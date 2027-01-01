#include "audio.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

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

static void cleanup_paths(const struct audio_paths *p)
{
    unlink(p->raw_path);
    unlink(p->wav_path);
    unlink(p->pid_path);
    unlink(p->lock_path);

    {
        char tmp[CTINYASR_PATH_MAX];
        snprintf(tmp, sizeof(tmp), "%s.tmp", p->wav_path);
        unlink(tmp);
    }
}

static int write_bytes(const char *path, const void *data, size_t len)
{
    FILE *fp = fopen(path, "wb");

    if (fp == NULL) {
        return -1;
    }
    if (fwrite(data, 1, len, fp) != len) {
        fclose(fp);
        return -1;
    }
    return fclose(fp) != 0 ? -1 : 0;
}

static void test_toggle_cycle(const struct audio_paths *p)
{
    char err[256];
    int action = -1;
    FILE *fp;
    long pid = -1;
    struct stat st;

    cleanup_paths(p);
    memset(err, 0, sizeof(err));
    CHECK(audio_toggle(p, &action, err, sizeof(err)) == AUDIO_OK);
    CHECK(action == 1);
    CHECK(access(p->pid_path, F_OK) == 0);
    fp = fopen(p->pid_path, "r");
    CHECK(fp != NULL);
    if (fp != NULL) {
        CHECK(fscanf(fp, "%ld", &pid) == 1);
        fclose(fp);
    }
    CHECK(pid > 0);
    sleep_ms(80);

    action = -1;
    CHECK(audio_toggle(p, &action, err, sizeof(err)) == AUDIO_OK);
    CHECK(action == 0);
    CHECK(access(p->pid_path, F_OK) != 0);
    CHECK(access(p->raw_path, F_OK) != 0);
    CHECK(stat(p->wav_path, &st) == 0);
    CHECK(st.st_size > 44);
    CHECK(audio_validate_wav(p->wav_path) == AUDIO_OK);
}

static void test_stale_lock(const struct audio_paths *p)
{
    char err[256];
    int action = -1;
    pid_t dead;
    int status;
    FILE *fp;
    long new_pid = -1;
    char buf[32];
    int n;

    cleanup_paths(p);
    dead = fork();
    CHECK(dead >= 0);
    if (dead == 0) {
        _exit(0);
    }
    while (waitpid(dead, &status, 0) < 0 && errno == EINTR) {
    }
    n = snprintf(buf, sizeof(buf), "%ld\n", (long)dead);
    CHECK(write_bytes(p->pid_path, buf, (size_t)n) == 0);

    CHECK(audio_toggle(p, &action, err, sizeof(err)) == AUDIO_OK);
    CHECK(action == 1);
    fp = fopen(p->pid_path, "r");
    CHECK(fp != NULL);
    if (fp != NULL) {
        CHECK(fscanf(fp, "%ld", &new_pid) == 1);
        fclose(fp);
    }
    CHECK(new_pid > 0 && new_pid != (long)dead);
    sleep_ms(50);

    action = -1;
    CHECK(audio_toggle(p, &action, err, sizeof(err)) == AUDIO_OK);
    CHECK(action == 0);
    CHECK(audio_validate_wav(p->wav_path) == AUDIO_OK);
}

