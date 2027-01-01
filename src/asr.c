// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2027 Traliran

#include "asr.h"
#include "audio.h"

#include "tinyasr.h"
#include "tinylid.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define LID_MAX_SECONDS 30
#define LID_MAX_SAMPLES ((size_t)CTINYASR_SAMPLE_RATE * LID_MAX_SECONDS)
#define LID_MAX_BYTES (LID_MAX_SAMPLES * 2u)
#define STREAM_CHUNK_BYTES 8192u

extern const unsigned char ctinyasr_embed_model_en_ru_uk[];
extern const unsigned char ctinyasr_embed_model_en_ru_uk_end[];
extern const unsigned char ctinyasr_embed_vad_silero[];
extern const unsigned char ctinyasr_embed_vad_silero_end[];
extern const unsigned char ctinyasr_embed_tinylid[];
extern const unsigned char ctinyasr_embed_tinylid_end[];

struct asr_models {
    tinyasr_models *tiny;
    TinylidModel *lid;
};

struct text_buffer {
    char *data;
    size_t len;
    size_t cap;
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

static int read_whole_file(const char *path, unsigned char **data,
                           size_t *len, char *err, size_t err_cap)
{
    FILE *fp;
    struct stat st;
    unsigned char *buf;
    size_t got;

    fp = fopen(path, "rb");
    if (fp == NULL) {
        set_err(err, err_cap, "cannot open %s: %s", path, strerror(errno));
        return ASR_ERR_IO;
    }
    if (fstat(fileno(fp), &st) != 0 || st.st_size < 0) {
        set_err(err, err_cap, "cannot stat %s: %s", path, strerror(errno));
        fclose(fp);
        return ASR_ERR_IO;
    }
    if ((uintmax_t)st.st_size > (uintmax_t)SIZE_MAX) {
        set_err(err, err_cap, "file is too large: %s", path);
        fclose(fp);
        return ASR_ERR_IO;
    }
    buf = malloc((size_t)st.st_size > 0 ? (size_t)st.st_size : 1u);
    if (buf == NULL) {
        set_err(err, err_cap, "out of memory reading %s", path);
        fclose(fp);
        return ASR_ERR_MEMORY;
    }
    got = fread(buf, 1, (size_t)st.st_size, fp);
    if (got != (size_t)st.st_size) {
        set_err(err, err_cap, "cannot read %s: %s", path, strerror(errno));
        free(buf);
        fclose(fp);
        return ASR_ERR_IO;
    }
    fclose(fp);
    *data = buf;
    *len = got;
    return ASR_OK;
}

static int get_resource(const char *opt_path, const char *env_name,
                        const unsigned char *embedded, const unsigned char *end,
                        unsigned char **data, size_t *len, int *owned,
                        char *err, size_t err_cap)
{
    const char *path = opt_path;

    if (path == NULL || path[0] == '\0') {
        path = getenv(env_name);
    }
    if (path != NULL && path[0] != '\0') {
        int rc = read_whole_file(path, data, len, err, err_cap);
        if (rc != ASR_OK) {
            return rc;
        }
        *owned = 1;
        return ASR_OK;
    }
    *data = (unsigned char *)embedded;
    *len = (size_t)(end - embedded);
    *owned = 0;
    if (*len == 0) {
        set_err(err, err_cap, "embedded resource is empty: %s", env_name);
        return ASR_ERR_MODEL;
    }
    return ASR_OK;
}

int asr_models_load(const struct asr_options *opts, struct asr_models **out,
                    char *err, size_t err_cap)
{
    unsigned char *model_data = NULL;
    unsigned char *vad_data = NULL;
    unsigned char *lid_data = NULL;
    size_t model_len = 0;
    size_t vad_len = 0;
    size_t lid_len = 0;
    int model_owned = 0;
    int vad_owned = 0;
    int lid_owned = 0;
    struct asr_models *models;
    int rc;

    if (out == NULL) {
        set_err(err, err_cap, "models output is NULL");
        return ASR_ERR_ARGS;
    }
    *out = NULL;

    rc = get_resource(opts != NULL ? opts->model_path : NULL,
                      "CTINYASR_MODEL", ctinyasr_embed_model_en_ru_uk,
                      ctinyasr_embed_model_en_ru_uk_end, &model_data,
                      &model_len, &model_owned, err, err_cap);
    if (rc != ASR_OK) {
        return rc;
    }
    rc = get_resource(opts != NULL ? opts->vad_path : NULL,
                      "CTINYASR_VAD", ctinyasr_embed_vad_silero,
                      ctinyasr_embed_vad_silero_end, &vad_data, &vad_len,
                      &vad_owned, err, err_cap);
    if (rc != ASR_OK) {
        if (model_owned) {
            free(model_data);
        }
        return rc;
    }
    rc = get_resource(opts != NULL ? opts->tinylid_path : NULL,
                      "CTINYASR_TINYLID", ctinyasr_embed_tinylid,
                      ctinyasr_embed_tinylid_end, &lid_data, &lid_len,
                      &lid_owned, err, err_cap);
    if (rc != ASR_OK) {
        if (model_owned) {
            free(model_data);
        }
        if (vad_owned) {
            free(vad_data);
        }
        return rc;
    }

    models = calloc(1, sizeof(*models));
    if (models == NULL) {
        set_err(err, err_cap, "out of memory");
        rc = ASR_ERR_MEMORY;
        goto fail;
    }
    if (err != NULL && err_cap > 0) {
        err[0] = '\0';
    }
    models->tiny = tinyasr_load(model_data, model_len, vad_data, vad_len,
                                err, err_cap);
    if (models->tiny == NULL) {
        if (err == NULL || err_cap == 0 || err[0] == '\0') {
            set_err(err, err_cap, "cannot load TinyASR model");
        }
        rc = ASR_ERR_MODEL;
        free(models);
        goto fail;
    }
    models->lid = tinylid_load(lid_data, lid_len);
    if (models->lid == NULL) {
        set_err(err, err_cap, "cannot load tinylid model");
        tinyasr_free(models->tiny);
        free(models);
        rc = ASR_ERR_MODEL;
        goto fail;
    }
    if (tinylid_set_vad(models->lid, vad_data, vad_len) != 0) {
        set_err(err, err_cap, "cannot initialize tinylid VAD");
        tinylid_free(models->lid);
        tinyasr_free(models->tiny);
        free(models);
        rc = ASR_ERR_MODEL;
        goto fail;
    }

    if (model_owned) {
        free(model_data);
    }
    if (vad_owned) {
        free(vad_data);
    }
    if (lid_owned) {
        free(lid_data);
    }
    *out = models;
    return ASR_OK;

fail:
    if (model_owned) {
        free(model_data);
    }
    if (vad_owned) {
        free(vad_data);
    }
    if (lid_owned) {
        free(lid_data);
    }
    return rc;
}

void asr_models_free(struct asr_models *models)
{
    if (models == NULL) {
        return;
    }
    if (models->lid != NULL) {
        tinylid_free(models->lid);
    }
    if (models->tiny != NULL) {
        tinyasr_free(models->tiny);
    }
    free(models);
}

size_t asr_convert_s16le_to_f32(const unsigned char *bytes, size_t byte_count,
                                float *out)
{
    size_t i;
    size_t count = byte_count / 2u;

    for (i = 0; i < count; i++) {
        int16_t sample = (int16_t)((uint16_t)bytes[i * 2u] |
                                   ((uint16_t)bytes[i * 2u + 1u] << 8));
        float value = (float)sample / 32768.0f;

        if (value > 1.0f) {
            value = 1.0f;
        } else if (value < -1.0f) {
            value = -1.0f;
        }
        out[i] = value;
    }
    return count;
}

static int text_reserve(struct text_buffer *buf, size_t extra,
                        char *err, size_t err_cap)
{
    size_t need = buf->len + extra + 1u;
    size_t new_cap;
    char *new_data;

    if (need <= buf->cap) {
        return ASR_OK;
    }
    new_cap = buf->cap == 0 ? 128u : buf->cap;
    while (new_cap < need) {
        if (new_cap > SIZE_MAX / 2u) {
            set_err(err, err_cap, "transcript is too long");
            return ASR_ERR_MEMORY;
        }
        new_cap *= 2u;
    }
    new_data = realloc(buf->data, new_cap);
    if (new_data == NULL) {
        set_err(err, err_cap, "out of memory");
        return ASR_ERR_MEMORY;
    }
    buf->data = new_data;
    buf->cap = new_cap;
    return ASR_OK;
}

static int text_append(struct text_buffer *buf, const char *s, size_t len,
                       char *err, size_t err_cap)
{
    int rc = text_reserve(buf, len, err, err_cap);

    if (rc != ASR_OK) {
        return rc;
    }
    memcpy(buf->data + buf->len, s, len);
    buf->len += len;
    buf->data[buf->len] = '\0';
    return ASR_OK;
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static int parse_hex4(const char **pp, unsigned int *out)
{
    const char *p = *pp;
    unsigned int v = 0;
    int i;

    for (i = 0; i < 4; i++) {
        int h = hex_value(p[i]);

        if (h < 0) {
            return -1;
        }
        v = (v << 4) | (unsigned int)h;
    }
    *pp = p + 4;
    *out = v;
    return 0;
}

static int append_utf8(struct text_buffer *buf, unsigned int cp,
                       char *err, size_t err_cap)
{
    char out[4];
    size_t n;

    if (cp <= 0x7fu) {
        out[0] = (char)cp;
        n = 1;
    } else if (cp <= 0x7ffu) {
        out[0] = (char)(0xc0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3fu));
        n = 2;
    } else if (cp <= 0xffffu) {
        out[0] = (char)(0xe0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3fu));
        out[2] = (char)(0x80u | (cp & 0x3fu));
        n = 3;
    } else if (cp <= 0x10ffffu) {
        out[0] = (char)(0xf0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3fu));
        out[3] = (char)(0x80u | (cp & 0x3fu));
        n = 4;
    } else {
        return -1;
    }
    return text_append(buf, out, n, err, err_cap);
}

