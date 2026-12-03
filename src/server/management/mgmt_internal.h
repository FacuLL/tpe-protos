#ifndef MGMT_INTERNAL_H
#define MGMT_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include "buffer.h"
#include "users.h"

/** tope de un pedido, contando el fin de línea */
#define MGMT_LINE_MAX     1024
/**
 * buffer de salida. Tiene que entrar la respuesta más larga, que es USERS con la lista llena:
 * "+OK\r\n", cada nombre de hasta 255 bytes con el '.' del escape y su \r\n, y ".\r\n" (unos 33 KB)
 */
#define MGMT_OUTPUT_SIZE  (5 + USERS_CAPACITY * (1 + USERS_MAX_NAME_LEN + 2) + 3)

/** estado de una conexión de administrador */
struct management_connection {
    int      fd;
    uint64_t accepted_at;                   /** cuándo se aceptó, en ms del reloj monotónico */
    uint64_t last_activity;                 /** cuándo se recibió algo por última vez, en ms del reloj monotónico */
    struct management_connection *previous; /** lista de conexiones abiertas, para que mgmt_timeout_sweep las recorra */
    struct management_connection *next;
    buffer   input;
    buffer   output;
    bool     discarding_long_line;          /** llegó una línea de más de MGMT_LINE_MAX: se descarta todo hasta el próximo \n */
    bool     authenticated;                 /** ya mandó un AUTH correcto */
    unsigned failed_auth_attempts;          /** AUTH fallidos en esta sesión */
    unsigned consecutive_errors;            /** errores seguidos del cliente, un pedido válido vuelve a 0 */
    bool     close_after_reply;             /** cerrar apenas se termine de mandar la respuesta (QUIT o límite alcanzado) */
    uint8_t  input_bytes[MGMT_LINE_MAX];
    uint8_t  output_bytes[MGMT_OUTPUT_SIZE];
};

/* ---- en mgmt.c: escribir en el buffer de salida de una conexión ---- */

/** copia el string 's' al buffer de salida, da false si no entra */
bool output_append(struct management_connection *connection, const char *s);

/** como output_append, pero arma el texto con un formato de printf. Da false si no entra */
bool output_append_format(struct management_connection *connection, const char *format, ...);

/** responde un error de los que cuentan para cortar la sesión por errores seguidos */
void reply_client_error(struct management_connection *connection, const char *reply);

/* ---- en mgmt_commands.c: responder un pedido ---- */

/** guarda los administradores de -a, contra los que se compara AUTH */
void commands_set_admins(const struct users *admins);

/** arma la respuesta a un pedido en el buffer de salida. 'line' es la línea sin el fin de línea, y se modifica */
void process_request(struct management_connection *connection, char *line);

#endif
