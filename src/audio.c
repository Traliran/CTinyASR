// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2027 Traliran

#include "audio.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_signal_seen = 0;

static void on_stop_signal(int sig)
{
    (void)sig;
    g_signal_seen = 1;
}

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

static int usable_dir(const char *dir)
{
    struct stat st;

    if (dir == NULL || dir[0] == '\0') {
        return 0;
    }
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return 0;
    }
    return access(dir, W_OK | X_OK) == 0;
}

int audio_paths_init(struct audio_paths *paths, char *err, size_t err_cap)
{
    const char *dir;
    unsigned long uid;
    int n;

    if (paths == NULL) {
        set_err(err, err_cap, "paths argument is NULL");
        return AUDIO_ERR_ARGS;
    }

    dir = getenv("CTINYASR_TMPDIR");
    if (!usable_dir(dir)) {
        dir = "/tmp";
    }
    if (!usable_dir(dir)) {
        dir = getenv("XDG_RUNTIME_DIR");
    }
    if (!usable_dir(dir)) {
        dir = getenv("TMPDIR");
    }
    if (!usable_dir(dir)) {
        set_err(err, err_cap, "no writable temporary directory");
        return AUDIO_ERR_ENV;
    }

    uid = (unsigned long)getuid();
    n = snprintf(paths->dir, sizeof(paths->dir), "%s", dir);
    if (n < 0 || (size_t)n >= sizeof(paths->dir)) {
        set_err(err, err_cap, "temporary directory path is too long");
        return AUDIO_ERR_ENV;
    }
    n = snprintf(paths->raw_path, sizeof(paths->raw_path),
                 "%s/ctinyasr-%lu.raw", dir, uid);
    if (n < 0 || (size_t)n >= sizeof(paths->raw_path)) {
        set_err(err, err_cap, "temporary path is too long");
        return AUDIO_ERR_ENV;
    }
    n = snprintf(paths->wav_path, sizeof(paths->wav_path),
                 "%s/ctinyasr-%lu.wav", dir, uid);
    if (n < 0 || (size_t)n >= sizeof(paths->wav_path)) {
        set_err(err, err_cap, "temporary path is too long");
        return AUDIO_ERR_ENV;
    }
    n = snprintf(paths->pid_path, sizeof(paths->pid_path),
                 "%s/ctinyasr-%lu.pid", dir, uid);
    if (n < 0 || (size_t)n >= sizeof(paths->pid_path)) {
        set_err(err, err_cap, "temporary path is too long");
        return AUDIO_ERR_ENV;
    }
    n = snprintf(paths->lock_path, sizeof(paths->lock_path),
                 "%s/ctinyasr-%lu.lock", dir, uid);
    if (n < 0 || (size_t)n >= sizeof(paths->lock_path)) {
        set_err(err, err_cap, "temporary path is too long");
        return AUDIO_ERR_ENV;
    }
    return AUDIO_OK;
}

static int command_exists(const char *name)
{
    const char *path_env;
    char *copy;
    char *save;
    char *part;
    char candidate[CTINYASR_PATH_MAX];
    int found = 0;

    if (name == NULL || name[0] == '\0') {
        return 0;
    }
    if (strchr(name, '/') != NULL) {
        return access(name, X_OK) == 0;
    }
    path_env = getenv("PATH");
    if (path_env == NULL || path_env[0] == '\0') {
        return 0;
    }
    copy = strdup(path_env);
    if (copy == NULL) {
        return 0;
    }
    save = NULL;
    for (part = strtok_r(copy, ":", &save); part != NULL;
         part = strtok_r(NULL, ":", &save)) {
        int n;

        if (part[0] == '\0') {
            continue;
        }
        n = snprintf(candidate, sizeof(candidate), "%s/%s", part, name);
        if (n < 0 || (size_t)n >= sizeof(candidate)) {
            continue;
        }
        if (access(candidate, X_OK) == 0) {
            found = 1;
            break;
        }
    }
    free(copy);
    return found;
}

static void sleep_ms(long ms)
{
    struct timespec req;
    struct timespec rem;

    req.tv_sec = ms / 1000;
    req.tv_nsec = (ms % 1000) * 1000000L;
    while (nanosleep(&req, &rem) != 0 && errno == EINTR) {
        req = rem;
    }
}

