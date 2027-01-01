#include "asr.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

static void test_conversion(void)
{
    const unsigned char bytes[] = {
        0x00, 0x00, /* 0 */
        0xff, 0x7f, /* 32767 */
        0x00, 0x80, /* -32768 */
        0x00, 0x40, /* 16384 */
        0x00, 0xc0  /* -16384 */
    };
    float out[5] = { 0 };
    size_t n = asr_convert_s16le_to_f32(bytes, sizeof(bytes), out);

    CHECK(n == 5);
    CHECK(out[0] == 0.0f);
    CHECK(fabsf(out[1] - (32767.0f / 32768.0f)) < 1e-6f);
    CHECK(out[2] == -1.0f);
    CHECK(out[3] == 0.5f);
    CHECK(out[4] == -0.5f);
}

static void test_json_words(void)
{
    char err[256] = "";
    char *text = NULL;
    int first = 1;
    const char *words1 =
        "[{\"text\":\"hi\\t\\\"\\\\\\n\",\"start\":0.00,\"end\":0.10,"
        "\"join\":false},{\"text\":\"!\",\"start\":0.10,\"end\":0.20,"
        "\"join\":true}]";
    const char *words2 =
        "[{\"text\":\"\\u041f\\u0440\\u0438\\u0432\\u0435\\u0442\","
        "\"join\":false},{\"text\":\" \\ud83d\\ude00\",\"join\":true}]";

    CHECK(asr_append_words_json(words1, &text, &first, err, sizeof(err)) ==
          ASR_OK);
    CHECK(text != NULL);
    CHECK(first == 0);
    if (text != NULL) {
        CHECK(strcmp(text, "hi\t\"\\\n!") == 0);
    }
    CHECK(asr_append_words_json(words2, &text, &first, err, sizeof(err)) ==
          ASR_OK);
    if (text != NULL) {
        CHECK(strstr(text, " Привет \xf0\x9f\x98\x80") != NULL);
    }
    CHECK(asr_append_words_json("[]", &text, &first, err, sizeof(err)) ==
          ASR_OK);
    {
        char *before = text;
        CHECK(asr_append_words_json("{bad", &text, &first, err, sizeof(err)) ==
              ASR_ERR_ENGINE);
        CHECK(text == before);
        CHECK(err[0] != '\0');
    }
    free(text);
}

static void put_le16(unsigned char *p, unsigned short v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
}

static void put_le32(unsigned char *p, unsigned int v)
{
    p[0] = (unsigned char)(v & 0xffu);
    p[1] = (unsigned char)((v >> 8) & 0xffu);
    p[2] = (unsigned char)((v >> 16) & 0xffu);
    p[3] = (unsigned char)((v >> 24) & 0xffu);
}

static int write_silence_wav(const char *path, size_t samples)
{
    unsigned char header[44];
    FILE *fp = fopen(path, "wb");
    unsigned char zeros[320];
    size_t left = samples;
    unsigned int data_size = (unsigned int)(samples * 2u);

    if (fp == NULL) {
        return -1;
    }
    memset(header, 0, sizeof(header));
    memset(zeros, 0, sizeof(zeros));
    memcpy(header, "RIFF", 4);
    put_le32(header + 4, 36u + data_size);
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
    put_le32(header + 40, data_size);
    if (fwrite(header, 1, sizeof(header), fp) != sizeof(header)) {
        fclose(fp);
        return -1;
    }
    while (left > 0) {
        size_t n = left > 160u ? 160u : left;
        if (fwrite(zeros, 2, n, fp) != n) {
            fclose(fp);
            return -1;
        }
        left -= n;
    }
    return fclose(fp) != 0 ? -1 : 0;
}

static void test_embedded_wav(const char *dir)
{
    char path[512];
    char err[512] = "";
    char *text = NULL;
    int rc;

    snprintf(path, sizeof(path), "%s/silence.wav", dir);
    CHECK(write_silence_wav(path, 1600) == 0);
    rc = asr_transcribe_wav(path, NULL, &text, err, sizeof(err));
    if (rc != ASR_OK) {
        fprintf(stderr, "transcribe error: %s\n", err);
    }
    CHECK(rc == ASR_OK);
    CHECK(text != NULL);
    if (text != NULL) {
        CHECK(strlen(text) == 0);
    }
    free(text);
    unlink(path);
}

static void test_errors(void)
{
    char err[256] = "";
    char *text = NULL;
    struct asr_options opts;
    struct asr_models *models = NULL;
    int rc;

    memset(&opts, 0, sizeof(opts));
    opts.model_path = "/nonexistent/ctinyasr-model.tzf";
    rc = asr_models_load(&opts, &models, err, sizeof(err));
    CHECK(rc == ASR_ERR_IO);
    CHECK(models == NULL);
    CHECK(err[0] != '\0');

    err[0] = '\0';
    rc = asr_transcribe_wav("/nonexistent/file.wav", NULL, &text, err,
                            sizeof(err));
    CHECK(rc == ASR_ERR_IO);
    CHECK(text == NULL);
    CHECK(err[0] != '\0');
}

int main(void)
{
    char dir[] = "/tmp/ctinyasr-asr-test-XXXXXX";

    if (mkdtemp(dir) == NULL) {
        perror("mkdtemp");
        return 1;
    }
    unsetenv("CTINYASR_MODEL");
    unsetenv("CTINYASR_VAD");
    unsetenv("CTINYASR_TINYLID");
    unsetenv("CTINYASR_LANG");

    test_conversion();
    test_json_words();
    test_errors();
    test_embedded_wav(dir);

    rmdir(dir);
    if (g_failures == 0) {
        printf("all asr tests passed\n");
        return 0;
    }
    fprintf(stderr, "%d asr test(s) failed\n", g_failures);
    return 1;
}
