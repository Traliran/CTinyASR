// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2027 Traliran

#include "input.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <linux/input-event-codes.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "ext-data-control-v1-client-protocol.h"
#include "virtual-keyboard-unstable-v1-client-protocol.h"

/* Newer wayland-scanner emits opaque structs without typedefs. */
typedef struct ext_data_control_manager_v1 ext_data_control_manager_v1;
typedef struct ext_data_control_device_v1 ext_data_control_device_v1;
typedef struct ext_data_control_source_v1 ext_data_control_source_v1;
typedef struct ext_data_control_offer_v1 ext_data_control_offer_v1;
typedef struct zwp_virtual_keyboard_manager_v1 zwp_virtual_keyboard_manager_v1;
typedef struct zwp_virtual_keyboard_v1 zwp_virtual_keyboard_v1;

#define WL_RESTORE_DELAY_MS 400
#define WL_CLIPBOARD_TIMEOUT_MS 500
#define WL_MAX_MIMES 16

struct wl_mime_offer {
    ext_data_control_offer_v1 *obj;
    char *mimes[WL_MAX_MIMES];
    size_t mime_count;
    struct wl_mime_offer *next;
};

struct wl_clip {
    struct wl_display *dpy;
    struct wl_registry *registry;
    struct wl_seat *seat;
    ext_data_control_manager_v1 *manager;
    ext_data_control_device_v1 *device;
    zwp_virtual_keyboard_manager_v1 *vk_manager;
    zwp_virtual_keyboard_v1 *vk;
    struct wl_mime_offer *offers;
    struct wl_mime_offer *current;
    int finished;
};

