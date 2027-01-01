#!/bin/sh
set -eu

bin=$1
fakebin=${2:-}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/ctinyasr-cli-test-XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

fail() {
    echo "FAIL test_cli: $*" >&2
    exit 1
}

"$bin" --version >"$tmp/out" 2>"$tmp/err" || fail "--version failed"
grep -q '^ctinyasr ' "$tmp/out" || fail "--version output"
[ ! -s "$tmp/err" ] || fail "--version wrote stderr"

"$bin" --help >"$tmp/out" 2>"$tmp/err" || fail "--help failed"
grep -q -- '--file' "$tmp/out" || fail "--help missing --file"
grep -q -- '--stdout' "$tmp/out" || fail "--help missing --stdout"
[ ! -s "$tmp/err" ] || fail "--help wrote stderr"

if "$bin" --definitely-unknown >"$tmp/out" 2>"$tmp/err"; then
    fail "unknown option accepted"
fi
[ -s "$tmp/err" ] || fail "unknown option wrote no error"

if "$bin" --file "/nonexistent/ctinyasr-input" --stdout \
    >"$tmp/out" 2>"$tmp/err"; then
    fail "missing input accepted"
fi
[ -s "$tmp/err" ] || fail "missing input wrote no error"

printf 'RIFF' >"$tmp/bad.wav"
if "$bin" --file "$tmp/bad.wav" --stdout >"$tmp/out" 2>"$tmp/err"; then
    fail "invalid WAV accepted"
fi
[ -s "$tmp/err" ] || fail "invalid WAV wrote no error"

dd if=/dev/zero of="$tmp/silence.raw" bs=3200 count=1 2>/dev/null
unset CTINYASR_BACKEND CTINYASR_LANG
"$bin" --file "$tmp/silence.raw" --stdout >"$tmp/out" 2>"$tmp/err" ||
    fail "silence raw transcription failed"
[ ! -s "$tmp/err" ] || fail "silence raw transcription wrote stderr"
"$bin" -f - --stdout <"$tmp/silence.raw" >"$tmp/out" 2>"$tmp/err" ||
    fail "stdin raw transcription failed"
[ ! -s "$tmp/err" ] || fail "stdin raw transcription wrote stderr"

if [ -n "$fakebin" ]; then
    mkdir -p "$tmp/toggle"
    PATH="$fakebin:$PATH" CTINYASR_AUDIO_BACKEND=pw-record \
        CTINYASR_TMPDIR="$tmp/toggle" "$bin" >"$tmp/out" 2>"$tmp/err" ||
        fail "toggle start failed"
    [ ! -s "$tmp/err" ] || fail "toggle start wrote stderr"
    sleep 0.05
    PATH="$fakebin:$PATH" CTINYASR_AUDIO_BACKEND=pw-record \
        CTINYASR_TMPDIR="$tmp/toggle" "$bin" --stdout \
        >"$tmp/out" 2>"$tmp/err" || fail "toggle stop/transcribe failed"
    [ ! -s "$tmp/err" ] || fail "toggle stop/transcribe wrote stderr"
fi

echo "all cli tests passed"
