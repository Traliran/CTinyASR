// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2027 Traliran

#include "asr.h"
#include "audio.h"
#include "input.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CTINYASR_VERSION "0.1.0"

static volatile sig_atomic_t g_stop_requested = 0;

struct cli_options {
    const char *file;
    const char *lang;
    enum input_backend backend;
    int once;
    int clipboard_only;
    int stdout_mode;
    int show_help;
    int show_version;
};

static void print_usage(FILE *out)
{
    fputs("Usage: ctinyasr [options]\n"
          "With no options, each invocation toggles recording: the first starts\n"
          "capture, the second stops, transcribes, and delivers the text.\n"
          "\n"
          "Options:\n"
          "  -f, --file <path>       transcribe WAV or raw mono 16 kHz s16le\n"
          "                          (use - for raw s16le on stdin)\n"
          "      --once              record until SIGINT/SIGTERM, then process\n"
          "  -l, --lang <code>       force language (default: auto; env CTINYASR_LANG)\n"
          "      --backend <mode>    auto, wayland, or x11 (env CTINYASR_BACKEND)\n"
          "      --clipboard-only    copy text without simulating Ctrl+V\n"
          "      --stdout            print text to stdout instead of pasting\n"
          "                          (with --clipboard-only: also copy)\n"
          "  -h, --help              show this help\n"
          "  -v, --version           show version\n",
          out);
}

static int usage_error(const char *msg)
{
    if (msg != NULL) {
        fprintf(stderr, "ctinyasr: %s\n", msg);
    }
    fputs("Try 'ctinyasr --help' for more information.\n", stderr);
    return 2;
}

static int parse_backend(const char *value, enum input_backend *out)
{
    if (strcmp(value, "auto") == 0) {
        *out = INPUT_BACKEND_AUTO;
        return 0;
    }
    if (strcmp(value, "wayland") == 0) {
        *out = INPUT_BACKEND_WAYLAND;
        return 0;
    }
    if (strcmp(value, "x11") == 0) {
        *out = INPUT_BACKEND_X11;
        return 0;
    }
    return -1;
}

static int parse_args(int argc, char **argv, struct cli_options *opts,
                      char **error)
{
    int i;

    memset(opts, 0, sizeof(*opts));
    opts->backend = INPUT_BACKEND_AUTO;
    for (i = 1; i < argc; i++) {
        const char *arg = argv[i];

        if (strcmp(arg, "-h") == 0 || strcmp(arg, "--help") == 0) {
            opts->show_help = 1;
        } else if (strcmp(arg, "-v") == 0 ||
                   strcmp(arg, "--version") == 0) {
            opts->show_version = 1;
        } else if (strcmp(arg, "--once") == 0) {
            opts->once = 1;
        } else if (strcmp(arg, "--clipboard-only") == 0) {
            opts->clipboard_only = 1;
        } else if (strcmp(arg, "--stdout") == 0) {
            opts->stdout_mode = 1;
        } else if (strcmp(arg, "-f") == 0 || strcmp(arg, "--file") == 0) {
            if (i + 1 >= argc) {
                *error = "missing argument for --file";
                return -1;
            }
            opts->file = argv[++i];
        } else if (strcmp(arg, "-l") == 0 || strcmp(arg, "--lang") == 0) {
            if (i + 1 >= argc) {
                *error = "missing argument for --lang";
                return -1;
            }
            opts->lang = argv[++i];
            if (opts->lang[0] == '\0') {
                *error = "language code must not be empty";
                return -1;
            }
        } else if (strcmp(arg, "--backend") == 0) {
            if (i + 1 >= argc) {
                *error = "missing argument for --backend";
                return -1;
            }
            if (parse_backend(argv[++i], &opts->backend) != 0) {
                *error = "--backend must be auto, wayland, or x11";
                return -1;
            }
        } else if (arg[0] == '-') {
            *error = "unknown option";
            return -1;
        } else {
            *error = "unexpected positional argument";
            return -1;
        }
    }
    if (opts->file != NULL && opts->once) {
        *error = "--file and --once cannot be used together";
        return -1;
    }
    return 0;
}

static int file_is_riff(FILE *fp)
{
    unsigned char head[4];

    if (fread(head, 1, sizeof(head), fp) != sizeof(head)) {
        return 0;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        return 0;
    }
    return memcmp(head, "RIFF", 4) == 0;
}

