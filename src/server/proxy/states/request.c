#include "request.h"

#include <arpa/inet.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include "buffer_io.h"
#include "logger.h"
#include "metrics.h"
#include "socks5_connection.h"

/** parsea lo que haya en from_client y, si el pedido está completo, decide qué hacer */
static unsigned request_process(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct request_st *d = &s->client.request;

    bool errored = false;
    const enum request_state st = request_consume(&s->from_client, &d->parser, &errored);
    if (!request_is_done(st, NULL)) {
        // faltan bytes
        return REQUEST_READ;
    }
    if (errored) {
        if (st == REQUEST_ERROR_UNSUPPORTED_ATYP) {
            // el pedido es SOCKS válido pero no sabemos leer la dirección: se avisa y se cierra
            d->reply = SOCKS5_REPLY_ADDRESS_TYPE_NOT_SUPPORTED;
            return REQUEST_WRITE;
        }
        // versión inválida o largo inválido: no hay nada coherente que responder
        return ERROR;
    }

    if (d->request.cmd != SOCKS5_CMD_CONNECT) {
        d->reply = SOCKS5_REPLY_COMMAND_NOT_SUPPORTED;
        return REQUEST_WRITE;
    }

    switch (d->request.dest_atyp) {
        case SOCKS5_ATYP_DOMAINNAME:
            return REQUEST_RESOLV;
        case SOCKS5_ATYP_IPV4:
        case SOCKS5_ATYP_IPV6:
            // no hace falta resolver, es una ip
            return REQUEST_CONNECTING;
        default:
            // el parser no debería terminar sin error con otro ATYP
            d->reply = SOCKS5_REPLY_ADDRESS_TYPE_NOT_SUPPORTED;
            return REQUEST_WRITE;
    }
}

unsigned request_read_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct request_st * data = &s->client.request;
    data->parser.request = &data->request;
    request_parser_init(&data->parser);
    // Respuesta default
    data->reply = SOCKS5_REPLY_GENERAL_FAILURE;

    selector_set_interest(key->s, s->client_fd, OP_READ);

    if (buffer_can_read(&s->from_client)) {
        // pipelining: el pedido llegó junto con el auth (o el hello) y ya está
        // en el buffer. Sin esto no llega ningún OP_READ que lo procese.
        return request_process(key);
    }
    return state;
}

unsigned request_read(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    switch (buffer_recv(key->fd, &s->from_client, NULL)) {
        case IO_OK:
            break;
        case IO_AGAIN:
            return REQUEST_READ;
        default:
            // IO_EOF (el cliente cerró a mitad del handshake), IO_FULL o IO_ERROR
            return ERROR;
    }
    return request_process(key);
}

void request_read_close(const unsigned state, struct selector_key *key) {
    (void) state;
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct request_st * data = &s->client.request;
    request_parser_close(&data->parser);
}

/**
 * trabajo de resolución. Es dueño de todo lo que usa el hilo, que nunca toca
 * la conexión: la conexión puede destruirse mientras resuelve (timeout o
 * apagado del servidor) y el hilo no se puede cancelar en medio de getaddrinfo.
 */
struct resolv_job {
    fd_selector      selector;
    int              client_fd;
    char             fqdn[256];
    char             port[6];       // "65535" + '\0'
    struct addrinfo *res;
    int              err;
    /** la conexión se destruyó: el hilo libera el job al terminar */
    bool             orphaned;
    /** el hilo terminó y notificó: el job pasa a ser de la conexión */
    bool             notified;
};

/**
 * protege orphaned/notified. El hilo lo mantiene tomado mientras notifica, así
 * la conexión (y el selector) no se destruyen en el medio.
 */
static pthread_mutex_t resolv_mutex = PTHREAD_MUTEX_INITIALIZER;

static void resolv_job_free(struct resolv_job *job) {
    if (job->res != NULL) {
        freeaddrinfo(job->res);
    }
    free(job);
}

