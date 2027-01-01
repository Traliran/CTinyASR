// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2027 Traliran

#ifndef CTINYASR_ASR_H
#define CTINYASR_ASR_H

#include <stddef.h>
#include <stdio.h>

enum asr_result {
    ASR_OK = 0,
    ASR_ERR_ARGS,
    ASR_ERR_IO,
    ASR_ERR_MODEL,
    ASR_ERR_AUDIO,
    ASR_ERR_ENGINE,
    ASR_ERR_MEMORY,
    ASR_ERR_WAV
};

struct asr_options {
    const char *model_path;
    const char *vad_path;
    const char *tinylid_path;
    const char *language;
};

struct asr_models;

/* Load embedded en-ru-uk + silero-vad + tinylid models. Optional overrides:
 * struct fields, or CTINYASR_MODEL / CTINYASR_VAD / CTINYASR_TINYLID environment
 * variables. Override files must be the unpacked model files. */
int asr_models_load(const struct asr_options *opts, struct asr_models **out,
                    char *err, size_t err_cap);
void asr_models_free(struct asr_models *models);

/* Convert little-endian s16le bytes to mono f32 in [-1, 1].
 * Returns the number of samples written (byte_count / 2). */
size_t asr_convert_s16le_to_f32(const unsigned char *bytes, size_t byte_count,
                                float *out);

/* Append words from a tinyasr_file_next() JSON array to a dynamically allocated
 * text buffer. Set *first_word = 1 and *text = NULL before the first call. */
int asr_append_words_json(const char *json, char **text, int *first_word,
                          char *err, size_t err_cap);

/* Transcribe raw little-endian s16le mono audio from a stream. */
int asr_transcribe_s16le(FILE *raw, const struct asr_options *opts,
                         char **text_out, char *err, size_t err_cap);

/* Transcribe a 16 kHz mono s16le PCM WAV file. */
int asr_transcribe_wav(const char *wav_path, const struct asr_options *opts,
                       char **text_out, char *err, size_t err_cap);

#endif