static int parse_json_string(const char **pp, struct text_buffer *out,
                             char *err, size_t err_cap)
{
    const char *p = *pp;

    if (*p != '"') {
        set_err(err, err_cap, "malformed TinyASR JSON: expected string");
        return ASR_ERR_ENGINE;
    }
    p++;
    while (*p != '\0' && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        int rc;

        if (c != '\\') {
            if (c < 0x20u) {
                set_err(err, err_cap, "malformed TinyASR JSON string");
                return ASR_ERR_ENGINE;
            }
            rc = text_append(out, (const char *)&c, 1, err, err_cap);
            if (rc != ASR_OK) {
                return rc;
            }
            continue;
        }
        if (*p == '\0') {
            break;
        }
        c = (unsigned char)*p++;
        switch (c) {
        case '"':
        case '\\':
        case '/':
            rc = text_append(out, (const char *)&c, 1, err, err_cap);
            break;
        case 'b':
            rc = text_append(out, "\b", 1, err, err_cap);
            break;
        case 'f':
            rc = text_append(out, "\f", 1, err, err_cap);
            break;
        case 'n':
            rc = text_append(out, "\n", 1, err, err_cap);
            break;
        case 'r':
            rc = text_append(out, "\r", 1, err, err_cap);
            break;
        case 't':
            rc = text_append(out, "\t", 1, err, err_cap);
            break;
        case 'u': {
            unsigned int cp;
            unsigned int low;

            if (parse_hex4(&p, &cp) != 0) {
                set_err(err, err_cap, "malformed TinyASR JSON unicode escape");
                return ASR_ERR_ENGINE;
            }
            if (cp >= 0xd800u && cp <= 0xdbffu) {
                const char *lowp = p + 2;

                if (p[0] != '\\' || p[1] != 'u' ||
                    parse_hex4(&lowp, &low) != 0 ||
                    low < 0xdc00u || low > 0xdfffu) {
                    set_err(err, err_cap,
                            "malformed TinyASR JSON surrogate pair");
                    return ASR_ERR_ENGINE;
                }
                p = lowp;
                cp = 0x10000u + ((cp - 0xd800u) << 10) + (low - 0xdc00u);
            } else if (cp >= 0xdc00u && cp <= 0xdfffu) {
                set_err(err, err_cap, "malformed TinyASR JSON surrogate pair");
                return ASR_ERR_ENGINE;
            }
            rc = append_utf8(out, cp, err, err_cap);
            break;
        }
        default:
            set_err(err, err_cap, "malformed TinyASR JSON escape");
            return ASR_ERR_ENGINE;
        }
        if (rc != ASR_OK) {
            return rc;
        }
    }
    if (*p != '"') {
        set_err(err, err_cap, "unterminated TinyASR JSON string");
        return ASR_ERR_ENGINE;
    }
    *pp = p + 1;
    return ASR_OK;
}

