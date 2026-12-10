#ifndef NETUTILS_H
#define NETUTILS_H

#include <netinet/in.h>

#include "buffer.h"

/** "[" + IPv6 (INET6_ADDRSTRLEN ya cuenta el '\0') + "]" + ":" + puerto de 5 dígitos */
#define SOCKADDR_TO_HUMAN_MIN (INET6_ADDRSTRLEN + 2 + 1 + 5)
/**
 * Describe de forma humana un sockaddr: "1.2.3.4:80" o "[::1]:80".
 *
 * @param buff     el buffer de escritura
 * @param buffsize el tamaño del buffer  de escritura
 *
 * @param af    address family
 * @param addr  la dirección en si
 * @param nport puerto en network byte order
 *
 */
const char *
sockaddr_to_human(char *buff, const size_t buffsize,
                  const struct sockaddr *addr);



/**
 * Escribe n bytes de buff en fd de forma bloqueante
 *
 * Retorna 0 si se realizó sin problema y errno si hubo problemas
 */
int
sock_blocking_write(const int fd, buffer *b);


/**
 * copia todo el contenido de source a dest de forma bloqueante.
 *
 * Retorna 0 si se realizó sin problema y errno si hubo problemas
 */
int
sock_blocking_copy(const int source, const int dest);

#endif
