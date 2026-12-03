/**
 * bobi.c - cliente del protocolo de management BOBI-P (Back-Office Bridge Interface Protocol).
 *
 * Hace una sola operación por ejecución, como curl: se conecta, se autentica, manda el comando,
 * muestra la respuesta con formato y se desconecta. El código de salida dice cómo terminó,
 * así se puede usar desde un script.
 */
#include <inttypes.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#include "client_connection.h"

#define BOBI_VERSION          "1.0"
#define PROTOCOL_GREETING     "+OK BOBI-P 1"
#define DEFAULT_ADDRESS       "127.0.0.1"
#define DEFAULT_PORT          "8080"
/** tope de una línea del protocolo, en los dos sentidos */
#define LINE_MAX_LENGTH       1024
/** METRICS manda 19 métricas, se deja lugar por si el servidor agrega más */
#define MAX_METRICS           64
#define METRIC_NAME_LENGTH    64

/** cómo terminó la ejecución. Es el código de salida del proceso */
enum exit_code {
    EXIT_CODE_OK         = 0,
    EXIT_CODE_USAGE      = 1,  /** argumentos mal escritos, ni se conecta */
    EXIT_CODE_CONNECTION = 2,  /** no se pudo conectar, se cortó la conexión o el servidor no habla BOBI-P */
    EXIT_CODE_AUTH       = 3,  /** admin o clave incorrectos */
    EXIT_CODE_REJECTED   = 4,  /** el servidor rechazó el comando (EXISTS, NOT_FOUND, RANGE...) */
};

struct client_args {
    const char *address;
    const char *port;
    const char *admin_name;
    const char *admin_password;
    const char *command;
    char      **arguments;
    size_t      argument_count;
};

/** respuesta simple del servidor: +OK o -ERR con su código */
struct reply {
    bool ok;
    char code[32];                          /** el código de error, vacío si fue +OK */
    char line[LINE_MAX_LENGTH];             /** la línea entera, para mostrarla si el código es desconocido */
};

/* ------------------------------------------------------------------ */
/* errores del servidor en español                                     */
/* ------------------------------------------------------------------ */

struct error_message {
    const char *code;
    const char *message;
};

/** el texto que manda el servidor es en inglés y puede cambiar, el cliente decide solo por el código */
static const struct error_message error_messages[] = {
    { "SYNTAX",    "el servidor no entendió el pedido (argumentos de más, de menos o mal escritos)" },
    { "UNKNOWN",   "el servidor no conoce ese comando (¿es otra versión del protocolo?)" },
    { "TOOLONG",   "el pedido es demasiado largo (el máximo es 1024 bytes)" },
    { "STATE",     "el comando no vale en este momento de la sesión" },
    { "AUTH",      "administrador o clave incorrectos" },
    { "EXISTS",    "ya existe un usuario con ese nombre" },
    { "NOT_FOUND", "no existe un usuario con ese nombre" },
    { "FULL",      "no hay lugar para más usuarios" },
    { "INVALID",   "nombre o clave no permitidos: de 1 a 255 caracteres ASCII visibles, sin espacios, y el nombre sin ':'" },
    { "RANGE",     "valor fuera de rango: el buffer va de 512 a 1048576 bytes" },
};

static void print_server_error(const struct reply *reply) {
    for (size_t i = 0; i < sizeof(error_messages) / sizeof(error_messages[0]); i++) {
        if (strcmp(error_messages[i].code, reply->code) == 0) {
            fprintf(stderr, "bobi: %s\n", error_messages[i].message);
            return;
        }
    }
    fprintf(stderr, "bobi: el servidor respondió con un error: %s\n", reply->line);
}

/* ------------------------------------------------------------------ */
/* pedidos y respuestas                                                */
/* ------------------------------------------------------------------ */

/** arma el pedido con formato de printf. Da false si no entra en una línea del protocolo */
static bool format_request(char *request, const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    const int length = vsnprintf(request, LINE_MAX_LENGTH, format, arguments);
    va_end(arguments);
    return length >= 0 && length < LINE_MAX_LENGTH - 2;   // -2 por el CRLF que se agrega al mandar
}

