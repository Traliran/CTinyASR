#!/bin/sh
set -eu

dest=$1
sha=$2
base="https://raw.githubusercontent.com/dkaraush/tinyasr/$sha"
files="Cargo.toml LICENSE include/tinyasr.h include/tinylid.h \
src/compat.rs src/context.rs src/fbank.rs src/ffi.rs src/file.rs \
src/kernels.rs src/lib.rs src/lid/ffi.rs src/lid/gemm.rs src/lid/mod.rs \
src/model.rs src/no_std_runtime.rs src/onnx.rs src/par.rs src/pool.rs \
src/session.rs src/text.rs src/tinypar.rs src/vad.rs src/zapformer.rs"

mkdir -p "$dest"
for f in $files; do
    out="$dest/$f"
    mkdir -p "$(dirname "$out")"
    curl -fsSL --retry 3 "$base/$f" -o "$out"
done
touch "$dest/.fetched"
