# CTinyASR

Most dictation tools drag in Python runtimes, browser stacks, or cloud services
just to turn speech into text. `CTinyASR` is a C11 single-binary dictation
utility that records audio, transcribes it with an embedded TinyASR engine, and
injects the result into the active window on Wayland or X11.

**Current version:** 0.1.0

## Why not Whisper Desktop / Speech Note?

Those tools ship large model payloads through a heavy runtime and require a
daemon or an Electron-style shell. `CTinyASR` puts the pinned TinyASR source and
the en-ru-uk, Silero VAD, and TinyLID models into one native binary at build
time, and its audio capture, recognition, and text injection stay on the local
machine.

## Key Features

- **Single native binary:** TinyASR compiled and linked in C11, with models
  embedded in `.rodata` at build time.
- **Automatic language detection:** TinyLID selects en/ru/uk; a manual override
  is available when needed.
- **Native text delivery:** Wayland `ext-data-control-v1` + virtual keyboard /
  `/dev/uinput`, or X11 `Xlib` + `XTest`, with clipboard restore.
- **Toggle or one-shot workflows:** call once to start and again to stop, or
  use `--once`, stdin, or `--file` for scripted transcription.
- **No runtime model or runner files:** only the optional microphone capture
  backend is external (`pw-record`, `parecord`, or `ffmpeg`).

## Quick Start

```sh
make
./ctinyasr --version
```

```console
$ ./ctinyasr --version
ctinyasr 0.1.0
$ ./ctinyasr --file sample.raw --stdout
example transcription
$ ./ctinyasr          # starts recording
$ ./ctinyasr          # stops, transcribes, and pastes
```

See [Requirements](#requirements) and [Build](#build) for setup details.

## Requirements

Build dependencies:

- C11 compiler (`gcc` or `clang`), `make`, `pkg-config`
- `cargo` and `rustc`
- `curl` and `gzip` (fetch pinned TinyASR source and model archives)
- `wayland-scanner`
- Development libraries/headers for X11, XTest, Wayland client, xkbcommon, and
  Linux input/uinput
- Network access during the first build to download pinned upstream sources and
  models

Runtime:

- Wayland or X11 session for text delivery
- `pw-record`, `parecord`, or `ffmpeg` on `PATH` for live microphone capture;
  `--file` and stdin transcription need none of them

If a dependency is missing, `make` stops and prints the exact packages for
Fedora, Debian/Ubuntu, and Arch Linux.

## Build

```sh
make          # builds ./ctinyasr
make test     # builds and runs audio, ASR, input, and CLI tests
sudo make install
make clean
```

`make install` installs the binary to `/usr/local/bin/ctinyasr`. Override the
location with `PREFIX` and/or `DESTDIR`, for example
`make install PREFIX=~/.local` or `make install DESTDIR=/tmp/pkg`.

The first build fetches TinyASR at commit
`82df8aaa266baacd80f54f80459028dd24e55b31` and its model archives, then embeds
`en-ru-uk.tzf`, `silero_vad.onnx`, and `tinylid.bin` into the binary.

Package installation examples:

| Distro | Command |
| --- | --- |
| Fedora | `sudo dnf install gcc make pkgconf-pkg-config cargo rust gzip curl libX11-devel libXtst-devel wayland-devel libxkbcommon-devel kernel-headers` |
| Debian / Ubuntu | `sudo apt install build-essential pkg-config cargo rustc gzip curl libx11-dev libxtst-dev libwayland-dev libxkbcommon-dev linux-libc-dev` |
| Arch Linux | `sudo pacman -S base-devel pkgconf rust gzip curl libx11 libxtst wayland libxkbcommon linux-api-headers` |

## Usage

```console
ctinyasr [options]
```

With no options, each call toggles recording: the first starts a detached
capture process, the second stops it, finalizes the WAV, transcribes, and
delivers the text. Text is pasted into the active window by default; if
synthetic input fails, the text is left in the clipboard with a warning on
`stderr` and the command still exits `0`.

| Option | Description |
| --- | --- |
| `-f, --file <path>` | Transcribe a 16 kHz mono s16le WAV file or raw s16le file. Use `-` for raw s16le on stdin. |
| `--once` | Record in the foreground until `SIGINT` or `SIGTERM`, then transcribe and deliver. |
| `-l, --lang <code>` | Force language instead of TinyLID auto-detection. |
| `--backend <auto\|wayland\|x11>` | Select the input backend explicitly. |
| `--clipboard-only` | Copy to the clipboard without simulating `Ctrl+V`. |
| `--stdout` | Print text to stdout instead of pasting; with `--clipboard-only`, also copy. |
| `-h, --help` | Show help. |
| `-v, --version` | Show version. |

Environment overrides:

| Variable | Purpose |
| --- | --- |
| `CTINYASR_BACKEND` | `auto`, `wayland`, or `x11` input backend override |
| `CTINYASR_AUDIO_BACKEND` | `pw-record`, `parecord`, or `ffmpeg` capture override |
| `CTINYASR_TMPDIR` | Temporary directory for recording state files |
| `CTINYASR_LANG` | Default language override |
| `CTINYASR_MODEL`, `CTINYASR_VAD`, `CTINYASR_TINYLID` | Paths to unpacked model overrides |

## How it works

1. Audio capture writes raw mono 16 kHz s16le PCM; stopping finalizes a WAV
   buffer.
2. The C ASR layer converts chunks to f32 with `int16 / 32768.0f`, feeds them
   to the linked TinyASR library, and parses the returned word JSON.
3. The input layer selects Wayland or X11, saves the current clipboard, sets
   the transcribed text, and simulates `Ctrl+V` (falling back to direct typing
   or leaving the text in the clipboard). The previous clipboard is restored
   after a short delay when possible.

## Project layout

```text
Makefile                    build, dependency check, embedding, and tests
src/main.c                  CLI parsing, toggle/--once/--file flows
src/audio.[ch]              capture toggle, PCM/WAV handling, temp paths
src/asr.[ch]                TinyASR/TinyLID integration, JSON text assembly
src/input.[ch]              backend auto-detection and dispatch
src/input_wayland.c         Wayland clipboard and virtual keyboard input
src/input_x11.c             X11 clipboard and XTest input
src/input_uinput.c          optional /dev/uinput Ctrl+V emulation
protocol/*.xml              Wayland protocol definitions
scripts/                    dependency check, pinned downloads, embedding
tests/                      audio, ASR, input, and CLI tests
```

## Contributing

Contributions are welcome. This repository does not include harness-specific folders.

### AI-Assisted Contributions

AI assistance is accepted only when you use the `TSkRun` skill from [https://github.com/Traliran/tskrun](https://github.com/Traliran/tskrun). Changes made with AI without following `TSkRun` will not be accepted.

In the pull request description, the **very first line** (right after the title/heading) must state that the patch was made with AI, followed by the `TSkRun` task report(s) (each strictly under 1000 tokens). If there were multiple AI tasks or runs, include **all** of them.

### Human Contributions

If a human wrote the patch, state that on the **first line after the heading** in the pull request description, followed by a description from the human author. There are no strict formatting rules for human descriptions beyond that first line.

## License

The CTinyASR source code is licensed under the GNU General Public License
v3.0 or later (GPL-3.0-or-later); see [LICENSE](LICENSE) for the full license
text. Third-party components and models downloaded and embedded at build time
retain their original licenses, including Apache License 2.0 for TinyASR and
its models and MIT License for Silero VAD and the Wayland protocol XML files;
see [NOTICE](NOTICE) for details and attributions.
