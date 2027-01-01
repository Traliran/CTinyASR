#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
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

static int write_fake_wav(const char *path)
{
    unsigned char header[44];
    unsigned char data[4] = { 0x01, 0x00, 0x02, 0x00 };
    FILE *out = fopen(path, "wb");

    if (out == NULL) {
        return 1;
    }
    memset(header, 0, sizeof(header));
    memcpy(header, "RIFF", 4);
    put_le32(header + 4, 36u + sizeof(data));
    memcpy(header + 8, "WAVE", 4);
    memcpy(header + 12, "fmt ", 4);
    put_le32(header + 16, 16u);
    put_le16(header + 20, 1u);
    put_le16(header + 22, 1u);
    put_le32(header + 24, 16000u);
    put_le32(header + 28, 32000u);
    put_le16(header + 32, 2u);
    put_le16(header + 34, 16u);
    memcpy(header + 36, "data", 4);
    put_le32(header + 40, (uint32_t)sizeof(data));
    if (fwrite(header, 1, sizeof(header), out) != sizeof(header) ||
        fwrite(data, 1, sizeof(data), out) != sizeof(data)) {
        fclose(out);
        return 1;
    }
    return fclose(out) != 0;
}

int main(int argc, char **argv)
{
    const char *base;

    if (argc < 1 || argv[0] == NULL) {
        return 2;
    }
    base = strrchr(argv[0], '/');
    base = base == NULL ? argv[0] : base + 1;

    if (strcmp(base, "ffmpeg") == 0) {
        if (argc < 2) {
            return 2;
        }
        return write_fake_wav(argv[argc - 1]);
    }

    {
        struct sigaction sa;
        const char *output;
        FILE *out;
        unsigned char chunk[320];
        struct timespec pause;
        size_t i;

        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_signal;
        sigemptyset(&sa.sa_mask);
        sigaction(SIGTERM, &sa, NULL);
        sigaction(SIGINT, &sa, NULL);

        if (argc < 2) {
            return 2;
        }
        output = argv[argc - 1];
        out = fopen(output, "wb");
        if (out == NULL) {
            return 1;
        }
        for (i = 0; i < sizeof(chunk); i += 2) {
            chunk[i] = (unsigned char)(i & 0xffu);
            chunk[i + 1] = 0;
        }
        pause.tv_sec = 0;
        pause.tv_nsec = 5000000L;
        while (!g_stop) {
            if (fwrite(chunk, 1, sizeof(chunk), out) != sizeof(chunk)) {
                fclose(out);
                return 1;
            }
            fflush(out);
            (void)nanosleep(&pause, NULL);
        }
        return fclose(out) != 0;
    }
}
