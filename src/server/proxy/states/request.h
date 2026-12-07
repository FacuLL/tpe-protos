#ifndef REQUEST_H
#define REQUEST_H

/**
 * request.h - estados REQUEST_READ, REQUEST_RESOLV, REQUEST_CONNECTING y
 * REQUEST_WRITE de la conexión SOCKSv5.
 *
 * Interno del proxy: solo lo incluyen socks5_connection.h y states/request.c.
 * El parser del mensaje está en parsers/request_parser.h.
 */
#include <netdb.h>

#include "request_parser.h"
#include "selector.h"
#include "socks5.h"

/**
 * datos de la etapa request (vive en la union `client' de la conexión).
 * Sigue vivo durante REQUEST_RESOLV y REQUEST_CONNECTING: hace falta el pedido
 * para reintentar con otra IP y para armar la respuesta.
 */
struct request_st {
    struct request        request;
    struct request_parser parser;
    /** código REP a enviar en REQUEST_WRITE */
    enum socks5_reply     reply;
};

/** datos del connect en curso (vive en la union `orig' de la conexión) */
struct connecting {
    /** dirección de `origin_resolution' que se está probando */
    struct addrinfo *current;
};

/* REQUEST_READ: lee y parsea el pedido */
unsigned request_read_init(const unsigned state, struct selector_key *key);
unsigned request_read      (struct selector_key *key);
void     request_read_close(const unsigned state, struct selector_key *key);

/* REQUEST_RESOLV: resolución de nombres en otro hilo (getaddrinfo) */
unsigned request_resolv_init(const unsigned state, struct selector_key *key);
unsigned request_resolv_done(struct selector_key *key);
/**
 * venció el plazo resolviendo: el pedido ya llegó completo, así que en lugar de
 * cerrar se responde SOCKS5_REPLY_HOST_UNREACHABLE (0x04)
 */
unsigned request_resolv_timeout(struct selector_key *key);

struct socks5_connection_data;
/**
 * desliga la conexión de una resolución en curso (se está destruyendo). El
 * hilo libera su trabajo cuando termina. No hace nada si no hay resolución.
 */
void     request_resolv_abandon(struct socks5_connection_data *s);

/* REQUEST_CONNECTING: connect no bloqueante, probando cada dirección */
unsigned request_connecting_init(const unsigned state, struct selector_key *key);
unsigned request_connecting     (struct selector_key *key);
/**
 * venció el plazo esperando el connect: cierra el intento en curso y, en lugar de
 * cerrar, responde SOCKS5_REPLY_TTL_EXPIRED (0x06), como ante un ETIMEDOUT
 */
unsigned request_connecting_timeout(struct selector_key *key);

/* REQUEST_WRITE: envía la respuesta al pedido */
unsigned request_write_init(const unsigned state, struct selector_key *key);
unsigned request_write     (struct selector_key *key);

#endif
