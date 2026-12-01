#include <arpa/inet.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <check.h>

#include "request_parser.h"
#include "socks5.h"

#define N(x) (sizeof(x)/sizeof((x)[0]))

/** CONNECT a example.org:80 */
static const uint8_t fqdn_request[] = {
    0x05, 0x01, 0x00, 0x03,
    0x0B, 'e', 'x', 'a', 'm', 'p', 'l', 'e', '.', 'o', 'r', 'g',
    0x00, 0x50,
};

/** deja en `b' (armado sobre `raw') los `n' bytes de `data' listos para leer */
static void
load(buffer *b, uint8_t *raw, const size_t raw_size, const uint8_t *data, const size_t n) {
    buffer_init(b, raw_size, raw);

    size_t   room;
    uint8_t *ptr = buffer_write_ptr(b, &room);
    ck_assert_uint_ge(room, n);
    memcpy(ptr, data, n);
    buffer_write_adv(b, n);
}

struct result {
    enum request_state state;
    bool               errored;
    /** bytes que quedaron sin leer en el buffer */
    size_t             pending;
};

/**
 * parsea `data' de una sola vez. `r' arranca con basura, como queda la union
 * de la conexión cuando se reusa.
 */
static struct result
parse(struct request_parser *p, struct request *r, const uint8_t *data, const size_t n) {
    memset(r, 0xFF, sizeof(*r));
    p->request = r;
    request_parser_init(p);

    uint8_t raw[512];
    buffer b;
    load(&b, raw, N(raw), data, n);

    struct result ret;
    ret.state = request_consume(&b, p, &ret.errored);
    buffer_read_ptr(&b, &ret.pending);
    return ret;
}

START_TEST (test_request_ipv4) {
    const uint8_t data[] = { 0x05, 0x01, 0x00, 0x01, 0x7F, 0x00, 0x00, 0x01, 0x00, 0x50 };
    struct request_parser p;
    struct request r;
    const struct result res = parse(&p, &r, data, N(data));

    ck_assert_int_eq(REQUEST_DONE, res.state);
    ck_assert(!res.errored);
    ck_assert_uint_eq(0, res.pending);
    ck_assert_uint_eq(SOCKS5_CMD_CONNECT, r.cmd);
    ck_assert_uint_eq(SOCKS5_ATYP_IPV4,   r.dest_atyp);
    ck_assert_uint_eq(htons(80),          r.dest_port);

    // la dirección queda lista para connect(): familia, puerto y relleno en cero
    struct sockaddr_in expected;
    memset(&expected, 0, sizeof(expected));
    expected.sin_family = AF_INET;
    expected.sin_port   = htons(80);
    ck_assert_int_eq(1, inet_pton(AF_INET, "127.0.0.1", &expected.sin_addr));
    ck_assert_int_eq(0, memcmp(&expected, &r.dest_addr.ipv4, sizeof(expected)));
}
END_TEST

START_TEST (test_request_ipv6) {
    const uint8_t data[] = {
        0x05, 0x01, 0x00, 0x04,
        0x20, 0x01, 0x0D, 0xB8, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x01, 0xBB,
    };
    struct request_parser p;
    struct request r;
    const struct result res = parse(&p, &r, data, N(data));

    ck_assert_int_eq(REQUEST_DONE, res.state);
    ck_assert(!res.errored);
    ck_assert_uint_eq(0, res.pending);
    ck_assert_uint_eq(SOCKS5_ATYP_IPV6, r.dest_atyp);
    ck_assert_uint_eq(htons(443),       r.dest_port);

    // flowinfo y scope_id tienen que quedar en cero
    struct sockaddr_in6 expected;
    memset(&expected, 0, sizeof(expected));
    expected.sin6_family = AF_INET6;
    expected.sin6_port   = htons(443);
    ck_assert_int_eq(1, inet_pton(AF_INET6, "2001:db8::1", &expected.sin6_addr));
    ck_assert_int_eq(0, memcmp(&expected, &r.dest_addr.ipv6, sizeof(expected)));
}
END_TEST

START_TEST (test_request_fqdn) {
    struct request_parser p;
    struct request r;
    const struct result res = parse(&p, &r, fqdn_request, N(fqdn_request));

    ck_assert_int_eq(REQUEST_DONE, res.state);
    ck_assert(!res.errored);
    ck_assert_uint_eq(0, res.pending);
    ck_assert_uint_eq(SOCKS5_ATYP_DOMAINNAME, r.dest_atyp);
    ck_assert_str_eq("example.org", r.dest_addr.fqdn);
    ck_assert_uint_eq(htons(80), r.dest_port);
}
END_TEST

