#ifndef MGMT_H
#define MGMT_H

#include "args.h"
#include "selector.h"

/**
 * mgmt - protocolo propio de monitoreo y configuración
 * (métricas, usuarios, configuración en tiempo de ejecución).
 */

/**
 * guarda los administradores de -a y abre el fd de reserva para el accept.
 * Se llama una vez al arrancar, antes del selector
 */
void mgmt_init(const struct socks5args *args);

/** cierra el fd de reserva. Se llama al terminar, después de destruir el selector */
void mgmt_destroy(void);

/**
 * handler de lectura del socket pasivo de management: acepta una conexión nueva.
 * Con MGMT_MAX_SESSIONS sesiones abiertas, las nuevas se aceptan y se cierran
 */
void mgmt_passive_accept(struct selector_key *key);

/**
 * cierra las sesiones vencidas: las que no se autenticaron a los 30 s del accept y las
 * autenticadas que llevan 300 s sin recibir nada. Se llama en cada vuelta del loop de main
 */
void mgmt_timeout_sweep(fd_selector selector);

#endif
