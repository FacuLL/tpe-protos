/**
 * request_parser.c - parser del pedido SOCKSv5 (RFC 1928, sección 4) y
 * serialización de la respuesta (sección 6).
 *
 * No usa memoria dinámica: el pedido se guarda en la `struct request' que
 * provee quien usa el parser.
 */
#include "request_parser.h"

#include <errno.h>
#include <string.h>

/** largo en bytes de los campos de tamaño fijo */
#define IPV4_LEN         4
#define IPV6_LEN         16
#define PORT_LEN         2
/** VER + REP + RSV + ATYP */
#define REPLY_HEADER_LEN 4

void
request_parser_init(struct request_parser *p) {
    p->state = REQUEST_VERSION;
    p->len   = 0;
    p->read  = 0;
    // el pedido vive en una union que antes tuvo otros datos. Tiene que quedar
    // en cero: sockaddr_in y sockaddr_in6 tienen campos que el parser no pisa
    // (sin_zero, sin6_flowinfo, sin6_scope_id) y connect() los mira.
    memset(p->request, 0, sizeof(*p->request));
}

/** dónde se guarda DST.ADDR según el tipo de dirección */
static uint8_t *
dest_addr_bytes(struct request *r) {
    uint8_t *ret = (uint8_t *) r->dest_addr.fqdn;

    switch (r->dest_atyp) {
        case SOCKS5_ATYP_IPV4:
            ret = (uint8_t *) &r->dest_addr.ipv4.sin_addr;
            break;
        case SOCKS5_ATYP_IPV6:
            ret = r->dest_addr.ipv6.sin6_addr.s6_addr;
            break;
    }
    return ret;
}

enum request_state
request_parser_feed(struct request_parser *p, const uint8_t b) {
    struct request *r = p->request;

    switch (p->state) {
        case REQUEST_VERSION:
            p->state = (b == SOCKS5_VERSION) ? REQUEST_CMD
                                             : REQUEST_ERROR_UNSUPPORTED_VERSION;
            break;

        case REQUEST_CMD:
            // un comando desconocido no es error del parser (ver request_parser.h)
            r->cmd   = b;
            p->state = REQUEST_RSV;
            break;

        case REQUEST_RSV:
            // reservado: se ignora
            p->state = REQUEST_ATYP;
            break;

        case REQUEST_ATYP:
            r->dest_atyp = b;
            p->read      = 0;
            switch (b) {
                case SOCKS5_ATYP_IPV4:
                    r->dest_addr.ipv4.sin_family = AF_INET;
                    p->len   = IPV4_LEN;
                    p->state = REQUEST_DSTADDR;
                    break;
                case SOCKS5_ATYP_IPV6:
                    r->dest_addr.ipv6.sin6_family = AF_INET6;
                    p->len   = IPV6_LEN;
                    p->state = REQUEST_DSTADDR;
                    break;
                case SOCKS5_ATYP_DOMAINNAME:
                    p->state = REQUEST_DSTADDR_FQDN_LEN;
                    break;
                default:
                    // sin conocer el tipo no se sabe cuánto mide la dirección
                    p->state = REQUEST_ERROR_UNSUPPORTED_ATYP;
                    break;
            }
            break;

        case REQUEST_DSTADDR_FQDN_LEN:
            p->len   = b;
            p->state = (b == 0) ? REQUEST_ERROR_INVALID_LENGTH : REQUEST_DSTADDR;
            break;

        case REQUEST_DSTADDR:
            // las direcciones IP llegan en network order: se guardan tal cual
            dest_addr_bytes(r)[p->read++] = b;
            if (p->read == p->len) {
                if (r->dest_atyp == SOCKS5_ATYP_DOMAINNAME) {
                    // len <= 255 y el arreglo tiene 256
                    r->dest_addr.fqdn[p->len] = '\0';
                }
                p->read  = 0;
                p->state = REQUEST_DSTPORT;
            }
            break;

        case REQUEST_DSTPORT:
            // también en network order
            ((uint8_t *) &r->dest_port)[p->read++] = b;
            if (p->read == PORT_LEN) {
                // la dirección queda completa, lista para connect()
                if (r->dest_atyp == SOCKS5_ATYP_IPV4) {
                    r->dest_addr.ipv4.sin_port = r->dest_port;
                } else if (r->dest_atyp == SOCKS5_ATYP_IPV6) {
                    r->dest_addr.ipv6.sin6_port = r->dest_port;
                }
                p->state = REQUEST_DONE;
            }
            break;

        case REQUEST_DONE:
        case REQUEST_ERROR_UNSUPPORTED_VERSION:
        case REQUEST_ERROR_UNSUPPORTED_ATYP:
        case REQUEST_ERROR_INVALID_LENGTH:
            // estado terminal: el byte no pertenece a este mensaje
            break;
    }
    return p->state;
}

