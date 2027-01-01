// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2027 Traliran

#include "input.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>

#define X11_RESTORE_DELAY_MS 400
#define X11_CLIPBOARD_TIMEOUT_MS 500

struct x11_source {
    Display *dpy;
    Window win;
    Atom clipboard;
    const char *text;
    size_t len;
    int active;
};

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

static long monotonic_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

static void sleep_ms(long ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static void handle_selection_request(Display *dpy, struct x11_source *src,
                                     XSelectionRequestEvent *req)
{
    Atom utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    Atom text_atom = XInternAtom(dpy, "TEXT", False);
    Atom targets = XInternAtom(dpy, "TARGETS", False);
    Atom plain_utf8 = XInternAtom(dpy, "text/plain;charset=utf-8", False);
    Atom plain = XInternAtom(dpy, "text/plain", False);
    Atom prop = req->property != None ? req->property : req->target;
    XEvent reply;
    Atom type = None;
    int format = 8;
    const unsigned char *data = NULL;
    int nitems = 0;

    memset(&reply, 0, sizeof(reply));
    reply.xselection.type = SelectionNotify;
    reply.xselection.display = req->display;
    reply.xselection.requestor = req->requestor;
    reply.xselection.selection = req->selection;
    reply.xselection.target = req->target;
    reply.xselection.property = None;
    reply.xselection.time = req->time;

    if (req->target == targets) {
        Atom list[6];

        list[0] = targets;
        list[1] = utf8;
        list[2] = text_atom;
        list[3] = XA_STRING;
        list[4] = plain_utf8;
        list[5] = plain;
        XChangeProperty(dpy, req->requestor, prop, XA_ATOM, 32,
                        PropModeReplace, (const unsigned char *)list, 6);
        reply.xselection.property = prop;
    } else if (req->target == utf8 || req->target == text_atom ||
               req->target == plain_utf8 || req->target == plain ||
               req->target == XA_STRING) {
        type = req->target == XA_STRING ? XA_STRING : utf8;
        data = (const unsigned char *)src->text;
        nitems = (int)src->len;
        XChangeProperty(dpy, req->requestor, prop, type, format,
                        PropModeReplace, data, nitems);
        reply.xselection.property = prop;
    }
    XSendEvent(dpy, req->requestor, False, NoEventMask, &reply);
    XFlush(dpy);
}

static void x11_pump(Display *dpy, struct x11_source *src, long timeout_ms)
{
    long start = monotonic_ms();
    int fd = ConnectionNumber(dpy);

    while (src->active) {
        while (XPending(dpy) > 0) {
            XEvent ev;

            XNextEvent(dpy, &ev);
            if (ev.type == SelectionRequest) {
                handle_selection_request(dpy, src,
                                         &ev.xselectionrequest);
            } else if (ev.type == SelectionClear &&
                       ev.xselectionclear.selection == src->clipboard) {
                src->active = 0;
                break;
            }
        }
        if (!src->active) {
            break;
        }
        {
            long elapsed = monotonic_ms() - start;
            long remain = timeout_ms - elapsed;
            fd_set set;
            struct timeval tv;

            if (remain <= 0) {
                break;
            }
            FD_ZERO(&set);
            FD_SET(fd, &set);
            tv.tv_sec = remain / 1000;
            tv.tv_usec = (remain % 1000) * 1000;
            if (select(fd + 1, &set, NULL, NULL, &tv) < 0 &&
                errno != EINTR) {
                break;
            }
        }
    }
}

static int x11_set_selection(Display *dpy, struct x11_source *src)
{
    src->active = 1;
    XSetSelectionOwner(dpy, src->clipboard, src->win, CurrentTime);
    XSync(dpy, False);
    return XGetSelectionOwner(dpy, src->clipboard) == src->win ? 0 : -1;
}

static int x11_try_ctrl_v(Display *dpy)
{
    int event_base;
    int error_base;
    int major;
    int minor;
    KeyCode ctrl;
    KeyCode v;

    if (!XTestQueryExtension(dpy, &event_base, &error_base, &major,
                             &minor)) {
        return -1;
    }
    ctrl = XKeysymToKeycode(dpy, XK_Control_L);
    v = XKeysymToKeycode(dpy, XK_v);
    if (ctrl == 0 || v == 0) {
        return -1;
    }
    if (!XTestFakeKeyEvent(dpy, ctrl, True, CurrentTime) ||
        !XTestFakeKeyEvent(dpy, v, True, CurrentTime) ||
        !XTestFakeKeyEvent(dpy, v, False, CurrentTime) ||
        !XTestFakeKeyEvent(dpy, ctrl, False, CurrentTime)) {
        return -1;
    }
    XSync(dpy, False);
    return 0;
}

static int utf8_next(const unsigned char *s, size_t len, size_t *pos,
                     unsigned int *cp)
{
    unsigned char c = s[*pos];
    unsigned int v;
    size_t need;
    size_t i;

    if (c < 0x80u) {
        *cp = c;
        (*pos)++;
        return 0;
    }
    if ((c & 0xe0u) == 0xc0u) {
        v = c & 0x1fu;
        need = 1;
    } else if ((c & 0xf0u) == 0xe0u) {
        v = c & 0x0fu;
        need = 2;
    } else if ((c & 0xf8u) == 0xf0u) {
        v = c & 0x07u;
        need = 3;
    } else {
        (*pos)++;
        return -1;
    }
    if (*pos + need >= len) {
        return -1;
    }
    for (i = 1; i <= need; i++) {
        unsigned char cc = s[*pos + i];

        if ((cc & 0xc0u) != 0x80u) {
            return -1;
        }
        v = (v << 6) | (cc & 0x3fu);
    }
    *pos += need + 1u;
    *cp = v;
    return 0;
}

static int x11_type_text(Display *dpy, const char *text)
{
    int min_kc;
    int max_kc;
    int per;
    KeySym *map;
    int kc = 0;
    KeySym *saved;
    KeySym *one;
    const unsigned char *bytes = (const unsigned char *)text;
    size_t len = strlen(text);
    size_t pos = 0;
    int rc = 0;
    int event_base;
    int error_base;
    int major;
    int minor;

    if (!XTestQueryExtension(dpy, &event_base, &error_base, &major,
                             &minor)) {
        return -1;
    }
    XDisplayKeycodes(dpy, &min_kc, &max_kc);
    map = XGetKeyboardMapping(dpy, (KeyCode)min_kc, max_kc - min_kc + 1,
                              &per);
    if (map == NULL || per <= 0) {
        if (map != NULL) {
            XFree(map);
        }
        return -1;
    }
    for (int i = max_kc; i >= min_kc; i--) {
        int all_empty = 1;

        for (int j = 0; j < per; j++) {
            if (map[(i - min_kc) * per + j] != NoSymbol) {
                all_empty = 0;
                break;
            }
        }
        if (all_empty) {
            kc = i;
            break;
        }
    }
    if (kc == 0) {
        XFree(map);
        return -1;
    }
    saved = malloc((size_t)per * sizeof(KeySym));
    one = calloc((size_t)per, sizeof(KeySym));
    if (saved == NULL || one == NULL) {
        free(saved);
        free(one);
        XFree(map);
        return -1;
    }
    memcpy(saved, &map[(kc - min_kc) * per], (size_t)per * sizeof(KeySym));
    XFree(map);

    while (pos < len) {
        unsigned int cp = 0;
        KeySym ks;

        while (pos < len && utf8_next(bytes, len, &pos, &cp) != 0) {
        }
        if (pos >= len && cp == 0) {
            break;
        }
        if (cp == '\n') {
            ks = XK_Return;
        } else if (cp == '\t') {
            ks = XK_Tab;
        } else if (cp == '\r') {
            continue;
        } else if (cp >= 0x20u && cp <= 0x7eu) {
            ks = (KeySym)cp;
        } else {
            ks = (KeySym)(0x01000000u | cp);
        }
        memset(one, 0, (size_t)per * sizeof(KeySym));
        one[0] = ks;
        XChangeKeyboardMapping(dpy, kc, per, one, 1);
        XSync(dpy, False);
        if (!XTestFakeKeyEvent(dpy, (KeyCode)kc, True, CurrentTime) ||
            !XTestFakeKeyEvent(dpy, (KeyCode)kc, False, CurrentTime)) {
            rc = -1;
        }
        XSync(dpy, False);
        sleep_ms(2);
        if (rc != 0) {
            break;
        }
    }
    XChangeKeyboardMapping(dpy, kc, per, saved, 1);
    XSync(dpy, False);
    free(saved);
    free(one);
    return rc;
}

static int x11_wait_selection_notify(Display *dpy, Window win, Atom clipboard,
                                     Atom target, long timeout_ms)
{
    long start = monotonic_ms();

    while (monotonic_ms() - start < timeout_ms) {
        while (XPending(dpy) > 0) {
            XEvent ev;

            XNextEvent(dpy, &ev);
            if (ev.type == SelectionNotify &&
                ev.xselection.requestor == win &&
                ev.xselection.selection == clipboard &&
                ev.xselection.target == target) {
                return ev.xselection.property != None ? 0 : -1;
            }
        }
        {
            int fd = ConnectionNumber(dpy);
            fd_set set;
            struct timeval tv;
            long remain = timeout_ms - (monotonic_ms() - start);

            if (remain <= 0) {
                break;
            }
            FD_ZERO(&set);
            FD_SET(fd, &set);
            tv.tv_sec = remain / 1000;
            tv.tv_usec = (remain % 1000) * 1000;
            if (select(fd + 1, &set, NULL, NULL, &tv) < 0 &&
                errno != EINTR) {
                break;
            }
        }
    }
    return -1;
}

/*
 * status: 0 = empty clipboard, 1 = saved, -1 = owner exists but unreadable.
 */
static void x11_read_clipboard(Display *dpy, Window win, Atom clipboard,
                               char **out, size_t *out_len, int *status)
{
    static const char *targets[] = { "UTF8_STRING", "text/plain;charset=utf-8",
                                     "XA_STRING" };
    Atom prop = XInternAtom(dpy, "CTINYASR_SELECTION", False);
    size_t i;

    *out = NULL;
    *out_len = 0;
    if (XGetSelectionOwner(dpy, clipboard) == None) {
        *status = 0;
        return;
    }
    *status = -1;
    for (i = 0; i < sizeof(targets) / sizeof(targets[0]); i++) {
        Atom target = strcmp(targets[i], "XA_STRING") == 0
                          ? XA_STRING
                          : XInternAtom(dpy, targets[i], False);
        unsigned char *data = NULL;
        Atom actual_type = None;
        int actual_format = 0;
        unsigned long nitems = 0;
        unsigned long bytes_after = 0;

        XDeleteProperty(dpy, win, prop);
        XConvertSelection(dpy, clipboard, target, prop, win, CurrentTime);
        XFlush(dpy);
        if (x11_wait_selection_notify(dpy, win, clipboard, target,
                                      X11_CLIPBOARD_TIMEOUT_MS) != 0) {
            continue;
        }
        if (XGetWindowProperty(dpy, win, prop, 0, 0x1fffffffl, False,
                               AnyPropertyType, &actual_type, &actual_format,
                               &nitems, &bytes_after, &data) != Success ||
            data == NULL || actual_format != 8 || nitems == 0) {
            if (data != NULL) {
                XFree(data);
            }
            XDeleteProperty(dpy, win, prop);
            continue;
        }
        *out = malloc(nitems + 1u);
        if (*out == NULL) {
            XFree(data);
            XDeleteProperty(dpy, win, prop);
            *status = -1;
            return;
        }
        memcpy(*out, data, nitems);
        (*out)[nitems] = '\0';
        *out_len = nitems;
        XFree(data);
        XDeleteProperty(dpy, win, prop);
        *status = 1;
        return;
    }
}

static int x11_spawn_owner(const char *text, size_t len)
{
    int fds[2];
    pid_t pid;
    pid_t grand;
    char status = 0;
    ssize_t n;
    int wstatus;

    if (pipe(fds) != 0) {
        return -1;
    }
    pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0) {
        close(fds[0]);
        (void)setsid();
        grand = fork();
        if (grand < 0) {
            status = 0;
            (void)write(fds[1], &status, 1);
            _exit(1);
        }
        if (grand > 0) {
            _exit(0);
        }
        {
            Display *dpy = XOpenDisplay(NULL);
            Window win;
            Atom clipboard;
            struct x11_source src;

            if (dpy == NULL) {
                status = 0;
                (void)write(fds[1], &status, 1);
                _exit(1);
            }
            win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0,
                                      1, 1, 0, 0, 0);
            clipboard = XInternAtom(dpy, "CLIPBOARD", False);
            memset(&src, 0, sizeof(src));
            src.dpy = dpy;
            src.win = win;
            src.clipboard = clipboard;
            src.text = text;
            src.len = len;
            if (x11_set_selection(dpy, &src) != 0) {
                status = 0;
                (void)write(fds[1], &status, 1);
                XCloseDisplay(dpy);
                _exit(1);
            }
            status = 1;
            (void)write(fds[1], &status, 1);
            close(fds[1]);
            for (;;) {
                XEvent ev;

                XNextEvent(dpy, &ev);
                if (ev.type == SelectionRequest) {
                    handle_selection_request(dpy, &src,
                                             &ev.xselectionrequest);
                } else if (ev.type == SelectionClear &&
                           ev.xselectionclear.selection == clipboard) {
                    break;
                }
            }
            XDestroyWindow(dpy, win);
            XCloseDisplay(dpy);
            _exit(0);
        }
    }
    close(fds[1]);
    while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {
    }
    do {
        n = read(fds[0], &status, 1);
    } while (n < 0 && errno == EINTR);
    close(fds[0]);
    return n == 1 && status == 1 ? 0 : -1;
}