static int acquire_lock(int fd)
{
    struct flock fl;

    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;
    while (fcntl(fd, F_SETLKW, &fl) != 0) {
        if (errno != EINTR) {
            return -1;
        }
    }
    return 0;
}

static pid_t read_pid_file(const char *path)
{
    FILE *fp;
    long value;

    fp = fopen(path, "r");
    if (fp == NULL) {
        return -1;
    }
    if (fscanf(fp, "%ld", &value) != 1 || value <= 0) {
        fclose(fp);
        return -1;
    }
    fclose(fp);
    return (pid_t)value;
}

static int write_pid_file(const char *path, pid_t pid, char *err, size_t err_cap)
{
    char buf[64];
    int n;
    int fd;
    ssize_t written;

    n = snprintf(buf, sizeof(buf), "%ld\n", (long)pid);
    if (n < 0 || (size_t)n >= sizeof(buf)) {
        set_err(err, err_cap, "invalid PID value");
        return AUDIO_ERR_IO;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        set_err(err, err_cap, "cannot write PID file %s: %s", path,
                strerror(errno));
        return AUDIO_ERR_IO;
    }
    written = write(fd, buf, (size_t)n);
    if (written != (ssize_t)n) {
        set_err(err, err_cap, "cannot write PID file %s", path);
        close(fd);
        return AUDIO_ERR_IO;
    }
    close(fd);
    return AUDIO_OK;
}

static int process_alive(pid_t pid)
{
    if (pid <= 0) {
        return 0;
    }
    if (kill(pid, 0) == 0) {
        return 1;
    }
    return errno == EPERM;
}

static int choose_backend(char **argv, const char *raw_path,
                          char *err, size_t err_cap)
{
    const char *forced = getenv("CTINYASR_AUDIO_BACKEND");
    const char *chosen = NULL;

    if (forced != NULL && forced[0] != '\0' && strcmp(forced, "auto") != 0) {
        if (strcmp(forced, "pw-record") == 0 ||
            strcmp(forced, "parecord") == 0 ||
            strcmp(forced, "ffmpeg") == 0) {
            chosen = forced;
        } else {
            set_err(err, err_cap, "unknown audio backend: %s", forced);
            return AUDIO_ERR_ENV;
        }
        if (!command_exists(chosen)) {
            set_err(err, err_cap, "audio backend not found: %s", chosen);
            return AUDIO_ERR_BACKEND;
        }
    } else if (command_exists("pw-record")) {
        chosen = "pw-record";
    } else if (command_exists("parecord")) {
        chosen = "parecord";
    } else if (command_exists("ffmpeg")) {
        chosen = "ffmpeg";
    }

    if (chosen == NULL) {
        set_err(err, err_cap,
                "no audio capture backend found (need pw-record, parecord, or ffmpeg)");
        return AUDIO_ERR_BACKEND;
    }

    if (strcmp(chosen, "pw-record") == 0) {
        argv[0] = "pw-record";
        argv[1] = "--rate";
        argv[2] = "16000";
        argv[3] = "--channels";
        argv[4] = "1";
        argv[5] = "--format";
        argv[6] = "s16";
        argv[7] = "--raw";
        argv[8] = (char *)raw_path;
        argv[9] = NULL;
    } else if (strcmp(chosen, "parecord") == 0) {
        argv[0] = "parecord";
        argv[1] = "--record";
        argv[2] = "--rate=16000";
        argv[3] = "--channels=1";
        argv[4] = "--format=s16le";
        argv[5] = "--raw";
        argv[6] = (char *)raw_path;
        argv[7] = NULL;
    } else {
        argv[0] = "ffmpeg";
        argv[1] = "-hide_banner";
        argv[2] = "-loglevel";
        argv[3] = "error";
        argv[4] = "-y";
        argv[5] = "-f";
        argv[6] = "pulse";
        argv[7] = "-i";
        argv[8] = "default";
        argv[9] = "-ac";
        argv[10] = "1";
        argv[11] = "-ar";
        argv[12] = "16000";
        argv[13] = "-f";
        argv[14] = "s16le";
        argv[15] = (char *)raw_path;
        argv[16] = NULL;
    }
    return AUDIO_OK;
}