enum request_state
request_consume(buffer *b, struct request_parser *p, bool *errored) {
    enum request_state st = p->state;

    // se corta en el último byte del pedido: lo que sigue en el buffer son
    // datos para el origen y tienen que quedar sin leer
    while (!request_is_done(st, NULL) && buffer_can_read(b)) {
        st = request_parser_feed(p, buffer_read(b));
    }
    request_is_done(st, errored);
    return st;
}

bool
request_is_done(const enum request_state state, bool *errored) {
    bool done  = false;
    bool error = false;

    switch (state) {
        case REQUEST_DONE:
            done = true;
            break;
        case REQUEST_ERROR_UNSUPPORTED_VERSION:
        case REQUEST_ERROR_UNSUPPORTED_ATYP:
        case REQUEST_ERROR_INVALID_LENGTH:
            done  = true;
            error = true;
            break;
        case REQUEST_VERSION:
        case REQUEST_CMD:
        case REQUEST_RSV:
        case REQUEST_ATYP:
        case REQUEST_DSTADDR_FQDN_LEN:
        case REQUEST_DSTADDR:
        case REQUEST_DSTPORT:
            break;
    }
    if (errored != NULL) {
        *errored = error;
    }
    return done;
}

const char *
request_error(const struct request_parser *p) {
    const char *ret = "";

    switch (p->state) {
        case REQUEST_ERROR_UNSUPPORTED_VERSION:
            ret = "unsupported version";
            break;
        case REQUEST_ERROR_UNSUPPORTED_ATYP:
            ret = "unsupported address type";
            break;
        case REQUEST_ERROR_INVALID_LENGTH:
            ret = "empty domain name";
            break;
        case REQUEST_VERSION:
        case REQUEST_CMD:
        case REQUEST_RSV:
        case REQUEST_ATYP:
        case REQUEST_DSTADDR_FQDN_LEN:
        case REQUEST_DSTADDR:
        case REQUEST_DSTPORT:
        case REQUEST_DONE:
            break;
    }
    return ret;
}

void
request_parser_close(struct request_parser *p) {
    // nada que liberar
    (void) p;
}

int
request_marshall(buffer *b, const enum socks5_reply reply, const struct sockaddr *bnd) {
    // sin dirección, o de una familia que el protocolo no puede expresar: 0.0.0.0:0
    struct sockaddr_in any;
    memset(&any, 0, sizeof(any));
    any.sin_family = AF_INET;
    if (bnd == NULL || (bnd->sa_family != AF_INET && bnd->sa_family != AF_INET6)) {
        bnd = (const struct sockaddr *) &any;
    }

    uint8_t     atyp;
    size_t      addr_len;
    const void *addr;
    const void *port;
    if (bnd->sa_family == AF_INET6) {
        const struct sockaddr_in6 *in6 = (const struct sockaddr_in6 *) bnd;
        atyp     = SOCKS5_ATYP_IPV6;
        addr_len = IPV6_LEN;
        addr     = &in6->sin6_addr;
        port     = &in6->sin6_port;
    } else {
        const struct sockaddr_in *in = (const struct sockaddr_in *) bnd;
        atyp     = SOCKS5_ATYP_IPV4;
        addr_len = IPV4_LEN;
        addr     = &in->sin_addr;
        port     = &in->sin_port;
    }

    const size_t len = REPLY_HEADER_LEN + addr_len + PORT_LEN;
    size_t       n;
    uint8_t     *out = buffer_write_ptr(b, &n);

    // o entra la respuesta entera o no se escribe nada
    if (n < len) {
        return -1;
    }
    out[0] = SOCKS5_VERSION;
    out[1] = (uint8_t) reply;
    out[2] = 0x00;
    out[3] = atyp;
    // dirección y puerto ya están en network order
    memcpy(out + REPLY_HEADER_LEN, addr, addr_len);
    memcpy(out + REPLY_HEADER_LEN + addr_len, port, PORT_LEN);
    buffer_write_adv(b, (ssize_t) len);
    return (int) len;
}

enum socks5_reply
errno_to_socks5_reply(const int e) {
    enum socks5_reply ret = SOCKS5_REPLY_GENERAL_FAILURE;

    switch (e) {
        case 0:
            ret = SOCKS5_REPLY_SUCCEEDED;
            break;
        case ECONNREFUSED:
            ret = SOCKS5_REPLY_CONNECTION_REFUSED;
            break;
        case EHOSTUNREACH:
            ret = SOCKS5_REPLY_HOST_UNREACHABLE;
            break;
        case ENETUNREACH:
        case ENETDOWN:
            ret = SOCKS5_REPLY_NETWORK_UNREACHABLE;
            break;
        case ETIMEDOUT:
            // el destino nunca contestó
            ret = SOCKS5_REPLY_TTL_EXPIRED;
            break;
        case EAFNOSUPPORT:
            // p. ej. destino IPv6 en un equipo sin IPv6
            ret = SOCKS5_REPLY_ADDRESS_TYPE_NOT_SUPPORTED;
            break;
    }
    return ret;
}
