/**
 * mgmt_commands.c - los comandos de BOBI-P: separar el pedido en palabras, validarlo contra la tabla
 * de comandos y armar la respuesta en el buffer de salida de la conexión.
 */
#include <inttypes.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "args.h"
#include "config.h"
#include "metrics.h"
#include "mgmt_internal.h"
#include "users.h"

/** SET BUFFER acepta hasta 7 dígitos, el máximo (1048576) tiene 7 */
#define MGMT_MAX_BUFFER_DIGITS       7
/** el comando que más argumentos lleva tiene 2 (AUTH, ADDUSER, PASSWD, SET) */
#define MGMT_MAX_ARGUMENTS           2
/** AUTH fallidos en una sesión antes de cerrarla */
#define MGMT_MAX_AUTH_FAILURES       3

/** un pedido separado en palabras. Los punteros apuntan adentro de la línea */
struct request {
    char   *command;
    char   *arguments[MGMT_MAX_ARGUMENTS];
    size_t  argument_count;
};

/** administradores que llegaron con -a. Los carga mgmt_init */
static const struct users *admins = NULL;

void commands_set_admins(const struct users *admin_list) {
    admins = admin_list;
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

/**
 * el disector POP3 es de la 2ª entrega: hasta que exista, el comando se valida
 * pero responde UNSUPPORTED en vez de un +OK que no cambia nada. No cuenta como
 * error del cliente
 */
static void set_dissectors(struct management_connection *connection, const char *value) {
    if (strcasecmp(value, "ON") != 0 && strcasecmp(value, "OFF") != 0) {
        reply_client_error(connection, "-ERR SYNTAX expected ON or OFF\r\n");
        return;
    }
    output_append(connection, "-ERR UNSUPPORTED credential dissectors are not implemented yet\r\n");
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
void process_request(struct management_connection *connection, char *line) {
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