static void *
resolv_thread(void *arg) {
    struct resolv_job *job = arg;

    pthread_detach(pthread_self());

    const struct addrinfo hints = {
        .ai_family   = AF_UNSPEC,       // IPv4 e IPv6
        .ai_socktype = SOCK_STREAM,
        .ai_protocol = IPPROTO_TCP,
        .ai_flags    = AI_NUMERICSERV,
    };
    job->err = getaddrinfo(job->fqdn, job->port, &hints, &job->res);
    if (job->err != 0) {
        job->res = NULL;
    }

    pthread_mutex_lock(&resolv_mutex);
    if (job->orphaned) {
        pthread_mutex_unlock(&resolv_mutex);
        resolv_job_free(job);
        return NULL;
    }
    job->notified = true;
    selector_notify_block(job->selector, job->client_fd);
    pthread_mutex_unlock(&resolv_mutex);
    // desde acá el job es de la conexión (request_resolv_done o
    // request_resolv_abandon lo liberan)
    return NULL;
}

unsigned request_resolv_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct request_st *d = &s->client.request;

    // mientras se resuelve no se lee ni se escribe al cliente
    selector_set_interest(key->s, s->client_fd, OP_NOOP);

    struct resolv_job *job = calloc(1, sizeof(*job));
    bool started = false;
    if (job != NULL) {
        job->selector  = key->s;
        job->client_fd = s->client_fd;
        strcpy(job->fqdn, d->request.dest_addr.fqdn);   // el parser garantiza <= 255 + '\0'
        snprintf(job->port, sizeof(job->port), "%hu", ntohs(d->request.dest_port));
        s->resolv_job = job;

        // el hilo no debe recibir señales (SIGTERM, SIGALRM del selector): bloquearlas
        // mientras se crea, que las herede bloqueadas, y restaurar las de este hilo
        sigset_t all, old;
        sigfillset(&all);
        pthread_sigmask(SIG_BLOCK, &all, &old);
        pthread_t tid;
        started = pthread_create(&tid, NULL, resolv_thread, job) == 0;
        pthread_sigmask(SIG_SETMASK, &old, NULL);
    }

    if (!started) {
        free(job);
        s->resolv_job = NULL;
        d->reply = SOCKS5_REPLY_GENERAL_FAILURE;
        return REQUEST_WRITE;
    }
    s->accepted_at = now_ms();   // el DNS no hereda lo que tardó el cliente en el handshake
    return state;
}

unsigned request_resolv_done(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct resolv_job *job = s->resolv_job;
    s->resolv_job = NULL;

    // el hilo ya no toca el job (notified): se lee sin el mutex
    if (job->err != 0) {
        s->client.request.reply = (job->err == EAI_MEMORY || job->err == EAI_SYSTEM)
                                ? SOCKS5_REPLY_GENERAL_FAILURE
                                : SOCKS5_REPLY_HOST_UNREACHABLE;
        resolv_job_free(job);
        return REQUEST_WRITE;
    }
    s->origin_resolution = job->res;   // pasa a ser de la conexión
    job->res = NULL;
    resolv_job_free(job);
    return REQUEST_CONNECTING;
}

unsigned request_resolv_timeout(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    // el hilo no se puede cancelar: libera su trabajo cuando getaddrinfo vuelva
    request_resolv_abandon(s);
    // como cualquier otra falla al resolver (ver request_resolv_done)
    s->client.request.reply = SOCKS5_REPLY_HOST_UNREACHABLE;
    return REQUEST_WRITE;
}

void request_resolv_abandon(struct socks5_connection_data *s) {
    struct resolv_job *job = s->resolv_job;
    if (job == NULL) {
        return;
    }
    s->resolv_job = NULL;

    pthread_mutex_lock(&resolv_mutex);
    const bool notified = job->notified;
    job->orphaned = true;
    pthread_mutex_unlock(&resolv_mutex);

    if (notified) {
        // el hilo terminó -> job es propiedad de la conexion
        resolv_job_free(job);
    }
}

/**
 * crea un socket no bloqueante, inicia el connect() y lo registra en el
 * selector con OP_WRITE (avisa cuando el connect termina, bien o mal).
 */
