/**
 * mgmt.c - servicio de monitoreo y configuración.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "buffer.h"
#include "config.h"
#include "metrics.h"
#include "mgmt.h"
#include "users.h"

/** tope de un pedido, contando el fin de línea */
#define MGMT_LINE_MAX     1024
/**
 * buffer de salida. Tiene que entrar la respuesta más larga, que es USERS con la lista llena:
 * "+OK\r\n", cada nombre de hasta 255 bytes con el '.' del escape y su \r\n, y ".\r\n" (unos 33 KB)
 */
#define MGMT_OUTPUT_SIZE  (5 + USERS_CAPACITY * (1 + USERS_MAX_NAME_LEN + 2) + 3)
/** SET BUFFER acepta hasta 7 dígitos, el máximo (1048576) tiene 7 */
#define MGMT_MAX_BUFFER_DIGITS       7
/** el Greeting del protocolo */
#define MGMT_GREETING     "+OK BOBI-P 1\r\n"
/** el comando que más argumentos lleva tiene 2 (AUTH, ADDUSER, PASSWD, SET) */
#define MGMT_MAX_ARGUMENTS           2
/** AUTH fallidos en una sesión antes de cerrarla */
#define MGMT_MAX_AUTH_FAILURES       3
/** errores seguidos del cliente (SYNTAX, UNKNOWN, TOOLONG, STATE) antes de cerrar */
#define MGMT_MAX_CONSECUTIVE_ERRORS  5
/**
 * plazo total desde el accept para autenticarse. Se mide desde el accept y no por inactividad:
 * si no, un cliente que manda un byte por segundo sin completar nunca la línea retiene la sesión
 * para siempre (slowloris). Es el mismo criterio que el handshake SOCKS
 */
#define MGMT_AUTH_TIMEOUT_MS         (30 * 1000)
/** ya autenticada, máximo sin recibir nada antes de cerrar la sesión */
#define MGMT_IDLE_TIMEOUT_MS         (300 * 1000)
/**
 * sesiones simultáneas. Cada una usa un fd, y esos fds salen de los que el proxy
 * deja fuera de su tope de conexiones (SOCKS5_RESERVED_FDS en socks5nio.c): sin tope,
 * las sesiones de management le quitan fds a las conexiones SOCKS ya prometidas
 */
#define MGMT_MAX_SESSIONS            4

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

/** un pedido separado en palabras. Los punteros apuntan adentro de la línea */
struct request {
    char   *command;
    char   *arguments[MGMT_MAX_ARGUMENTS];
    size_t  argument_count;
};

/** administradores que llegaron con -a. Los carga mgmt_init */
static const struct users *admins = NULL;

/** primera conexión de la lista de abiertas (NULL si no hay ninguna) */
static struct management_connection *open_connections = NULL;

/** cuántas sesiones hay abiertas, para no pasar MGMT_MAX_SESSIONS */
static size_t open_sessions = 0;

/**
 * fd de reserva: si accept falla por falta de fds se cierra este para poder
 * aceptar y cerrar la conexión pendiente (mismo truco que el accept SOCKS)
 */
static int spare_fd = -1;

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

/**
 * milisegundos del reloj monotónico, que no salta si alguien cambia la hora de la máquina.
 * Con segundos enteros el plazo efectivo quedaba hasta 1 s más corto
 */
static uint64_t now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t) now.tv_sec * 1000 + (uint64_t) now.tv_nsec / 1000000;
}

/** la agrega al principio de la lista de conexiones abiertas */
static void add_to_open_connections(struct management_connection *connection) {
    connection->previous = NULL;
    connection->next = open_connections;
    if (open_connections != NULL) {
        open_connections->previous = connection;
    }
    open_connections = connection;
}

