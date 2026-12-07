/**
 * mgmt.c - servicio de monitoreo y configuración.
 * Esta parte maneja las conexiones de administradores (accept, lectura, escritura, cierre, timeouts)
 * y corta lo recibido en líneas. Qué se responde a cada línea (los comandos) está en mgmt_commands.c.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "buffer.h"
#include "mgmt.h"
#include "mgmt_internal.h"

/** el Greeting del protocolo */
#define MGMT_GREETING     "+OK BOBI-P 1\r\n"
/** errores seguidos del cliente (SYNTAX, UNKNOWN, TOOLONG, STATE) antes de cerrar */
#define MGMT_MAX_CONSECUTIVE_ERRORS  5
/**
 * plazo total desde el accept para autenticarse. Se mide desde el accept y no por inactividad:
 * si no, un cliente que manda un byte por segundo sin completar nunca la línea retiene la sesión
 * para siempre (slowloris). Es el mismo criterio que el handshake SOCKS
 */
#define MGMT_AUTH_TIMEOUT_MS         (30 * 1000)
/** ya autenticada, máximo sin recibir nada antes de cerrar la sesión */
#define MGMT_IDLE_TIMEOUT_MS         (300 * 1000)
/**
 * sesiones simultáneas. Cada una usa un fd, y esos fds salen de los que el proxy
 * deja fuera de su tope de conexiones (SOCKS5_RESERVED_FDS en socks5nio.c): sin tope,
 * las sesiones de management le quitan fds a las conexiones SOCKS ya prometidas
 */
#define MGMT_MAX_SESSIONS            4

/** primera conexión de la lista de abiertas (NULL si no hay ninguna) */
static struct management_connection *open_connections = NULL;

/** cuántas sesiones hay abiertas, para no pasar MGMT_MAX_SESSIONS */
static size_t open_sessions = 0;

/**
 * fd de reserva: si accept falla por falta de fds se cierra este para poder
 * aceptar y cerrar la conexión pendiente (mismo truco que el accept SOCKS)
 */
static int spare_fd = -1;

static void mgmt_read (struct selector_key *key);
static void mgmt_write(struct selector_key *key);
static void mgmt_close(struct selector_key *key);

static const struct fd_handler mgmt_handler = {
    .handle_read  = mgmt_read,
    .handle_write = mgmt_write,
    .handle_close = mgmt_close,
};

/** la conexión que se guardó en el selector al registrar el fd */
static struct management_connection *connection_of(struct selector_key *key) {
    return key->data;
}

/**
 * milisegundos del reloj monotónico, que no salta si alguien cambia la hora de la máquina.
 * Con segundos enteros el plazo efectivo quedaba hasta 1 s más corto
 */
static uint64_t now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t) now.tv_sec * 1000 + (uint64_t) now.tv_nsec / 1000000;
}

/** la agrega al principio de la lista de conexiones abiertas */
static void add_to_open_connections(struct management_connection *connection) {
    connection->previous = NULL;
    connection->next = open_connections;
    if (open_connections != NULL) {
        open_connections->previous = connection;
    }
    open_connections = connection;
}

/** la saca de la lista uniendo a su anterior con su siguiente. Con los dos punteros no hace falta recorrer */
static void remove_from_open_connections(struct management_connection *connection) {
    if (connection->previous != NULL) {
        connection->previous->next = connection->next;
    } else {
        open_connections = connection->next;
    }
    if (connection->next != NULL) {
        connection->next->previous = connection->previous;
    }
}

/** copia el string 's' al buffer de salida, da false si no entra */
bool output_append(struct management_connection *connection, const char *s) {
    const size_t len = strlen(s);
    size_t free_space;
    uint8_t *destination = buffer_write_ptr(&connection->output, &free_space);
    if (len > free_space) {
        return false;
    }
    memcpy(destination, s, len);
    buffer_write_adv(&connection->output, len);
    return true;
}

/** como output_append, pero arma el texto con un formato de printf. Da false si no entra */
bool output_append_format(struct management_connection *connection, const char *format, ...) {
    size_t free_space;
    char *destination = (char *) buffer_write_ptr(&connection->output, &free_space);

    va_list arguments;
    va_start(arguments, format);
    const int length = vsnprintf(destination, free_space, format, arguments);
    va_end(arguments);

    // vsnprintf también escribe el '\0' del final, por eso con length == free_space ya no entra
    if (length < 0 || (size_t) length >= free_space) {
        return false;
    }
    buffer_write_adv(&connection->output, length);
    return true;
}