static int spawn_background(char *const argv[], pid_t *out_pid,
                            char *err, size_t err_cap)
{
    int pipe_fds[2];
    pid_t pid;
    int exec_errno = 0;
    ssize_t n;

    if (pipe(pipe_fds) != 0) {
        set_err(err, err_cap, "pipe failed: %s", strerror(errno));
        return AUDIO_ERR_IO;
    }
    if (fcntl(pipe_fds[1], F_SETFD, FD_CLOEXEC) != 0) {
        set_err(err, err_cap, "fcntl failed: %s", strerror(errno));
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return AUDIO_ERR_IO;
    }

    pid = fork();
    if (pid < 0) {
        set_err(err, err_cap, "fork failed: %s", strerror(errno));
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return AUDIO_ERR_IO;
    }
    if (pid == 0) {
        int null_fd;

        close(pipe_fds[0]);
        (void)setsid();
        null_fd = open("/dev/null", O_RDWR);
        if (null_fd >= 0) {
            (void)dup2(null_fd, STDIN_FILENO);
            (void)dup2(null_fd, STDOUT_FILENO);
            if (null_fd > STDERR_FILENO) {
                close(null_fd);
            }
        }
        execvp(argv[0], argv);
        exec_errno = errno;
        (void)write(pipe_fds[1], &exec_errno, sizeof(exec_errno));
        _exit(127);
    }

    close(pipe_fds[1]);
    do {
        n = read(pipe_fds[0], &exec_errno, sizeof(exec_errno));
    } while (n < 0 && errno == EINTR);
    close(pipe_fds[0]);

    if (n == (ssize_t)sizeof(exec_errno)) {
        int status;

        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        }
        set_err(err, err_cap, "cannot start %s: %s", argv[0],
                strerror(exec_errno));
        return AUDIO_ERR_BACKEND;
    }
    if (n < 0) {
        set_err(err, err_cap, "cannot communicate with capture process: %s",
                strerror(errno));
        return AUDIO_ERR_IO;
    }
    *out_pid = pid;
    return AUDIO_OK;
}

static int wait_for_exit(pid_t pid, int timeout_ms)
{
    int elapsed = 0;

    while (elapsed < timeout_ms) {
        int status;
        pid_t r = waitpid(pid, &status, WNOHANG);

        if (r == pid) {
            return 0;
        }
        if (r < 0 && errno == ECHILD) {
            if (kill(pid, 0) != 0 && errno == ESRCH) {
                return 0;
            }
        } else if (r < 0) {
            if (errno == ESRCH) {
                return 0;
            }
        }
        sleep_ms(10);
        elapsed += 10;
    }
    return -1;
}

static void put_le16(unsigned char *p, uint16_t v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
}

static void put_le32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static uint32_t get_le32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void make_wav_header(unsigned char header[44], uint32_t data_size)
{
    memset(header, 0, 44);
    memcpy(header, "RIFF", 4);
    put_le32(header + 4, 36u + data_size);
    memcpy(header + 8, "WAVE", 4);
    memcpy(header + 12, "fmt ", 4);
    put_le32(header + 16, 16u);
    put_le16(header + 20, 1u);
    put_le16(header + 22, (uint16_t)CTINYASR_CHANNELS);
    put_le32(header + 24, (uint32_t)CTINYASR_SAMPLE_RATE);
    put_le32(header + 28, (uint32_t)(CTINYASR_SAMPLE_RATE * CTINYASR_CHANNELS *
                                     (CTINYASR_BITS_PER_SAMPLE / 8)));
    put_le16(header + 32, (uint16_t)(CTINYASR_CHANNELS *
                                     (CTINYASR_BITS_PER_SAMPLE / 8)));
    put_le16(header + 34, (uint16_t)CTINYASR_BITS_PER_SAMPLE);
    memcpy(header + 36, "data", 4);
    put_le32(header + 40, data_size);
}

