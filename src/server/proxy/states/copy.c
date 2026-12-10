#include "copy.h"

#include <stdbool.h>
#include <sys/socket.h>

#include "buffer_io.h"
#include "metrics.h"
#include "socks5_connection.h"

// lado de la copia que corresponde al fd del evento
static struct copy *copy_side(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    return key->fd == s->client_fd ? &s->client.copy : &s->orig.copy;
}

// Calcula el interés de un lado según lo que sigue abierto y el estado de los buffers
static void copy_interest(fd_selector sel, struct copy *c) {
    fd_interest ret = OP_NOOP;

    if (c->duplex & OP_READ) {
        if (!buffer_can_write(c->rb)) {
            // el final del buffer está ocupado pero puede haber lugar al principio
            buffer_compact(c->rb);
        }
        if (buffer_can_write(c->rb)) {
            ret |= OP_READ;
        }
    }
    if ((c->duplex & OP_WRITE) && buffer_can_read(c->wb)) {
        ret |= OP_WRITE;
    }
    selector_set_interest(sel, *c->fd, ret);
}

/**
 * half-close: cuando el otro lado ya no va a mandar nada (cerró su lectura) y
 * no queda nada pendiente para este lado, se le avisa EOF con shutdown(SHUT_WR).
 * Hacerlo antes perdería lo que todavía está en el buffer.
 */
static void copy_try_shutdown_write(struct copy *c) {
    if ((c->duplex & OP_WRITE) && !(c->other->duplex & OP_READ) && !buffer_can_read(c->wb)) {
        shutdown(*c->fd, SHUT_WR);
        c->duplex &= ~OP_WRITE;
    }
}

/**
 * manda a `c' lo que tiene pendiente en su buffer de escritura (un solo send).
 * Si no entra todo, copy_next le pone OP_WRITE y el resto sale cuando el
 * selector avise. Retorna false ante un error de I/O.
 */
static bool copy_flush(struct socks5_connection_data *s, struct copy *c) {
    size_t n;
    switch (buffer_send(*c->fd, c->wb, &n)) {
        case IO_OK:
            break;
        case IO_AGAIN:   // el socket no tiene lugar: se espera OP_WRITE
        case IO_FULL:    // no hay nada pendiente
            return true;
        default:
            // IO_ERROR (p. ej. EPIPE): este lado ya no recibe, no tiene sentido seguir
            return false;
    }

    if (c == &s->client.copy) {
        metrics_add_bytes_origin_to_client(n);
    } else {
        metrics_add_bytes_client_to_origin(n);
    }

    copy_try_shutdown_write(c);
    return true;
}

// recalcula intereses de ambos lados y decide si la copia terminó
static unsigned copy_next(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct copy *client = &s->client.copy;
    struct copy *orig   = &s->orig.copy;

    copy_interest(key->s, client);
    copy_interest(key->s, orig);

    if (client->duplex == OP_NOOP && orig->duplex == OP_NOOP) {
        return DONE;   // los dos sentidos cerrados y todo entregado
    }
    return COPY;
}

unsigned copy_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct copy *client = &s->client.copy;
    struct copy *orig   = &s->orig.copy;

    // cliente -> from_client -> origen; origen -> to_client -> cliente
    client->fd     = &s->client_fd;
    client->rb     = &s->from_client;
    client->wb     = &s->to_client;
    client->duplex = OP_READ | OP_WRITE;
    client->other  = orig;

    orig->fd       = &s->origin_fd;
    orig->rb       = &s->to_client;
    orig->wb       = &s->from_client;
    orig->duplex   = OP_READ | OP_WRITE;
    orig->other    = client;

    // from_client puede traer datos que llegaron junto con el pedido (pipelining)
    if (!copy_flush(s, orig)) {
        return ERROR;
    }
    copy_interest(key->s, client);
    copy_interest(key->s, orig);
    return state;
}

unsigned copy_read(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct copy *c = copy_side(key);

    switch (buffer_recv(key->fd, c->rb, NULL)) {
        case IO_OK:
            break;
        case IO_AGAIN:
        case IO_FULL:   // no debería pasar. Sin lugar no hay OP_READ
            return COPY;
        case IO_EOF:
            // Este lado no va a mandar más. El otro recibe EOF cuando se le haya entregado todo lo pendiente
            shutdown(*c->fd, SHUT_RD);
            c->duplex &= ~OP_READ;
            copy_try_shutdown_write(c->other);
            return copy_next(key);
        default:
            // IO_ERROR (p. ej. ECONNRESET): se corta todo
            return ERROR;
    }

    // lo leído se manda ya al otro lado, sin esperar otra vuelta del select
    // (select -> read -> write en vez de select -> read -> select -> write)
    if ((c->other->duplex & OP_WRITE) && !copy_flush(s, c->other)) {
        return ERROR;
    }
    return copy_next(key);
}

/** el resto de lo que no entró al escribir desde copy_read */
unsigned copy_write(struct selector_key *key) {
    if (!copy_flush(ATTACHMENT(key), copy_side(key))) {
        return ERROR;
    }
    return copy_next(key);
}
