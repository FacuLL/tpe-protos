/**
 * hello_parser.c - parser del mensaje de negociación de método (RFC 1928, sección 3).
 *
 * No usa memoria dinámica: todo el estado vive en `struct hello_parser'.
 */
#include "hello_parser.h"

#include "socks5.h"

/** bytes de la respuesta: VER + METHOD */
#define HELLO_REPLY_LEN 2

void
hello_parser_init(struct hello_parser *p) {
    // los campos públicos (callback y data) no se tocan: pueden venir ya seteados
    p->state     = HELLO_VERSION;
    p->remaining = 0;
}

enum hello_state
hello_parser_feed(struct hello_parser *p, const uint8_t b) {
    switch (p->state) {
        case HELLO_VERSION:
            p->state = (b == SOCKS5_VERSION) ? HELLO_NMETHODS
                                             : HELLO_ERROR_UNSUPPORTED_VERSION;
            break;

        case HELLO_NMETHODS:
            p->remaining = b;
            // con NMETHODS en 0 no llega ningún método: esperar uno más dejaría
            // la conexión colgada. El mensaje terminó y no se ofreció nada.
            p->state = (b == 0) ? HELLO_DONE : HELLO_METHODS;
            break;

        case HELLO_METHODS:
            if (p->on_authentication_method != NULL) {
                p->on_authentication_method(p, b);
            }
            p->remaining--;
            if (p->remaining == 0) {
                p->state = HELLO_DONE;
            }
            break;

        case HELLO_DONE:
        case HELLO_ERROR_UNSUPPORTED_VERSION:
            // estado terminal: el byte no pertenece a este mensaje
            break;
    }
    return p->state;
}

enum hello_state
hello_consume(buffer *b, struct hello_parser *p, bool *errored) {
    enum hello_state st = p->state;

    // se corta en el último byte del mensaje: lo que sigue en el buffer es de
    // la etapa siguiente y tiene que quedar sin leer
    while (!hello_is_done(st, NULL) && buffer_can_read(b)) {
        st = hello_parser_feed(p, buffer_read(b));
    }
    hello_is_done(st, errored);
    return st;
}

bool
hello_is_done(const enum hello_state state, bool *errored) {
    bool done  = false;
    bool error = false;

    switch (state) {
        case HELLO_DONE:
            done = true;
            break;
        case HELLO_ERROR_UNSUPPORTED_VERSION:
            done  = true;
            error = true;
            break;
        case HELLO_VERSION:
        case HELLO_NMETHODS:
        case HELLO_METHODS:
            break;
    }
    if (errored != NULL) {
        *errored = error;
    }
    return done;
}

const char *
hello_error(const struct hello_parser *p) {
    const char *ret = "";

    switch (p->state) {
        case HELLO_ERROR_UNSUPPORTED_VERSION:
            ret = "unsupported version";
            break;
        case HELLO_VERSION:
        case HELLO_NMETHODS:
        case HELLO_METHODS:
        case HELLO_DONE:
            break;
    }
    return ret;
}

void
hello_parser_close(struct hello_parser *p) {
    // nada que liberar
    (void) p;
}

int
hello_marshall(buffer *b, const uint8_t method) {
    size_t   n;
    uint8_t *out = buffer_write_ptr(b, &n);

    // o entra la respuesta entera o no se escribe nada
    if (n < HELLO_REPLY_LEN) {
        return -1;
    }
    out[0] = SOCKS5_VERSION;
    out[1] = method;
    buffer_write_adv(b, HELLO_REPLY_LEN);
    return HELLO_REPLY_LEN;
}