/** el pedido llega partido en dos lecturas: se prueba cada punto de corte */
START_TEST (test_request_partial_reads) {
    for (size_t cut = 1; cut < N(fqdn_request); cut++) {
        struct request r;
        struct request_parser p = { .request = &r };
        request_parser_init(&p);

        uint8_t raw[32];
        buffer b;
        bool errored = true;

        load(&b, raw, N(raw), fqdn_request, cut);
        ck_assert(!request_is_done(request_consume(&b, &p, &errored), NULL));
        ck_assert(!errored);
        ck_assert(!buffer_can_read(&b));

        load(&b, raw, N(raw), fqdn_request + cut, N(fqdn_request) - cut);
        ck_assert_int_eq(REQUEST_DONE, request_consume(&b, &p, &errored));
        ck_assert(!errored);
        ck_assert_str_eq("example.org", r.dest_addr.fqdn);
        ck_assert_uint_eq(htons(80), r.dest_port);
    }
}
END_TEST

START_TEST (test_request_errors) {
    static const struct {
        uint8_t            data[6];
        size_t             n;
        enum request_state state;
        /** bytes que tienen que quedar sin leer: se corta en el que falló */
        size_t             pending;
    } cases[] = {
        // SOCKSv4
        { { 0x04, 0x01, 0x00, 0x01 },             4, REQUEST_ERROR_UNSUPPORTED_VERSION, 3 },
        // el tipo de dirección 0x02 no existe
        { { 0x05, 0x01, 0x00, 0x02, 0x7F },       5, REQUEST_ERROR_UNSUPPORTED_ATYP,    1 },
        // nombre de dominio vacío
        { { 0x05, 0x01, 0x00, 0x03, 0x00, 0x50 }, 6, REQUEST_ERROR_INVALID_LENGTH,      1 },
    };
    for (unsigned i = 0; i < N(cases); i++) {
        struct request_parser p;
        struct request r;
        const struct result res = parse(&p, &r, cases[i].data, cases[i].n);

        ck_assert_int_eq(cases[i].state, res.state);
        ck_assert(res.errored);
        ck_assert_str_ne("", request_error(&p));
        ck_assert_uint_eq(cases[i].pending, res.pending);
    }
}
END_TEST

/** un comando desconocido no corta el parseo: lo rechaza quien usa el parser */
START_TEST (test_request_unknown_cmd) {
    const uint8_t data[] = { 0x05, 0x7F, 0x00, 0x01, 0x7F, 0x00, 0x00, 0x01, 0x00, 0x50 };
    struct request_parser p;
    struct request r;
    const struct result res = parse(&p, &r, data, N(data));

    ck_assert_int_eq(REQUEST_DONE, res.state);
    ck_assert(!res.errored);
    ck_assert_uint_eq(0x7F, r.cmd);
}
END_TEST

/** nombre de 255 bytes: entra justo con el '\0' en el arreglo */
START_TEST (test_request_fqdn_max_length) {
    uint8_t data[4 + 1 + 255 + 2] = { 0x05, 0x01, 0x00, 0x03, 255 };
    memset(data + 5, 'a', 255);
    data[260] = 0x1F;
    data[261] = 0x90;

    struct request_parser p;
    struct request r;
    const struct result res = parse(&p, &r, data, N(data));

    ck_assert_int_eq(REQUEST_DONE, res.state);
    ck_assert(!res.errored);
    ck_assert_uint_eq(0, res.pending);
    ck_assert_uint_eq(255, strlen(r.dest_addr.fqdn));
    ck_assert_uint_eq(htons(8080), r.dest_port);
}
END_TEST

/** el cliente manda datos pegados al pedido: tienen que quedar en el buffer */
START_TEST (test_request_leaves_following_bytes) {
    const uint8_t data[] = {
        0x05, 0x01, 0x00, 0x01, 0x7F, 0x00, 0x00, 0x01, 0x00, 0x50,
        'G', 'E', 'T',
    };
    struct request_parser p;
    struct request r;
    const struct result res = parse(&p, &r, data, N(data));

    ck_assert_int_eq(REQUEST_DONE, res.state);
    ck_assert(!res.errored);
    ck_assert_uint_eq(3, res.pending);
}
END_TEST

