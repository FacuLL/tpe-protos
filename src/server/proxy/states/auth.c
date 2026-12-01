#include "auth.h"

#include "socks5_connection.h"

unsigned auth_read_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct auth_st * data = &s->client.auth;
    auth_parser_init(&data->parser);

    selector_set_interest(key->s, s->client_fd, OP_READ);
    return state;
}

unsigned auth_read(struct selector_key *key) {
    (void) key;
    // TODO: consumir, validar con users_authenticate(), copiar el usuario a
    //       s->username (client.auth se pisa en la etapa request) y armar la respuesta
    return ERROR;
}

void auth_read_close(const unsigned state, struct selector_key *key) {
    (void) state;
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct auth_st * data = &s->client.auth;
    auth_parser_close(&data->parser);
}

unsigned auth_write_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    selector_set_interest(key->s, s->client_fd, OP_WRITE);
    return state;
}

unsigned auth_write(struct selector_key *key) {
    (void) key;
    return ERROR; // TODO
}
