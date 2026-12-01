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
    bool    discarding_long_line;           /** llegó una línea de más de MGMT_LINE_MAX: se descarta todo hasta el próximo \n */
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

/** cuántos bytes hay desde read hasta el primer \n inclusive, o 0 si todavía no llegó */
static size_t line_length(buffer *input) {
    size_t pending;
    uint8_t *start = buffer_read_ptr(input, &pending);
    for (size_t i = 0; i < pending; i++) {
        if (start[i] == '\n') {
            return i + 1;
        }
    }
    return 0;
}

/** saca la línea del buffer de entrada y la copia a 'line' como string sin el \n (y sin el \r de antes si está) */
static void take_line(buffer *input, size_t length, char *line) {
    size_t pending;
    uint8_t *start = buffer_read_ptr(input, &pending);
    size_t text_length = length - 1;
    if (text_length > 0 && start[text_length - 1] == '\r') {
        text_length--;
    }
    memcpy(line, start, text_length);
    line[text_length] = '\0';
    buffer_read_adv(input, length);
}

/** arma la respuesta a un pedido en el buffer de salida */
static void process_request(struct management_connection *connection, const char *line) {
    (void) line; // TODO: separar comando y argumentos
    output_append(connection, "-ERR UNKNOWN\r\n");
}

/**
 * atiende el próximo pedido completo que haya en el buffer de entrada.
 * - Si hay uno, deja la respuesta en el buffer de salida y pasa a OP_WRITE.
 * - Si no, pasa a OP_READ a esperar más bytes.
 * 
 * La llaman mgmt_read cuando llegan bytes y mgmt_write cuando termina de mandar
 * una respuesta, porque puede haber otro pedido esperando que ya se leyó
 */
static void serve_next_request(struct selector_key *key) {
    struct management_connection *connection = connection_of(key);

    if (connection->discarding_long_line) {
        size_t rest_of_long_line = line_length(&connection->input);
        if (rest_of_long_line == 0) {
            // todavía no terminó la línea larga (sigue sin aparecer el \n), se tira todo lo que llegó
            buffer_reset(&connection->input);
            selector_set_interest_key(key, OP_READ);
            return;
        }
        buffer_read_adv(&connection->input, rest_of_long_line);
        connection->discarding_long_line = false;
    }

    size_t length = line_length(&connection->input);
    if (length > 0) {
        char line[MGMT_LINE_MAX];
        take_line(&connection->input, length, line);
        process_request(connection, line);
        selector_set_interest_key(key, OP_WRITE);
        return;
    }

    // la línea llegó a medias: se lleva al principio para hacerle lugar al resto
    buffer_compact(&connection->input);
    if (!buffer_can_write(&connection->input)) {
        // el buffer se llenó y no apareció el \n: el pedido pasa el tope
        buffer_reset(&connection->input);
        connection->discarding_long_line = true;
        output_append(connection, "-ERR TOOLONG\r\n");
        selector_set_interest_key(key, OP_WRITE);
        return;
    }
    selector_set_interest_key(key, OP_READ);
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
        // se envió toda la respuesta, sigue con el próximo pedido
        serve_next_request(key);
    }
}

/** lee lo que llegó y atiende el pedido si ya está completo */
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
    serve_next_request(key);
}

/** el selector lo llama al des-registrar el fd, también al apagar el servidor */
static void mgmt_close(struct selector_key *key) {
    close(key->fd);
    free(connection_of(key));
}
