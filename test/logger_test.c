#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <check.h>

#include <arpa/inet.h>
#include <unistd.h>

#include "logger.h"
#include "metrics.h"
#include "selector.h"

static fd_selector s;
static char        path[64];

static void
setup(void) {
    const struct selector_init conf = {
        .signal         = SIGALRM,
        .select_timeout = { .tv_sec = 1, .tv_nsec = 0 },
    };
    ck_assert_int_eq(SELECTOR_SUCCESS, selector_init(&conf));
    s = selector_new(16);
    ck_assert_ptr_nonnull(s);
    snprintf(path, sizeof(path), "/tmp/logger_test_%d", (int) getpid());
    fclose(fopen(path, "w"));   // archivo vacío
    metrics_init();
    ck_assert(logger_init(s, path));
}

static void
teardown(void) {
    selector_destroy(s);
    logger_destroy();
    selector_close();
    unlink(path);
}

/** lee el archivo de log completo */
static void
read_log(char *out, const size_t size) {
    FILE *f = fopen(path, "r");
    const size_t n = fread(out, 1, size - 1, f);
    out[n] = '\0';
    fclose(f);
}

static struct sockaddr_in
client_addr(void) {
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(51234) };
    inet_pton(AF_INET, "192.168.0.5", &a.sin_addr);
    return a;
}

START_TEST (test_logger_writes_via_selector) {
    struct sockaddr_in a = client_addr();
    log_access("juan", (struct sockaddr *) &a, "www.itba.edu.ar", 443, 0x00);

    char got[1024];
    read_log(got, sizeof(got));
    ck_assert_str_eq("", got);          // encolado: todavía no se escribió

    ck_assert_int_eq(SELECTOR_SUCCESS, selector_select(s));
    read_log(got, sizeof(got));
    ck_assert_ptr_nonnull(strstr(got, "\tA\tjuan\t192.168.0.5:51234\twww.itba.edu.ar:443\t00\n"));
}
END_TEST

START_TEST (test_logger_sanitizes_fields) {
    struct sockaddr_in a = client_addr();
    log_access("juan", (struct sockaddr *) &a, "evil\nFAKE LINE", 80, 0x05);
    logger_destroy();                   // vuelca lo pendiente sin selector

    char got[1024];
    read_log(got, sizeof(got));
    ck_assert_ptr_nonnull(strstr(got, "evil?FAKE LINE:80\t05\n"));
    ck_assert_ptr_null(strstr(got, "\nFAKE"));
}
END_TEST

START_TEST (test_logger_drops_when_full) {
    struct sockaddr_in a = client_addr();
    for (int i = 0; i < 2000; i++) {    // ~120 KB sin dejar correr al selector
        log_access("juan", (struct sockaddr *) &a, "www.itba.edu.ar", 443, 0x00);
    }
    struct metrics_snapshot m;
    metrics_get(&m);
    ck_assert_uint_gt(m.log_lines_dropped, 0);
}
END_TEST

Suite *
suite(void) {
    Suite *su = suite_create("logger");
    TCase *tc = tcase_create("logger");

    tcase_add_checked_fixture(tc, setup, teardown);
    tcase_add_test(tc, test_logger_writes_via_selector);
    tcase_add_test(tc, test_logger_sanitizes_fields);
    tcase_add_test(tc, test_logger_drops_when_full);
    suite_add_tcase(su, tc);

    return su;
}

int
main(void) {
    SRunner *sr = srunner_create(suite());
    srunner_run_all(sr, CK_NORMAL);
    const int number_failed = srunner_ntests_failed(sr);
    srunner_free(sr);
    return (number_failed == 0) ? EXIT_SUCCESS : EXIT_FAILURE;
}
