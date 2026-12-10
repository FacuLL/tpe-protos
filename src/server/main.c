/**
 * main.c - servidor proxy SOCKSv5 concurrente.
 *
 * Interpreta los argumentos de línea de comandos, monta los sockets
 * pasivos (SOCKS y management) y atiende todas las conexiones en un único
 * hilo usando el selector (I/O no bloqueante multiplexada).
 *
 * Basado en ejemplos/main.c provisto por la cátedra (Juan F. Codagnone).
 */
#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "args.h"
#include "config.h"
#include "logger.h"
#include "metrics.h"
#include "mgmt.h"
#include "users.h"
#include "selector.h"
#include "socks5nio.h"

#define PORT_STR_LEN      6     /* "65535" + '\0' */
#define LISTEN_BACKLOG    SOMAXCONN
#define SELECTOR_INITIAL  1024
#define SELECT_TIMEOUT_S  1     /* también marca cada cuánto se revisan los timeouts */
#define MIN_CONNECTIONS   500   // Salta warning si no se soportan como minimo esta cantidad
/* sin -l / -L se escucha en una dirección IPv4 y otra IPv6: hasta 2 sockets por servicio */
#define MAX_LISTENERS     2

/** sockets pasivos de un servicio */
struct listeners {
    int    fds[MAX_LISTENERS];
    size_t count;
};

/**
 * SIGTERM/SIGINT. La primera pide un cierre ordenado: no se aceptan conexiones
 * nuevas y se termina cuando las abiertas terminan solas. La segunda corta todo.
 */
static volatile sig_atomic_t stop_requested  = false;
static volatile sig_atomic_t force_requested = false;

static void
sigterm_handler(const int signal) {
    (void) signal;
    if (stop_requested) {
        force_requested = true;
    }
    stop_requested = true;
}

/**
 * Crea un socket pasivo TCP no bloqueante escuchando en `addr':`port'.
 * `addr' debe ser una dirección numérica IPv4 o IPv6 (no se resuelve DNS).
 * Si es IPv6, `v6only' indica si acepta solo IPv6 o también IPv4 (dual stack).
 *
 * Retorna el fd, o -1 ante error (dejando un mensaje en `*err_msg').
 */
static int
create_passive_socket(const char *addr, const unsigned short port, const bool v6only,
                      const char **err_msg) {
    char port_str[PORT_STR_LEN];
    snprintf(port_str, sizeof(port_str), "%hu", port);

    struct addrinfo hints = {
        .ai_family   = AF_UNSPEC,
        .ai_socktype = SOCK_STREAM,
        .ai_protocol = IPPROTO_TCP,
        .ai_flags    = AI_PASSIVE | AI_NUMERICHOST | AI_NUMERICSERV,
    };
    struct addrinfo *res = NULL;
    if (getaddrinfo(addr, port_str, &hints, &res) != 0 || res == NULL) {
        errno    = EINVAL;
        *err_msg = "invalid listening address";
        return -1;
    }

    int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        *err_msg = "unable to create socket";
        goto fail;
    }

    // man 7 ip. no importa reportar nada si falla.
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &(int){ 1 }, sizeof(int));
    if (res->ai_family == AF_INET6) {
        // se fija siempre: el default del sistema (net.ipv6.bindv6only) varía
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &(int){ v6only ? 1 : 0 }, sizeof(int));
    }

    if (bind(fd, res->ai_addr, res->ai_addrlen) < 0) {
        *err_msg = "unable to bind socket";
        goto fail;
    }
    if (listen(fd, LISTEN_BACKLOG) < 0) {
        *err_msg = "unable to listen";
        goto fail;
    }
    if (selector_fd_set_nio(fd) == -1) {
        *err_msg = "unable to set socket as non-blocking";
        goto fail;
    }

    freeaddrinfo(res);
    return fd;

fail:
    if (fd >= 0) {
        close(fd);
    }
    freeaddrinfo(res);
    return -1;
}

/**
 * Abre los sockets pasivos de un servicio.
 *
 * Si se pidió una dirección (`addr' != NULL) se escucha solo en ella; si es "::" acepta
 * también IPv4 (dual stack). Si no, se escucha en `default_v4' y en `default_v6' con
 * dos sockets separados (el IPv6 con IPV6_V6ONLY): así las conexiones IPv4 se registran
 * como 1.2.3.4 y no como ::ffff:1.2.3.4, y en un host sin IPv6 el servicio igual arranca.
 * Alcanza con que se pueda abrir uno de los dos; la falla del otro se avisa por stderr.
 *
 * Retorna false ante error (dejando un mensaje en `*err_msg').
 */
