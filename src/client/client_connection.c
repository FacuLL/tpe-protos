/**
 * client_connection.c - conexión bloqueante del cliente bobi.
 *
 * El cliente atiende un solo servidor y hace una cosa a la vez, así que alcanza con sockets
 * bloqueantes: cada send y cada recv esperan lo que haga falta.
 */
#include <errno.h>
#include <string.h>
#include <netdb.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include "client_connection.h"

bool client_connect(struct client_connection *connection, const char *address, const char *port) {
    struct addrinfo hints = {
        .ai_family   = AF_UNSPEC,       // IPv4 o IPv6, lo que resuelva
        .ai_socktype = SOCK_STREAM,
        .ai_flags    = AI_NUMERICSERV,  // el puerto es un número, no un nombre de servicio
    };
    struct addrinfo *addresses = NULL;
    if (getaddrinfo(address, port, &hints, &addresses) != 0) {
        return false;
    }

    connection->fd = -1;
    for (struct addrinfo *candidate = addresses; candidate != NULL && connection->fd == -1; candidate = candidate->ai_next) {
        const int fd = socket(candidate->ai_family, candidate->ai_socktype, candidate->ai_protocol);
        if (fd == -1) {
            continue;
        }
        if (connect(fd, candidate->ai_addr, candidate->ai_addrlen) == -1) {
            close(fd);   // por ejemplo localhost resolvió a ::1 y el servidor escucha solo en IPv4: se prueba la siguiente
            continue;
        }
        connection->fd = fd;
    }
    freeaddrinfo(addresses);

    connection->start = 0;
    connection->end = 0;
    return connection->fd != -1;
}

bool client_send_line(struct client_connection *connection, const char *line) {
    char message[CLIENT_READ_BUFFER_SIZE];
    const size_t line_length = strlen(line);
    if (line_length + 2 > sizeof(message)) {
        return false;
    }
    memcpy(message, line, line_length);
    memcpy(message + line_length, "\r\n", 2);

    // send puede mandar solo una parte aunque el socket sea bloqueante, así que se repite hasta mandar todo
    size_t sent_total = 0;
    while (sent_total < line_length + 2) {
        const ssize_t sent = send(connection->fd, message + sent_total, line_length + 2 - sent_total, MSG_NOSIGNAL);
        if (sent == -1) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        sent_total += sent;
    }
    return true;
}

/** posición del primer \n entre start y end, o -1 si todavía no llegó */
static long find_newline(const struct client_connection *connection) {
    for (size_t i = connection->start; i < connection->end; i++) {
        if (connection->buffer[i] == '\n') {
            return (long) i;
        }
    }
    return -1;
}

/** recibe más bytes al final del buffer. Da false si el servidor cerró o hubo un error */
static bool receive_more(struct client_connection *connection) {
    // lo pendiente se lleva al principio para hacer lugar
    const size_t pending = connection->end - connection->start;
    memmove(connection->buffer, connection->buffer + connection->start, pending);
    connection->start = 0;
    connection->end = pending;
    if (connection->end == sizeof(connection->buffer)) {
        return false;   // el buffer está lleno y no apareció el \n
    }

    ssize_t received;
    do {
        received = recv(connection->fd, connection->buffer + connection->end, sizeof(connection->buffer) - connection->end, 0);
    } while (received == -1 && errno == EINTR);
    if (received <= 0) {
        return false;
    }
    connection->end += received;
    return true;
}

bool client_read_line(struct client_connection *connection, char *line, size_t size) {
    long newline = find_newline(connection);
    while (newline == -1) {
        if (!receive_more(connection)) {
            return false;
        }
        newline = find_newline(connection);
    }

    size_t text_length = (size_t) newline - connection->start;
    if (text_length > 0 && connection->buffer[connection->start + text_length - 1] == '\r') {
        text_length--;
    }
    if (text_length + 1 > size) {
        return false;
    }
    memcpy(line, connection->buffer + connection->start, text_length);
    line[text_length] = '\0';
    connection->start = (size_t) newline + 1;
    return true;
}

void client_close(struct client_connection *connection) {
    if (connection->fd != -1) {
        close(connection->fd);
        connection->fd = -1;
    }
}