/** responde un error de los que cuentan para cortar la sesión por errores seguidos */
void reply_client_error(struct management_connection *connection, const char *reply) {
    output_append(connection, reply);
    connection->consecutive_errors++;
    if (connection->consecutive_errors >= MGMT_MAX_CONSECUTIVE_ERRORS) {
        connection->close_after_reply = true;
    }
}

/** desregistra el fd. El selector llama a mgmt_close, que libera todo */
static void end_connection(struct selector_key *key) {
    selector_unregister_fd(key->s, key->fd);
}

/** cuántos bytes hay desde read hasta el primer \n inclusive, o 0 si todavía no llegó */
static size_t line_length(buffer *input) {
    size_t pending;
    uint8_t *start = buffer_read_ptr(input, &pending);
    for (size_t i = 0; i < pending; i++) {
        if (start[i] == '\n') {
            return i + 1;
        }
    }
    return 0;
}

/** saca la línea del buffer de entrada y la copia a 'line' como string sin el \n (y sin el \r de antes si está) */
static void take_line(buffer *input, size_t length, char *line) {
    size_t pending;
    uint8_t *start = buffer_read_ptr(input, &pending);
    size_t text_length = length - 1;
    if (text_length > 0 && start[text_length - 1] == '\r') {
        text_length--;
    }
    memcpy(line, start, text_length);
    line[text_length] = '\0';
    buffer_read_adv(input, length);
}

/**
 * envía lo que haya en el buffer de salida (un solo send).
 *
 * Retorna true si quedó todo enviado y la sesión sigue: se puede atender el próximo
 * pedido. Si no entró todo queda en OP_WRITE y el resto sale en mgmt_write. Si la
 * conexión terminó (error de I/O, QUIT o un límite alcanzado) ya está liberada.
 */
static bool flush_output(struct selector_key *key) {
    struct management_connection *connection = connection_of(key);
    size_t pending;
    uint8_t *to_send = buffer_read_ptr(&connection->output, &pending);

    if (pending > 0) {
        const ssize_t sent = send(key->fd, to_send, pending, MSG_NOSIGNAL);
        if (sent == -1) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
                selector_set_interest_key(key, OP_WRITE);   // se reintenta cuando haya lugar
                return false;
            }
            end_connection(key); // EPIPE, ECONNRESET...: la conexión murió (>_<)
            return false;
        }
        buffer_read_adv(&connection->output, sent);
        if (buffer_can_read(&connection->output)) {
            selector_set_interest_key(key, OP_WRITE);
            return false;
        }
    }

    if (connection->close_after_reply) {
        end_connection(key); // QUIT o se alcanzó un límite de errores, termina la conexión
        return false;
    }
    return true;
}

/**
 * atiende los pedidos completos que haya en el buffer de entrada. La respuesta de cada
 * uno se manda en el momento (select -> read -> write, sin esperar otra vuelta del
 * selector); si no entra toda, se sigue en mgmt_write y los pedidos que quedan esperan.
 * Cuando no queda ningún pedido completo, pasa a OP_READ a esperar más bytes.
 *
 * La llaman mgmt_read cuando llegan bytes y mgmt_write cuando termina de mandar
 * una respuesta, porque puede haber otro pedido esperando que ya se leyó.
 * Es un loop y no recursión: un cliente puede mandar cientos de pedidos de una vez.
 */
static void serve_requests(struct selector_key *key) {
    struct management_connection *connection = connection_of(key);

    for (;;) {
        if (connection->discarding_long_line) {
            size_t rest_of_long_line = line_length(&connection->input);
            if (rest_of_long_line == 0) {
                // todavía no terminó la línea larga (sigue sin aparecer el \n), se tira todo lo que llegó
                buffer_reset(&connection->input);
                selector_set_interest_key(key, OP_READ);
                return;
            }
            buffer_read_adv(&connection->input, rest_of_long_line);
            connection->discarding_long_line = false;
        }

        size_t length = line_length(&connection->input);
        if (length > 0) {
            char line[MGMT_LINE_MAX];
            take_line(&connection->input, length, line);
            process_request(connection, line);
        } else {
            // la línea llegó a medias: se lleva al principio para hacerle lugar al resto
            buffer_compact(&connection->input);
            if (buffer_can_write(&connection->input)) {
                selector_set_interest_key(key, OP_READ);
                return;
            }
            // el buffer se llenó y no apareció el \n: el pedido pasa el tope
            buffer_reset(&connection->input);
            connection->discarding_long_line = true;
            reply_client_error(connection, "-ERR TOOLONG request exceeds 1024 bytes\r\n");
        }

        if (!flush_output(key)) {
            return;   // quedó respuesta pendiente (OP_WRITE) o la conexión terminó
        }
    }
}

