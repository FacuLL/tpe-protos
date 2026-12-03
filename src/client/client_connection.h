#ifndef CLIENT_CONNECTION_H
#define CLIENT_CONNECTION_H

/**
 * client_connection - conexión bloqueante del cliente bobi con el servidor de management.
 * Manda y recibe líneas de texto terminadas en CRLF, que es todo lo que necesita BOBI-P.
 */
#include <stdbool.h>
#include <stddef.h>

/** lugar para lo que llegó y todavía no se leyó como línea */
#define CLIENT_READ_BUFFER_SIZE 4096

struct client_connection {
    int    fd;
    char   buffer[CLIENT_READ_BUFFER_SIZE];
    size_t start;                           /** primer byte que todavía no se devolvió como parte de una línea */
    size_t end;                             /** hasta dónde hay bytes recibidos */
};

/** se conecta a 'address':'port', probando cada dirección que devuelve getaddrinfo. Da false si ninguna anduvo */
bool client_connect(struct client_connection *connection, const char *address, const char *port);

/** manda 'line' agregándole el CRLF. Da false si se cortó la conexión */
bool client_send_line(struct client_connection *connection, const char *line);

/** deja en 'line' la próxima línea, sin el CRLF. Da false si se cortó la conexión o si la línea no entra en 'size' */
bool client_read_line(struct client_connection *connection, char *line, size_t size);

void client_close(struct client_connection *connection);

#endif
