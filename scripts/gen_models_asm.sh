#!/bin/sh
set -eu

dir=$1

emit() {
    symbol=$1
    file=$2
    printf '#if defined(__APPLE__)\n'
    printf '.section __TEXT,__const\n'
    printf '.p2align 4\n'
    printf '.globl _%s\n_%s:\n' "$symbol" "$symbol"
    printf '.incbin "%s/%s"\n' "$dir" "$file"
    printf '.globl _%s_end\n_%s_end:\n' "$symbol" "$symbol"
    printf '#else\n'
    printf '.section .rodata\n'
    printf '.balign 16\n'
    printf '.globl %s\n.type %s, @object\n%s:\n' "$symbol" "$symbol" "$symbol"
    printf '.incbin "%s/%s"\n' "$dir" "$file"
    printf '.globl %s_end\n%s_end:\n' "$symbol" "$symbol"
    printf '#endif\n\n'
}

emit ctinyasr_embed_model_en_ru_uk en-ru-uk.tzf
emit ctinyasr_embed_vad_silero silero_vad.onnx
emit ctinyasr_embed_tinylid tinylid.bin

printf '#if !defined(__APPLE__)\n'
printf '.section .note.GNU-stack,"",@progbits\n'
printf '#endif\n'
