#ifndef BUFFER_IO_H
#define BUFFER_IO_H

/**
 * buffer_io.h - I/O entre un socket no bloqueante y un `buffer'.
 *
 * Cada función hace a lo sumo UNA operación de I/O (un recv o un send):
 * nunca bloquea ni hace loops. Si queda trabajo pendiente, quien llama vuelve
 * a esperar el evento correspondiente del selector.
 */
#include <stddef.h>

#include "buffer.h"

enum io_result {
    /** se transfirieron *n bytes (> 0) */
    IO_OK,
    /** no se pudo transferir nada por ahora (EAGAIN/EWOULDBLOCK/EINTR): esperar otro evento */
    IO_AGAIN,
    /** recv devolvió 0: el otro extremo cerró su lado de escritura */
    IO_EOF,
    /** buffer_recv: el buffer no tiene lugar. buffer_send: el buffer no tiene datos */
    IO_FULL,
    /** error de I/O (errno queda seteado): cerrar la conexión */
    IO_ERROR,
};

/**
 * recv de `fd' al espacio libre de `b' y avanza su puntero de escritura.
 *
 * @param n si no es NULL, recibe la cantidad de bytes leídos (0 si no es IO_OK)
 */
enum io_result buffer_recv(int fd, buffer *b, size_t *n);

/**
 * send de los datos pendientes de `b' a `fd' y avanza su puntero de lectura.
 * Puede enviar solo una parte: usar buffer_can_read(b) para saber si quedó algo.
 * Usa MSG_NOSIGNAL: si el otro extremo cerró, devuelve IO_ERROR en vez de SIGPIPE.
 *
 * @param n si no es NULL, recibe la cantidad de bytes enviados (0 si no es IO_OK)
 */
enum io_result buffer_send(int fd, buffer *b, size_t *n);

#endif
