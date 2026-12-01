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

/** handler de lectura del socket pasivo SOCKS: acepta una conexión nueva */
void socksv5_passive_accept(struct selector_key *key);

/**
 * cierra las conexiones inactivas: más de 30 s sin actividad durante el
 * handshake, o más de 300 s sin tráfico en la copia. Se llama después de
 * cada selector_select; hace a lo sumo una pasada por segundo.
 */
void socksv5_timeout_sweep(fd_selector s);

/** libera los recursos globales (pool de conexiones) al terminar */
void socksv5_pool_destroy(void);

#endif