static void skip_ws(const char **pp)
{
    while (**pp == ' ' || **pp == '\t' || **pp == '\n' || **pp == '\r') {
        (*pp)++;
    }
}

static int skip_json_value(const char **pp, char *err, size_t err_cap);

static int skip_json_array_or_object(const char **pp, char open, char close,
                                     char *err, size_t err_cap)
{
    const char *p = *pp;

    if (*p != open) {
        return -1;
    }
    p++;
    skip_ws(&p);
    if (*p == close) {
        *pp = p + 1;
        return 0;
    }
    for (;;) {
        skip_ws(&p);
        if (open == '{') {
            struct text_buffer key = { 0 };
            int rc = parse_json_string(&p, &key, err, err_cap);

            free(key.data);
            if (rc != ASR_OK) {
                return -1;
            }
            skip_ws(&p);
            if (*p != ':') {
                return -1;
            }
            p++;
            skip_ws(&p);
        }
        if (skip_json_value(&p, err, err_cap) != 0) {
            return -1;
        }
        skip_ws(&p);
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == close) {
            *pp = p + 1;
            return 0;
        }
        return -1;
    }
}

static int skip_json_value(const char **pp, char *err, size_t err_cap)
{
    const char *p = *pp;

    skip_ws(&p);
    if (*p == '"') {
        struct text_buffer scratch = { 0 };
        int rc = parse_json_string(&p, &scratch, err, err_cap);

        free(scratch.data);
        if (rc != ASR_OK) {
            return -1;
        }
        *pp = p;
        return 0;
    }
    if (*p == '[' || *p == '{') {
        char close = *p == '[' ? ']' : '}';
        if (skip_json_array_or_object(&p, *p, close, err, err_cap) != 0) {
            return -1;
        }
        *pp = p;
        return 0;
    }
    if (strncmp(p, "true", 4) == 0) {
        *pp = p + 4;
        return 0;
    }
    if (strncmp(p, "false", 5) == 0) {
        *pp = p + 5;
        return 0;
    }
    if (strncmp(p, "null", 4) == 0) {
        *pp = p + 4;
        return 0;
    }
    if (*p == '-' || (*p >= '0' && *p <= '9')) {
        p++;
        while ((*p >= '0' && *p <= '9') || *p == '.' || *p == 'e' ||
               *p == 'E' || *p == '+' || *p == '-') {
            p++;
        }
        *pp = p;
        return 0;
    }
    set_err(err, err_cap, "malformed TinyASR JSON value");
    return -1;
}