int audio_write_wav_from_pcm(FILE *pcm, const char *wav_path,
                             char *err, size_t err_cap)
{
    char tmp_path[CTINYASR_PATH_MAX];
    unsigned char header[44];
    unsigned char buffer[8192];
    uint64_t total = 0;
    FILE *out;
    int n;
    size_t got;

    if (pcm == NULL || wav_path == NULL || wav_path[0] == '\0') {
        set_err(err, err_cap, "invalid WAV output arguments");
        return AUDIO_ERR_ARGS;
    }
    n = snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", wav_path);
    if (n < 0 || (size_t)n >= sizeof(tmp_path)) {
        set_err(err, err_cap, "WAV path is too long");
        return AUDIO_ERR_ENV;
    }

    out = fopen(tmp_path, "wb");
    if (out == NULL) {
        set_err(err, err_cap, "cannot create %s: %s", tmp_path,
                strerror(errno));
        return AUDIO_ERR_IO;
    }
    memset(header, 0, sizeof(header));
    if (fwrite(header, 1, sizeof(header), out) != sizeof(header)) {
        set_err(err, err_cap, "cannot write WAV header: %s", strerror(errno));
        fclose(out);
        unlink(tmp_path);
        return AUDIO_ERR_IO;
    }
    while ((got = fread(buffer, 1, sizeof(buffer), pcm)) > 0) {
        if (fwrite(buffer, 1, got, out) != got) {
            set_err(err, err_cap, "cannot write WAV data: %s",
                    strerror(errno));
            fclose(out);
            unlink(tmp_path);
            return AUDIO_ERR_IO;
        }
        total += got;
        if (total > (uint64_t)UINT32_MAX - 36u) {
            set_err(err, err_cap, "PCM data is too large for WAV");
            fclose(out);
            unlink(tmp_path);
            return AUDIO_ERR_WAV;
        }
    }
    if (ferror(pcm)) {
        set_err(err, err_cap, "cannot read PCM input");
        fclose(out);
        unlink(tmp_path);
        return AUDIO_ERR_IO;
    }
    make_wav_header(header, (uint32_t)total);
    if (fseek(out, 0, SEEK_SET) != 0 ||
        fwrite(header, 1, sizeof(header), out) != sizeof(header) ||
        fflush(out) != 0) {
        set_err(err, err_cap, "cannot finalize WAV file: %s",
                strerror(errno));
        fclose(out);
        unlink(tmp_path);
        return AUDIO_ERR_IO;
    }
    if (fclose(out) != 0) {
        set_err(err, err_cap, "cannot close WAV file: %s", strerror(errno));
        unlink(tmp_path);
        return AUDIO_ERR_IO;
    }
    if (rename(tmp_path, wav_path) != 0) {
        set_err(err, err_cap, "cannot finalize WAV file %s: %s", wav_path,
                strerror(errno));
        unlink(tmp_path);
        return AUDIO_ERR_IO;
    }
    return AUDIO_OK;
}

int audio_validate_wav(const char *wav_path)
{
    FILE *fp;
    unsigned char riff[12];
    unsigned char chunk[8];
    int have_fmt = 0;
    int valid = 0;

    if (wav_path == NULL) {
        return AUDIO_ERR_ARGS;
    }
    fp = fopen(wav_path, "rb");
    if (fp == NULL) {
        return AUDIO_ERR_IO;
    }
    if (fread(riff, 1, sizeof(riff), fp) != sizeof(riff) ||
        memcmp(riff, "RIFF", 4) != 0 ||
        memcmp(riff + 8, "WAVE", 4) != 0) {
        fclose(fp);
        return AUDIO_ERR_WAV;
    }

    while (fread(chunk, 1, sizeof(chunk), fp) == sizeof(chunk)) {
        uint32_t size = get_le32(chunk + 4);

        if (memcmp(chunk, "fmt ", 4) == 0) {
            unsigned char fmt[16];
            unsigned int audio_format;
            unsigned int channels;
            unsigned long rate;
            unsigned long byte_rate;
            unsigned int block_align;
            unsigned int bits;
            long skip;

            if (size < 16 || fread(fmt, 1, sizeof(fmt), fp) != sizeof(fmt)) {
                break;
            }
            audio_format = (unsigned int)fmt[0] | ((unsigned int)fmt[1] << 8);
            channels = (unsigned int)fmt[2] | ((unsigned int)fmt[3] << 8);
            rate = get_le32(fmt + 4);
            byte_rate = get_le32(fmt + 8);
            block_align = (unsigned int)fmt[12] | ((unsigned int)fmt[13] << 8);
            bits = (unsigned int)fmt[14] | ((unsigned int)fmt[15] << 8);
            if (audio_format != 1 || channels != CTINYASR_CHANNELS ||
                rate != CTINYASR_SAMPLE_RATE ||
                byte_rate != CTINYASR_SAMPLE_RATE *
                                CTINYASR_CHANNELS *
                                (CTINYASR_BITS_PER_SAMPLE / 8) ||
                block_align != CTINYASR_CHANNELS *
                                   (CTINYASR_BITS_PER_SAMPLE / 8) ||
                bits != CTINYASR_BITS_PER_SAMPLE) {
                break;
            }
            have_fmt = 1;
            skip = (long)(size - 16u) + (long)(size & 1u);
            if (skip > 0 && fseek(fp, skip, SEEK_CUR) != 0) {
                break;
            }
        } else if (memcmp(chunk, "data", 4) == 0) {
            long data_pos;
            long file_size;

            if (!have_fmt) {
                break;
            }
            data_pos = ftell(fp);
            if (data_pos < 0 || fseek(fp, 0, SEEK_END) != 0) {
                break;
            }
            file_size = ftell(fp);
            if (file_size < data_pos ||
                (uint64_t)(file_size - data_pos) < (uint64_t)size) {
                break;
            }
            valid = 1;
            break;
        } else {
            long skip = (long)size + (long)(size & 1u);

            if (skip < 0 || fseek(fp, skip, SEEK_CUR) != 0) {
                break;
            }
        }
    }
    fclose(fp);
    return valid ? AUDIO_OK : AUDIO_ERR_WAV;
}

