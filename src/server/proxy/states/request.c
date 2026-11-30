#include "request.h"

#include "socks5_connection.h"

void request_read_init(const unsigned state, struct selector_key *key) {
    (void) state;
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct request_st * data = &s->client.request;
    data->parser.request = &data->request;
    request_parser_init(&data->parser);

    selector_set_interest(key->s, s->client_fd, OP_READ);
}

unsigned request_read(struct selector_key *key) {
    (void) key;
    // TODO: consumir; según ATYP ir a REQUEST_RESOLV (FQDN) o REQUEST_CONNECTING (IP).
    //       Rechazar CONNECT a la dirección de management (REP 0x02).
    return ERROR;
}

void request_read_close(const unsigned state, struct selector_key *key) {
    (void) state;
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct request_st * data = &s->client.request;
    request_parser_close(&data->parser);
}

void request_resolv_init(const unsigned state, struct selector_key *key) {
    (void) state;
    (void) key;
    // TODO: client_fd en OP_NOOP y lanzar el hilo de getaddrinfo
    //       (al terminar: selector_notify_block)
}

unsigned request_resolv_done(struct selector_key *key) {
    (void) key;
    return ERROR; // TODO
}

void request_connecting_init(const unsigned state, struct selector_key *key) {
    (void) state;
    (void) key;
    // TODO: crear origin_fd no bloqueante, connect(), registrarlo en el
    //       selector con OP_WRITE y references++
}

unsigned request_connecting(struct selector_key *key) {
    (void) key;
    // TODO: getsockopt(SO_ERROR); si falló, probar la siguiente dirección
    return ERROR;
}

void request_write_init(const unsigned state, struct selector_key *key) {
    (void) state;
    struct socks5_connection_data *s = ATTACHMENT(key);

    selector_set_interest(key->s, s->client_fd, OP_WRITE);
    if (s->origin_fd != -1) {
        selector_set_interest(key->s, s->origin_fd, OP_NOOP);
    }
}

unsigned request_write(struct selector_key *key) {
    (void) key;
    // TODO: enviar el reply; metrics_request_replied(reply); log_access(...)
    return ERROR;
}