int asr_append_words_json(const char *json, char **text, int *first_word,
                          char *err, size_t err_cap)
{
    const char *p = json;
    struct text_buffer buf;
    int rc = ASR_OK;

    if (json == NULL || text == NULL || first_word == NULL) {
        set_err(err, err_cap, "invalid JSON append arguments");
        return ASR_ERR_ARGS;
    }
    buf.data = *text;
    buf.len = *text != NULL ? strlen(*text) : 0;
    buf.cap = buf.len + 1u;

    skip_ws(&p);
    if (*p != '[') {
        set_err(err, err_cap, "malformed TinyASR JSON: expected array");
        return ASR_ERR_ENGINE;
    }
    p++;
    skip_ws(&p);
    if (*p == ']') {
        p++;
        skip_ws(&p);
        if (*p != '\0') {
            set_err(err, err_cap, "malformed TinyASR JSON tail");
            return ASR_ERR_ENGINE;
        }
        return ASR_OK;
    }

    for (;;) {
        struct text_buffer word = { 0 };
        int join = 0;
        int have_text = 0;

        skip_ws(&p);
        if (*p != '{') {
            set_err(err, err_cap, "malformed TinyASR JSON word");
            rc = ASR_ERR_ENGINE;
            free(word.data);
            break;
        }
        p++;
        skip_ws(&p);
        if (*p == '}') {
            set_err(err, err_cap, "malformed TinyASR JSON word object");
            rc = ASR_ERR_ENGINE;
            free(word.data);
            break;
        }
        for (;;) {
            char key[32];
            const char *key_start;
            size_t key_len;
            struct text_buffer keybuf = { 0 };

            skip_ws(&p);
            if (parse_json_string(&p, &keybuf, err, err_cap) != ASR_OK) {
                free(keybuf.data);
                rc = ASR_ERR_ENGINE;
                break;
            }
            key_start = keybuf.data != NULL ? keybuf.data : "";
            key_len = keybuf.len < sizeof(key) - 1u ? keybuf.len
                                                    : sizeof(key) - 1u;
            memcpy(key, key_start, key_len);
            key[key_len] = '\0';
            free(keybuf.data);

            skip_ws(&p);
            if (*p != ':') {
                set_err(err, err_cap, "malformed TinyASR JSON object");
                rc = ASR_ERR_ENGINE;
                break;
            }
            p++;
            skip_ws(&p);
            if (strcmp(key, "text") == 0) {
                free(word.data);
                memset(&word, 0, sizeof(word));
                if (parse_json_string(&p, &word, err, err_cap) != ASR_OK) {
                    rc = ASR_ERR_ENGINE;
                    break;
                }
                have_text = 1;
            } else if (strcmp(key, "join") == 0) {
                if (strncmp(p, "true", 4) == 0) {
                    join = 1;
                    p += 4;
                } else if (strncmp(p, "false", 5) == 0) {
                    join = 0;
                    p += 5;
                } else {
                    set_err(err, err_cap, "malformed TinyASR JSON join flag");
                    rc = ASR_ERR_ENGINE;
                    break;
                }
            } else {
                if (skip_json_value(&p, err, err_cap) != 0) {
                    rc = ASR_ERR_ENGINE;
                    break;
                }
            }
            skip_ws(&p);
            if (*p == ',') {
                p++;
                continue;
            }
            if (*p == '}') {
                p++;
                break;
            }
            set_err(err, err_cap, "malformed TinyASR JSON object end");
            rc = ASR_ERR_ENGINE;
            break;
        }
        if (rc != ASR_OK) {
            free(word.data);
            break;
        }
        if (!have_text) {
            set_err(err, err_cap, "TinyASR JSON word has no text");
            rc = ASR_ERR_ENGINE;
            free(word.data);
            break;
        }
        if (*first_word == 0 && join == 0) {
            rc = text_append(&buf, " ", 1, err, err_cap);
            if (rc != ASR_OK) {
                free(word.data);
                break;
            }
        }
        if (word.len > 0) {
            rc = text_append(&buf, word.data, word.len, err, err_cap);
            if (rc != ASR_OK) {
                free(word.data);
                break;
            }
        }
        *first_word = 0;
        free(word.data);

        skip_ws(&p);
        if (*p == ',') {
            p++;
            continue;
        }
        if (*p == ']') {
            p++;
            break;
        }
        set_err(err, err_cap, "malformed TinyASR JSON array end");
        rc = ASR_ERR_ENGINE;
        break;
    }

    if (rc == ASR_OK) {
        skip_ws(&p);
        if (*p != '\0') {
            set_err(err, err_cap, "malformed TinyASR JSON trailing data");
            rc = ASR_ERR_ENGINE;
        }
    }
    if (rc == ASR_OK) {
        if (buf.data == NULL) {
            buf.data = malloc(1);
            if (buf.data == NULL) {
                set_err(err, err_cap, "out of memory");
                return ASR_ERR_MEMORY;
            }
            buf.data[0] = '\0';
        }
        *text = buf.data;
    }
    return rc;
}