/** lee una respuesta simple. Da false si se cortó la conexión o la línea no es ni +OK ni -ERR */
static bool read_reply(struct client_connection *connection, struct reply *reply) {
    if (!client_read_line(connection, reply->line, sizeof(reply->line))) {
        return false;
    }
    reply->code[0] = '\0';
    if (strcmp(reply->line, "+OK") == 0 || strncmp(reply->line, "+OK ", 4) == 0) {
        reply->ok = true;
        return true;
    }
    if (strncmp(reply->line, "-ERR ", 5) == 0) {
        reply->ok = false;
        // el código es la palabra que sigue a "-ERR ", hasta el próximo espacio o el final
        const char *code = reply->line + 5;
        const size_t code_length = strcspn(code, " ");
        if (code_length == 0 || code_length >= sizeof(reply->code)) {
            return false;
        }
        memcpy(reply->code, code, code_length);
        reply->code[code_length] = '\0';
        return true;
    }
    return false;
}

/**
 * manda el pedido y lee la respuesta simple. Si fue un error, lo muestra.
 * Devuelve EXIT_CODE_OK solo si el servidor respondió +OK
 */
static enum exit_code send_request(struct client_connection *connection, const char *request) {
    struct reply reply;
    if (!client_send_line(connection, request) || !read_reply(connection, &reply)) {
        fprintf(stderr, "bobi: se cortó la conexión con el servidor\n");
        return EXIT_CODE_CONNECTION;
    }
    if (!reply.ok) {
        print_server_error(&reply);
        return EXIT_CODE_REJECTED;
    }
    return EXIT_CODE_OK;
}

/**
 * lee las líneas de datos de una respuesta multilínea hasta la línea ".", y llama a 'on_line' con cada una.
 * Como en POP3, una línea que empieza con '.' trae un '.' de más adelante, y se saca antes de pasarla
 */
static bool read_data_lines(struct client_connection *connection, void (*on_line)(const char *line, void *data), void *data) {
    char line[LINE_MAX_LENGTH];
    while (client_read_line(connection, line, sizeof(line))) {
        if (strcmp(line, ".") == 0) {
            return true;
        }
        on_line(line[0] == '.' ? line + 1 : line, data);
    }
    return false;
}

/** manda un comando multilínea y procesa sus datos con 'on_line' */
static enum exit_code send_multiline_request(struct client_connection *connection, const char *request, void (*on_line)(const char *line, void *data), void *data) {
    const enum exit_code result = send_request(connection, request);
    if (result != EXIT_CODE_OK) {
        return result;
    }
    if (!read_data_lines(connection, on_line, data)) {
        fprintf(stderr, "bobi: se cortó la conexión en medio de la respuesta\n");
        return EXIT_CODE_CONNECTION;
    }
    return EXIT_CODE_OK;
}

/* ------------------------------------------------------------------ */
/* METRICS                                                             */
/* ------------------------------------------------------------------ */

struct metrics_table {
    size_t   count;
    char     names[MAX_METRICS][METRIC_NAME_LENGTH];
    uint64_t values[MAX_METRICS];
};

/** guarda una línea "nombre valor". Las que no tienen esa forma se ignoran */
static void store_metric(const char *line, void *data) {
    struct metrics_table *metrics = data;
    if (metrics->count == MAX_METRICS) {
        return;
    }
    const char *space = strchr(line, ' ');
    if (space == NULL || (size_t) (space - line) >= METRIC_NAME_LENGTH) {
        return;
    }
    char *end;
    const uint64_t value = strtoull(space + 1, &end, 10);
    if (*end != '\0') {
        return;
    }
    memcpy(metrics->names[metrics->count], line, space - line);
    metrics->names[metrics->count][space - line] = '\0';
    metrics->values[metrics->count] = value;
    metrics->count++;
}

