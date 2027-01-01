// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2027 Traliran

#ifndef CTINYASR_AUDIO_H
#define CTINYASR_AUDIO_H

#include <stddef.h>
#include <stdio.h>

#define CTINYASR_SAMPLE_RATE 16000
#define CTINYASR_CHANNELS 1
#define CTINYASR_BITS_PER_SAMPLE 16

#define CTINYASR_PATH_MAX 4096

enum audio_result {
    AUDIO_OK = 0,
    AUDIO_ERR_ARGS,
    AUDIO_ERR_ENV,
    AUDIO_ERR_IO,
    AUDIO_ERR_BACKEND,
    AUDIO_ERR_STATE,
    AUDIO_ERR_WAV,
    AUDIO_ERR_SIGNAL
};

struct audio_paths {
    char dir[CTINYASR_PATH_MAX];
    char raw_path[CTINYASR_PATH_MAX];
    char wav_path[CTINYASR_PATH_MAX];
    char pid_path[CTINYASR_PATH_MAX];
    char lock_path[CTINYASR_PATH_MAX];
};

/*
 * Resolve the temporary buffer directory. Order: CTINYASR_TMPDIR (explicit
 * override), /tmp, $XDG_RUNTIME_DIR, $TMPDIR. Files are named per UID.
 */
int audio_paths_init(struct audio_paths *paths, char *err, size_t err_cap);

/*
 * Toggle recording: start a detached capture process when idle, or stop the
 * running one and finalize the raw buffer into a WAV file.
 * *action is set to 1 when recording started, 0 when it stopped.
 */
int audio_toggle(const struct audio_paths *paths, int *action,
                 char *err, size_t err_cap);

/* Write mono 16 kHz s16le WAV from a raw PCM stream. */
int audio_write_wav_from_pcm(FILE *pcm, const char *wav_path,
                             char *err, size_t err_cap);

/* Return AUDIO_OK when path is a mono 16 kHz s16le PCM WAV file. */
int audio_validate_wav(const char *wav_path);

/*
 * Prepare an input source for transcription.
 * "-" reads raw s16le PCM from stdin and writes a WAV buffer.
 * A valid WAV path is returned directly.
 * Other files are converted with ffmpeg when allow_ffmpeg is nonzero.
 */
int audio_prepare_input(const char *input, const struct audio_paths *paths,
                        int allow_ffmpeg, char *out_path, size_t out_cap,
                        char *err, size_t err_cap);

#endif
