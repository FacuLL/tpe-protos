/**
 * logger.c - registro de accesos y de credenciales capturadas.
 *
 * Las líneas se arman al instante pero NO se escriben al instante: se encolan
 * en un buffer en memoria y el selector avisa (OP_WRITE) cuando el fd acepta
 * datos. Así un disco lento o una terminal trabada no frenan al servidor.
 *
 * Si la cola se llena, la línea nueva se descarta entera (nunca a medias) y
 * se cuenta en metrics (log_lines_dropped).
 *
 * Formato: una línea por evento, campos separados por TAB:
 *   2026-11-30T18:04:05Z  A  juan  192.168.0.5:51234  www.itba.edu.ar:443  00
 *   2026-11-30T18:04:09Z  P  juan  192.168.0.5:51240  pop.test:110  POP3  ana  secreto
 *   (A = acceso, P = credenciales capturadas)
 *
 * No hay mutex: todo se invoca desde el hilo del selector.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "buffer.h"
#include "logger.h"
#include "metrics.h"
#include "netutils.h"

/** tamaño de la cola en memoria */
#define LOG_QUEUE_SIZE (64 * 1024)
/** una línea con todos los campos al máximo (4 x 255 + direcciones) entra holgada */
#define LOG_LINE_MAX   2048
/** largo máximo de un campo de texto (RFC 1929 / FQDN) */
#define LOG_FIELD_MAX  256

static uint8_t     queue_data[LOG_QUEUE_SIZE];
static buffer      queue;
static fd_selector selector;
static int         log_fd = -1;
/** flags originales del fd, para devolverlo como estaba (stdout es compartido) */
static int         saved_flags;

static void logger_write(struct selector_key *key);

static const struct fd_handler logger_handler = {
    .handle_write = logger_write,
    // handle_close NULL: el fd lo cierra logger_destroy, después de vaciar la cola
};

bool
logger_init(fd_selector s, const char *path) {
    log_fd = (path == NULL)
           ? STDOUT_FILENO
           : open(path, O_WRONLY | O_CREAT | O_APPEND, 0640);
    if (log_fd < 0) {
        return false;
    }
    saved_flags = fcntl(log_fd, F_GETFL);
    if (saved_flags == -1 || selector_fd_set_nio(log_fd) == -1
     || selector_register(s, log_fd, &logger_handler, OP_NOOP, NULL) != SELECTOR_SUCCESS) {
        if (log_fd != STDOUT_FILENO) {
            close(log_fd);
        }
        log_fd = -1;
        return false;
    }
    selector = s;
    buffer_init(&queue, sizeof(queue_data), queue_data);
    return true;
}

/** el selector avisa que el fd acepta datos: escribimos lo que se pueda */
static void
logger_write(struct selector_key *key) {
    size_t n;
    uint8_t *p = buffer_read_ptr(&queue, &n);
    const ssize_t w = write(key->fd, p, n);
    if (w > 0) {
        // escritura parcial: avanzamos solo lo escrito, el resto queda para la próxima
        buffer_read_adv(&queue, w);
    } else if (w < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
        // error real (disco lleno, stdout cerrado...): perdemos lo pendiente
        // en lugar de reintentar para siempre
        buffer_reset(&queue);
    }
    if (!buffer_can_read(&queue)) {
        // nada más que escribir: si siguiéramos con OP_WRITE el selector
        // nos despertaría en cada vuelta sin motivo
        selector_set_interest_key(key, OP_NOOP);
    }
}

/** agrega una línea completa a la cola, o la descarta entera si no entra */
static void
enqueue(const char *line, const size_t len) {
    size_t space;
    uint8_t *w = buffer_write_ptr(&queue, &space);
    if (len > space) {
        // lo ya escrito libera lugar al principio: lo recuperamos
        buffer_compact(&queue);
        w = buffer_write_ptr(&queue, &space);
    }
    if (len > space) {
        metrics_log_line_dropped();
        return;
    }
    memcpy(w, line, len);
    buffer_write_adv(&queue, (ssize_t) len);
    selector_set_interest(selector, log_fd, OP_WRITE);
}