static int transcribe_file(const char *path, const struct asr_options *opts,
                           char **text, char *err, size_t err_cap)
{
    FILE *fp;
    int rc;

    if (strcmp(path, "-") == 0) {
        return asr_transcribe_s16le(stdin, opts, text, err, err_cap);
    }
    if (audio_validate_wav(path) == AUDIO_OK) {
        return asr_transcribe_wav(path, opts, text, err, err_cap);
    }
    fp = fopen(path, "rb");
    if (fp == NULL) {
        snprintf(err, err_cap, "cannot open input file %s: %s", path,
                 strerror(errno));
        return ASR_ERR_IO;
    }
    if (file_is_riff(fp)) {
        snprintf(err, err_cap,
                 "input is not a 16 kHz mono s16le WAV file: %s", path);
        fclose(fp);
        return ASR_ERR_WAV;
    }
    rc = asr_transcribe_s16le(fp, opts, text, err, err_cap);
    fclose(fp);
    return rc;
}

static int deliver_text(const char *text, const struct cli_options *opts,
                        char *err, size_t err_cap)
{
    struct input_options input_opts;

    if (text == NULL || text[0] == '\0') {
        return 0;
    }
    if (opts->stdout_mode) {
        fputs(text, stdout);
        fputc('\n', stdout);
        if (fflush(stdout) != 0) {
            snprintf(err, err_cap, "cannot write to stdout: %s",
                     strerror(errno));
            return 1;
        }
        if (!opts->clipboard_only) {
            return 0;
        }
    }
    memset(&input_opts, 0, sizeof(input_opts));
    input_opts.backend = opts->backend;
    input_opts.clipboard_only = opts->clipboard_only;
    if (input_send_text(text, &input_opts, err, err_cap) != 0) {
        return 1;
    }
    return 0;
}

static void on_stop_signal(int sig)
{
    (void)sig;
    g_stop_requested = 1;
}

static void wait_for_stop_signal(void)
{
    sigset_t block;
    sigset_t old;

    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    sigaddset(&block, SIGTERM);
    sigprocmask(SIG_BLOCK, &block, &old);
    while (!g_stop_requested) {
        sigsuspend(&old);
    }
    sigprocmask(SIG_SETMASK, &old, NULL);
}

static int run_once(const struct audio_paths *paths,
                    const struct asr_options *asr_opts, char **text,
                    char *err, size_t err_cap)
{
    struct sigaction sa;
    int action = 0;
    int rc;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    g_stop_requested = 0;

    rc = audio_toggle(paths, &action, err, err_cap);
    if (rc != AUDIO_OK) {
        return rc;
    }
    if (action != 1) {
        snprintf(err, err_cap,
                 "cannot start recording: another recording is active");
        return AUDIO_ERR_STATE;
    }
    wait_for_stop_signal();
    action = -1;
    rc = audio_toggle(paths, &action, err, err_cap);
    if (rc != AUDIO_OK) {
        return rc;
    }
    if (action != 0) {
        snprintf(err, err_cap, "cannot stop recording");
        return AUDIO_ERR_STATE;
    }
    return asr_transcribe_wav(paths->wav_path, asr_opts, text, err, err_cap);
}

int main(int argc, char **argv)
{
    struct cli_options opts;
    struct asr_options asr_opts;
    struct audio_paths paths;
    char err[2048] = "";
    char *text = NULL;
    char *parse_error = NULL;
    int rc;

    if (parse_args(argc, argv, &opts, &parse_error) != 0) {
        return usage_error(parse_error);
    }
    if (opts.show_help) {
        print_usage(stdout);
        return 0;
    }
    if (opts.show_version) {
        printf("ctinyasr %s\n", CTINYASR_VERSION);
        return 0;
    }

    memset(&asr_opts, 0, sizeof(asr_opts));
    asr_opts.language = opts.lang;

    if (opts.file != NULL) {
        rc = transcribe_file(opts.file, &asr_opts, &text, err, sizeof(err));
    } else {
        rc = audio_paths_init(&paths, err, sizeof(err));
        if (rc == AUDIO_OK && opts.once) {
            rc = run_once(&paths, &asr_opts, &text, err, sizeof(err));
        } else if (rc == AUDIO_OK) {
            int action = 0;

            rc = audio_toggle(&paths, &action, err, sizeof(err));
            if (rc == AUDIO_OK && action == 1) {
                return 0;
            }
            if (rc == AUDIO_OK) {
                rc = asr_transcribe_wav(paths.wav_path, &asr_opts, &text,
                                        err, sizeof(err));
            }
        }
    }
    if (rc != ASR_OK && rc != AUDIO_OK) {
        fprintf(stderr, "ctinyasr: %s\n",
                err[0] != '\0' ? err : "operation failed");
        free(text);
        return 1;
    }
    if (deliver_text(text, &opts, err, sizeof(err)) != 0) {
        fprintf(stderr, "ctinyasr: %s\n",
                err[0] != '\0' ? err : "cannot deliver text");
        free(text);
        return 1;
    }
    free(text);
    return 0;
}
