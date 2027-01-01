// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2027 Traliran

#ifndef CTINYASR_INPUT_H
#define CTINYASR_INPUT_H

#include <stddef.h>

enum input_backend {
    INPUT_BACKEND_AUTO = 0,
    INPUT_BACKEND_WAYLAND,
    INPUT_BACKEND_X11
};

struct input_options {
    enum input_backend backend;
    int clipboard_only;
};

/*
 * Auto-detect the session backend from WAYLAND_DISPLAY / XDG_SESSION_TYPE
 * and DISPLAY. CTINYASR_BACKEND=auto|wayland|x11 overrides detection.
 */
int input_detect_backend(enum input_backend *out, char *err, size_t err_cap);

/*
 * Paste text into the active window using the active session backend:
 * clipboard + Ctrl+V, then optional direct typing, then leave in clipboard.
 * Returns 0 when the text was pasted or left in the clipboard.
 */
int input_send_text(const char *text, const struct input_options *opts,
                    char *err, size_t err_cap);

/* Platform helpers used by the input dispatcher. */
int input_wayland_send(const char *text, int clipboard_only,
                       char *err, size_t err_cap);
int input_x11_send(const char *text, int clipboard_only,
                   char *err, size_t err_cap);
int input_uinput_ctrl_v(void);

#endif
