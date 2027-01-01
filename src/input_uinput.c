// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2027 Traliran

#include "input.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if defined(__linux__)

#include <linux/input.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>

static int emit_event(int fd, uint16_t type, uint16_t code, int32_t value)
{
    struct input_event ev;
    struct timespec ts;

    memset(&ev, 0, sizeof(ev));
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ev.time.tv_sec = ts.tv_sec;
    ev.time.tv_usec = ts.tv_nsec / 1000;
    ev.type = type;
    ev.code = code;
    ev.value = value;
    return write(fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev) ? 0 : -1;
}

static int emit_key(int fd, uint16_t code, int32_t value)
{
    if (emit_event(fd, EV_KEY, code, value) != 0) {
        return -1;
    }
    return emit_event(fd, EV_SYN, SYN_REPORT, 0);
}

int input_uinput_ctrl_v(void)
{
    int fd;
    int rc = -1;
    struct uinput_setup setup;
    struct timespec delay;

    fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 ||
        ioctl(fd, UI_SET_KEYBIT, KEY_LEFTCTRL) < 0 ||
        ioctl(fd, UI_SET_KEYBIT, KEY_V) < 0) {
        close(fd);
        return -1;
    }
    memset(&setup, 0, sizeof(setup));
    strncpy(setup.name, "ctinyasr virtual keyboard",
            sizeof(setup.name) - 1u);
    setup.id.bustype = BUS_USB;
    setup.id.vendor = 0x1;
    setup.id.product = 0x1;
    setup.id.version = 1;
    if (ioctl(fd, UI_DEV_SETUP, &setup) < 0 ||
        ioctl(fd, UI_DEV_CREATE) < 0) {
        close(fd);
        return -1;
    }

    delay.tv_sec = 0;
    delay.tv_nsec = 100000000L;
    nanosleep(&delay, NULL);

    if (emit_key(fd, KEY_LEFTCTRL, 1) == 0 &&
        emit_key(fd, KEY_V, 1) == 0 &&
        emit_key(fd, KEY_V, 0) == 0 &&
        emit_key(fd, KEY_LEFTCTRL, 0) == 0) {
        rc = 0;
    }
    (void)ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return rc;
}

#else

int input_uinput_ctrl_v(void)
{
    return -1;
}

#endif