/**
 * copia `in' a `out' reemplazando los caracteres de control por '?'.
 * Los campos vienen de la red (usuario, FQDN, credenciales): sin esto, un
 * "\n" en un nombre de dominio inventaría una línea falsa en el registro.
 */
static const char *
clean(const char *in, char *out) {
    if (in == NULL) {
        return "-";
    }
    size_t i = 0;
    for (; in[i] != '\0' && i < LOG_FIELD_MAX - 1; i++) {
        const unsigned char c = (unsigned char) in[i];
        out[i] = (c < 0x20 || c == 0x7F) ? '?' : (char) c;
    }
    out[i] = '\0';
    return out;
}

/** escribe en `out' la fecha y hora actual en UTC (ISO 8601) */
static void
timestamp(char *out, const size_t size) {
    const time_t now = time(NULL);
    struct tm tm;
    gmtime_r(&now, &tm);
    strftime(out, size, "%Y-%m-%dT%H:%M:%SZ", &tm);
}

void
log_access(const char *user, const struct sockaddr *client,
           const char *dest_host, const uint16_t dest_port, const uint8_t reply) {
    if (log_fd < 0) {
        return;
    }
    char ts[32], addr[SOCKADDR_TO_HUMAN_MIN], u[LOG_FIELD_MAX], h[LOG_FIELD_MAX];
    char line[LOG_LINE_MAX];
    timestamp(ts, sizeof(ts));
    sockaddr_to_human(addr, sizeof(addr), client);

    const int len = snprintf(line, sizeof(line), "%s\tA\t%s\t%s\t%s:%u\t%02X\n",
                             ts, clean(user, u), addr, clean(dest_host, h),
                             (unsigned) dest_port, (unsigned) reply);
    if (len > 0 && (size_t) len < sizeof(line)) {
        enqueue(line, (size_t) len);
    }
}

void
log_credentials(const char *user, const struct sockaddr *client,
                const char *dest_host, const uint16_t dest_port,
                const char *protocol,
                const char *username, const char *password) {
    if (log_fd < 0) {
        return;
    }
    char ts[32], addr[SOCKADDR_TO_HUMAN_MIN];
    char u[LOG_FIELD_MAX], h[LOG_FIELD_MAX], pr[LOG_FIELD_MAX];
    char cu[LOG_FIELD_MAX], cp[LOG_FIELD_MAX];
    char line[LOG_LINE_MAX];
    timestamp(ts, sizeof(ts));
    sockaddr_to_human(addr, sizeof(addr), client);

    const int len = snprintf(line, sizeof(line), "%s\tP\t%s\t%s\t%s:%u\t%s\t%s\t%s\n",
                             ts, clean(user, u), addr, clean(dest_host, h),
                             (unsigned) dest_port, clean(protocol, pr),
                             clean(username, cu), clean(password, cp));
    if (len > 0 && (size_t) len < sizeof(line)) {
        enqueue(line, (size_t) len);
    }
}

void
logger_destroy(void) {
    if (log_fd < 0) {
        return;
    }
    // al terminar sí bloqueamos: preferimos no perder las últimas líneas
    fcntl(log_fd, F_SETFL, saved_flags & ~O_NONBLOCK);
    while (buffer_can_read(&queue)) {
        size_t n;
        uint8_t *p = buffer_read_ptr(&queue, &n);
        const ssize_t w = write(log_fd, p, n);
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w <= 0) {
            break;
        }
        buffer_read_adv(&queue, w);
    }
    // stdout se devuelve como estaba: lo comparte la terminal/shell
    fcntl(log_fd, F_SETFL, saved_flags);
    if (log_fd != STDOUT_FILENO) {
        close(log_fd);
    }
    log_fd = -1;
}