static int finalize_recording(const struct audio_paths *paths,
                              char *err, size_t err_cap)
{
    FILE *raw;
    int rc;

    raw = fopen(paths->raw_path, "rb");
    if (raw == NULL) {
        set_err(err, err_cap, "recording buffer is missing: %s",
                strerror(errno));
        return AUDIO_ERR_IO;
    }
    rc = audio_write_wav_from_pcm(raw, paths->wav_path, err, err_cap);
    fclose(raw);
    if (rc != AUDIO_OK) {
        return rc;
    }
    unlink(paths->raw_path);
    return AUDIO_OK;
}

static int stop_recording(const struct audio_paths *paths, pid_t pid,
                          char *err, size_t err_cap)
{
    struct sigaction sa;
    struct sigaction old_int;
    struct sigaction old_term;
    int status;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_stop_signal;
    sigemptyset(&sa.sa_mask);
    g_signal_seen = 0;
    (void)sigaction(SIGINT, &sa, &old_int);
    (void)sigaction(SIGTERM, &sa, &old_term);

    if (kill(pid, SIGTERM) != 0 && errno != ESRCH) {
        set_err(err, err_cap, "cannot stop recorder %ld: %s", (long)pid,
                strerror(errno));
        (void)sigaction(SIGINT, &old_int, NULL);
        (void)sigaction(SIGTERM, &old_term, NULL);
        return AUDIO_ERR_STATE;
    }
    if (wait_for_exit(pid, 2000) != 0) {
        (void)kill(pid, SIGKILL);
        (void)wait_for_exit(pid, 1000);
    }

    status = finalize_recording(paths, err, err_cap);
    unlink(paths->pid_path);

    (void)sigaction(SIGINT, &old_int, NULL);
    (void)sigaction(SIGTERM, &old_term, NULL);
    return status;
}

static int start_recording(const struct audio_paths *paths,
                           char *err, size_t err_cap)
{
    char *argv[18];
    pid_t pid;
    int rc;

    rc = choose_backend(argv, paths->raw_path, err, err_cap);
    if (rc != AUDIO_OK) {
        return rc;
    }
    unlink(paths->raw_path);
    rc = spawn_background(argv, &pid, err, err_cap);
    if (rc != AUDIO_OK) {
        return rc;
    }
    rc = write_pid_file(paths->pid_path, pid, err, err_cap);
    if (rc != AUDIO_OK) {
        (void)kill(pid, SIGTERM);
        (void)wait_for_exit(pid, 500);
        (void)kill(pid, SIGKILL);
        return rc;
    }
    return AUDIO_OK;
}