/** el valor de la métrica 'name', o 0 si el servidor no la mandó */
static uint64_t metric_value(const struct metrics_table *metrics, const char *name) {
    for (size_t i = 0; i < metrics->count; i++) {
        if (strcmp(metrics->names[i], name) == 0) {
            return metrics->values[i];
        }
    }
    return 0;
}

struct metric_label {
    const char *name;
    const char *label;
};

/** los códigos REP de error de RFC 1928, en el orden en que los manda el servidor */
static const struct metric_label reply_failure_labels[] = {
    { "reply_general_failure",       "falla general" },
    { "reply_not_allowed",           "conexión no permitida" },
    { "reply_network_unreachable",   "red inalcanzable" },
    { "reply_host_unreachable",      "host inalcanzable" },
    { "reply_connection_refused",    "conexión rechazada" },
    { "reply_ttl_expired",           "TTL expirado" },
    { "reply_command_not_supported", "comando no soportado" },
    { "reply_address_not_supported", "tipo de dirección no soportado" },
};
#define REPLY_FAILURE_COUNT (sizeof(reply_failure_labels) / sizeof(reply_failure_labels[0]))

/** las métricas que el cliente sabe mostrar. Las demás van al final, tal cual llegan */
static const char *known_metrics[] = {
    "start_time", "historic_connections", "current_connections", "max_concurrent_connections",
    "bytes_client_to_origin", "bytes_origin_to_client", "reply_succeeded",
    "reply_general_failure", "reply_not_allowed", "reply_network_unreachable", "reply_host_unreachable",
    "reply_connection_refused", "reply_ttl_expired", "reply_command_not_supported", "reply_address_not_supported",
    "auth_failures", "log_lines_dropped",
};

static bool is_known_metric(const char *name) {
    for (size_t i = 0; i < sizeof(known_metrics) / sizeof(known_metrics[0]); i++) {
        if (strcmp(known_metrics[i], name) == 0) {
            return true;
        }
    }
    return false;
}

/** escribe 'bytes' en la unidad más cómoda: 512 B, 3.4 KiB, 12.0 MiB... */
static void format_bytes(uint64_t bytes, char *text, size_t size) {
    static const char *units[] = { "B", "KiB", "MiB", "GiB", "TiB" };
    double value = (double) bytes;
    size_t unit = 0;
    while (value >= 1024 && unit < sizeof(units) / sizeof(units[0]) - 1) {
        value /= 1024;
        unit++;
    }
    if (unit == 0) {
        snprintf(text, size, "%" PRIu64 " B", bytes);
    } else {
        snprintf(text, size, "%.1f %s", value, units[unit]);
    }
}

/**
 * imprime 'text' y lo completa con espacios hasta 'width' columnas. Cuenta caracteres y no bytes,
 * porque en UTF-8 una letra con tilde ocupa 2 bytes y %-26s quedaría corrido
 */
static void print_padded(const char *text, int width) {
    int columns = 0;
    for (const char *c = text; *c != '\0'; c++) {
        // los bytes 10xxxxxx son la continuación de un carácter que ya se contó
        if (((unsigned char) *c & 0xC0) != 0x80) {
            columns++;
        }
    }
    printf("%s%*s", text, width > columns ? width - columns : 0, "");
}

static void print_start_time(uint64_t start_time) {
    const time_t start = (time_t) start_time;
    struct tm local;
    char date[32] = "?";
    if (localtime_r(&start, &local) != NULL) {
        strftime(date, sizeof(date), "%d/%m/%Y %H:%M:%S", &local);
    }
    const time_t now = time(NULL);
    const uint64_t uptime = now > start ? (uint64_t) (now - start) : 0;
    printf("Servidor encendido desde el %s (hace %" PRIu64 " d %02" PRIu64 ":%02" PRIu64 ":%02" PRIu64 ")\n",
           date, uptime / 86400, uptime / 3600 % 24, uptime / 60 % 60, uptime % 60);
}

