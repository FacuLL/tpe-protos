#ifndef MGMT_H
#define MGMT_H

#include "args.h"
#include "selector.h"

/**
 * mgmt - protocolo propio de monitoreo y configuración
 * (métricas, usuarios, configuración en tiempo de ejecución).
 */

/** guarda los administradores de -a. Se llama una vez al arrancar, antes del selector */
void mgmt_init(const struct socks5args *args);

/** handler de lectura del socket pasivo de management: acepta una conexión nueva */
void mgmt_passive_accept(struct selector_key *key);

/** cierra las sesiones inactivas. Se llama en cada vuelta del loop de main */
void mgmt_timeout_sweep(fd_selector selector);

#endif
