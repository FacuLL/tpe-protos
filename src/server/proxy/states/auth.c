#include "auth.h"

#include <string.h>

#include "buffer_io.h"
#include "metrics.h"
#include "socks5_connection.h"
#include "users.h"

/** parsea lo que haya en from_client y, si el mensaje está completo, autentica */
static unsigned auth_process(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);
    struct auth_st *d = &s->client.auth;

    bool errored = false;
    const enum auth_state st = auth_consume(&s->from_client, &d->parser, &errored);
    if (!auth_is_done(st, NULL)) {
        // faltan bytes
        return AUTH_USERPASS_READ;
    }
    if (errored) {
        return ERROR;
    }

    const bool ok = users_authenticate(d->parser.username, d->parser.password);
    memset(d->parser.password, 0, sizeof(d->parser.password));

    if (ok) {
        d->status = SOCKS5_AUTH_SUCCESS;
        strcpy(s->username, d->parser.username); // Hay que guardarlo para proximas etapas
    } else {
        d->status = SOCKS5_AUTH_FAILURE;
        metrics_auth_failed();
    }
    return AUTH_USERPASS_WRITE;
}

unsigned auth_read_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct auth_st * data = &s->client.auth;
    auth_parser_init(&data->parser);

    selector_set_interest(key->s, s->client_fd, OP_READ);

    if (buffer_can_read(&s->from_client)) {
        // pipelining: el auth llegó junto con el hello y ya está en el buffer.
        // Sin esto no llega ningún OP_READ que lo procese.
        return auth_process(key);
    }
    return state;
}

unsigned auth_read(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    switch (buffer_recv(key->fd, &s->from_client, NULL)) {
        case IO_OK:
            break;
        case IO_AGAIN:
            return AUTH_USERPASS_READ;
        default:
            // IO_EOF (el cliente cerró a mitad del handshake), IO_FULL o IO_ERROR
            return ERROR;
    }
    return auth_process(key);
}

void auth_read_close(const unsigned state, struct selector_key *key) {
    (void) state;
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct auth_st * data = &s->client.auth;
    auth_parser_close(&data->parser);
}

unsigned auth_write_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    // to_client está vacío al entrar: solo falla si el buffer es más chico que 2 bytes
    if (auth_marshall(&s->to_client, s->client.auth.status) == -1) {
        return ERROR;
    }
    (void) state;
    selector_set_interest(key->s, s->client_fd, OP_WRITE);
    // se intenta mandar ya: si entra todo, no hace falta esperar al selector
    return auth_write(key);
}

unsigned auth_write(struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    if (buffer_send(s->client_fd, &s->to_client, NULL) == IO_ERROR) {
        return ERROR;
    }

    if (buffer_can_read(&s->to_client)) {
        // Faltan escribir bytes
        return AUTH_USERPASS_WRITE;
    }

    return s->client.auth.status == SOCKS5_AUTH_SUCCESS ? REQUEST_READ : ERROR;
}