static void print_metrics(const struct metrics_table *metrics) {
    print_start_time(metric_value(metrics, "start_time"));

    printf("\nConexiones SOCKS\n");
    printf("  históricas                  %" PRIu64 "\n", metric_value(metrics, "historic_connections"));
    printf("  abiertas ahora              %" PRIu64 "\n", metric_value(metrics, "current_connections"));
    printf("  máximo simultáneas          %" PRIu64 "\n", metric_value(metrics, "max_concurrent_connections"));

    const uint64_t to_origin = metric_value(metrics, "bytes_client_to_origin");
    const uint64_t to_client = metric_value(metrics, "bytes_origin_to_client");
    char text[32];
    printf("\nTráfico\n");
    format_bytes(to_origin, text, sizeof(text));
    printf("  cliente -> origen           %s\n", text);
    format_bytes(to_client, text, sizeof(text));
    printf("  origen -> cliente           %s\n", text);
    format_bytes(to_origin + to_client, text, sizeof(text));
    printf("  total                       %s\n", text);

    const uint64_t succeeded = metric_value(metrics, "reply_succeeded");
    uint64_t failed = 0;
    for (size_t i = 0; i < REPLY_FAILURE_COUNT; i++) {
        failed += metric_value(metrics, reply_failure_labels[i].name);
    }
    printf("\nPedidos SOCKS\n");
    printf("  exitosos                    %" PRIu64 "\n", succeeded);
    if (succeeded + failed > 0) {
        printf("  fallidos                    %" PRIu64 " (%.1f %%)\n", failed, 100.0 * failed / (succeeded + failed));
    } else {
        printf("  fallidos                    0\n");
    }
    // solo los códigos que pasaron alguna vez, para no llenar la pantalla de ceros
    for (size_t i = 0; i < REPLY_FAILURE_COUNT; i++) {
        const uint64_t count = metric_value(metrics, reply_failure_labels[i].name);
        if (count > 0) {
            printf("    ");
            print_padded(reply_failure_labels[i].label, 26);
            printf("%" PRIu64 "\n", count);
        }
    }
    printf("  autenticaciones fallidas    %" PRIu64 "\n", metric_value(metrics, "auth_failures"));

    printf("\nRegistro de accesos\n");
    printf("  líneas descartadas          %" PRIu64 "\n", metric_value(metrics, "log_lines_dropped"));

    bool header_printed = false;
    for (size_t i = 0; i < metrics->count; i++) {
        if (!is_known_metric(metrics->names[i])) {
            if (!header_printed) {
                printf("\nOtras métricas\n");
                header_printed = true;
            }
            printf("  %-28s%" PRIu64 "\n", metrics->names[i], metrics->values[i]);
        }
    }
}

static enum exit_code command_metrics(struct client_connection *connection, char **arguments) {
    (void) arguments;
    struct metrics_table metrics = { .count = 0 };
    const enum exit_code result = send_multiline_request(connection, "METRICS", store_metric, &metrics);
    if (result == EXIT_CODE_OK) {
        print_metrics(&metrics);
    }
    return result;
}

/* ------------------------------------------------------------------ */
/* USERS y CONFIG                                                      */
/* ------------------------------------------------------------------ */

static void print_user(const char *name, void *data) {
    size_t *count = data;
    printf("  %s\n", name);
    (*count)++;
}

static enum exit_code command_users(struct client_connection *connection, char **arguments) {
    (void) arguments;
    size_t count = 0;
    const enum exit_code result = send_multiline_request(connection, "USERS", print_user, &count);
    if (result == EXIT_CODE_OK) {
        if (count == 0) {
            printf("No hay usuarios del proxy cargados.\n");
        } else {
            printf("%zu usuario%s del proxy\n", count, count == 1 ? "" : "s");
        }
    }
    return result;
}