static void drain_file(tinyasr_file *file, struct text_buffer *text,
                       int *first_word, char *err, size_t err_cap, int *rc)
{
    const char *json;

    if (*rc != ASR_OK) {
        return;
    }
    for (;;) {
        json = tinyasr_file_next(file);
        if (json == NULL) {
            break;
        }
        {
            char *tmp = text->data;
            int fw = *first_word;
            int r = asr_append_words_json(json, &tmp, &fw, err, err_cap);

            if (r != ASR_OK) {
                *rc = r;
                return;
            }
            text->data = tmp;
            text->len = tmp != NULL ? strlen(tmp) : 0;
            text->cap = text->len + 1u;
            *first_word = fw;
        }
    }
}

static int transcribe_stream(FILE *in, size_t max_bytes,
                             const struct asr_options *opts, char **text_out,
                             char *err, size_t err_cap)
{
    struct asr_models *models = NULL;
    struct text_buffer text = { 0 };
    unsigned char *bytes = NULL;
    float *lid_samples = NULL;
    float *chunk = NULL;
    size_t lid_bytes = LID_MAX_BYTES;
    size_t lid_n;
    size_t remaining = max_bytes;
    int first_word = 1;
    int rc;
    int eof = 0;
    char lang[64];
    const char *override_lang;
    tinyasr_file *file = NULL;

    if (in == NULL || text_out == NULL) {
        set_err(err, err_cap, "invalid transcription arguments");
        return ASR_ERR_ARGS;
    }
    *text_out = NULL;

    rc = asr_models_load(opts, &models, err, err_cap);
    if (rc != ASR_OK) {
        return rc;
    }

    bytes = malloc(STREAM_CHUNK_BYTES);
    lid_samples = malloc(LID_MAX_SAMPLES * sizeof(float));
    chunk = malloc((STREAM_CHUNK_BYTES / 2u) * sizeof(float));
    if (bytes == NULL || lid_samples == NULL || chunk == NULL) {
        set_err(err, err_cap, "out of memory");
        rc = ASR_ERR_MEMORY;
        goto done;
    }

    if (lid_bytes > remaining) {
        lid_bytes = remaining;
    }
    {
        size_t got = 0;
        size_t lid_read_target = lid_bytes;
        int hit_eof = 0;

        while (got < lid_read_target) {
            size_t want = lid_read_target - got;
            size_t n;

            if (want > STREAM_CHUNK_BYTES) {
                want = STREAM_CHUNK_BYTES;
            }
            n = fread(bytes, 1, want, in);
            if (n < want) {
                if (ferror(in)) {
                    set_err(err, err_cap, "cannot read audio input");
                    rc = ASR_ERR_IO;
                    goto done;
                }
                hit_eof = 1;
            }
            if (n > 0) {
                size_t samples = asr_convert_s16le_to_f32(
                    bytes, n, lid_samples + got / 2u);
                (void)samples;
                got += n;
            }
            if (hit_eof) {
                eof = 1;
                break;
            }
        }
        if (got % 2u != 0) {
            got--;
            eof = 1;
        }
        lid_n = got / 2u;
        if (remaining != SIZE_MAX) {
            remaining -= got;
        }
        if (hit_eof) {
            remaining = 0;
        }
    }

    override_lang = opts != NULL ? opts->language : NULL;
    if (override_lang == NULL || override_lang[0] == '\0') {
        override_lang = getenv("CTINYASR_LANG");
    }
    lang[0] = '\0';
    if (override_lang != NULL && override_lang[0] != '\0') {
        if (strlen(override_lang) >= sizeof(lang)) {
            set_err(err, err_cap, "language override is too long");
            rc = ASR_ERR_ARGS;
            goto done;
        }
        strcpy(lang, override_lang);
    } else {
        char candidates[256];
        size_t cand_len = 0;
        uint32_t count = tinyasr_lang_count(models->tiny);
        uint32_t i;
        float prob = 0.0f;
        int32_t detected = 0;

        for (i = 0; i < count; i++) {
            const char *code = tinyasr_lang(models->tiny, i);
            size_t code_len;

            if (code == NULL) {
                continue;
            }
            code_len = strlen(code);
            if (cand_len + code_len + 2u >= sizeof(candidates)) {
                break;
            }
            if (cand_len > 0) {
                candidates[cand_len++] = ',';
            }
            memcpy(candidates + cand_len, code, code_len);
            cand_len += code_len;
        }
        candidates[cand_len] = '\0';
        if (cand_len > 0 && lid_n > 0) {
            detected = tinylid_detect(models->lid, lid_samples, lid_n,
                                      candidates, lang, sizeof(lang), &prob);
            if (detected < 0) {
                set_err(err, err_cap, "tinylid language detection failed");
                rc = ASR_ERR_ENGINE;
                goto done;
            }
        }
        if (detected != 1 || lang[0] == '\0') {
            const char *fallback = tinyasr_lang(models->tiny, 0);
            if (fallback == NULL || strlen(fallback) >= sizeof(lang)) {
                set_err(err, err_cap, "no fallback language in model");
                rc = ASR_ERR_MODEL;
                goto done;
            }
            strcpy(lang, fallback);
        }
    }

    file = tinyasr_file_new(models->tiny, lang, 0, err, err_cap);
    if (file == NULL) {
        if (err == NULL || err_cap == 0 || err[0] == '\0') {
            set_err(err, err_cap, "cannot create TinyASR recognition (%s)",
                    lang);
        }
        rc = ASR_ERR_ENGINE;
        goto done;
    }
    if (lid_n > 0) {
        tinyasr_file_push(file, lid_samples, lid_n);
        drain_file(file, &text, &first_word, err, err_cap, &rc);
        if (rc != ASR_OK) {
            goto done;
        }
    }

    while (!eof && (remaining == SIZE_MAX || remaining > 0)) {
        int chunk_eof = 0;
        size_t want = remaining == SIZE_MAX ? STREAM_CHUNK_BYTES
                                            : (remaining < STREAM_CHUNK_BYTES
                                                   ? remaining
                                                   : STREAM_CHUNK_BYTES);
        size_t got;

        got = fread(bytes, 1, want, in);
        if (got < want) {
            if (ferror(in)) {
                set_err(err, err_cap, "cannot read audio input");
                rc = ASR_ERR_IO;
                goto done;
            }
            chunk_eof = 1;
        }
        if (got > 0) {
            size_t samples;

            if (got % 2u != 0) {
                got--;
            }
            samples = asr_convert_s16le_to_f32(bytes, got, chunk);
            tinyasr_file_push(file, chunk, samples);
            drain_file(file, &text, &first_word, err, err_cap, &rc);
            if (rc != ASR_OK) {
                goto done;
            }
        }
        if (remaining != SIZE_MAX) {
            remaining -= got;
            if (remaining == 0) {
                chunk_eof = 1;
            }
        }
        if (chunk_eof) {
            eof = 1;
        }
    }

    tinyasr_file_finish(file);
    drain_file(file, &text, &first_word, err, err_cap, &rc);
    if (rc != ASR_OK) {
        goto done;
    }

    if (text.data == NULL) {
        text.data = malloc(1);
        if (text.data == NULL) {
            set_err(err, err_cap, "out of memory");
            rc = ASR_ERR_MEMORY;
            goto done;
        }
        text.data[0] = '\0';
    }
    *text_out = text.data;
    text.data = NULL;
    rc = ASR_OK;

done:
    free(text.data);
    if (file != NULL) {
        tinyasr_file_free(file);
    }
    free(chunk);
    free(lid_samples);
    free(bytes);
    asr_models_free(models);
    return rc;
}

