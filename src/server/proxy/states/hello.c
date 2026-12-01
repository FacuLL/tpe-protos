#include "hello.h"

#include "socks5_connection.h"

unsigned hello_read_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct hello_st * data = &s->client.hello;
    hello_parser_init(&data->parser);

    selector_set_interest(key->s, s->client_fd, OP_READ);
    return state;
}

unsigned hello_read(struct selector_key *key) {
    (void) key;
    return ERROR; // TODO
}

void hello_read_close(const unsigned state, struct selector_key *key) {
    (void) state;
    struct socks5_connection_data *s = ATTACHMENT(key);

    struct hello_st * data = &s->client.hello;
    hello_parser_close(&data->parser);
}

unsigned hello_write_init(const unsigned state, struct selector_key *key) {
    struct socks5_connection_data *s = ATTACHMENT(key);

    selector_set_interest(key->s, s->client_fd, OP_WRITE);
    return state;
}

unsigned hello_write(struct selector_key *key) {
    (void) key;
    return ERROR; // TODO
}