/** traduce cada línea "nombre valor" de CONFIG. Las que no conoce las muestra tal cual */
static void print_config_line(const char *line, void *data) {
    (void) data;
    if (strncmp(line, "io_buffer_size ", 15) == 0) {
        printf("Buffer de E/S de las conexiones nuevas: %s bytes\n", line + 15);
    } else if (strcmp(line, "dissectors on") == 0) {
        printf("Disectores de credenciales POP3: prendidos\n");
    } else if (strcmp(line, "dissectors off") == 0) {
        printf("Disectores de credenciales POP3: apagados\n");
    } else {
        printf("%s\n", line);
    }
}

static enum exit_code command_config(struct client_connection *connection, char **arguments) {
    (void) arguments;
    return send_multiline_request(connection, "CONFIG", print_config_line, NULL);
}

/* ------------------------------------------------------------------ */
/* comandos que cambian algo                                           */
/* ------------------------------------------------------------------ */

static enum exit_code command_adduser(struct client_connection *connection, char **arguments) {
    char request[LINE_MAX_LENGTH];
    if (!format_request(request, "ADDUSER %s %s", arguments[0], arguments[1])) {
        fprintf(stderr, "bobi: el nombre y la clave son demasiado largos\n");
        return EXIT_CODE_USAGE;
    }
    const enum exit_code result = send_request(connection, request);
    if (result == EXIT_CODE_OK) {
        printf("Listo: se agregó el usuario %s.\n", arguments[0]);
    }
    return result;
}

static enum exit_code command_deluser(struct client_connection *connection, char **arguments) {
    char request[LINE_MAX_LENGTH];
    if (!format_request(request, "DELUSER %s", arguments[0])) {
        fprintf(stderr, "bobi: el nombre es demasiado largo\n");
        return EXIT_CODE_USAGE;
    }
    const enum exit_code result = send_request(connection, request);
    if (result == EXIT_CODE_OK) {
        printf("Listo: se borró el usuario %s.\n", arguments[0]);
    }
    return result;
}

static enum exit_code command_passwd(struct client_connection *connection, char **arguments) {
    char request[LINE_MAX_LENGTH];
    if (!format_request(request, "PASSWD %s %s", arguments[0], arguments[1])) {
        fprintf(stderr, "bobi: el nombre y la clave son demasiado largos\n");
        return EXIT_CODE_USAGE;
    }
    const enum exit_code result = send_request(connection, request);
    if (result == EXIT_CODE_OK) {
        printf("Listo: se cambió la clave de %s. Rige desde su próxima autenticación.\n", arguments[0]);
    }
    return result;
}

/** set buffer <bytes> o set dissectors on|off. El valor lo valida el servidor */
static enum exit_code command_set(struct client_connection *connection, char **arguments) {
    const char *option = arguments[0];
    const char *value  = arguments[1];
    const bool is_buffer     = strcasecmp(option, "buffer") == 0;
    const bool is_dissectors = strcasecmp(option, "dissectors") == 0;
    if (!is_buffer && !is_dissectors) {
        fprintf(stderr, "bobi: set solo acepta 'buffer' o 'dissectors'\n");
        return EXIT_CODE_USAGE;
    }

    char request[LINE_MAX_LENGTH];
    if (!format_request(request, "SET %s %s", is_buffer ? "BUFFER" : "DISSECTORS", value)) {
        fprintf(stderr, "bobi: el valor es demasiado largo\n");
        return EXIT_CODE_USAGE;
    }
    const enum exit_code result = send_request(connection, request);
    if (result == EXIT_CODE_OK && is_buffer) {
        printf("Listo: las conexiones nuevas van a usar un buffer de %s bytes.\n", value);
    } else if (result == EXIT_CODE_OK) {
        printf("Listo: disectores %s.\n", strcasecmp(value, "on") == 0 ? "prendidos" : "apagados");
    }
    return result;
}

/* ------------------------------------------------------------------ */
/* tabla de comandos, argumentos y main                                */
/* ------------------------------------------------------------------ */

struct client_command {
    const char *name;
    size_t      argument_count;
    const char *usage;
    const char *description;
    enum exit_code (*run)(struct client_connection *connection, char **arguments);
};

