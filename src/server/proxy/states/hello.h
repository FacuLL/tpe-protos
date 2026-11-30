#ifndef HELLO_H
#define HELLO_H

/**
 * hello.h - estados HELLO_READ y HELLO_WRITE de la conexión SOCKSv5.
 *
 * Interno del proxy: solo lo incluyen socks5_connection.h y states/hello.c.
 * El parser del mensaje está en parsers/hello_parser.h.
 */
#include <stdint.h>

#include "hello_parser.h"
#include "selector.h"

/** datos de la etapa hello (vive en la union `client' de la conexión) */
struct hello_st {
    struct hello_parser parser;
    /** el método de autenticación seleccionado */
    uint8_t             method;
};

/* HELLO_READ: lee y parsea la negociación de método */
void     hello_read_init (const unsigned state, struct selector_key *key);
unsigned hello_read      (struct selector_key *key);
void     hello_read_close(const unsigned state, struct selector_key *key);

/* HELLO_WRITE: envía el método elegido */
void     hello_write_init(const unsigned state, struct selector_key *key);
unsigned hello_write     (struct selector_key *key);

#endif
