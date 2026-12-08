/**
 * socks5nio.c - atención de conexiones SOCKSv5.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "metrics.h"
#include "stm.h"

#include "socks5_connection.h"
#include "socks5nio.h"

#define N(x) (sizeof(x) / sizeof((x)[0]))

/**
 * plazo total desde el accept hasta entrar en COPY. Se mide desde el accept y
 * no por inactividad: si no, un cliente que manda un byte cada pocos segundos
 * retiene la conexión para siempre sin terminar el handshake (slowloris).
 */
#define SOCKS5_HANDSHAKE_TIMEOUT_MS (30 * 1000)
/**
 * al vencer un plazo, un estado con on_timeout puede seguir en lugar de cerrar
 * (p. ej. esperando al origen se le responde un error al cliente). Margen que
 * tiene para terminar: si vuelve a vencer, se cierra.
 */
#define SOCKS5_TIMEOUT_GRACE_MS     (5 * 1000)
/** máximo sin tráfico en COPY */
#define SOCKS5_IDLE_TIMEOUT_MS      (300 * 1000)
/** cada cuánto se recorre la lista de conexiones buscando vencidas */
#define SWEEP_INTERVAL_MS          250

/**
 * fds que no son de conexiones SOCKS: stdin/stdout/stderr, los dos sockets
 * pasivos, los fds de reserva de SOCKS y de management, el log, las sesiones
 * de management (MGMT_MAX_SESSIONS, 4, en mgmt.c) y los fds temporales de
 * getaddrinfo. Si cambia alguno de esos topes, revisar este número.
 */
#define SOCKS5_RESERVED_FDS        16

/** conexiones vivas (lista doblemente enlazada), para los timeouts */
static struct socks5_connection_data *connections = NULL;

/**
 * fd de reserva: si accept falla por falta de fds se cierra este para poder
 * aceptar y rechazar la conexión pendiente.
 */
static int spare_fd = -1;

/** tope de conexiones simultáneas (socksv5_init) y conexiones abiertas ahora */
static size_t max_connections  = 0;
static size_t open_connections = 0;

/**
 * sockets pasivos SOCKS (socksv5_set_listeners; el array es de quien llama).
 * Con el tope lleno se deja de leerlos (OP_NOOP): las conexiones nuevas
 * esperan en el backlog de listen() y se aceptan cuando se libera lugar.
 */
static fd_selector listener_selector = NULL;
static const int  *listener_fds      = NULL;
static size_t      listener_count    = 0;
static bool        accepting         = true;

static struct socks5_connection_data *socks_new(int client_fd);
static void set_accepting(bool on);
static void socks_destroy(struct socks5_connection_data *data);

static const struct state_definition socks5_states[] = {
    {
        .state          = HELLO_READ,
        .on_arrival     = hello_read_init,
        .on_departure   = hello_read_close,
        .on_read_ready  = hello_read,
    },
    {
        .state          = HELLO_WRITE,
        .on_arrival     = hello_write_init,
        .on_write_ready = hello_write,
    },
    {
        .state          = AUTH_USERPASS_READ,
        .on_arrival     = auth_read_init,
        .on_departure   = auth_read_close,
        .on_read_ready  = auth_read,
    },
    {
        .state          = AUTH_USERPASS_WRITE,
        .on_arrival     = auth_write_init,
        .on_write_ready = auth_write,
    },
    {
        .state          = REQUEST_READ,
        .on_arrival     = request_read_init,
        .on_departure   = request_read_close,
        .on_read_ready  = request_read,
    },
    {
        .state          = REQUEST_RESOLV,
        .on_arrival     = request_resolv_init,
        .on_block_ready = request_resolv_done,
        .on_timeout     = request_resolv_timeout,
    },
    {
        .state          = REQUEST_CONNECTING,
        .on_arrival     = request_connecting_init,
        .on_write_ready = request_connecting,
        .on_timeout     = request_connecting_timeout,
    },
    {
        .state          = REQUEST_WRITE,
        .on_arrival     = request_write_init,
        .on_write_ready = request_write,
    },
    {
        .state          = COPY,
        .on_arrival     = copy_init,
        .on_read_ready  = copy_read,
        .on_write_ready = copy_write,
    },
    { .state = DONE  },
    { .state = ERROR },
};

// Handlers del selector

static void socksv5_read (struct selector_key *key);
static void socksv5_write(struct selector_key *key);
static void socksv5_block(struct selector_key *key);
static void socksv5_close(struct selector_key *key);
static void socksv5_done (struct selector_key *key);

