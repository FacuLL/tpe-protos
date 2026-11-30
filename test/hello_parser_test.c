#include <stdlib.h>
#include <string.h>
#include <check.h>

#include "hello_parser.h"
#include "socks5.h"

#define N(x) (sizeof(x)/sizeof((x)[0]))

/** métodos que recibió el callback, en orden de llegada */
struct methods {
    uint8_t  seen[255];
    unsigned count;
};

static void
on_method(struct hello_parser *p, const uint8_t method) {
    struct methods *m = p->data;
    m->seen[m->count++] = method;
}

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

START_TEST (test_hello_normal) {
    struct methods m = { .count = 0 };
    struct hello_parser p = { .on_authentication_method = on_method, .data = &m };
    hello_parser_init(&p);

    const uint8_t data[] = { 0x05, 0x02, 0x00, 0x02 };
    uint8_t raw[16];
    buffer b;
    load(&b, raw, N(raw), data, N(data));

    bool errored = true;
    ck_assert_int_eq(HELLO_DONE, hello_consume(&b, &p, &errored));
    ck_assert(!errored);
    ck_assert(!buffer_can_read(&b));

    ck_assert_uint_eq(2, m.count);
    ck_assert_uint_eq(SOCKS5_METHOD_NO_AUTH,  m.seen[0]);
    ck_assert_uint_eq(SOCKS5_METHOD_USERPASS, m.seen[1]);
}
END_TEST

START_TEST (test_hello_byte_by_byte) {
    struct methods m = { .count = 0 };
    struct hello_parser p = { .on_authentication_method = on_method, .data = &m };
    hello_parser_init(&p);

    ck_assert_int_eq(HELLO_NMETHODS, hello_parser_feed(&p, 0x05));
    ck_assert_int_eq(HELLO_METHODS,  hello_parser_feed(&p, 0x03));
    ck_assert_uint_eq(0, m.count);
    ck_assert_int_eq(HELLO_METHODS,  hello_parser_feed(&p, 0x00));
    ck_assert_int_eq(HELLO_METHODS,  hello_parser_feed(&p, 0x01));
    ck_assert_uint_eq(2, m.count);
    ck_assert_int_eq(HELLO_DONE,     hello_parser_feed(&p, 0x02));

    ck_assert_uint_eq(3, m.count);
    ck_assert_uint_eq(0x00, m.seen[0]);
    ck_assert_uint_eq(0x01, m.seen[1]);
    ck_assert_uint_eq(0x02, m.seen[2]);
}
END_TEST

/** el mensaje llega partido en dos lecturas */
START_TEST (test_hello_partial_reads) {
    struct methods m = { .count = 0 };
    struct hello_parser p = { .on_authentication_method = on_method, .data = &m };
    hello_parser_init(&p);

    const uint8_t first[]  = { 0x05, 0x02, 0x00 };
    const uint8_t second[] = { 0x02 };
    uint8_t raw[16];
    buffer b;

    load(&b, raw, N(raw), first, N(first));
    bool errored = true;
    const enum hello_state st = hello_consume(&b, &p, &errored);
    ck_assert_int_eq(HELLO_METHODS, st);
    ck_assert(!hello_is_done(st, NULL));
    ck_assert(!errored);
    ck_assert(!buffer_can_read(&b));
    ck_assert_uint_eq(1, m.count);

    load(&b, raw, N(raw), second, N(second));
    ck_assert_int_eq(HELLO_DONE, hello_consume(&b, &p, &errored));
    ck_assert(!errored);
    ck_assert_uint_eq(2, m.count);
    ck_assert_uint_eq(SOCKS5_METHOD_USERPASS, m.seen[1]);
}
END_TEST

START_TEST (test_hello_unsupported_version) {
    struct methods m = { .count = 0 };
    struct hello_parser p = { .on_authentication_method = on_method, .data = &m };
    hello_parser_init(&p);

    // SOCKSv4
    const uint8_t data[] = { 0x04, 0x01, 0x00 };
    uint8_t raw[16];
    buffer b;
    load(&b, raw, N(raw), data, N(data));

    bool errored = false;
    ck_assert_int_eq(HELLO_ERROR_UNSUPPORTED_VERSION, hello_consume(&b, &p, &errored));
    ck_assert(errored);
    ck_assert_str_ne("", hello_error(&p));
    ck_assert_uint_eq(0, m.count);
    // se corta en el byte que falló
    ck_assert_uint_eq(2, pending(&b));

    // una vez en error, sigue en error
    ck_assert_int_eq(HELLO_ERROR_UNSUPPORTED_VERSION, hello_parser_feed(&p, 0x05));
}
END_TEST

/** NMETHODS en 0: el mensaje termina ahí, no hay que esperar un método */
START_TEST (test_hello_no_methods) {
    struct methods m = { .count = 0 };
    struct hello_parser p = { .on_authentication_method = on_method, .data = &m };
    hello_parser_init(&p);

    const uint8_t data[] = { 0x05, 0x00 };
    uint8_t raw[16];
    buffer b;
    load(&b, raw, N(raw), data, N(data));

    bool errored = true;
    ck_assert_int_eq(HELLO_DONE, hello_consume(&b, &p, &errored));
    ck_assert(!errored);
    ck_assert_uint_eq(0, m.count);
}
END_TEST

START_TEST (test_hello_max_methods) {
    struct methods m = { .count = 0 };
    struct hello_parser p = { .on_authentication_method = on_method, .data = &m };
    hello_parser_init(&p);

    uint8_t data[2 + 255] = { 0x05, 0xFF };
    for (unsigned i = 0; i < 255; i++) {
        data[2 + i] = (uint8_t) i;
    }
    uint8_t raw[N(data)];
    buffer b;
    load(&b, raw, N(raw), data, N(data));

    bool errored = true;
    ck_assert_int_eq(HELLO_DONE, hello_consume(&b, &p, &errored));
    ck_assert(!errored);
    ck_assert(!buffer_can_read(&b));
    ck_assert_uint_eq(255, m.count);
    for (unsigned i = 0; i < 255; i++) {
        ck_assert_uint_eq(i, m.seen[i]);
    }
}
END_TEST

