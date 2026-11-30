#ifndef AUTH_H
#define AUTH_H

/**
 * auth.h - estados AUTH_USERPASS_READ y AUTH_USERPASS_WRITE (RFC 1929).
 *
 * Interno del proxy: solo lo incluyen socks5_connection.h y states/auth.c.
 * El parser del mensaje está en parsers/auth_parser.h.
 */
#include <stdint.h>

#include "auth_parser.h"
#include "selector.h"

/** datos de la etapa auth (vive en la union `client' de la conexión) */
struct auth_st {
    struct auth_parser parser;
    /** SOCKS5_AUTH_SUCCESS o SOCKS5_AUTH_FAILURE, a enviar en AUTH_USERPASS_WRITE */
    uint8_t            status;
};

/* AUTH_USERPASS_READ: lee y parsea usuario/contraseña, y los valida */
void     auth_read_init (const unsigned state, struct selector_key *key);
unsigned auth_read      (struct selector_key *key);
void     auth_read_close(const unsigned state, struct selector_key *key);

/* AUTH_USERPASS_WRITE: envía el resultado de la autenticación */
void     auth_write_init(const unsigned state, struct selector_key *key);
unsigned auth_write     (struct selector_key *key);

#endif
