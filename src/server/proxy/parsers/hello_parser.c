/**
 * hello_parser.c - parser del mensaje de negociación de método.
 *
 * STUB: compila y falla siempre. TODO(Fran): implementar según hello_parser.h.
 */
#include "hello_parser.h"

void
hello_parser_init(struct hello_parser *p) {
    (void) p;
}

enum hello_state
hello_parser_feed(struct hello_parser *p, const uint8_t b) {
    (void) p;
    (void) b;
    return HELLO_ERROR_UNSUPPORTED_VERSION;
}

enum hello_state
hello_consume(buffer *b, struct hello_parser *p, bool *errored) {
    (void) b;
    (void) p;
    if (errored != NULL) {
        *errored = true;
    }
    return HELLO_ERROR_UNSUPPORTED_VERSION;
}

bool
hello_is_done(const enum hello_state state, bool *errored) {
    (void) state;
    if (errored != NULL) {
        *errored = true;
    }
    return true;
}

const char *
hello_error(const struct hello_parser *p) {
    (void) p;
    return "hello parser not implemented";
}

void
hello_parser_close(struct hello_parser *p) {
    (void) p;
}

int
hello_marshall(buffer *b, const uint8_t method) {
    (void) b;
    (void) method;
    return -1;
}