int audio_toggle(const struct audio_paths *paths, int *action,
                 char *err, size_t err_cap)
{
    int lock_fd;
    pid_t pid;
    int rc;

    if (paths == NULL || action == NULL) {
        set_err(err, err_cap, "invalid toggle arguments");
        return AUDIO_ERR_ARGS;
    }
    lock_fd = open(paths->lock_path, O_RDWR | O_CREAT, 0600);
    if (lock_fd < 0) {
        set_err(err, err_cap, "cannot open lock file %s: %s",
                paths->lock_path, strerror(errno));
        return AUDIO_ERR_IO;
    }
    if (acquire_lock(lock_fd) != 0) {
        set_err(err, err_cap, "cannot lock %s: %s", paths->lock_path,
                strerror(errno));
        close(lock_fd);
        return AUDIO_ERR_IO;
    }

    pid = read_pid_file(paths->pid_path);
    if (pid > 0 && process_alive(pid)) {
        rc = stop_recording(paths, pid, err, err_cap);
        if (rc == AUDIO_OK) {
            *action = 0;
        }
    } else {
        if (pid > 0 || access(paths->pid_path, F_OK) == 0) {
            unlink(paths->pid_path);
        }
        rc = start_recording(paths, err, err_cap);
        if (rc == AUDIO_OK) {
            *action = 1;
        }
    }

    close(lock_fd);
    return rc;
}

static int run_foreground(char *const argv[], char *err, size_t err_cap)
{
    pid_t pid = fork();
    int status;

    if (pid < 0) {
        set_err(err, err_cap, "fork failed: %s", strerror(errno));
        return AUDIO_ERR_IO;
    }
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            set_err(err, err_cap, "waitpid failed: %s", strerror(errno));
            return AUDIO_ERR_IO;
        }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        set_err(err, err_cap, "ffmpeg conversion failed");
        return AUDIO_ERR_BACKEND;
    }
    return AUDIO_OK;
}

int audio_prepare_input(const char *input, const struct audio_paths *paths,
                        int allow_ffmpeg, char *out_path, size_t out_cap,
                        char *err, size_t err_cap)
{
    char *argv[17];
    int n;
    int rc;

    if (input == NULL || input[0] == '\0' || paths == NULL ||
        out_path == NULL || out_cap == 0) {
        set_err(err, err_cap, "invalid input arguments");
        return AUDIO_ERR_ARGS;
    }

    if (strcmp(input, "-") == 0) {
        rc = audio_write_wav_from_pcm(stdin, paths->wav_path, err, err_cap);
        if (rc != AUDIO_OK) {
            return rc;
        }
        n = snprintf(out_path, out_cap, "%s", paths->wav_path);
        if (n < 0 || (size_t)n >= out_cap) {
            set_err(err, err_cap, "output path is too long");
            return AUDIO_ERR_ENV;
        }
        return AUDIO_OK;
    }

    if (audio_validate_wav(input) == AUDIO_OK) {
        n = snprintf(out_path, out_cap, "%s", input);
        if (n < 0 || (size_t)n >= out_cap) {
            set_err(err, err_cap, "output path is too long");
            return AUDIO_ERR_ENV;
        }
        return AUDIO_OK;
    }

    if (!allow_ffmpeg) {
        set_err(err, err_cap,
                "input is not a 16 kHz mono s16le WAV file");
        return AUDIO_ERR_WAV;
    }
    if (!command_exists("ffmpeg")) {
        set_err(err, err_cap,
                "input is not a 16 kHz mono s16le WAV file and ffmpeg is not installed");
        return AUDIO_ERR_BACKEND;
    }

    argv[0] = "ffmpeg";
    argv[1] = "-hide_banner";
    argv[2] = "-loglevel";
    argv[3] = "error";
    argv[4] = "-y";
    argv[5] = "-i";
    argv[6] = (char *)input;
    argv[7] = "-ac";
    argv[8] = "1";
    argv[9] = "-ar";
    argv[10] = "16000";
    argv[11] = "-c:a";
    argv[12] = "pcm_s16le";
    argv[13] = "-f";
    argv[14] = "wav";
    argv[15] = (char *)paths->wav_path;
    argv[16] = NULL;
    rc = run_foreground(argv, err, err_cap);
    if (rc != AUDIO_OK) {
        return rc;
    }
    if (audio_validate_wav(paths->wav_path) != AUDIO_OK) {
        set_err(err, err_cap, "ffmpeg produced an unsupported WAV file");
        return AUDIO_ERR_WAV;
    }
    n = snprintf(out_path, out_cap, "%s", paths->wav_path);
    if (n < 0 || (size_t)n >= out_cap) {
        set_err(err, err_cap, "output path is too long");
        return AUDIO_ERR_ENV;
    }
    return AUDIO_OK;
}