static const struct client_command commands[] = {
    { "metrics", 0, "metrics",                     "métricas del servidor",                    command_metrics },
    { "users",   0, "users",                       "lista los usuarios del proxy",             command_users   },
    { "adduser", 2, "adduser <nombre> <clave>",    "agrega un usuario del proxy",              command_adduser },
    { "deluser", 1, "deluser <nombre>",            "borra un usuario del proxy",               command_deluser },
    { "passwd",  2, "passwd <nombre> <clave>",     "cambia la clave de un usuario del proxy",  command_passwd  },
    { "config",  0, "config",                      "configuración vigente",                    command_config  },
    { "set",     2, "set buffer <bytes>",          "buffer de E/S de las conexiones nuevas",   command_set     },
};
#define COMMAND_COUNT (sizeof(commands) / sizeof(commands[0]))

/** busca el comando por nombre, sin distinguir mayúsculas. NULL si no existe */
static const struct client_command *find_command(const char *name) {
    for (size_t i = 0; i < COMMAND_COUNT; i++) {
        if (strcasecmp(commands[i].name, name) == 0) {
            return &commands[i];
        }
    }
    return NULL;
}

static void print_usage(FILE *output) {
    fprintf(output,
        "Uso: bobi [-L dirección] [-P puerto] -a admin:clave COMANDO [ARGUMENTOS]\n"
        "\n"
        "Cliente de BOBI-P, el protocolo de monitoreo y configuración de socks5d.\n"
        "\n"
        "Opciones:\n"
        "  -h                   imprime esta ayuda y termina\n"
        "  -v                   imprime la versión y termina\n"
        "  -L <dirección>       dirección del servicio de management (default " DEFAULT_ADDRESS ")\n"
        "  -P <puerto>          puerto del servicio de management (default " DEFAULT_PORT ")\n"
        "  -a <admin>:<clave>   administrador con el que autenticarse (uno de los -a del servidor)\n"
        "\n"
        "Comandos:\n");
    for (size_t i = 0; i < COMMAND_COUNT; i++) {
        fprintf(output, "  %-30s %s\n", commands[i].usage, commands[i].description);
    }
    fprintf(output,
        "  %-30s %s\n"
        "\n"
        "El buffer va de 512 a 1048576 bytes.\n"
        "\n", "set dissectors on|off", "prende o apaga los disectores de POP3");
    fprintf(output,
        "Códigos de salida:\n"
        "  0  el comando se aplicó\n"
        "  1  argumentos mal escritos\n"
        "  2  no se pudo conectar o se cortó la conexión\n"
        "  3  administrador o clave incorrectos\n"
        "  4  el servidor rechazó el comando\n");
}

/** true si 'text' es un puerto entre 1 y 65535, solo con dígitos */
static bool is_valid_port(const char *text) {
    if (text[0] == '\0' || strlen(text) > 5) {
        return false;
    }
    for (const char *c = text; *c != '\0'; c++) {
        if (*c < '0' || *c > '9') {
            return false;
        }
    }
    const long port = strtol(text, NULL, 10);
    return port >= 1 && port <= 65535;
}

/** termina el programa con un error de uso. _Noreturn le avisa al compilador que no vuelve */
static _Noreturn void usage_error(const char *message) {
    fprintf(stderr, "bobi: %s\nProbá 'bobi -h' para ver la ayuda.\n", message);
    exit(EXIT_CODE_USAGE);
}

