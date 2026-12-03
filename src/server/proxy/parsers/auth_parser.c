/**
 * auth_parser.c - parser de la sub-negociación usuario/contraseña (RFC 1929).
 *
 * No usa memoria dinámica: usuario y contraseña quedan en `struct auth_parser'.
 */
#include "auth_parser.h"

/** bytes de la respuesta: VER + STATUS */
#define AUTH_REPLY_LEN 2

void
auth_parser_init(struct auth_parser *p) {
    p->state       = AUTH_VERSION;
    p->len         = 0;
    p->read        = 0;
    // la estructura vive en una union que se reusa: que no quede basura a la vista
    p->username[0] = '\0';
    p->password[0] = '\0';
}

enum auth_state
auth_parser_feed(struct auth_parser *p, const uint8_t b) {
    switch (p->state) {
        case AUTH_VERSION:
            p->state = (b == SOCKS5_AUTH_VERSION) ? AUTH_ULEN
                                                  : AUTH_ERROR_UNSUPPORTED_VERSION;
            break;

        case AUTH_ULEN:
            p->len   = b;
            p->read  = 0;
            p->state = (b == 0) ? AUTH_ERROR_INVALID_LENGTH : AUTH_UNAME;
            break;

        case AUTH_UNAME:
            // len <= 255 y el arreglo tiene 256: siempre hay lugar para el '\0'
            p->username[p->read++] = (char) b;
            if (p->read == p->len) {
                p->username[p->read] = '\0';
                p->state = AUTH_PLEN;
            }
            break;

        case AUTH_PLEN:
            p->len   = b;
            p->read  = 0;
            p->state = (b == 0) ? AUTH_ERROR_INVALID_LENGTH : AUTH_PASSWD;
            break;

        case AUTH_PASSWD:
            p->password[p->read++] = (char) b;
            if (p->read == p->len) {
                p->password[p->read] = '\0';
                p->state = AUTH_DONE;
            }
            break;

        case AUTH_DONE:
        case AUTH_ERROR_UNSUPPORTED_VERSION:
        case AUTH_ERROR_INVALID_LENGTH:
            // estado terminal: el byte no pertenece a este mensaje
            break;
    }
    return p->state;
}

enum auth_state
auth_consume(buffer *b, struct auth_parser *p, bool *errored) {
    enum auth_state st = p->state;

    // se corta en el último byte del mensaje: lo que sigue en el buffer es de
    // la etapa siguiente y tiene que quedar sin leer
    while (!auth_is_done(st, NULL) && buffer_can_read(b)) {
        st = auth_parser_feed(p, buffer_read(b));
    }
    auth_is_done(st, errored);
    return st;
}

bool
auth_is_done(const enum auth_state state, bool *errored) {
    bool done  = false;
    bool error = false;

    switch (state) {
        case AUTH_DONE:
            done = true;
            break;
        case AUTH_ERROR_UNSUPPORTED_VERSION:
        case AUTH_ERROR_INVALID_LENGTH:
            done  = true;
            error = true;
            break;
        case AUTH_VERSION:
        case AUTH_ULEN:
        case AUTH_UNAME:
        case AUTH_PLEN:
        case AUTH_PASSWD:
            break;
    }
    if (errored != NULL) {
        *errored = error;
    }
    return done;
}

const char *
auth_error(const struct auth_parser *p) {
    const char *ret = "";

    switch (p->state) {
        case AUTH_ERROR_UNSUPPORTED_VERSION:
            ret = "unsupported version";
            break;
        case AUTH_ERROR_INVALID_LENGTH:
            ret = "empty username or password";
            break;
        case AUTH_VERSION:
        case AUTH_ULEN:
        case AUTH_UNAME:
        case AUTH_PLEN:
        case AUTH_PASSWD:
        case AUTH_DONE:
            break;
    }
    return ret;
}

void
auth_parser_close(struct auth_parser *p) {
    // nada que liberar
    (void) p;
}

int
auth_marshall(buffer *b, const uint8_t status) {
    size_t   n;
    uint8_t *out = buffer_write_ptr(b, &n);

    // o entra la respuesta entera o no se escribe nada
    if (n < AUTH_REPLY_LEN) {
        return -1;
    }
    out[0] = SOCKS5_AUTH_VERSION;
    out[1] = status;
    buffer_write_adv(b, AUTH_REPLY_LEN);
    return AUTH_REPLY_LEN;
}