int asr_transcribe_s16le(FILE *raw, const struct asr_options *opts,
                         char **text_out, char *err, size_t err_cap)
{
    return transcribe_stream(raw, SIZE_MAX, opts, text_out, err, err_cap);
}

int asr_transcribe_wav(const char *wav_path, const struct asr_options *opts,
                       char **text_out, char *err, size_t err_cap)
{
    FILE *fp;
    unsigned char riff[12];
    unsigned char chunk[8];
    int have_fmt = 0;
    uint32_t data_size = 0;
    long data_offset = 0;
    int found_data = 0;
    int rc;

    if (wav_path == NULL || text_out == NULL) {
        set_err(err, err_cap, "invalid WAV transcription arguments");
        return ASR_ERR_ARGS;
    }
    *text_out = NULL;
    fp = fopen(wav_path, "rb");
    if (fp == NULL) {
        set_err(err, err_cap, "cannot open %s: %s", wav_path,
                strerror(errno));
        return ASR_ERR_IO;
    }
    if (fread(riff, 1, sizeof(riff), fp) != sizeof(riff) ||
        memcmp(riff, "RIFF", 4) != 0 || memcmp(riff + 8, "WAVE", 4) != 0) {
        set_err(err, err_cap, "unsupported WAV file: %s", wav_path);
        fclose(fp);
        return ASR_ERR_WAV;
    }
    while (fread(chunk, 1, sizeof(chunk), fp) == sizeof(chunk)) {
        uint32_t size = (uint32_t)chunk[4] |
                        ((uint32_t)chunk[5] << 8) |
                        ((uint32_t)chunk[6] << 16) |
                        ((uint32_t)chunk[7] << 24);

        if (memcmp(chunk, "fmt ", 4) == 0) {
            unsigned char fmt[16];
            unsigned int audio_format;
            unsigned int channels;
            unsigned int rate;
            unsigned int bits;

            if (size < 16 || fread(fmt, 1, sizeof(fmt), fp) != sizeof(fmt)) {
                break;
            }
            audio_format = (unsigned int)fmt[0] | ((unsigned int)fmt[1] << 8);
            channels = (unsigned int)fmt[2] | ((unsigned int)fmt[3] << 8);
            rate = (unsigned int)fmt[4] | ((unsigned int)fmt[5] << 8) |
                   ((unsigned int)fmt[6] << 16) | ((unsigned int)fmt[7] << 24);
            bits = (unsigned int)fmt[14] | ((unsigned int)fmt[15] << 8);
            if (audio_format != 1 || channels != 1 ||
                rate != (unsigned int)CTINYASR_SAMPLE_RATE || bits != 16) {
                break;
            }
            have_fmt = 1;
            if (size > 16 && fseek(fp, (long)(size - 16u) + (long)(size & 1u),
                                   SEEK_CUR) != 0) {
                break;
            } else if (size == 16 && (size & 1u) &&
                       fseek(fp, 1, SEEK_CUR) != 0) {
                break;
            }
        } else if (memcmp(chunk, "data", 4) == 0) {
            if (!have_fmt) {
                break;
            }
            data_size = size;
            data_offset = ftell(fp);
            if (data_offset < 0) {
                break;
            }
            found_data = 1;
            break;
        } else {
            long skip = (long)size + (long)(size & 1u);

            if (skip < 0 || fseek(fp, skip, SEEK_CUR) != 0) {
                break;
            }
        }
    }
    if (!have_fmt || !found_data ||
        fseek(fp, data_offset, SEEK_SET) != 0) {
        set_err(err, err_cap, "unsupported or malformed WAV file: %s",
                wav_path);
        fclose(fp);
        return ASR_ERR_WAV;
    }
    rc = transcribe_stream(fp, (size_t)data_size, opts, text_out, err,
                           err_cap);
    fclose(fp);
    return rc;
}