struct wl_source {
    const char *text;
    size_t len;
    int cancelled;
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

static int write_all(int fd, const char *data, size_t len)
{
    size_t off = 0;

    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);

        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static void source_send(void *data, ext_data_control_source_v1 *source,
                        const char *mime_type, int32_t fd)
{
    struct wl_source *src = data;

    (void)source;
    (void)mime_type;
    (void)write_all(fd, src->text, src->len);
    close(fd);
}

static void source_cancelled(void *data,
                             ext_data_control_source_v1 *source)
{
    struct wl_source *src = data;

    (void)source;
    src->cancelled = 1;
}

static const struct ext_data_control_source_v1_listener source_listener = {
    .send = source_send,
    .cancelled = source_cancelled
};

static void offer_offer(void *data, ext_data_control_offer_v1 *offer,
                        const char *mime_type)
{
    struct wl_mime_offer *off = data;

    (void)offer;
    if (off->mime_count >= WL_MAX_MIMES || mime_type == NULL) {
        return;
    }
    off->mimes[off->mime_count] = strdup(mime_type);
    if (off->mimes[off->mime_count] != NULL) {
        off->mime_count++;
    }
}

static const struct ext_data_control_offer_v1_listener offer_listener = {
    .offer = offer_offer
};

static void free_offer(struct wl_mime_offer *off)
{
    size_t i;

    if (off == NULL) {
        return;
    }
    if (off->obj != NULL) {
        ext_data_control_offer_v1_destroy(off->obj);
    }
    for (i = 0; i < off->mime_count; i++) {
        free(off->mimes[i]);
    }
    free(off);
}

static void data_offer(void *data, ext_data_control_device_v1 *device,
                       ext_data_control_offer_v1 *id)
{
    struct wl_clip *clip = data;
    struct wl_mime_offer *off = calloc(1, sizeof(*off));

    (void)device;
    if (off == NULL) {
        return;
    }
    off->obj = id;
    off->next = clip->offers;
    clip->offers = off;
    ext_data_control_offer_v1_add_listener(id, &offer_listener, off);
}

static void selection_changed(void *data, ext_data_control_device_v1 *device,
                              ext_data_control_offer_v1 *id)
{
    struct wl_clip *clip = data;
    struct wl_mime_offer **pp = &clip->offers;
    struct wl_mime_offer *keep = NULL;

    (void)device;
    while (*pp != NULL) {
        struct wl_mime_offer *off = *pp;

        if (off->obj == id) {
            keep = off;
            pp = &off->next;
        } else {
            *pp = off->next;
            free_offer(off);
        }
    }
    clip->current = keep;
}

static void device_finished(void *data, ext_data_control_device_v1 *device)
{
    struct wl_clip *clip = data;

    (void)device;
    clip->finished = 1;
}

static void primary_selection(void *data,
                              ext_data_control_device_v1 *device,
                              ext_data_control_offer_v1 *id)
{
    (void)data;
    (void)device;
    if (id != NULL) {
        ext_data_control_offer_v1_destroy(id);
    }
}

static const struct ext_data_control_device_v1_listener device_listener = {
    .data_offer = data_offer,
    .selection = selection_changed,
    .finished = device_finished,
    .primary_selection = primary_selection
};

static void registry_global(void *data, struct wl_registry *registry,
                            uint32_t name, const char *interface,
                            uint32_t version)
{
    struct wl_clip *clip = data;

    (void)version;
    if (strcmp(interface, wl_seat_interface.name) == 0 &&
        clip->seat == NULL) {
        clip->seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
    } else if (strcmp(interface,
                      ext_data_control_manager_v1_interface.name) == 0 &&
               clip->manager == NULL) {
        clip->manager = wl_registry_bind(
            registry, name, &ext_data_control_manager_v1_interface, 1);
    } else if (strcmp(interface,
                      zwp_virtual_keyboard_manager_v1_interface.name) == 0 &&
               clip->vk_manager == NULL) {
        clip->vk_manager = wl_registry_bind(
            registry, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
    }
}

static void registry_global_remove(void *data, struct wl_registry *registry,
                                   uint32_t name)
{
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove
};

static void wl_clip_cleanup(struct wl_clip *clip)
{
    struct wl_mime_offer *off = clip->offers;

    while (off != NULL) {
        struct wl_mime_offer *next = off->next;

        free_offer(off);
        off = next;
    }
    clip->offers = NULL;
    clip->current = NULL;
    if (clip->vk != NULL) {
        zwp_virtual_keyboard_v1_destroy(clip->vk);
        clip->vk = NULL;
    }
    if (clip->device != NULL) {
        ext_data_control_device_v1_destroy(clip->device);
        clip->device = NULL;
    }
    if (clip->manager != NULL) {
        ext_data_control_manager_v1_destroy(clip->manager);
        clip->manager = NULL;
    }
    if (clip->vk_manager != NULL) {
        zwp_virtual_keyboard_manager_v1_destroy(clip->vk_manager);
        clip->vk_manager = NULL;
    }
    if (clip->seat != NULL) {
        wl_seat_destroy(clip->seat);
        clip->seat = NULL;
    }
    if (clip->registry != NULL) {
        wl_registry_destroy(clip->registry);
        clip->registry = NULL;
    }
    if (clip->dpy != NULL) {
        wl_display_disconnect(clip->dpy);
        clip->dpy = NULL;
    }
}

static int wl_clip_setup(struct wl_clip *clip, char *err, size_t err_cap)
{
    memset(clip, 0, sizeof(*clip));
    clip->dpy = wl_display_connect(NULL);
    if (clip->dpy == NULL) {
        set_err(err, err_cap, "cannot connect to Wayland display");
        return -1;
    }
    clip->registry = wl_display_get_registry(clip->dpy);
    wl_registry_add_listener(clip->registry, &registry_listener, clip);
    if (wl_display_roundtrip(clip->dpy) < 0) {
        set_err(err, err_cap, "Wayland registry roundtrip failed");
        wl_clip_cleanup(clip);
        return -1;
    }
    if (clip->seat == NULL) {
        set_err(err, err_cap, "Wayland compositor exposes no wl_seat");
        wl_clip_cleanup(clip);
        return -1;
    }
    if (clip->manager == NULL) {
        set_err(err, err_cap,
                "Wayland compositor does not support ext-data-control-v1");
        wl_clip_cleanup(clip);
        return -1;
    }
    clip->device = ext_data_control_manager_v1_get_data_device(
        clip->manager, clip->seat);
    ext_data_control_device_v1_add_listener(clip->device, &device_listener,
                                            clip);
    if (wl_display_roundtrip(clip->dpy) < 0) {
        set_err(err, err_cap, "Wayland data device roundtrip failed");
        wl_clip_cleanup(clip);
        return -1;
    }
    return 0;
}

static const char *pick_text_mime(const struct wl_mime_offer *off)
{
    static const char *preferred[] = {
        "text/plain;charset=utf-8",
        "text/plain;charset=UTF-8",
        "UTF8_STRING",
        "text/plain",
        "STRING",
        "TEXT"
    };
    size_t i;
    size_t j;

    if (off == NULL) {
        return NULL;
    }
    for (i = 0; i < sizeof(preferred) / sizeof(preferred[0]); i++) {
        for (j = 0; j < off->mime_count; j++) {
            if (strcmp(off->mimes[j], preferred[i]) == 0) {
                return off->mimes[j];
            }
        }
    }
    for (j = 0; j < off->mime_count; j++) {
        if (strncmp(off->mimes[j], "text/", 5) == 0) {
            return off->mimes[j];
        }
    }
    return NULL;
}

static void wl_read_saved_clipboard(struct wl_clip *clip, char **out,
                                    size_t *out_len, int *status)
{
    const char *mime;
    int fds[2];
    size_t cap = 256;
    size_t len = 0;
    char *buf;
    long deadline;

    *out = NULL;
    *out_len = 0;
    *status = 0;
    if (clip->current == NULL) {
        return;
    }
    mime = pick_text_mime(clip->current);
    if (mime == NULL) {
        *status = -1;
        return;
    }
    if (pipe(fds) != 0) {
        *status = -1;
        return;
    }
    ext_data_control_offer_v1_receive(clip->current->obj, mime, fds[1]);
    close(fds[1]);
    (void)wl_display_flush(clip->dpy);

    buf = malloc(cap);
    if (buf == NULL) {
        close(fds[0]);
        *status = -1;
        return;
    }
    (void)fcntl(fds[0], F_SETFL, O_NONBLOCK);
    deadline = monotonic_ms() + WL_CLIPBOARD_TIMEOUT_MS;
    for (;;) {
        struct pollfd pfd;
        long remain = deadline - monotonic_ms();
        int pr;
        ssize_t n;

        if (remain <= 0) {
            free(buf);
            close(fds[0]);
            *status = -1;
            return;
        }
        pfd.fd = fds[0];
        pfd.events = POLLIN;
        pfd.revents = 0;
        pr = poll(&pfd, 1, (int)remain);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            close(fds[0]);
            *status = -1;
            return;
        }
        if (pr == 0) {
            free(buf);
            close(fds[0]);
            *status = -1;
            return;
        }
        n = read(fds[0], buf + len, cap - len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN) {
                continue;
            }
            free(buf);
            close(fds[0]);
            *status = -1;
            return;
        }
        if (n == 0) {
            break;
        }
        len += (size_t)n;
        if (len == cap) {
            char *new_buf;

            if (cap > (size_t)-1 / 2u) {
                free(buf);
                close(fds[0]);
                *status = -1;
                return;
            }
            cap *= 2u;
            new_buf = realloc(buf, cap);
            if (new_buf == NULL) {
                free(buf);
                close(fds[0]);
                *status = -1;
                return;
            }
            buf = new_buf;
        }
    }
    close(fds[0]);
    *out = buf;
    *out_len = len;
    *status = 1;
}