static int start_connect(struct selector_key *key, const struct sockaddr *addr, socklen_t len) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    const int fd = socket(addr->sa_family, SOCK_STREAM, IPPROTO_TCP);
    if (fd == -1) {
        return errno;
    }
    int err;
    if (selector_fd_set_nio(fd) == -1) {
        err = errno;
        goto fail;
    }
    if (connect(fd, addr, len) == -1 && errno != EINPROGRESS) {
        err = errno;
        goto fail;
    }
    if (selector_register(key->s, fd, &socks5_handler, OP_WRITE, s) != SELECTOR_SUCCESS) {
        err = ENOMEM;   // sin lugar en el selector: no es culpa del destino
        goto fail;
    }
    s->origin_fd   = fd;
    s->accepted_at = now_ms();   // cada IP arranca con el plazo completo
    s->timed_out   = false;
    s->references++;   // se libera al desregistrar origin_fd (socksv5_close)
    return 0;

fail:
    close(fd);
    return err;
}

// Desregistra y cierra el origin_fd de un intento fallido
static void close_origin(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    if (s->origin_fd != -1) {
        selector_unregister_fd(key->s, s->origin_fd);   // references-- vía socksv5_close
        close(s->origin_fd);
        s->origin_fd = -1;
    }
}

static int try_connect(struct selector_key *key, int last_error) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct request_st *d = &s->client.request;
    int err = last_error;

    if (s->origin_resolution == NULL) {
        struct sockaddr_storage addr;
        socklen_t len;
        memset(&addr, 0, sizeof(addr));
        if (d->request.dest_atyp == SOCKS5_ATYP_IPV4) {
            struct sockaddr_in *in = (struct sockaddr_in *) &addr;
            *in            = d->request.dest_addr.ipv4;
            in->sin_family = AF_INET;
            in->sin_port   = d->request.dest_port;
            len = sizeof(*in);
        } else {
            struct sockaddr_in6 *in6 = (struct sockaddr_in6 *) &addr;
            *in6             = d->request.dest_addr.ipv6;
            in6->sin6_family = AF_INET6;
            in6->sin6_port   = d->request.dest_port;
            len = sizeof(*in6);
        }
        return start_connect(key, (struct sockaddr *) &addr, len);
    }

    for (; s->orig.conn.current != NULL; s->orig.conn.current = s->orig.conn.current->ai_next) {
        const struct addrinfo *ai = s->orig.conn.current;
        err = start_connect(key, ai->ai_addr, ai->ai_addrlen);
        if (err == 0) {
            return 0;
        }
    }
    return err;
}

unsigned request_connecting_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct request_st *d = &s->client.request;

    // del cliente no se lee nada hasta tener respuesta
    selector_set_interest(key->s, s->client_fd, OP_NOOP);

    s->orig.conn.current = s->origin_resolution;   // NULL si el destino es una IP
    const int err = try_connect(key, EHOSTUNREACH);
    if (err != 0) {
        // fallaron todos en el acto: no hay connect en curso que esperar
        d->reply = errno_to_socks5_reply(err);
        return REQUEST_WRITE;
    }
    return state;   // origin_fd avisa con OP_WRITE cuando termine el connect
}

unsigned request_connecting(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct request_st *d = &s->client.request;

    int err = 0;
    socklen_t len = sizeof(err);
    if (getsockopt(s->origin_fd, SOL_SOCKET, SO_ERROR, &err, &len) == -1) {
        err = errno;
    }

    if (err == 0) {
        // SO_ERROR == 0 también si el connect sigue en curso
        struct sockaddr_storage peer;
        socklen_t peer_len = sizeof(peer);
        if (getpeername(s->origin_fd, (struct sockaddr *) &peer, &peer_len) == -1) {
            if (errno == ENOTCONN) {
                return REQUEST_CONNECTING;
            }
            err = errno;
        } else {
            d->reply = SOCKS5_REPLY_SUCCEEDED;
            return REQUEST_WRITE;
        }
    }

    // falló este intento, probar la siguiente dirección, si hay
    close_origin(key);
    if (s->origin_resolution != NULL) {
        s->orig.conn.current = s->orig.conn.current->ai_next;
    }
    if (s->origin_resolution != NULL && s->orig.conn.current != NULL) {
        err = try_connect(key, err);
        if (err == 0) {
            return REQUEST_CONNECTING;   // mismo estado, on_arrival no se vuelve a llamar
        }
    }
    d->reply = errno_to_socks5_reply(err);
    return REQUEST_WRITE;
}

