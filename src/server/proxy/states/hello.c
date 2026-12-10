#include "hello.h"

#include <assert.h>

#include "buffer_io.h"
#include "socks5_connection.h"

static void on_authenticated_method(struct hello_parser *p, uint8_t method) {
    uint8_t *selected = p->data;

    if (method == SOCKS5_METHOD_USERPASS) {
        *selected = SOCKS5_METHOD_USERPASS;
    }
}

unsigned hello_read_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct hello_st * data = &s->client.hello;
    hello_parser_init(&data->parser);
    data->method = SOCKS5_METHOD_NO_ACCEPTABLE;
    data->parser.on_authentication_method = on_authenticated_method;
    data->parser.data = &data->method;

    selector_set_interest(key->s, s->client_fd, OP_READ);
    return state;
}

unsigned hello_read(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct hello_st *d = &s->client.hello;

    switch (buffer_recv(key->fd, &s->from_client, NULL)) {
        case IO_OK:
            break;
        case IO_AGAIN:
            return HELLO_READ;
        default:
            // IO_EOF (el cliente cerró a mitad del handshake), IO_FULL o IO_ERROR
            return ERROR;
    }

    bool errored = false;
    const enum hello_state st = hello_consume(&s->from_client, &d->parser, &errored);
    if (!hello_is_done(st, NULL)) {
        // faltan bytes
        return HELLO_READ;
    }
    if (errored) {
        return ERROR;
    }
    return HELLO_WRITE;
}

void hello_read_close(const unsigned state, struct selector_key *key) {
    (void) state;
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct hello_st * data = &s->client.hello;
    hello_parser_close(&data->parser);
}

unsigned hello_write_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    const int n = hello_marshall(&s->to_client, s->client.hello.method);
    assert(n != -1);   // to_client está vacío al entrar: siempre hay lugar para 2 bytes
    (void) state;
    selector_set_interest(key->s, s->client_fd, OP_WRITE);
    // se intenta mandar ya: si entra todo, no hace falta esperar al selector
    return hello_write(key);
}

unsigned hello_write(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    if (buffer_send(s->client_fd, &s->to_client, NULL) == IO_ERROR) {
        return ERROR;
    }

    if (buffer_can_read(&s->to_client)) {
        // Faltan escribir bytes
        return HELLO_WRITE;
    }

    switch (s->client.hello.method) {
        case SOCKS5_METHOD_USERPASS: return AUTH_USERPASS_READ;
        case SOCKS5_METHOD_NO_AUTH:  return REQUEST_READ;
        default:                     return ERROR;   // 0xFF ya se avisó
    }
}