/** la saca de la lista uniendo a su anterior con su siguiente. Con los dos punteros no hace falta recorrer */
static void remove_from_open_connections(struct management_connection *connection) {
    if (connection->previous != NULL) {
        connection->previous->next = connection->next;
    } else {
        open_connections = connection->next;
    }
    if (connection->next != NULL) {
        connection->next->previous = connection->previous;
    }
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

/** como output_append, pero arma el texto con un formato de printf. Da false si no entra */
static bool output_append_format(struct management_connection *connection, const char *format, ...) {
    size_t free_space;
    char *destination = (char *) buffer_write_ptr(&connection->output, &free_space);

    va_list arguments;
    va_start(arguments, format);
    const int length = vsnprintf(destination, free_space, format, arguments);
    va_end(arguments);

    // vsnprintf también escribe el '\0' del final, por eso con length == free_space ya no entra
    if (length < 0 || (size_t) length >= free_space) {
        return false;
    }
    buffer_write_adv(&connection->output, length);
    return true;
}

/** responde un error de los que cuentan para cortar la sesión por errores seguidos */
static void reply_client_error(struct management_connection *connection, const char *reply) {
    output_append(connection, reply);
    connection->consecutive_errors++;
    if (connection->consecutive_errors >= MGMT_MAX_CONSECUTIVE_ERRORS) {
        connection->close_after_reply = true;
    }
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

/**
 * separa la línea en comando y argumentos, cambiando cada espacio por un '\0'.
 * Da false si sobran argumentos o si queda una palabra vacía (dos espacios seguidos, o un espacio al principio o al final)
 */
static bool split_request(char *line, struct request *request) {
    request->command = line;
    request->argument_count = 0;

    char *space = strchr(line, ' ');
    while (space != NULL) {
        if (request->argument_count == MGMT_MAX_ARGUMENTS) {
            return false;
        }
        *space = '\0';
        char *word = space + 1;
        request->arguments[request->argument_count] = word;
        request->argument_count++;
        space = strchr(word, ' ');
    }

    if (request->command[0] == '\0') {
        return false;
    }
    for (size_t i = 0; i < request->argument_count; i++) {
        if (request->arguments[i][0] == '\0') {
            return false;
        }
    }
    return true;
}

/** true si el nombre y la clave son los de algún administrador de -a */
static bool is_admin(const char *name, const char *password) {
    if (admins == NULL) {
        return false;
    }
    for (size_t i = 0; i < MAX_ADMINS && admins[i].name != NULL; i++) {
        if (strcmp(admins[i].name, name) == 0 && strcmp(admins[i].pass, password) == 0) {
            return true;
        }
    }
    return false;
}

static void command_auth(struct management_connection *connection, const struct request *request) {
    if (is_admin(request->arguments[0], request->arguments[1])) {
        connection->authenticated = true;
        output_append(connection, "+OK\r\n");
        return;
    }
    connection->failed_auth_attempts++;
    output_append(connection, "-ERR AUTH invalid credentials\r\n");
    if (connection->failed_auth_attempts >= MGMT_MAX_AUTH_FAILURES) {
        connection->close_after_reply = true;
    }
}

static void command_quit(struct management_connection *connection, const struct request *request) {
    (void) request; // "usa" el parámetro para evitar el warning de variable sin usar (QUIT no tiene argumentos pero la firma lo pide, mejor esto que un falso warning)
    output_append(connection, "+OK\r\n");
    connection->close_after_reply = true;
}

/** agrega una línea "nombre valor" a la respuesta de METRICS */
static void append_metric(struct management_connection *connection, const char *name, uint64_t value) {
    output_append_format(connection, "%s %" PRIu64 "\r\n", name, value);
}

/** nombre de cada contador de respuestas SOCKS, en el orden de los códigos REP de RFC 1928 */
static const char *reply_metric_names[METRICS_REPLY_CODES] = {
    "reply_succeeded",
    "reply_general_failure",
    "reply_not_allowed",
    "reply_network_unreachable",
    "reply_host_unreachable",
    "reply_connection_refused",
    "reply_ttl_expired",
    "reply_command_not_supported",
    "reply_address_not_supported",
};

static void command_metrics(struct management_connection *connection, const struct request *request) {
    (void) request;
    struct metrics_snapshot metrics;
    metrics_get(&metrics);

    output_append(connection, "+OK\r\n");
    append_metric(connection, "start_time",                 (uint64_t) metrics.start_time);
    append_metric(connection, "historic_connections",       metrics.historic_connections);
    append_metric(connection, "current_connections",        metrics.current_connections);
    append_metric(connection, "max_concurrent_connections", metrics.max_concurrent_connections);
    append_metric(connection, "bytes_client_to_origin",     metrics.bytes_client_to_origin);
    append_metric(connection, "bytes_origin_to_client",     metrics.bytes_origin_to_client);
    for (size_t i = 0; i < METRICS_REPLY_CODES; i++) {
        append_metric(connection, reply_metric_names[i], metrics.replies[i]);
    }
    append_metric(connection, "auth_failures",              metrics.auth_failures);
    append_metric(connection, "log_lines_dropped",          metrics.log_lines_dropped);
    output_append(connection, ".\r\n");
}

/** users_foreach la llama una vez por usuario. 'data' es la conexión que pidió USERS */
static void append_user_name(const char *name, void *data) {
    struct management_connection *connection = data;
    // como en POP3: un dato que empieza con '.' se manda con otro '.' adelante, así ".\r\n" solo puede ser el fin de la lista
    const char *escape = name[0] == '.' ? "." : "";
    output_append_format(connection, "%s%s\r\n", escape, name);
}

static void command_users(struct management_connection *connection, const struct request *request) {
    (void) request;
    output_append(connection, "+OK\r\n");
    users_foreach(append_user_name, connection);
    output_append(connection, ".\r\n");
}

/** respuesta para cada resultado de users.c, los errores corresponden uno a uno con los códigos del protocolo */
static const char *users_status_replies[] = {
    [USERS_OK]        = "+OK\r\n",
    [USERS_EXISTS]    = "-ERR EXISTS user already exists\r\n",
    [USERS_NOT_FOUND] = "-ERR NOT_FOUND user not found\r\n",
    [USERS_FULL]      = "-ERR FULL user limit reached\r\n",
    [USERS_INVALID]   = "-ERR INVALID invalid user name or password\r\n",
};

static void reply_users_status(struct management_connection *connection, enum users_status status) {
    output_append(connection, users_status_replies[status]);
}

// users.c valida el nombre y la clave con las reglas del protocolo y devuelve USERS_INVALID si no cumplen

static void command_adduser(struct management_connection *connection, const struct request *request) {
    reply_users_status(connection, users_add(request->arguments[0], request->arguments[1]));
}

static void command_deluser(struct management_connection *connection, const struct request *request) {
    reply_users_status(connection, users_remove(request->arguments[0]));
}

static void command_passwd(struct management_connection *connection, const struct request *request) {
    reply_users_status(connection, users_set_password(request->arguments[0], request->arguments[1]));
}

static void command_config(struct management_connection *connection, const struct request *request) {
    (void) request;
    const struct server_config *config = config_get();
    output_append(connection, "+OK\r\n");
    output_append_format(connection, "io_buffer_size %zu\r\n", config->io_buffer_size);
    output_append_format(connection, "dissectors %s\r\n", config->disectors_enabled ? "on" : "off");
    output_append(connection, ".\r\n");
}

/** true si 'text' tiene entre 1 y 'max_digits' dígitos y nada más (sin signo ni espacios) */
static bool is_number(const char *text, size_t max_digits) {
    size_t length = 0;
    while (text[length] != '\0') {
        if (length == max_digits || text[length] < '0' || text[length] > '9') {
            return false;
        }
        length++;
    }
    return length > 0;
}

static void set_buffer(struct management_connection *connection, const char *value) {
    if (!is_number(value, MGMT_MAX_BUFFER_DIGITS)) {
        reply_client_error(connection, "-ERR SYNTAX buffer size must be a number of up to 7 digits\r\n");
        return;
    }
    // con 7 dígitos como mucho no hay overflow posible
    const size_t size = strtoul(value, NULL, 10);
    if (!config_set_io_buffer_size(size)) {
        output_append_format(connection, "-ERR RANGE buffer size must be between %d and %d\r\n",
                             CONFIG_MIN_IO_BUFFER_SIZE, CONFIG_MAX_IO_BUFFER_SIZE);
        return;
    }
    output_append(connection, "+OK\r\n");
}

static void set_dissectors(struct management_connection *connection, const char *value) {
    if (strcasecmp(value, "ON") == 0) {
        config_set_disectors_enabled(true);
    } else if (strcasecmp(value, "OFF") == 0) {
        config_set_disectors_enabled(false);
    } else {
        reply_client_error(connection, "-ERR SYNTAX expected ON or OFF\r\n");
        return;
    }
    output_append(connection, "+OK\r\n");
}

/** SET tiene dos argumentos: qué se cambia (BUFFER o DISSECTORS) y el valor nuevo */
static void command_set(struct management_connection *connection, const struct request *request) {
    const char *option = request->arguments[0];
    const char *value  = request->arguments[1];
    if (strcasecmp(option, "BUFFER") == 0) {
        set_buffer(connection, value);
    } else if (strcasecmp(option, "DISSECTORS") == 0) {
        set_dissectors(connection, value);
    } else {
        reply_client_error(connection, "-ERR SYNTAX unknown SET option\r\n");
    }
}

/** en qué estado de la sesión vale cada comando */
enum command_state {
    ONLY_BEFORE_AUTH,
    ONLY_AFTER_AUTH,
    ANY_STATE,
};

struct command {
    const char         *name;
    size_t              argument_count;
    enum command_state  valid_in;
    void (*run)(struct management_connection *connection, const struct request *request);
};

/** los comandos del protocolo */
static const struct command commands[] = {
    { "AUTH",    2, ONLY_BEFORE_AUTH, command_auth    },
    { "METRICS", 0, ONLY_AFTER_AUTH,  command_metrics },
    { "USERS",   0, ONLY_AFTER_AUTH,  command_users   },
    { "ADDUSER", 2, ONLY_AFTER_AUTH,  command_adduser },
    { "DELUSER", 1, ONLY_AFTER_AUTH,  command_deluser },
    { "PASSWD",  2, ONLY_AFTER_AUTH,  command_passwd  },
    { "CONFIG",  0, ONLY_AFTER_AUTH,  command_config  },
    { "SET",     2, ONLY_AFTER_AUTH,  command_set     },
    { "QUIT",    0, ANY_STATE,        command_quit    },
};

/** busca el comando por nombre, sin distinguir mayúsculas. NULL si no existe */
static const struct command *find_command(const char *name) {
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
        if (strcasecmp(commands[i].name, name) == 0) {
            return &commands[i];
        }
    }
    return NULL;
}

/** arma la respuesta a un pedido en el buffer de salida */
static void process_request(struct management_connection *connection, char *line) {
    struct request request;
    if (!split_request(line, &request)) {
        reply_client_error(connection, "-ERR SYNTAX malformed request\r\n");
        return;
    }

    const struct command *command = find_command(request.command);
    if (command == NULL) {
        reply_client_error(connection, "-ERR UNKNOWN unknown command\r\n");
        return;
    }
    if (command->valid_in == ONLY_AFTER_AUTH && !connection->authenticated) {
        reply_client_error(connection, "-ERR STATE authentication required\r\n");
        return;
    }
    if (command->valid_in == ONLY_BEFORE_AUTH && connection->authenticated) {
        reply_client_error(connection, "-ERR STATE already authenticated\r\n");
        return;
    }
    if (request.argument_count != command->argument_count) {
        reply_client_error(connection, "-ERR SYNTAX wrong number of arguments\r\n");
        return;
    }

    // SET todavía puede responder SYNTAX adentro. Si el comando no sumó un error, el pedido fue válido y se corta la racha
    const unsigned errors_before = connection->consecutive_errors;
    command->run(connection, &request);
    if (connection->consecutive_errors == errors_before) {
        connection->consecutive_errors = 0;
    }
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
        reply_client_error(connection, "-ERR TOOLONG request exceeds 1024 bytes\r\n");
        selector_set_interest_key(key, OP_WRITE);
        return;
    }
    selector_set_interest_key(key, OP_READ);
}