unsigned request_connecting_timeout(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    close_origin(key);
    // el origen nunca contestó: lo mismo que un connect que falla con ETIMEDOUT
    int err = ETIMEDOUT;
    if (s->origin_resolution != NULL && (s->orig.conn.current = s->orig.conn.current->ai_next) != NULL
        && (err = try_connect(key, ETIMEDOUT)) == 0) {
        return REQUEST_CONNECTING;   // siguiente IP, con plazo nuevo
    }
    s->client.request.reply = errno_to_socks5_reply(err);
    return REQUEST_WRITE;
}

unsigned request_write_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct request_st *d = &s->client.request;

    // dirección local del socket hacia el origen.
    struct sockaddr_storage bnd;
    socklen_t bnd_len = sizeof(bnd);
    const struct sockaddr *bnd_addr = NULL;
    if (d->reply == SOCKS5_REPLY_SUCCEEDED
        && getsockname(s->origin_fd, (struct sockaddr *) &bnd, &bnd_len) == 0) {
        bnd_addr = (struct sockaddr *) &bnd;
    }

    if (request_marshall(&s->to_client, d->reply, bnd_addr) == -1) {
        return ERROR;
    }

    (void) state;
    selector_set_interest(key->s, s->client_fd, OP_WRITE);
    if (s->origin_fd != -1) {
        selector_set_interest(key->s, s->origin_fd, OP_NOOP);
    }
    // se intenta mandar ya: si entra todo, no hace falta esperar al selector
    return request_write(key);
}

/**
 * registra el pedido en el registro de accesos, con el destino tal como lo pidió el
 * cliente: el FQDN sin resolver o la IP en texto. IPv6 va entre corchetes para que
 * "host:puerto" no sea ambiguo
 */
static void log_request(const struct socks5_connection_data *s, const enum socks5_reply reply) {
    const struct request *r = &s->client.request.request;
    // "[" + IPv6 + "]"; INET6_ADDRSTRLEN ya cuenta el '\0'
    char ip[INET6_ADDRSTRLEN + 2];
    const char *dest = NULL;   // ATYP desconocido: el logger escribe "-"

    switch (r->dest_atyp) {
        case SOCKS5_ATYP_DOMAINNAME:
            dest = r->dest_addr.fqdn;
            break;
        case SOCKS5_ATYP_IPV4:
            if (inet_ntop(AF_INET, &r->dest_addr.ipv4.sin_addr, ip, sizeof(ip)) != NULL) {
                dest = ip;
            }
            break;
        case SOCKS5_ATYP_IPV6:
            ip[0] = '[';
            if (inet_ntop(AF_INET6, &r->dest_addr.ipv6.sin6_addr, ip + 1, sizeof(ip) - 2) != NULL) {
                strcat(ip, "]");
                dest = ip;
            }
            break;
        default:
            break;
    }

    const char *user = s->username[0] != '\0' ? s->username : NULL;
    log_access(user, (const struct sockaddr *) &s->client_addr, dest, ntohs(r->dest_port), reply);
}

unsigned request_write(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    const enum socks5_reply reply = s->client.request.reply;

    // por s->client_fd y no key->fd: desde request_write_init el evento puede ser del origen
    if (buffer_send(s->client_fd, &s->to_client, NULL) == IO_ERROR) {
        return ERROR;
    }
    if (buffer_can_read(&s->to_client)) {
        // faltan bytes por enviar
        return REQUEST_WRITE;
    }

    metrics_request_replied(reply);
    log_request(s, reply);

    // ante un fallo, el servidor cierra la conexión después de responder (RFC 1928)
    return reply == SOCKS5_REPLY_SUCCEEDED ? COPY : ERROR;
}
