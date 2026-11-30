#ifndef COPY_H
#define COPY_H

/**
 * copy.h - estado COPY: copia bidireccional cliente <-> origen.
 *
 * Interno del proxy: solo lo incluyen socks5_connection.h y states/copy.c.
 */
#include "buffer.h"
#include "selector.h"

/**
 * datos de un lado de la copia. Hay uno en la union `client' y otro en la
 * union `orig' de la conexión, con los buffers cruzados.
 */
struct copy {
    /** fd de este lado */
    int         *fd;
    /** buffer donde se escribe lo que se lee de `fd' */
    buffer      *rb;
    /** buffer de donde se toma lo que se escribe en `fd' */
    buffer      *wb;
    /** direcciones que siguen abiertas (OP_READ y/o OP_WRITE), para el half-close */
    fd_interest  duplex;
    /** el otro lado de la copia */
    struct copy *other;
};

void     copy_init (const unsigned state, struct selector_key *key);
unsigned copy_read (struct selector_key *key);
unsigned copy_write(struct selector_key *key);

#endif