void mgmt_init(const struct socks5args *args) {
    commands_set_admins(args->admins);
    spare_fd = open("/dev/null", O_RDONLY);
}

void mgmt_destroy(void) {
    if (spare_fd != -1) {
        close(spare_fd);
        spare_fd = -1;
    }
}

void mgmt_passive_accept(struct selector_key *key) {
    const int client_fd = accept(key->fd, NULL, NULL);
    if (client_fd == -1) {
        if ((errno == EMFILE || errno == ENFILE) && spare_fd != -1) {
            // sin fds la conexión queda en el backlog y pselect avisa de nuevo en cada vuelta
            // (loop al 100% de CPU). Se libera el fd de reserva para aceptarla y cerrarla en el acto
            close(spare_fd);
            const int rejected = accept(key->fd, NULL, NULL);
            if (rejected != -1) {
                close(rejected);
            }
            spare_fd = open("/dev/null", O_RDONLY);
        }
        return;
    }
    if (open_sessions >= MGMT_MAX_SESSIONS) {
        // lleno: se acepta solo para sacarla del backlog (si no, pselect avisa en cada vuelta) y se cierra
        close(client_fd);
        return;
    }
    if (selector_fd_set_nio(client_fd) == -1) {
        close(client_fd);
        return;
    }
    struct management_connection *connection = calloc(1, sizeof(*connection));
    if (connection == NULL) {
        close(client_fd);
        return;
    }
    connection->fd = client_fd;
    connection->accepted_at   = now_ms();
    connection->last_activity = connection->accepted_at;
    buffer_init(&connection->input,  sizeof(connection->input_bytes),  connection->input_bytes);
    buffer_init(&connection->output, sizeof(connection->output_bytes), connection->output_bytes);

    output_append(connection, MGMT_GREETING);

    if (selector_register(key->s, client_fd, &mgmt_handler, OP_NOOP, connection) != SELECTOR_SUCCESS) {
        free(connection);
        close(client_fd);
        return;
    }
    add_to_open_connections(connection);
    open_sessions++;

    // el saludo se manda ya; si no entra, queda en OP_WRITE
    struct selector_key connection_key = { .s = key->s, .fd = client_fd, .data = connection };
    if (flush_output(&connection_key)) {
        serve_requests(&connection_key);   // nada que atender todavía: pasa a OP_READ
    }
}

/**
 * cierra las sesiones vencidas: las que no se autenticaron a los MGMT_AUTH_TIMEOUT_MS del accept,
 * y las autenticadas que pasaron MGMT_IDLE_TIMEOUT_MS sin recibir nada.
 * Solo cuenta lo recibido: un cliente que no lee sus respuestas queda trabado en OP_WRITE,
 * no se le lee nada, y también termina cerrado
 */
void mgmt_timeout_sweep(fd_selector selector) {
    const uint64_t now = now_ms();
    struct management_connection *connection = open_connections;
    while (connection != NULL) {
        // se guarda antes, porque desregistrar el fd llama a mgmt_close, que libera 'connection'
        struct management_connection *next = connection->next;
        const bool expired = connection->authenticated
                           ? now - connection->last_activity >= MGMT_IDLE_TIMEOUT_MS
                           : now - connection->accepted_at   >= MGMT_AUTH_TIMEOUT_MS;
        if (expired) {
            selector_unregister_fd(selector, connection->fd);
        }
        connection = next;
    }
}

/** el resto de una respuesta que no entró al mandarla desde serve_requests */
static void mgmt_write(struct selector_key *key) {
    if (flush_output(key)) {
        // se envió toda la respuesta, sigue con el próximo pedido
        serve_requests(key);
    }
}

/** lee lo que llegó y atiende el pedido si ya está completo */
static void mgmt_read(struct selector_key *key) {
    struct management_connection *connection = connection_of(key);
    size_t free_space;
    uint8_t *destination = buffer_write_ptr(&connection->input, &free_space);

    const ssize_t received = recv(key->fd, destination, free_space, 0);
    if (received == 0) {
        end_connection(key); // el cliente cerró (FIN)
        return;
    }
    if (received == -1) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return;
        }
        end_connection(key); // ECONNRESET y similares
        return;
    }
    connection->last_activity = now_ms();
    buffer_write_adv(&connection->input, received);
    serve_requests(key);
}

/** el selector lo llama al des-registrar el fd, también al apagar el servidor */
static void mgmt_close(struct selector_key *key) {
    struct management_connection *connection = connection_of(key);
    remove_from_open_connections(connection);
    open_sessions--;
    close(key->fd);
    free(connection);
}
