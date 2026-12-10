#ifndef SOCKS5_CONNECTION_H
#define SOCKS5_CONNECTION_H

/**
 * socks5_connection.h - estado de una conexión SOCKSv5.
 *
 * Interno del proxy: lo incluyen socks5nio.c y los archivos de states/. Nadie fuera de
 * proxy/ debería incluirlo (la interfaz pública es socks5nio.h).
 */
#include <netdb.h>
#include <sys/socket.h>
#include <time.h>

#include "buffer.h"
#include "selector.h"
#include "socks5.h"
#include "stm.h"

#include "auth.h"
#include "copy.h"
#include "hello.h"
#include "request.h"

enum socks5_state {
    /**
     * recibe el mensaje `hello` del cliente, y lo procesa
     *
     * Intereses:
     *     - OP_READ sobre client_fd
     *
     * Transiciones:
     *   - HELLO_READ  mientras el mensaje no esté completo
     *   - HELLO_WRITE cuando está completo
     *   - ERROR       ante cualquier error (IO/parseo)
     */
    HELLO_READ,

    /**
     * envía la respuesta del `hello' al cliente.
     *
     * Intereses:
     *     - OP_WRITE sobre client_fd
     *
     * Transiciones:
     *   - HELLO_WRITE         mientras queden bytes por enviar
     *   - AUTH_USERPASS_READ  si se eligió usuario/contraseña
     *   - REQUEST_READ        si se eligió sin autenticación
     *   - ERROR               ante cualquier error (IO/parseo)
     */
    HELLO_WRITE,

    AUTH_USERPASS_READ,
    AUTH_USERPASS_WRITE,
    REQUEST_READ,
    REQUEST_RESOLV,
    REQUEST_CONNECTING,
    REQUEST_WRITE,
    COPY,

    // Estados terminales
    DONE,
    ERROR,

    NUMBER_STATES
};

struct socks5_connection_data {
    int client_fd;
    /** -1 mientras no exista (hasta REQUEST_CONNECTING) */
    int origin_fd;

    struct sockaddr_storage client_addr;
    socklen_t               client_addr_len;

    /** resultado de getaddrinfo del destino; se libera al destruir la conexión */
    struct addrinfo *origin_resolution;

    /** resolución en curso (solo en REQUEST_RESOLV); ver request_resolv_abandon */
    struct resolv_job *resolv_job;

    /** usuario autenticado sobrevive a la etapa auth */
    char username[SOCKS5_AUTH_MAX_LEN + 1];

    /** maquinas de estados */
    struct state_machine stm;

    /** estados para el client_fd */
    union {
        struct hello_st   hello;
        struct auth_st    auth;
        struct request_st request;
        struct copy       copy;
    } client;
    /** estados para el origin_fd */
    union {
        struct connecting conn;
        struct copy       copy;
    } orig;

    buffer from_client, to_client;

    /** cantidad de fds registrados en el selector que apuntan a esta estructura */
    unsigned references;

    /** momento del accept (milisegundos de CLOCK_MONOTONIC): plazo del handshake;
     *  se reinicia con cada intento de connect, así cada IP tiene su plazo */
    uint64_t accepted_at;
    /** último evento de I/O (milisegundos de CLOCK_MONOTONIC): inactividad en COPY */
    uint64_t last_activity;
    /**
     * ya venció un plazo y el estado siguió (on_timeout) en lugar de cerrar: tiene
     * SOCKS5_TIMEOUT_GRACE_MS más y, si vuelve a vencer, se cierra sin consultarlo
     */
    bool     timed_out;

    /** lista de conexiones vivas, para recorrerlas en socksv5_timeout_sweep */
    struct socks5_connection_data *prev, *next;
};

#define ATTACHMENT(key) ((struct socks5_connection_data *)(key)->data)

/**
 * handler del selector para los fds de una conexión SOCKSv5 (cliente y origen).
 * Definido en socks5nio.c; los estados lo usan para registrar origin_fd.
 */
extern const struct fd_handler socks5_handler;

/** milisegundos de CLOCK_MONOTONIC; definido en socks5nio.c */
uint64_t now_ms(void);

#endif