static bool
open_listeners(const char *service, const char *addr, const char *default_v4,
               const char *default_v6, const unsigned short port,
               struct listeners *listeners, const char **err_msg) {
    const char *addrs[MAX_LISTENERS] = { addr, NULL };
    if (addr == NULL) {
        addrs[0] = default_v4;
        addrs[1] = default_v6;
    }

    listeners->count = 0;
    const char *last_err = NULL;
    for (size_t i = 0; i < MAX_LISTENERS && addrs[i] != NULL; i++) {
        const int fd = create_passive_socket(addrs[i], port, addr == NULL, &last_err);
        if (fd < 0) {
            if (addr == NULL) {
                const int saved_errno = errno; // para el perror de main si fallan los dos
                fprintf(stderr, "warning: %s not listening on %s:%hu: %s: %s\n",
                        service, addrs[i], port, last_err, strerror(saved_errno));
                errno = saved_errno;
            }
            continue;
        }
        listeners->fds[listeners->count++] = fd;
        // las IPv6 van entre corchetes: "[::]:1080" y no ":::1080".
        // Por stderr, como todos los mensajes del servidor: stdout es el registro de accesos
        const bool ipv6 = strchr(addrs[i], ':') != NULL;
        fprintf(stderr, "%s listening on %s%s%s:%hu\n", service,
                ipv6 ? "[" : "", addrs[i], ipv6 ? "]" : "", port);
    }

    if (listeners->count == 0) {
        *err_msg = last_err;
        return false;
    }
    return true;
}

/** registra en el selector todos los sockets pasivos de un servicio */
static selector_status
register_listeners(fd_selector selector, const struct listeners *listeners,
                   const struct fd_handler *handler) {
    for (size_t i = 0; i < listeners->count; i++) {
        const selector_status ss = selector_register(selector, listeners->fds[i], handler,
                                                     OP_READ, NULL);
        if (ss != SELECTOR_SUCCESS) {
            return ss;
        }
    }
    return SELECTOR_SUCCESS;
}

static void
close_listeners(struct listeners *listeners) {
    for (size_t i = 0; i < listeners->count; i++) {
        close(listeners->fds[i]);
    }
    listeners->count = 0;
}

/** deja de aceptar conexiones de un servicio: saca sus sockets pasivos del selector y los cierra */
static void
stop_listeners(fd_selector selector, struct listeners *listeners) {
    for (size_t i = 0; i < listeners->count; i++) {
        selector_unregister_fd(selector, listeners->fds[i]);
    }
    close_listeners(listeners);
}