void mgmt_init(const struct socks5args *args) {
    admins = args->admins;
    spare_fd = open("/dev/null", O_RDONLY);
}

void mgmt_destroy(void) {
    if (spare_fd != -1) {
        close(spare_fd);
        spare_fd = -1;
    }
}

void mgmt_passive_accept(struct selector_key *key) {
    const int client_fd = accept(key->fd, NULL, NULL);
    if (client_fd == -1) {
        if ((errno == EMFILE || errno == ENFILE) && spare_fd != -1) {
            // sin fds la conexión queda en el backlog y pselect avisa de nuevo en cada vuelta
            // (loop al 100% de CPU). Se libera el fd de reserva para aceptarla y cerrarla en el acto
            close(spare_fd);
            const int rejected = accept(key->fd, NULL, NULL);
            if (rejected != -1) {
                close(rejected);
            }
            spare_fd = open("/dev/null", O_RDONLY);
        }
        return;
    }
    if (open_sessions >= MGMT_MAX_SESSIONS) {
        // lleno: se acepta solo para sacarla del backlog (si no, pselect avisa en cada vuelta) y se cierra
        close(client_fd);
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
    connection->fd = client_fd;
    connection->accepted_at   = now_ms();
    connection->last_activity = connection->accepted_at;
    buffer_init(&connection->input,  sizeof(connection->input_bytes),  connection->input_bytes);
    buffer_init(&connection->output, sizeof(connection->output_bytes), connection->output_bytes);

    // el saludo queda en el buffer y se envía cuando el socket acepte escritura
    output_append(connection, MGMT_GREETING);

    if (selector_register(key->s, client_fd, &mgmt_handler, OP_WRITE, connection) != SELECTOR_SUCCESS) {
        free(connection);
        close(client_fd);
        return;
    }
    add_to_open_connections(connection);
    open_sessions++;
}

/**
 * cierra las sesiones vencidas: las que no se autenticaron a los MGMT_AUTH_TIMEOUT_MS del accept,
 * y las autenticadas que pasaron MGMT_IDLE_TIMEOUT_MS sin recibir nada.
 * Solo cuenta lo recibido: un cliente que no lee sus respuestas queda trabado en OP_WRITE,
 * no se le lee nada, y también termina cerrado
 */
void mgmt_timeout_sweep(fd_selector selector) {
    const uint64_t now = now_ms();
    struct management_connection *connection = open_connections;
    while (connection != NULL) {
        // se guarda antes, porque desregistrar el fd llama a mgmt_close, que libera 'connection'
        struct management_connection *next = connection->next;
        const bool expired = connection->authenticated
                           ? now - connection->last_activity >= MGMT_IDLE_TIMEOUT_MS
                           : now - connection->accepted_at   >= MGMT_AUTH_TIMEOUT_MS;
        if (expired) {
            selector_unregister_fd(selector, connection->fd);
        }
        connection = next;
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
        if (connection->close_after_reply) {
            end_connection(key); // QUIT o se alcanzó un límite de errores, termina la conexión
            return;
        }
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
    connection->last_activity = now_ms();
    buffer_write_adv(&connection->input, received);
    serve_next_request(key);
}

/** el selector lo llama al des-registrar el fd, también al apagar el servidor */
static void mgmt_close(struct selector_key *key) {
    struct management_connection *connection = connection_of(key);
    remove_from_open_connections(connection);
    open_sessions--;
    close(key->fd);
    free(connection);
}