static void parse_args(int argc, char **argv, struct client_args *args) {
    args->address = DEFAULT_ADDRESS;
    args->port = DEFAULT_PORT;
    args->admin_name = NULL;
    args->admin_password = NULL;

    int option;
    // el '+' hace que getopt pare en el primer argumento que no es opción (el comando)
    while ((option = getopt(argc, argv, "+hvL:P:a:")) != -1) {
        switch (option) {
            case 'h':
                print_usage(stdout);
                exit(EXIT_CODE_OK);
            case 'v':
                printf("bobi " BOBI_VERSION " (BOBI-P 1)\n");
                exit(EXIT_CODE_OK);
            case 'L':
                args->address = optarg;
                break;
            case 'P':
                if (!is_valid_port(optarg)) {
                    usage_error("el puerto tiene que ser un número entre 1 y 65535");
                }
                args->port = optarg;
                break;
            case 'a': {
                char *separator = strchr(optarg, ':');
                if (separator == NULL) {
                    usage_error("-a va con la forma admin:clave");
                }
                *separator = '\0';
                args->admin_name = optarg;
                args->admin_password = separator + 1;
                break;
            }
            default:
                usage_error("opción desconocida");
        }
    }

    if (args->admin_name == NULL) {
        usage_error("falta -a admin:clave");
    }
    if (optind >= argc) {
        usage_error("falta el comando");
    }
    args->command = argv[optind];
    args->arguments = &argv[optind + 1];
    args->argument_count = argc - optind - 1;
}

/** el protocolo separa con espacios, así que ningún argumento puede tener uno */
static bool has_space(const char *text) {
    return strchr(text, ' ') != NULL;
}

static bool arguments_are_valid(const struct client_args *args) {
    if (has_space(args->admin_name) || has_space(args->admin_password)) {
        return false;
    }
    for (size_t i = 0; i < args->argument_count; i++) {
        if (has_space(args->arguments[i])) {
            return false;
        }
    }
    return true;
}

/** lee el saludo y se autentica */
static enum exit_code start_session(struct client_connection *connection, const struct client_args *args) {
    char greeting[LINE_MAX_LENGTH];
    if (!client_read_line(connection, greeting, sizeof(greeting))) {
        fprintf(stderr, "bobi: el servidor cerró la conexión sin saludar\n");
        return EXIT_CODE_CONNECTION;
    }
    if (strcmp(greeting, PROTOCOL_GREETING) != 0) {
        fprintf(stderr, "bobi: el servidor no habla BOBI-P 1 (saludó con '%s')\n", greeting);
        return EXIT_CODE_CONNECTION;
    }

    char request[LINE_MAX_LENGTH];
    if (!format_request(request, "AUTH %s %s", args->admin_name, args->admin_password)) {
        fprintf(stderr, "bobi: el administrador y la clave son demasiado largos\n");
        return EXIT_CODE_USAGE;
    }
    const enum exit_code result = send_request(connection, request);
    // send_request ya mostró el error. Si el código fue AUTH, se informa con su propio código de salida
    return result == EXIT_CODE_REJECTED ? EXIT_CODE_AUTH : result;
}

/** se despide con QUIT. Si falla no importa: el comando ya se hizo y la conexión se cierra igual */
static void end_session(struct client_connection *connection) {
    struct reply reply;
    if (client_send_line(connection, "QUIT")) {
        read_reply(connection, &reply);
    }
}

int main(int argc, char **argv) {
    struct client_args args;
    parse_args(argc, argv, &args);

    const struct client_command *command = find_command(args.command);
    if (command == NULL) {
        usage_error("comando desconocido");
    }
    if (args.argument_count != command->argument_count) {
        fprintf(stderr, "bobi: uso: bobi [opciones] %s\n", command->usage);
        return EXIT_CODE_USAGE;
    }
    if (!arguments_are_valid(&args)) {
        usage_error("los argumentos no pueden tener espacios");
    }

    struct client_connection connection;
    if (!client_connect(&connection, args.address, args.port)) {
        fprintf(stderr, "bobi: no se pudo conectar a %s:%s (¿está corriendo socks5d?)\n", args.address, args.port);
        return EXIT_CODE_CONNECTION;
    }

    enum exit_code result = start_session(&connection, &args);
    if (result == EXIT_CODE_OK) {
        result = command->run(&connection, args.arguments);
    }
    if (result != EXIT_CODE_CONNECTION) {
        end_session(&connection);
    }
    client_close(&connection);
    return result;
}
