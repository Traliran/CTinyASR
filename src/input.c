// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2027 Traliran

#include "input.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *err, size_t cap, const char *fmt, ...)
{
    va_list ap;

    if (err == NULL || cap == 0) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

static int parse_backend(const char *name, enum input_backend *out)
{
    if (strcmp(name, "auto") == 0) {
        *out = INPUT_BACKEND_AUTO;
        return 0;
    }
    if (strcmp(name, "wayland") == 0) {
        *out = INPUT_BACKEND_WAYLAND;
        return 0;
    }
    if (strcmp(name, "x11") == 0) {
        *out = INPUT_BACKEND_X11;
        return 0;
    }
    return -1;
}

int input_detect_backend(enum input_backend *out, char *err, size_t err_cap)
{
    const char *override;
    const char *session;
    const char *wayland_display;
    const char *display;

    if (out == NULL) {
        set_err(err, err_cap, "backend output is NULL");
        return -1;
    }
    override = getenv("CTINYASR_BACKEND");
    if (override != NULL && override[0] != '\0' &&
        strcmp(override, "auto") != 0) {
        if (parse_backend(override, out) != 0) {
            set_err(err, err_cap, "unknown input backend: %s", override);
            return -1;
        }
        return 0;
    }

    session = getenv("XDG_SESSION_TYPE");
    wayland_display = getenv("WAYLAND_DISPLAY");
    display = getenv("DISPLAY");
    if ((session != NULL && strcmp(session, "wayland") == 0) ||
        (wayland_display != NULL && wayland_display[0] != '\0')) {
        *out = INPUT_BACKEND_WAYLAND;
        return 0;
    }
    if (display != NULL && display[0] != '\0') {
        *out = INPUT_BACKEND_X11;
        return 0;
    }
    set_err(err, err_cap, "no Wayland or X11 session detected");
    return -1;
}

int input_send_text(const char *text, const struct input_options *opts,
                    char *err, size_t err_cap)
{
    enum input_backend backend = INPUT_BACKEND_AUTO;
    int clipboard_only = 0;

    if (text == NULL) {
        set_err(err, err_cap, "text is NULL");
        return -1;
    }
    if (opts != NULL) {
        backend = opts->backend;
        clipboard_only = opts->clipboard_only;
        if (backend == INPUT_BACKEND_AUTO) {
            const char *override = getenv("CTINYASR_BACKEND");

            if (override != NULL && override[0] != '\0' &&
                strcmp(override, "auto") != 0) {
                if (parse_backend(override, &backend) != 0) {
                    set_err(err, err_cap, "unknown input backend: %s",
                            override);
                    return -1;
                }
            }
        }
    }
    if (backend == INPUT_BACKEND_AUTO) {
        if (input_detect_backend(&backend, err, err_cap) != 0) {
            return -1;
        }
    }
    if (backend == INPUT_BACKEND_WAYLAND) {
        return input_wayland_send(text, clipboard_only, err, err_cap);
    }
    if (backend == INPUT_BACKEND_X11) {
        return input_x11_send(text, clipboard_only, err, err_cap);
    }
    set_err(err, err_cap, "invalid input backend");
    return -1;
}
