/**
 * mgmt.c - servicio de monitoreo y configuración.
 */
#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "buffer.h"
#include "mgmt.h"

/** tope de un pedido, contando el fin de línea */
#define MGMT_LINE_MAX     1024
/** buffer de salida (capaz después se agranda para USERS y METRICS) */
#define MGMT_OUTPUT_SIZE  4096
/** el Greeting del protocolo */
#define MGMT_GREETING     "+OK BOBI-P 1\r\n"

/** estado de una conexión de administrador */
struct management_connection {
    buffer  input;
    buffer  output;
    uint8_t input_bytes[MGMT_LINE_MAX];
    uint8_t output_bytes[MGMT_OUTPUT_SIZE];
};

static void mgmt_read (struct selector_key *key);
static void mgmt_write(struct selector_key *key);
static void mgmt_close(struct selector_key *key);

static const struct fd_handler mgmt_handler = {
    .handle_read  = mgmt_read,
    .handle_write = mgmt_write,
    .handle_close = mgmt_close,
};

/** la conexión que se guardó en el selector al registrar el fd */
static struct management_connection *connection_of(struct selector_key *key) {
    return key->data;
}

/** copia el string 's' al buffer de salida, da false si no entra */
static bool output_append(struct management_connection *connection, const char *s) {
    const size_t len = strlen(s);
    size_t free_space;
    uint8_t *destination = buffer_write_ptr(&connection->output, &free_space);
    if (len > free_space) {
        return false;
    }
    memcpy(destination, s, len);
    buffer_write_adv(&connection->output, len);
    return true;
}

/** desregistra el fd. El selector llama a mgmt_close, que libera todo */
static void end_connection(struct selector_key *key) {
    selector_unregister_fd(key->s, key->fd);
}

void mgmt_passive_accept(struct selector_key *key) {
    const int client_fd = accept(key->fd, NULL, NULL);
    if (client_fd == -1) {
        return;
    }
    if (selector_fd_set_nio(client_fd) == -1) {
        close(client_fd);
        return;
    }
    struct management_connection *connection = calloc(1, sizeof(*connection));
    if (connection == NULL) {
        close(client_fd);
        return;
    }
    buffer_init(&connection->input,  sizeof(connection->input_bytes),  connection->input_bytes);
    buffer_init(&connection->output, sizeof(connection->output_bytes), connection->output_bytes);

    // el saludo queda en el buffer y se envía cuando el socket acepte escritura
    output_append(connection, MGMT_GREETING);

    if (selector_register(key->s, client_fd, &mgmt_handler, OP_WRITE, connection) != SELECTOR_SUCCESS) {
        free(connection);
        close(client_fd);
    }
}

/** envía lo que haya en el buffer de salida, puede mandar solo una parte */
static void mgmt_write(struct selector_key *key) {
    struct management_connection *connection = connection_of(key);
    size_t pending;
    uint8_t *to_send = buffer_read_ptr(&connection->output, &pending);

    const ssize_t sent = send(key->fd, to_send, pending, MSG_NOSIGNAL);
    if (sent == -1) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return;          // se reintenta en la próxima vuelta del selector
        }
        end_connection(key); // EPIPE, ECONNRESET...: la conexión murió (>_<)
        return;
    }
    buffer_read_adv(&connection->output, sent);

    if (!buffer_can_read(&connection->output)) {
        // se envió todo lo del buffer, esperamos al próximo pedido
        selector_set_interest_key(key, OP_READ);
    }
}

/** lee lo que llegó (WIP) */
static void mgmt_read(struct selector_key *key) {
    struct management_connection *connection = connection_of(key);
    size_t free_space;
    uint8_t *destination = buffer_write_ptr(&connection->input, &free_space);

    const ssize_t received = recv(key->fd, destination, free_space, 0);
    if (received == 0) {
        end_connection(key); // el cliente cerró (FIN)
        return;
    }
    if (received == -1) {
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            return;
        }
        end_connection(key); // ECONNRESET y similares
        return;
    }
    buffer_write_adv(&connection->input, received);

    // TODO: buscar fin de línea y procesar el pedido
    buffer_reset(&connection->input);
}

/** el selector lo llama al des-registrar el fd, también al apagar el servidor */
static void mgmt_close(struct selector_key *key) {
    close(key->fd);
    free(connection_of(key));
}
