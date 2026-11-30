/**
 * auth_parser.c - parser de la sub-negociación usuario/contraseña (RFC 1929).
 *
 * STUB: compila y falla siempre. TODO(Fran): implementar según auth_parser.h.
 */
#include "auth_parser.h"

void
auth_parser_init(struct auth_parser *p) {
    (void) p;
}

enum auth_state
auth_parser_feed(struct auth_parser *p, const uint8_t b) {
    (void) p;
    (void) b;
    return AUTH_ERROR_UNSUPPORTED_VERSION;
}

enum auth_state
auth_consume(buffer *b, struct auth_parser *p, bool *errored) {
    (void) b;
    (void) p;
    if (errored != NULL) {
        *errored = true;
    }
    return AUTH_ERROR_UNSUPPORTED_VERSION;
}

bool
auth_is_done(const enum auth_state state, bool *errored) {
    (void) state;
    if (errored != NULL) {
        *errored = true;
    }
    return true;
}

const char *
auth_error(const struct auth_parser *p) {
    (void) p;
    return "auth parser not implemented";
}

void
auth_parser_close(struct auth_parser *p) {
    (void) p;
}

int
auth_marshall(buffer *b, const uint8_t status) {
    (void) b;
    (void) status;
    return -1;
}
