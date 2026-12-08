#ifndef SOCKS5NIO_H
#define SOCKS5NIO_H

#include "selector.h"

/**
 * socks5nio - atención de conexiones SOCKSv5 (RFC 1928 / RFC 1929)
 * usando sockets no bloqueantes y el selector.
 *
 * Interfaz pública del proxy. El estado interno de cada conexión está en
 * socks5_connection.h.
 */

#include <stddef.h>

/**
 * prepara la atención de conexiones. Calcula el tope de conexiones
 * simultáneas a partir del límite de fds del proceso (RLIMIT_NOFILE, acotado
 * por FD_SETSIZE). Devuelve ese tope.
 */
size_t socksv5_init(void);

/**
 * sockets pasivos SOCKS, ya registrados en el selector con OP_READ. Con el
 * tope de conexiones lleno se les saca el interés de lectura: las conexiones
 * nuevas esperan en el backlog de listen() y se aceptan a medida que se
 * libera lugar. Se guarda el puntero, no una copia: `fds' tiene que seguir
 * vivo hasta llamar con count 0, cosa que hay que hacer antes de
 * desregistrarlos o cerrarlos.
 */
void socksv5_set_listeners(fd_selector s, const int *fds, size_t count);

/** handler de lectura del socket pasivo SOCKS: acepta una conexión nueva */
void socksv5_passive_accept(struct selector_key *key);

/**
 * cierra las conexiones vencidas: las que no terminaron el handshake (no
 * llegaron a COPY) a los 30 s del accept, y las que llevan más de 300 s sin
 * tráfico en la copia. Se llama después de cada selector_select; recorre la
 * lista a lo sumo cada 250 ms.
 */
void socksv5_timeout_sweep(fd_selector s);

/** cuántas conexiones SOCKS están abiertas (en cualquier etapa) */
size_t socksv5_open_connections(void);

/** libera los recursos globales (pool de conexiones) al terminar */
void socksv5_pool_destroy(void);

#endif