static ext_data_control_source_v1 *wl_make_source(struct wl_clip *clip,
                                                  struct wl_source *src,
                                                  const char *text,
                                                  size_t len)
{
    ext_data_control_source_v1 *source;

    memset(src, 0, sizeof(*src));
    src->text = text;
    src->len = len;
    source = ext_data_control_manager_v1_create_data_source(clip->manager);
    if (source == NULL) {
        return NULL;
    }
    ext_data_control_source_v1_add_listener(source, &source_listener, src);
    ext_data_control_source_v1_offer(source, "text/plain;charset=utf-8");
    ext_data_control_source_v1_offer(source, "UTF8_STRING");
    ext_data_control_source_v1_offer(source, "text/plain");
    ext_data_control_source_v1_offer(source, "STRING");
    return source;
}

static int wl_set_selection(struct wl_clip *clip, struct wl_source *src,
                            const char *text, size_t len,
                            ext_data_control_source_v1 **out_source)
{
    ext_data_control_source_v1 *source =
        wl_make_source(clip, src, text, len);

    if (source == NULL) {
        return -1;
    }
    ext_data_control_device_v1_set_selection(clip->device, source);
    if (wl_display_flush(clip->dpy) < 0) {
        ext_data_control_source_v1_destroy(source);
        return -1;
    }
    *out_source = source;
    return 0;
}

static uint32_t now_ms_u32(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u +
                      (uint64_t)ts.tv_nsec / 1000000u);
}