const struct fd_handler socks5_handler = {
    .handle_read  = socksv5_read,
    .handle_write = socksv5_write,
    .handle_block = socksv5_block,
    .handle_close = socksv5_close,
};

/**
 * milisegundos de CLOCK_MONOTONIC (no salta si cambia la hora del sistema).
 * Con segundos enteros el plazo efectivo quedaba hasta 1 s más corto.
 */
static uint64_t
now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000 + (uint64_t) ts.tv_nsec / 1000000;
}

static void
socksv5_read(struct selector_key *key) {
    ATTACHMENT(key)->last_activity = now_ms();
    const enum socks5_state st = stm_handler_read(&ATTACHMENT(key)->stm, key);
    if (st == ERROR || st == DONE) {
        socksv5_done(key);
    }
}

static void
socksv5_write(struct selector_key *key) {
    ATTACHMENT(key)->last_activity = now_ms();
    const enum socks5_state st = stm_handler_write(&ATTACHMENT(key)->stm, key);
    if (st == ERROR || st == DONE) {
        socksv5_done(key);
    }
}

static void
socksv5_block(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    if (s->resolv_job == NULL) {
        // notificación de una resolución abandonada cuyo fd se reusó para otra
        // conexión: no es para esta (stm abortaría sin on_block_ready)
        return;
    }
    s->last_activity = now_ms();
    const enum socks5_state st = stm_handler_block(&s->stm, key);
    if (st == ERROR || st == DONE) {
        socksv5_done(key);
    }
}

/** el selector lo invoca al desregistrar cada fd */
static void
socksv5_close(struct selector_key *key) {
    socks_destroy(ATTACHMENT(key));
}

/** desregistra y cierra ambos fds (cada desregistro libera una referencia) */
static void
socksv5_done(struct selector_key *key) {
    // se copian antes: el último unregister libera la estructura
    const int fds[] = {
        ATTACHMENT(key)->client_fd,
        ATTACHMENT(key)->origin_fd,
    };
    for (unsigned i = 0; i < N(fds); i++) {
        if (fds[i] != -1) {
            if (selector_unregister_fd(key->s, fds[i]) != SELECTOR_SUCCESS) {
                abort();
            }
            close(fds[i]);
        }
    }
}

////////////////////////////////////////////////////////////////////////////////

void
socksv5_passive_accept(struct selector_key *key) {
    struct sockaddr_storage client_addr;
    socklen_t client_addr_len = sizeof(client_addr);
    struct socks5_connection_data *data = NULL;

    if (open_connections >= max_connections) {
        // no debería pasar (con el tope lleno no se lee el socket pasivo), pero
        // si pasa la conexión se deja en el backlog en vez de aceptarla
        set_accepting(false);
        return;
    }
    const int client = accept(key->fd, (struct sockaddr *) &client_addr, &client_addr_len);
    if (client == -1) {
        if ((errno == EMFILE || errno == ENFILE) && spare_fd != -1) {
            // sin fds la conexión queda en el backlog y pselect avisa de nuevo
            // en cada vuelta (loop al 100% de CPU). Se libera el fd de reserva
            // para aceptarla y cerrarla en el acto.
            close(spare_fd);
            const int rejected = accept(key->fd, NULL, NULL);
            if (rejected != -1) {
                close(rejected);
            }
            spare_fd = open("/dev/null", O_RDONLY);
        }
        return;
    }
    if (selector_fd_set_nio(client) == -1) {
        goto fail;
    }
    data = socks_new(client);
    if (data == NULL) {
        goto fail;
    }
    memcpy(&data->client_addr, &client_addr, client_addr_len);
    data->client_addr_len = client_addr_len;

    if (selector_register(key->s, client, &socks5_handler, OP_READ, data) != SELECTOR_SUCCESS) {
        goto fail;
    }
    return;

fail:
    close(client);
    socks_destroy(data);
}

size_t
socksv5_init(void) {
    // fds que el proceso puede abrir; el selector (pselect) además no admite
    // fds >= FD_SETSIZE, así que no sirve contar más allá de eso
    size_t usable = FD_SETSIZE;
    struct rlimit rl;
    if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY
        && rl.rlim_cur < usable) {
        usable = (size_t) rl.rlim_cur;
    }

    // cada conexión usa dos fds: cliente y origen
    max_connections = usable > SOCKS5_RESERVED_FDS ? (usable - SOCKS5_RESERVED_FDS) / 2 : 0;

    spare_fd = open("/dev/null", O_RDONLY);
    return max_connections;
}