static void test_wav_io(const struct audio_paths *p)
{
    char err[256];
    unsigned char raw[6] = { 1, 0, 2, 0, 3, 0 };
    unsigned char header[44];
    FILE *fp;
    struct stat st;
    char out[CTINYASR_PATH_MAX];

    cleanup_paths(p);
    {
        char raw_path[CTINYASR_PATH_MAX];
        snprintf(raw_path, sizeof(raw_path), "%s.rawtest", p->wav_path);
        CHECK(write_bytes(raw_path, raw, sizeof(raw)) == 0);
        fp = fopen(raw_path, "rb");
        CHECK(fp != NULL);
        if (fp != NULL) {
            CHECK(audio_write_wav_from_pcm(fp, p->wav_path, err,
                                           sizeof(err)) == AUDIO_OK);
            fclose(fp);
        }
        unlink(raw_path);
    }
    CHECK(audio_validate_wav(p->wav_path) == AUDIO_OK);
    CHECK(stat(p->wav_path, &st) == 0 && st.st_size == 50);
    fp = fopen(p->wav_path, "rb");
    CHECK(fp != NULL);
    if (fp != NULL) {
        CHECK(fread(header, 1, sizeof(header), fp) == sizeof(header));
        fclose(fp);
        CHECK(memcmp(header, "RIFF", 4) == 0);
        CHECK(memcmp(header + 8, "WAVE", 4) == 0);
        CHECK(header[24] == 0x80 && header[25] == 0x3e);
        CHECK(header[40] == 6 && header[41] == 0);
    }

    /* Direct WAV input is accepted without copying. */
    CHECK(audio_prepare_input(p->wav_path, p, 0, out, sizeof(out), err,
                              sizeof(err)) == AUDIO_OK);
    CHECK(strcmp(out, p->wav_path) == 0);

    /* Raw stdin input is wrapped into a WAV buffer. */
    {
        char stdin_raw[CTINYASR_PATH_MAX];
        snprintf(stdin_raw, sizeof(stdin_raw), "%s.stdin", p->wav_path);
        CHECK(write_bytes(stdin_raw, raw, sizeof(raw)) == 0);
        CHECK(freopen(stdin_raw, "rb", stdin) != NULL);
        unlink(p->wav_path);
        CHECK(audio_prepare_input("-", p, 0, out, sizeof(out), err,
                                  sizeof(err)) == AUDIO_OK);
        CHECK(strcmp(out, p->wav_path) == 0);
        CHECK(audio_validate_wav(p->wav_path) == AUDIO_OK);
        unlink(stdin_raw);
    }
}

static void test_ffmpeg_input(const struct audio_paths *p)
{
    char err[256];
    char garbage_path[CTINYASR_PATH_MAX];
    char out[CTINYASR_PATH_MAX];
    const unsigned char garbage[8] = { 'n', 'o', 't', 'w', 'a', 'v', '!', '!' };

    cleanup_paths(p);
    snprintf(garbage_path, sizeof(garbage_path), "%s.input", p->wav_path);
    CHECK(write_bytes(garbage_path, garbage, sizeof(garbage)) == 0);
    CHECK(audio_prepare_input(garbage_path, p, 0, out, sizeof(out), err,
                              sizeof(err)) == AUDIO_ERR_WAV);
    CHECK(audio_prepare_input(garbage_path, p, 1, out, sizeof(out), err,
                              sizeof(err)) == AUDIO_OK);
    CHECK(strcmp(out, p->wav_path) == 0);
    CHECK(audio_validate_wav(p->wav_path) == AUDIO_OK);
    unlink(garbage_path);
}

int main(void)
{
    char root[] = "/tmp/ctinyasr-test-XXXXXX";
    char fakebin[CTINYASR_PATH_MAX];
    char cwd[CTINYASR_PATH_MAX];
    struct audio_paths p;
    char err[256];

    if (mkdtemp(root) == NULL) {
        perror("mkdtemp");
        return 1;
    }
    if (getcwd(cwd, sizeof(cwd)) == NULL) {
        perror("getcwd");
        return 1;
    }
    snprintf(fakebin, sizeof(fakebin), "%s/build/fakebin", cwd);
    setenv("CTINYASR_TMPDIR", root, 1);
    unsetenv("CTINYASR_AUDIO_BACKEND");
    setenv("PATH", fakebin, 1);

    CHECK(audio_paths_init(&p, err, sizeof(err)) == AUDIO_OK);
    CHECK(strncmp(p.dir, root, strlen(root)) == 0);

    test_toggle_cycle(&p);
    test_stale_lock(&p);
    test_wav_io(&p);
    test_ffmpeg_input(&p);

    cleanup_paths(&p);
    rmdir(root);

    if (g_failures == 0) {
        printf("all audio tests passed\n");
        return 0;
    }
    fprintf(stderr, "%d audio test(s) failed\n", g_failures);
    return 1;
}