static int wl_upload_keymap(struct wl_clip *clip, const char *map,
                            size_t map_len)
{
    char path[] = "/tmp/ctinyasr-keymap-XXXXXX";
    int fd;

    if (clip->vk_manager == NULL || clip->seat == NULL ||
        map_len > UINT32_MAX) {
        return -1;
    }
    if (clip->vk == NULL) {
        clip->vk = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(
            clip->vk_manager, clip->seat);
        if (clip->vk == NULL) {
            return -1;
        }
    }
    fd = mkstemp(path);
    if (fd < 0) {
        return -1;
    }
    unlink(path);
    if (write_all(fd, map, map_len) != 0 || lseek(fd, 0, SEEK_SET) < 0) {
        close(fd);
        return -1;
    }
    zwp_virtual_keyboard_v1_keymap(
        clip->vk, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)map_len);
    close(fd);
    return 0;
}

static int wl_try_ctrl_v(struct wl_clip *clip)
{
    struct xkb_context *ctx;
    struct xkb_keymap *keymap;
    const char *map_str;
    size_t map_len;
    uint32_t t;
    int rc = -1;

    if (clip->vk_manager == NULL || clip->seat == NULL) {
        return -1;
    }
    ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (ctx == NULL) {
        return -1;
    }
    keymap = xkb_keymap_new_from_names(ctx, NULL,
                                       XKB_KEYMAP_COMPILE_NO_FLAGS);
    if (keymap == NULL) {
        xkb_context_unref(ctx);
        return -1;
    }
    map_str = xkb_keymap_get_as_string(keymap, XKB_KEYMAP_FORMAT_TEXT_V1);
    if (map_str == NULL) {
        xkb_keymap_unref(keymap);
        xkb_context_unref(ctx);
        return -1;
    }
    map_len = strlen(map_str) + 1u;
    if (wl_upload_keymap(clip, map_str, map_len) != 0) {
        free((void *)map_str);
        xkb_keymap_unref(keymap);
        xkb_context_unref(ctx);
        return -1;
    }
    free((void *)map_str);
    xkb_keymap_unref(keymap);
    xkb_context_unref(ctx);
    if (wl_display_roundtrip(clip->dpy) < 0 ||
        wl_display_get_error(clip->dpy) != 0) {
        return -1;
    }
    t = now_ms_u32();
    zwp_virtual_keyboard_v1_modifiers(clip->vk, 4, 0, 0, 0);
    zwp_virtual_keyboard_v1_key(clip->vk, t, KEY_LEFTCTRL, 1);
    zwp_virtual_keyboard_v1_key(clip->vk, t + 1u, KEY_V, 1);
    zwp_virtual_keyboard_v1_key(clip->vk, t + 2u, KEY_V, 0);
    zwp_virtual_keyboard_v1_key(clip->vk, t + 3u, KEY_LEFTCTRL, 0);
    zwp_virtual_keyboard_v1_modifiers(clip->vk, 0, 0, 0, 0);
    if (wl_display_roundtrip(clip->dpy) >= 0 &&
        wl_display_get_error(clip->dpy) == 0) {
        rc = 0;
    } else {
        zwp_virtual_keyboard_v1_destroy(clip->vk);
        clip->vk = NULL;
    }
    return rc;
}

static int wl_utf8_next(const unsigned char *s, size_t len, size_t *pos,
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
        (*pos) = len;
        return -1;
    }
    for (i = 1; i <= need; i++) {
        unsigned char cc = s[*pos + i];

        if ((cc & 0xc0u) != 0x80u) {
            (*pos)++;
            return -1;
        }
        v = (v << 6) | (cc & 0x3fu);
    }
    *pos += need + 1u;
    *cp = v;
    return 0;
}