/** hello y request llegan juntos: el request tiene que quedar en el buffer */
START_TEST (test_hello_leaves_next_message) {
    struct methods m = { .count = 0 };
    struct hello_parser p = { .on_authentication_method = on_method, .data = &m };
    hello_parser_init(&p);

    const uint8_t data[] = {
        0x05, 0x01, 0x00,                                           // hello
        0x05, 0x01, 0x00, 0x01, 0x7F, 0x00, 0x00, 0x01, 0x00, 0x50, // request
    };
    uint8_t raw[32];
    buffer b;
    load(&b, raw, N(raw), data, N(data));

    bool errored = true;
    ck_assert_int_eq(HELLO_DONE, hello_consume(&b, &p, &errored));
    ck_assert(!errored);
    ck_assert_uint_eq(1, m.count);

    size_t n;
    const uint8_t *rest = buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(10, n);
    ck_assert_int_eq(0, memcmp(rest, data + 3, n));

    // llamar de nuevo con el parser terminado no consume nada
    ck_assert_int_eq(HELLO_DONE, hello_consume(&b, &p, &errored));
    ck_assert(!errored);
    ck_assert_uint_eq(10, pending(&b));
    ck_assert_uint_eq(1, m.count);
}
END_TEST

START_TEST (test_hello_null_callback) {
    struct hello_parser p = { .on_authentication_method = NULL, .data = NULL };
    hello_parser_init(&p);

    const uint8_t data[] = { 0x05, 0x02, 0x00, 0x02 };
    uint8_t raw[16];
    buffer b;
    load(&b, raw, N(raw), data, N(data));

    bool errored = true;
    ck_assert_int_eq(HELLO_DONE, hello_consume(&b, &p, &errored));
    ck_assert(!errored);
}
END_TEST

/** init no pisa el callback ni `data', y deja el parser listo para otro mensaje */
START_TEST (test_hello_init) {
    struct methods m = { .count = 0 };
    struct hello_parser p = { .on_authentication_method = on_method, .data = &m };
    hello_parser_init(&p);

    ck_assert(p.on_authentication_method == on_method);
    ck_assert_ptr_eq(&m, p.data);

    ck_assert_int_eq(HELLO_ERROR_UNSUPPORTED_VERSION, hello_parser_feed(&p, 0x04));
    hello_parser_init(&p);
    ck_assert(p.on_authentication_method == on_method);
    ck_assert_ptr_eq(&m, p.data);
    ck_assert_int_eq(HELLO_NMETHODS, hello_parser_feed(&p, 0x05));
    ck_assert_int_eq(HELLO_METHODS,  hello_parser_feed(&p, 0x01));
    ck_assert_int_eq(HELLO_DONE,     hello_parser_feed(&p, 0x00));
    ck_assert_str_eq("", hello_error(&p));

    hello_parser_close(&p);
}
END_TEST

START_TEST (test_hello_is_done) {
    static const struct {
        enum hello_state state;
        bool             done;
        bool             errored;
    } cases[] = {
        { HELLO_VERSION,                   false, false },
        { HELLO_NMETHODS,                  false, false },
        { HELLO_METHODS,                   false, false },
        { HELLO_DONE,                      true,  false },
        { HELLO_ERROR_UNSUPPORTED_VERSION, true,  true  },
    };
    for (unsigned i = 0; i < N(cases); i++) {
        // arranca con el valor contrario: tiene que quedar escrito siempre
        bool errored = !cases[i].errored;
        ck_assert_int_eq(cases[i].done,    hello_is_done(cases[i].state, &errored));
        ck_assert_int_eq(cases[i].errored, errored);
        // `errored' es opcional
        ck_assert_int_eq(cases[i].done,    hello_is_done(cases[i].state, NULL));
    }
}
END_TEST

START_TEST (test_hello_marshall) {
    uint8_t raw[3];
    buffer b;
    buffer_init(&b, N(raw), raw);

    ck_assert_int_eq(2, hello_marshall(&b, SOCKS5_METHOD_USERPASS));
    size_t n;
    const uint8_t *out = buffer_read_ptr(&b, &n);
    ck_assert_uint_eq(2, n);
    ck_assert_uint_eq(SOCKS5_VERSION,         out[0]);
    ck_assert_uint_eq(SOCKS5_METHOD_USERPASS, out[1]);

    // queda 1 byte libre: no entra la respuesta y no se escribe nada
    ck_assert_int_eq(-1, hello_marshall(&b, SOCKS5_METHOD_NO_ACCEPTABLE));
    ck_assert_uint_eq(2, pending(&b));
}
END_TEST

Suite *
suite(void) {
    Suite *s  = suite_create("hello_parser");
    TCase *tc = tcase_create("hello_parser");

    tcase_add_test(tc, test_hello_normal);
    tcase_add_test(tc, test_hello_byte_by_byte);
    tcase_add_test(tc, test_hello_partial_reads);
    tcase_add_test(tc, test_hello_unsupported_version);
    tcase_add_test(tc, test_hello_no_methods);
    tcase_add_test(tc, test_hello_max_methods);
    tcase_add_test(tc, test_hello_leaves_next_message);
    tcase_add_test(tc, test_hello_null_callback);
    tcase_add_test(tc, test_hello_init);
    tcase_add_test(tc, test_hello_is_done);
    tcase_add_test(tc, test_hello_marshall);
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