/** serializa la respuesta y la compara byte a byte con `expected' */
static void
assert_reply(const enum socks5_reply reply, const struct sockaddr *bnd,
             const uint8_t *expected, const size_t n) {
    uint8_t raw[32];
    buffer b;
    buffer_init(&b, N(raw), raw);

    ck_assert_int_eq((int) n, request_marshall(&b, reply, bnd));
    size_t got;
    const uint8_t *out = buffer_read_ptr(&b, &got);
    ck_assert_uint_eq(n, got);
    ck_assert_int_eq(0, memcmp(expected, out, n));
}

START_TEST (test_request_marshall) {
    // sin dirección (respuestas de error): 0.0.0.0:0
    const uint8_t no_addr[] = { 0x05, 0x05, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
    assert_reply(SOCKS5_REPLY_CONNECTION_REFUSED, NULL, no_addr, N(no_addr));

    struct sockaddr_in in;
    memset(&in, 0, sizeof(in));
    in.sin_family = AF_INET;
    in.sin_port   = htons(1080);
    ck_assert_int_eq(1, inet_pton(AF_INET, "192.168.0.1", &in.sin_addr));
    const uint8_t ipv4[] = { 0x05, 0x00, 0x00, 0x01, 0xC0, 0xA8, 0x00, 0x01, 0x04, 0x38 };
    assert_reply(SOCKS5_REPLY_SUCCEEDED, (const struct sockaddr *) &in, ipv4, N(ipv4));

    struct sockaddr_in6 in6;
    memset(&in6, 0, sizeof(in6));
    in6.sin6_family = AF_INET6;
    in6.sin6_port   = htons(443);
    ck_assert_int_eq(1, inet_pton(AF_INET6, "2001:db8::1", &in6.sin6_addr));
    const uint8_t ipv6[] = {
        0x05, 0x00, 0x00, 0x04,
        0x20, 0x01, 0x0D, 0xB8, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x01, 0xBB,
    };
    assert_reply(SOCKS5_REPLY_SUCCEEDED, (const struct sockaddr *) &in6, ipv6, N(ipv6));

    // falta 1 byte para la respuesta IPv6 (22): no se escribe nada
    uint8_t raw[21];
    buffer b;
    buffer_init(&b, N(raw), raw);
    ck_assert_int_eq(-1, request_marshall(&b, SOCKS5_REPLY_SUCCEEDED, (const struct sockaddr *) &in6));
    ck_assert(!buffer_can_read(&b));
}
END_TEST

START_TEST (test_errno_to_socks5_reply) {
    ck_assert_int_eq(SOCKS5_REPLY_SUCCEEDED,                  errno_to_socks5_reply(0));
    ck_assert_int_eq(SOCKS5_REPLY_CONNECTION_REFUSED,         errno_to_socks5_reply(ECONNREFUSED));
    ck_assert_int_eq(SOCKS5_REPLY_HOST_UNREACHABLE,           errno_to_socks5_reply(EHOSTUNREACH));
    ck_assert_int_eq(SOCKS5_REPLY_NETWORK_UNREACHABLE,        errno_to_socks5_reply(ENETUNREACH));
    ck_assert_int_eq(SOCKS5_REPLY_NETWORK_UNREACHABLE,        errno_to_socks5_reply(ENETDOWN));
    ck_assert_int_eq(SOCKS5_REPLY_TTL_EXPIRED,                errno_to_socks5_reply(ETIMEDOUT));
    ck_assert_int_eq(SOCKS5_REPLY_ADDRESS_TYPE_NOT_SUPPORTED, errno_to_socks5_reply(EAFNOSUPPORT));
    // cualquier otro error
    ck_assert_int_eq(SOCKS5_REPLY_GENERAL_FAILURE,            errno_to_socks5_reply(EPIPE));
}
END_TEST

Suite *
suite(void) {
    Suite *s  = suite_create("request_parser");
    TCase *tc = tcase_create("request_parser");

    tcase_add_test(tc, test_request_ipv4);
    tcase_add_test(tc, test_request_ipv6);
    tcase_add_test(tc, test_request_fqdn);
    tcase_add_test(tc, test_request_partial_reads);
    tcase_add_test(tc, test_request_errors);
    tcase_add_test(tc, test_request_unknown_cmd);
    tcase_add_test(tc, test_request_fqdn_max_length);
    tcase_add_test(tc, test_request_leaves_following_bytes);
    tcase_add_test(tc, test_request_marshall);
    tcase_add_test(tc, test_errno_to_socks5_reply);
    suite_add_tcase(s, tc);

    return s;
}

int
main(void) {
    SRunner *sr = srunner_create(suite());
    srunner_run_all(sr, CK_NORMAL);
    const int number_failed = srunner_ntests_failed(sr);
    srunner_free(sr);
    return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