static int wl_type_text(struct wl_clip *clip, const char *text)
{
    const unsigned char *bytes = (const unsigned char *)text;
    size_t len = strlen(text);
    size_t pos = 0;

    if (clip->vk_manager == NULL || clip->seat == NULL) {
        return -1;
    }
    while (pos < len) {
        unsigned int cps[200];
        size_t count = 0;
        size_t i;
        char *map = NULL;
        size_t map_len = 0;
        FILE *fp;
        struct xkb_context *ctx;
        struct xkb_keymap *check;
        uint32_t t;

        while (pos < len && count < sizeof(cps) / sizeof(cps[0])) {
            unsigned int cp = 0;

            if (wl_utf8_next(bytes, len, &pos, &cp) != 0) {
                continue;
            }
            if (cp == '\r' || cp == 0) {
                continue;
            }
            cps[count++] = cp;
        }
        if (count == 0) {
            continue;
        }
        fp = open_memstream(&map, &map_len);
        if (fp == NULL) {
            return -1;
        }
        fprintf(fp,
                "xkb_keymap {\n"
                "xkb_keycodes \"ctinyasr\" {\n"
                "minimum = 8;\nmaximum = 255;\n");
        for (i = 0; i < count; i++) {
            fprintf(fp, "<K%u> = %u;\n", (unsigned)(16u + i),
                    (unsigned)(16u + i));
        }
        fprintf(fp,
                "};\n"
                "xkb_types \"ctinyasr\" {\n"
                "type \"ONE_LEVEL\" {\n"
                "modifiers = none;\n"
                "level_name[Level1] = \"Any\";\n"
                "};\n"
                "};\n"
                "xkb_compatibility \"ctinyasr\" {\n"
                "};\n"
                "xkb_symbols \"ctinyasr\" {\n");
        for (i = 0; i < count; i++) {
            fprintf(fp,
                    "key <K%u> { type[Group1] = \"ONE_LEVEL\", "
                    "symbols[Group1] = [ ",
                    (unsigned)(16u + i));
            if (cps[i] == '\n') {
                fputs("Return", fp);
            } else if (cps[i] == '\t') {
                fputs("Tab", fp);
            } else {
                fprintf(fp, "U%04X", cps[i]);
            }
            fputs(" ] };\n", fp);
        }
        fprintf(fp, "};\n};\n");
        if (fclose(fp) != 0 || map == NULL) {
            free(map);
            return -1;
        }
        ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
        if (ctx == NULL) {
            free(map);
            return -1;
        }
        check = xkb_keymap_new_from_string(ctx, map,
                                           XKB_KEYMAP_FORMAT_TEXT_V1,
                                           XKB_KEYMAP_COMPILE_NO_FLAGS);
        if (check == NULL) {
            xkb_context_unref(ctx);
            free(map);
            return -1;
        }
        xkb_keymap_unref(check);
        xkb_context_unref(ctx);
        if (wl_upload_keymap(clip, map, map_len) != 0) {
            free(map);
            return -1;
        }
        free(map);
        if (wl_display_roundtrip(clip->dpy) < 0 ||
            wl_display_get_error(clip->dpy) != 0) {
            return -1;
        }
        zwp_virtual_keyboard_v1_modifiers(clip->vk, 0, 0, 0, 0);
        t = now_ms_u32();
        for (i = 0; i < count; i++) {
            uint32_t key = (uint32_t)(8u + i);

            zwp_virtual_keyboard_v1_key(clip->vk, t++, key, 1);
            zwp_virtual_keyboard_v1_key(clip->vk, t++, key, 0);
        }
        if (wl_display_roundtrip(clip->dpy) < 0 ||
            wl_display_get_error(clip->dpy) != 0) {
            return -1;
        }
    }
    return 0;
}

static void wl_pump(struct wl_clip *clip, long timeout_ms)
{
    long start = monotonic_ms();
    int fd = wl_display_get_fd(clip->dpy);

    while (monotonic_ms() - start < timeout_ms) {
        struct pollfd pfd;
        long remain = timeout_ms - (monotonic_ms() - start);
        int pr;

        while (wl_display_prepare_read(clip->dpy) != 0) {
            if (wl_display_dispatch_pending(clip->dpy) < 0) {
                return;
            }
        }
        if (wl_display_flush(clip->dpy) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(clip->dpy);
            return;
        }
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        pr = poll(&pfd, 1, remain > 0 ? (int)remain : 0);
        if (pr > 0) {
            if (wl_display_read_events(clip->dpy) < 0) {
                return;
            }
        } else {
            wl_display_cancel_read(clip->dpy);
            if (pr == 0) {
                break;
            }
            if (errno != EINTR) {
                return;
            }
        }
        if (wl_display_dispatch_pending(clip->dpy) < 0) {
            return;
        }
    }
}

