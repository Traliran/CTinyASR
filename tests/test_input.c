#include "input.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

static void clear_env(void)
{
    unsetenv("CTINYASR_BACKEND");
    unsetenv("XDG_SESSION_TYPE");
    unsetenv("WAYLAND_DISPLAY");
    unsetenv("DISPLAY");
    unsetenv("XDG_RUNTIME_DIR");
}

static void test_detection(void)
{
    enum input_backend b = INPUT_BACKEND_AUTO;
    char err[256] = "";

    clear_env();
    CHECK(input_detect_backend(&b, err, sizeof(err)) != 0);
    CHECK(err[0] != '\0');

    clear_env();
    setenv("XDG_SESSION_TYPE", "wayland", 1);
    err[0] = '\0';
    CHECK(input_detect_backend(&b, err, sizeof(err)) == 0);
    CHECK(b == INPUT_BACKEND_WAYLAND);

    clear_env();
    setenv("WAYLAND_DISPLAY", "wayland-0", 1);
    CHECK(input_detect_backend(&b, err, sizeof(err)) == 0);
    CHECK(b == INPUT_BACKEND_WAYLAND);

    clear_env();
    setenv("DISPLAY", ":0", 1);
    CHECK(input_detect_backend(&b, err, sizeof(err)) == 0);
    CHECK(b == INPUT_BACKEND_X11);

    clear_env();
    setenv("XDG_SESSION_TYPE", "wayland", 1);
    setenv("DISPLAY", ":0", 1);
    setenv("CTINYASR_BACKEND", "x11", 1);
    CHECK(input_detect_backend(&b, err, sizeof(err)) == 0);
    CHECK(b == INPUT_BACKEND_X11);

    clear_env();
    setenv("CTINYASR_BACKEND", "bogus", 1);
    err[0] = '\0';
    CHECK(input_detect_backend(&b, err, sizeof(err)) != 0);
    CHECK(err[0] != '\0');
}

static void test_failure_paths(void)
{
    struct input_options opts;
    char err[256] = "";

    clear_env();
    CHECK(input_send_text(NULL, NULL, err, sizeof(err)) != 0);
    CHECK(err[0] != '\0');

    memset(&opts, 0, sizeof(opts));
    opts.backend = INPUT_BACKEND_WAYLAND;
    setenv("XDG_RUNTIME_DIR", "/nonexistent", 1);
    setenv("WAYLAND_DISPLAY", "ctinyasr-missing", 1);
    err[0] = '\0';
    CHECK(input_send_text("hi", &opts, err, sizeof(err)) != 0);
    CHECK(err[0] != '\0');

    clear_env();
    opts.backend = INPUT_BACKEND_X11;
    setenv("DISPLAY", ":99999", 1);
    err[0] = '\0';
    CHECK(input_send_text("hi", &opts, err, sizeof(err)) != 0);
    CHECK(err[0] != '\0');

    clear_env();
    opts.backend = INPUT_BACKEND_AUTO;
    setenv("CTINYASR_BACKEND", "bogus", 1);
    err[0] = '\0';
    CHECK(input_send_text("hi", &opts, err, sizeof(err)) != 0);
    CHECK(err[0] != '\0');
}

int main(void)
{
    test_detection();
    test_failure_paths();
    if (g_failures == 0) {
        printf("all input tests passed\n");
        return 0;
    }
    fprintf(stderr, "%d input test(s) failed\n", g_failures);
    return 1;
}
