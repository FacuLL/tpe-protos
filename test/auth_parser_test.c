#include <stdlib.h>
#include <string.h>
#include <check.h>

#include "auth_parser.h"
#include "socks5.h"

#define N(x) (sizeof(x)/sizeof((x)[0]))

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

/** bytes que quedan por leer en `b' */
static size_t
pending(buffer *b) {
    size_t n;
    buffer_read_ptr(b, &n);
    return n;
}

START_TEST (test_auth_normal) {
    struct auth_parser p;
    auth_parser_init(&p);

    const uint8_t data[] = { 0x01, 0x04, 'u', 's', 'e', 'r', 0x04, 'p', 'a', 's', 's' };
    uint8_t raw[16];
    buffer b;
    load(&b, raw, N(raw), data, N(data));

    bool errored = true;
    ck_assert_int_eq(AUTH_DONE, auth_consume(&b, &p, &errored));
    ck_assert(!errored);
    ck_assert(!buffer_can_read(&b));
    ck_assert_str_eq("user", p.username);
    ck_assert_str_eq("pass", p.password);
}
END_TEST

/** el mensaje llega partido en tres lecturas, cortado en el medio de cada campo */
START_TEST (test_auth_partial_reads) {
    struct auth_parser p;
    auth_parser_init(&p);

    const uint8_t first[]  = { 0x01, 0x04, 'u', 's' };
    const uint8_t second[] = { 'e', 'r', 0x04, 'p' };
    const uint8_t third[]  = { 'a', 's', 's' };
    uint8_t raw[16];
    buffer b;
    bool errored = true;

    load(&b, raw, N(raw), first, N(first));
    ck_assert_int_eq(AUTH_UNAME, auth_consume(&b, &p, &errored));
    ck_assert(!errored);
    ck_assert(!buffer_can_read(&b));

    load(&b, raw, N(raw), second, N(second));
    ck_assert_int_eq(AUTH_PASSWD, auth_consume(&b, &p, &errored));
    ck_assert(!errored);
    ck_assert_str_eq("user", p.username);

    load(&b, raw, N(raw), third, N(third));
    ck_assert_int_eq(AUTH_DONE, auth_consume(&b, &p, &errored));
    ck_assert(!errored);
    ck_assert_str_eq("user", p.username);
    ck_assert_str_eq("pass", p.password);
}
END_TEST

START_TEST (test_auth_errors) {
    static const struct {
        uint8_t         data[4];
        size_t          n;
        enum auth_state state;
        /** bytes que tienen que quedar sin leer: se corta en el que falló */
        size_t          pending;
    } cases[] = {
        // la versión de la sub-negociación es 1, no 5
        { { 0x05, 0x01, 'u' },       3, AUTH_ERROR_UNSUPPORTED_VERSION, 2 },
        // usuario vacío
        { { 0x01, 0x00, 0x01, 'p' }, 4, AUTH_ERROR_INVALID_LENGTH,      2 },
        // contraseña vacía
        { { 0x01, 0x01, 'u', 0x00 }, 4, AUTH_ERROR_INVALID_LENGTH,      0 },
    };
    for (unsigned i = 0; i < N(cases); i++) {
        struct auth_parser p;
        auth_parser_init(&p);

        uint8_t raw[16];
        buffer b;
        load(&b, raw, N(raw), cases[i].data, cases[i].n);

        bool errored = false;
        ck_assert_int_eq(cases[i].state, auth_consume(&b, &p, &errored));
        ck_assert(errored);
        ck_assert_str_ne("", auth_error(&p));
        ck_assert_uint_eq(cases[i].pending, pending(&b));
    }
}
END_TEST

/** largos máximos: los 255 bytes y el '\0' entran justo en los arreglos */
START_TEST (test_auth_max_length) {
    struct auth_parser p;
    auth_parser_init(&p);

    uint8_t data[1 + 1 + 255 + 1 + 255];
    data[0] = 0x01;
    data[1] = 255;
    memset(data + 2, 'u', 255);
    data[257] = 255;
    memset(data + 258, 'p', 255);

    uint8_t raw[N(data)];
    buffer b;
    load(&b, raw, N(raw), data, N(data));

    bool errored = true;
    ck_assert_int_eq(AUTH_DONE, auth_consume(&b, &p, &errored));
    ck_assert(!errored);
    ck_assert(!buffer_can_read(&b));
    ck_assert_uint_eq(255, strlen(p.username));
    ck_assert_uint_eq(255, strlen(p.password));
    ck_assert_int_eq('u', p.username[254]);
    ck_assert_int_eq('p', p.password[0]);
}
END_TEST

/** auth y request llegan juntos: el request tiene que quedar en el buffer */
START_TEST (test_auth_leaves_next_message) {
    struct auth_parser p;
    auth_parser_init(&p);

    const uint8_t data[] = {
        0x01, 0x01, 'u', 0x01, 'p',                                 // auth
        0x05, 0x01, 0x00, 0x01, 0x7F, 0x00, 0x00, 0x01, 0x00, 0x50, // request
    };
    uint8_t raw[32];
    buffer b;
    load(&b, raw, N(raw), data, N(data));

    bool errored = true;
    ck_assert_int_eq(AUTH_DONE, auth_consume(&b, &p, &errored));
    ck_assert(!errored);

    size_t n;
    const uint8_t *rest = buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(10, n);
    ck_assert_int_eq(0, memcmp(rest, data + 5, n));
}
END_TEST

START_TEST (test_auth_marshall) {
    uint8_t raw[3];
    buffer b;
    buffer_init(&b, N(raw), raw);

    ck_assert_int_eq(2, auth_marshall(&b, SOCKS5_AUTH_FAILURE));
    size_t n;
    const uint8_t *out = buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(2, n);
    ck_assert_uint_eq(SOCKS5_AUTH_VERSION, out[0]);
    ck_assert_uint_eq(SOCKS5_AUTH_FAILURE, out[1]);

    // queda 1 byte libre: no entra la respuesta y no se escribe nada
    ck_assert_int_eq(-1, auth_marshall(&b, SOCKS5_AUTH_SUCCESS));
    ck_assert_uint_eq(2, pending(&b));
}
END_TEST

Suite *
suite(void) {
    Suite *s  = suite_create("auth_parser");
    TCase *tc = tcase_create("auth_parser");

    tcase_add_test(tc, test_auth_normal);
    tcase_add_test(tc, test_auth_partial_reads);
    tcase_add_test(tc, test_auth_errors);
    tcase_add_test(tc, test_auth_max_length);
    tcase_add_test(tc, test_auth_leaves_next_message);
    tcase_add_test(tc, test_auth_marshall);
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