void
socksv5_timeout_sweep(fd_selector s) {
    static uint64_t last_sweep = 0;
    const uint64_t now = now_ms();
    if (now - last_sweep < SWEEP_INTERVAL_MS) {
        return;   // no hace falta recorrer la lista en cada evento
    }
    last_sweep = now;

    struct socks5_connection_data *next;
    for (struct socks5_connection_data *c = connections; c != NULL; c = next) {
        next = c->next;   // socksv5_done puede liberar `c'
        const bool     in_copy = stm_state(&c->stm) == COPY;
        const uint64_t since   = in_copy ? c->last_activity : c->accepted_at;
        const uint64_t limit   = in_copy ? SOCKS5_IDLE_TIMEOUT_MS
                               : SOCKS5_HANDSHAKE_TIMEOUT_MS + (c->timed_out ? SOCKS5_TIMEOUT_GRACE_MS : 0);
        if (now - since < limit) {
            continue;
        }

        struct selector_key key = { .s = s, .fd = c->client_fd, .data = c };
        if (!c->timed_out) {
            // cada estado decide (on_timeout); los que no lo definen van a ERROR
            c->timed_out = true;
            const unsigned st = stm_handler_timeout(&c->stm, &key, ERROR);
            if (st != ERROR && st != DONE) {
                continue;
            }
        }
        socksv5_done(&key);
    }
}

void
socksv5_set_listeners(fd_selector s, const int *fds, const size_t count) {
    listener_selector = s;
    listener_fds      = fds;
    listener_count    = count;
    for (size_t i = 0; i < count && !accepting; i++) {
        selector_set_interest(s, fds[i], OP_NOOP);
    }
}

/**
 * prende o apaga la lectura de los sockets pasivos: apagada, el kernel
 * encola las conexiones nuevas en el backlog hasta que se libere lugar
 */
static void
set_accepting(const bool on) {
    if (on == accepting) {
        return;
    }
    accepting = on;
    for (size_t i = 0; i < listener_count; i++) {
        selector_set_interest(listener_selector, listener_fds[i], on ? OP_READ : OP_NOOP);
    }
}

size_t
socksv5_open_connections(void) {
    return open_connections;
}

void
socksv5_pool_destroy(void) {
    if (spare_fd != -1) {
        close(spare_fd);
        spare_fd = -1;
    }
}

static struct socks5_connection_data *
socks_new(const int client_fd) {
    struct socks5_connection_data *data = calloc(1, sizeof(*data));
    if (data == NULL) {
        return NULL;
    }
    data->client_fd  = client_fd;
    data->origin_fd  = -1;
    data->references = 1;

    const size_t size = config_get()->io_buffer_size;
    uint8_t *from_client_raw = malloc(size);
    uint8_t *to_client_raw   = malloc(size);
    if (from_client_raw == NULL || to_client_raw == NULL) {
        free(from_client_raw);
        free(to_client_raw);
        free(data);
        return NULL;
    }
    buffer_init(&data->from_client, size, from_client_raw);
    buffer_init(&data->to_client,   size, to_client_raw);

    data->stm.initial   = HELLO_READ;
    data->stm.states    = socks5_states;
    data->stm.max_state = N(socks5_states) - 1;
    stm_init(&data->stm);

    data->accepted_at   = now_ms();
    data->last_activity = data->accepted_at;
    data->next = connections;
    if (connections != NULL) {
        connections->prev = data;
    }
    connections = data;
    open_connections++;
    if (open_connections >= max_connections) {
        set_accepting(false);   // tope lleno: las nuevas esperan en el backlog
    }

    // balanceado con metrics_connection_closed en socks_destroy
    metrics_connection_opened();
    return data;
}

/** libera una referencia; destruye la conexión al liberar la última */
static void
socks_destroy(struct socks5_connection_data *data) {
    if (data == NULL) {
        return;
    }
    if (data->references > 1) {
        data->references--;
        return;
    }
    request_resolv_abandon(data);   // si se destruye mientras resuelve (timeout, apagado)

    if (data->prev != NULL) {
        data->prev->next = data->next;
    } else {
        connections = data->next;
    }
    if (data->next != NULL) {
        data->next->prev = data->prev;
    }
    open_connections--;
    if (open_connections < max_connections) {
        set_accepting(true);
    }

    if (data->origin_resolution != NULL) {
        freeaddrinfo(data->origin_resolution);
    }
    free(data->from_client.data);
    free(data->to_client.data);
    free(data);
    metrics_connection_closed();
}