static int wl_spawn_owner(const char *text, size_t len)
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
            int null_fd;
            struct wl_clip clip;
            char err[256];
            struct wl_source src;
            ext_data_control_source_v1 *source = NULL;

            (void)signal(SIGPIPE, SIG_IGN);
            null_fd = open("/dev/null", O_RDWR);
            if (null_fd >= 0) {
                (void)dup2(null_fd, STDIN_FILENO);
                (void)dup2(null_fd, STDOUT_FILENO);
                (void)dup2(null_fd, STDERR_FILENO);
                if (null_fd > STDERR_FILENO) {
                    close(null_fd);
                }
            }
            if (wl_clip_setup(&clip, err, sizeof(err)) != 0 ||
                wl_set_selection(&clip, &src, text, len, &source) != 0 ||
                wl_display_roundtrip(clip.dpy) < 0 ||
                wl_display_get_error(clip.dpy) != 0) {
                if (source != NULL) {
                    ext_data_control_source_v1_destroy(source);
                }
                wl_clip_cleanup(&clip);
                status = 0;
                (void)write(fds[1], &status, 1);
                _exit(1);
            }
            status = 1;
            (void)write(fds[1], &status, 1);
            close(fds[1]);
            while (!src.cancelled) {
                if (wl_display_dispatch(clip.dpy) < 0) {
                    break;
                }
            }
            if (source != NULL) {
                ext_data_control_source_v1_destroy(source);
            }
            wl_clip_cleanup(&clip);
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

static void wl_restore_clipboard(struct wl_clip *clip, const char *text,
                                 size_t len, const char *prev,
                                 size_t prev_len, int prev_status)
{
    if (prev_status == 1) {
        if (wl_spawn_owner(prev, prev_len) == 0) {
            return;
        }
        fprintf(stderr,
                "ctinyasr: warning: cannot restore previous clipboard\n");
        (void)wl_spawn_owner(text, len);
        return;
    }
    if (prev_status == 0) {
        ext_data_control_device_v1_set_selection(clip->device, NULL);
        (void)wl_display_flush(clip->dpy);
        return;
    }
    fprintf(stderr,
            "ctinyasr: warning: cannot read previous clipboard; leaving text in clipboard\n");
    (void)wl_spawn_owner(text, len);
}

int input_wayland_send(const char *text, int clipboard_only,
                       char *err, size_t err_cap)
{
    struct wl_clip clip;
    struct wl_source src;
    ext_data_control_source_v1 *source = NULL;
    char *prev = NULL;
    size_t prev_len = 0;
    int prev_status = 0;
    size_t len = strlen(text);
    int pasted = 0;

    (void)signal(SIGPIPE, SIG_IGN);
    if (wl_clip_setup(&clip, err, err_cap) != 0) {
        return -1;
    }
    if (clipboard_only) {
        int rc = wl_spawn_owner(text, len);

        wl_clip_cleanup(&clip);
        if (rc != 0) {
            set_err(err, err_cap, "cannot set Wayland clipboard");
            return -1;
        }
        return 0;
    }

    wl_read_saved_clipboard(&clip, &prev, &prev_len, &prev_status);
    if (prev_status == -1) {
        fprintf(stderr,
                "ctinyasr: warning: cannot read previous Wayland clipboard\n");
    }
    if (wl_set_selection(&clip, &src, text, len, &source) != 0) {
        free(prev);
        wl_clip_cleanup(&clip);
        if (input_uinput_ctrl_v() == 0 ||
            (clip.vk_manager != NULL)) {
            /* Ctrl+V without clipboard cannot work; leave text error. */
        }
        set_err(err, err_cap, "cannot set Wayland clipboard");
        return -1;
    }
    (void)wl_display_roundtrip(clip.dpy);

    if (wl_try_ctrl_v(&clip) == 0) {
        pasted = 1;
    } else if (input_uinput_ctrl_v() == 0) {
        pasted = 1;
    } else if (wl_type_text(&clip, text) == 0) {
        pasted = 1;
    }

    if (pasted) {
        wl_pump(&clip, WL_RESTORE_DELAY_MS);
        wl_restore_clipboard(&clip, text, len, prev, prev_len, prev_status);
    } else {
        fprintf(stderr,
                "ctinyasr: warning: cannot simulate Ctrl+V; text left in clipboard\n");
        if (wl_spawn_owner(text, len) != 0) {
            set_err(err, err_cap, "cannot leave text in Wayland clipboard");
            free(prev);
            if (source != NULL) {
                ext_data_control_source_v1_destroy(source);
            }
            wl_clip_cleanup(&clip);
            return -1;
        }
    }
    free(prev);
    if (source != NULL) {
        ext_data_control_source_v1_destroy(source);
    }
    wl_clip_cleanup(&clip);
    return 0;
}
