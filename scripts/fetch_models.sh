#!/bin/sh
set -eu

cache_dir=$1
sha=$2
base="https://raw.githubusercontent.com/dkaraush/tinyasr/$sha/models"

mkdir -p "$cache_dir"
for f in en-ru-uk.tzf.gz silero_vad.onnx.gz tinylid.bin.gz; do
    out="$cache_dir/$f"
    if [ ! -s "$out" ]; then
        curl -fsSL --retry 3 "$base/$f" -o "$out.part"
        mv "$out.part" "$out"
    fi
done
touch "$cache_dir/.fetched"