static int x11_restore_clipboard(Display *dpy, Atom clipboard,
                                 const char *text, size_t len,
                                 const char *prev, size_t prev_len,
                                 int prev_status)
{
    if (prev_status == 1) {
        if (x11_spawn_owner(prev, prev_len) == 0) {
            return 0;
        }
        fprintf(stderr,
                "ctinyasr: warning: cannot restore previous clipboard\n");
        (void)x11_spawn_owner(text, len);
        return -1;
    }
    if (prev_status == 0) {
        XSetSelectionOwner(dpy, clipboard, None, CurrentTime);
        XSync(dpy, False);
        return 0;
    }
    fprintf(stderr,
            "ctinyasr: warning: cannot read previous clipboard; leaving text in clipboard\n");
    (void)x11_spawn_owner(text, len);
    return -1;
}

int input_x11_send(const char *text, int clipboard_only,
                   char *err, size_t err_cap)
{
    Display *dpy;
    Window win;
    Atom clipboard;
    size_t len = strlen(text);
    struct x11_source src;
    char *prev = NULL;
    size_t prev_len = 0;
    int prev_status = -1;
    int pasted = 0;

    dpy = XOpenDisplay(NULL);
    if (dpy == NULL) {
        set_err(err, err_cap, "cannot open X11 display: %s",
                strerror(errno));
        return -1;
    }
    win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0,
                              0, 0);
    clipboard = XInternAtom(dpy, "CLIPBOARD", False);

    if (clipboard_only) {
        int rc = x11_spawn_owner(text, len);

        XDestroyWindow(dpy, win);
        XCloseDisplay(dpy);
        if (rc != 0) {
            set_err(err, err_cap, "cannot set X11 clipboard");
            return -1;
        }
        return 0;
    }

    x11_read_clipboard(dpy, win, clipboard, &prev, &prev_len, &prev_status);
    if (prev_status == -1) {
        fprintf(stderr,
                "ctinyasr: warning: cannot read previous X11 clipboard\n");
    }

    memset(&src, 0, sizeof(src));
    src.dpy = dpy;
    src.win = win;
    src.clipboard = clipboard;
    src.text = text;
    src.len = len;
    if (x11_set_selection(dpy, &src) == 0) {
        if (x11_try_ctrl_v(dpy) == 0) {
            x11_pump(dpy, &src, X11_RESTORE_DELAY_MS);
            pasted = 1;
        } else if (x11_type_text(dpy, text) == 0) {
            pasted = 1;
        }
    } else if (x11_type_text(dpy, text) == 0) {
        pasted = 1;
    }

    if (pasted) {
        (void)x11_restore_clipboard(dpy, clipboard, text, len, prev,
                                    prev_len, prev_status);
    } else {
        fprintf(stderr,
                "ctinyasr: warning: cannot simulate paste; text left in clipboard\n");
        if (x11_spawn_owner(text, len) != 0) {
            set_err(err, err_cap, "cannot leave text in X11 clipboard");
            free(prev);
            XDestroyWindow(dpy, win);
            XCloseDisplay(dpy);
            return -1;
        }
    }
    free(prev);
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    return 0;
}