int
main(const int argc, char **argv) {
    struct socks5args args;
    parse_args(argc, argv, &args);

    // no tenemos nada que leer de stdin
    close(STDIN_FILENO);

    const char      *err_msg  = NULL;
    selector_status  ss       = SELECTOR_SUCCESS;
    fd_selector      selector = NULL;
    struct listeners socks    = { .count = 0 };
    struct listeners mgmt     = { .count = 0 };
    int              ret      = 0;

    config_init(&args);
    metrics_init();
    users_init();
    for (int i = 0; i < MAX_USERS && args.users[i].name != NULL; i++) {
        if (users_add(args.users[i].name, args.users[i].pass) != USERS_OK) {
            fprintf(stderr, "invalid user: %s\n", args.users[i].name);
            ret = 1;
            goto finally;
        }
    }
    mgmt_init(&args);

    // SIGTERM/SIGINT: la primera cierra ordenadamente (espera las conexiones abiertas), la segunda corta todo.
    struct sigaction stop_action = { .sa_handler = sigterm_handler };
    sigemptyset(&stop_action.sa_mask);
    sigaction(SIGTERM, &stop_action, NULL);
    sigaction(SIGINT,  &stop_action, NULL);
    signal(SIGPIPE, SIG_IGN);

    // sin -l: todas las interfaces, IPv4 e IPv6
    if (!open_listeners("SOCKSv5", args.socks_addr, "0.0.0.0", "::", args.socks_port,
                        &socks, &err_msg)) {
        goto finally;
    }

    // el tope de conexiones sale del límite de fds que el sistema le dio al proceso
    const size_t max_connections = socksv5_init();
    fprintf(stderr, "Accepting up to %zu concurrent connections\n", max_connections);
    if (max_connections < MIN_CONNECTIONS) {
        fprintf(stderr, "warning: fd limit too low for %d connections (raise it with ulimit -n)\n",
                MIN_CONNECTIONS);
    }

    // sin -L: solo loopback, IPv4 e IPv6
    if (!open_listeners("Management", args.mng_addr, "127.0.0.1", "::1", args.mng_port,
                        &mgmt, &err_msg)) {
        goto finally;
    }

    const struct selector_init conf = {
        .signal = SIGALRM,
        .select_timeout = {
            .tv_sec  = SELECT_TIMEOUT_S,
            .tv_nsec = 0,
        },
    };
    if (selector_init(&conf) != SELECTOR_SUCCESS) {
        err_msg = "initializing selector";
        goto finally;
    }

    selector = selector_new(SELECTOR_INITIAL);
    if (selector == NULL) {
        err_msg = "unable to create selector";
        goto finally;
    }

    // el logger necesita el selector: escribe cuando el fd está listo (OP_WRITE)
    // los argumentos de la cátedra no tienen opción para el archivo del registro: va a
    // stdout (NULL) y quien opera el servidor lo redirige (socks5d ... > accesos.log)
    if (!logger_init(selector, NULL)) {
        err_msg = "initializing logger";
        goto finally;
    }

    const struct fd_handler socks_handler = {
        .handle_read  = socksv5_passive_accept,
        .handle_write = NULL,
        .handle_close = NULL, // nada que liberar
    };
    ss = register_listeners(selector, &socks, &socks_handler);
    if (ss != SELECTOR_SUCCESS) {
        err_msg = "registering SOCKS fd";
        goto finally;
    }
    // con el tope de conexiones lleno, socks5nio deja de leerlos (backlog)
    socksv5_set_listeners(selector, socks.fds, socks.count);

    const struct fd_handler mgmt_handler = {
        .handle_read  = mgmt_passive_accept,
        .handle_write = NULL,
        .handle_close = NULL, // nada que liberar
    };
    ss = register_listeners(selector, &mgmt, &mgmt_handler);
    if (ss != SELECTOR_SUCCESS) {
        err_msg = "registering management fd";
        goto finally;
    }

    bool draining = false;
    while (!force_requested) {
        err_msg = NULL;
        ss = selector_select(selector);
        if (ss != SELECTOR_SUCCESS) {
            err_msg = "serving";
            goto finally;
        }
        socksv5_timeout_sweep(selector);
        mgmt_timeout_sweep(selector);

        if (stop_requested && !draining) {
            // cierre ordenado: sin conexiones nuevas, las abiertas siguen hasta terminar
            // (los plazos del handshake y de inactividad siguen valiendo)
            draining = true;
            socksv5_set_listeners(selector, NULL, 0);
            stop_listeners(selector, &socks);
            stop_listeners(selector, &mgmt);
            // por stderr: stdout es el registro de accesos
            const size_t active = socksv5_open_connections();
            if (active > 0) {
                fprintf(stderr, "Signal received, not accepting new connections. Waiting for %zu "
                                "active connections to finish (Ctrl+C again to force)\n", active);
            }
        }
        if (draining && socksv5_open_connections() == 0) {
            break;
        }
    }
    fprintf(stderr, force_requested ? "Forced shutdown, cleaning up and exiting\n"
                                    : "Signal received, no active connections left. Cleaning up and exiting\n");

finally:
    if (ss != SELECTOR_SUCCESS) {
        fprintf(stderr, "%s: %s\n", (err_msg == NULL) ? "" : err_msg,
                ss == SELECTOR_IO ? strerror(errno) : selector_error(ss));
        ret = 2;
    } else if (err_msg != NULL) {
        perror(err_msg);
        ret = 1;
    }

    socksv5_set_listeners(NULL, NULL, 0);   // el selector deja de existir
    if (selector != NULL) {
        selector_destroy(selector);
    }
    selector_close();

    socksv5_pool_destroy();
    mgmt_destroy();
    users_destroy();
    // después de selector_destroy: el selector ya no usa el fd y vaciamos la cola
    logger_destroy();

    close_listeners(&socks);
    close_listeners(&mgmt);
    return ret;
}
