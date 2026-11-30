/**
 * request_parser.c - parser del pedido SOCKSv5 y serialización de la respuesta.
 *
 * STUB: compila y falla siempre. TODO(Fran): implementar según request_parser.h.
 */
#include "request_parser.h"

void
request_parser_init(struct request_parser *p) {
    (void) p;
}

enum request_state
request_parser_feed(struct request_parser *p, const uint8_t b) {
    (void) p;
    (void) b;
    return REQUEST_ERROR_UNSUPPORTED_VERSION;
}

enum request_state
request_consume(buffer *b, struct request_parser *p, bool *errored) {
    (void) b;
    (void) p;
    if (errored != NULL) {
        *errored = true;
    }
    return REQUEST_ERROR_UNSUPPORTED_VERSION;
}

bool
request_is_done(const enum request_state state, bool *errored) {
    (void) state;
    if (errored != NULL) {
        *errored = true;
    }
    return true;
}

const char *
request_error(const struct request_parser *p) {
    (void) p;
    return "request parser not implemented";
}

void
request_parser_close(struct request_parser *p) {
    (void) p;
}

int
request_marshall(buffer *b, const enum socks5_reply reply, const struct sockaddr *bnd) {
    (void) b;
    (void) reply;
    (void) bnd;
    return -1;
}

enum socks5_reply
errno_to_socks5_reply(const int e) {
    (void) e;
    return SOCKS5_REPLY_GENERAL_FAILURE;
}
