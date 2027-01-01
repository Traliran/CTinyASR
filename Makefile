CC ?= cc
CFLAGS ?= -O2
PREFIX ?= /usr/local
WARN = -std=c11 -Wall -Wextra -Wpedantic -D_POSIX_C_SOURCE=200809L

BUILD = build
FAKEBIN = $(BUILD)/fakebin

TINYASR_SHA = 82df8aaa266baacd80f54f80459028dd24e55b31
TINYASR_DIR = $(BUILD)/tinyasr
TINYASR_LIB = $(TINYASR_DIR)/target/release/libtinyasr.a
MODEL_CACHE = $(BUILD)/models-cache
MODEL_DIR = $(BUILD)/models
EMBED_S = $(BUILD)/embedded_models.S
EMBED_O = $(BUILD)/embedded_models.o
PROTO_DIR = $(BUILD)/protocol
WL_DATA_XML = protocol/ext-data-control-v1.xml
WL_VK_XML = protocol/virtual-keyboard-unstable-v1.xml
WL_DATA_H = $(PROTO_DIR)/ext-data-control-v1-client-protocol.h
WL_DATA_C = $(PROTO_DIR)/ext-data-control-v1-protocol.c
WL_VK_H = $(PROTO_DIR)/virtual-keyboard-unstable-v1-client-protocol.h
WL_VK_C = $(PROTO_DIR)/virtual-keyboard-unstable-v1-protocol.c
INPUT_OBJS = $(BUILD)/input.o $(BUILD)/input_x11.o $(BUILD)/input_wayland.o $(BUILD)/input_uinput.o $(BUILD)/wl-data.o $(BUILD)/wl-vk.o
PKG_CFLAGS = $(shell pkg-config --cflags x11 xtst wayland-client xkbcommon 2>/dev/null)
PKG_LIBS = $(shell pkg-config --libs x11 xtst wayland-client xkbcommon 2>/dev/null)

all: ctinyasr

check-deps:
	@sh scripts/check_deps.sh

$(BUILD): check-deps
	mkdir -p $(BUILD)

$(BUILD)/audio.o: src/audio.c src/audio.h | $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Isrc -c src/audio.c -o $@

$(BUILD)/test_audio: tests/test_audio.c $(BUILD)/audio.o
	$(CC) $(CFLAGS) $(WARN) -Isrc tests/test_audio.c $(BUILD)/audio.o -o $@

$(BUILD)/fake_capture: tests/fake_capture.c | $(BUILD)
	$(CC) $(CFLAGS) $(WARN) tests/fake_capture.c -o $@

$(FAKEBIN)/pw-record $(FAKEBIN)/parecord $(FAKEBIN)/ffmpeg: $(BUILD)/fake_capture
	mkdir -p $(FAKEBIN)
	cp $(BUILD)/fake_capture $(FAKEBIN)/pw-record
	cp $(BUILD)/fake_capture $(FAKEBIN)/parecord
	cp $(BUILD)/fake_capture $(FAKEBIN)/ffmpeg

$(TINYASR_DIR)/.fetched: scripts/fetch_tinyasr.sh | $(BUILD)
	sh scripts/fetch_tinyasr.sh "$(TINYASR_DIR)" "$(TINYASR_SHA)"

$(TINYASR_LIB): $(TINYASR_DIR)/.fetched
	cd "$(TINYASR_DIR)" && cargo build --release --features c-api

$(MODEL_CACHE)/.fetched: scripts/fetch_models.sh | $(BUILD)
	sh scripts/fetch_models.sh "$(MODEL_CACHE)" "$(TINYASR_SHA)"

$(MODEL_DIR)/en-ru-uk.tzf: $(MODEL_CACHE)/.fetched
	mkdir -p $(MODEL_DIR)
	gzip -dc "$(MODEL_CACHE)/en-ru-uk.tzf.gz" > $@.tmp
	mv $@.tmp $@

$(MODEL_DIR)/silero_vad.onnx: $(MODEL_CACHE)/.fetched
	mkdir -p $(MODEL_DIR)
	gzip -dc "$(MODEL_CACHE)/silero_vad.onnx.gz" > $@.tmp
	mv $@.tmp $@

$(MODEL_DIR)/tinylid.bin: $(MODEL_CACHE)/.fetched
	mkdir -p $(MODEL_DIR)
	gzip -dc "$(MODEL_CACHE)/tinylid.bin.gz" > $@.tmp
	mv $@.tmp $@

$(EMBED_S): $(MODEL_DIR)/en-ru-uk.tzf $(MODEL_DIR)/silero_vad.onnx $(MODEL_DIR)/tinylid.bin scripts/gen_models_asm.sh
	sh scripts/gen_models_asm.sh "$(abspath $(MODEL_DIR))" > $@

$(EMBED_O): $(EMBED_S)
	$(CC) -c $(EMBED_S) -o $@

$(BUILD)/asr.o: src/asr.c src/asr.h src/audio.h $(TINYASR_DIR)/.fetched
	$(CC) $(CFLAGS) $(WARN) -Isrc -I$(TINYASR_DIR)/include -c src/asr.c -o $@

$(BUILD)/test_asr: tests/test_asr.c $(BUILD)/asr.o $(EMBED_O) $(TINYASR_LIB)
	$(CC) $(CFLAGS) $(WARN) -Isrc tests/test_asr.c $(BUILD)/asr.o $(EMBED_O) $(TINYASR_LIB) -lpthread -ldl -lm -o $@

$(PROTO_DIR):
	mkdir -p $(PROTO_DIR)

$(WL_DATA_H): $(WL_DATA_XML) | $(PROTO_DIR)
	wayland-scanner client-header $(WL_DATA_XML) $@

$(WL_DATA_C): $(WL_DATA_XML) | $(PROTO_DIR)
	wayland-scanner private-code $(WL_DATA_XML) $@

$(WL_VK_H): $(WL_VK_XML) | $(PROTO_DIR)
	wayland-scanner client-header $(WL_VK_XML) $@

$(WL_VK_C): $(WL_VK_XML) | $(PROTO_DIR)
	wayland-scanner private-code $(WL_VK_XML) $@

$(BUILD)/wl-data.o: $(WL_DATA_C) $(WL_DATA_H)
	$(CC) $(CFLAGS) $(WARN) $(PKG_CFLAGS) -I$(PROTO_DIR) -c $(WL_DATA_C) -o $@

$(BUILD)/wl-vk.o: $(WL_VK_C) $(WL_VK_H)
	$(CC) $(CFLAGS) $(WARN) $(PKG_CFLAGS) -I$(PROTO_DIR) -c $(WL_VK_C) -o $@

$(BUILD)/input.o: src/input.c src/input.h | $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Isrc -c src/input.c -o $@

$(BUILD)/input_x11.o: src/input_x11.c src/input.h | $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Isrc $(PKG_CFLAGS) -c src/input_x11.c -o $@

$(BUILD)/input_wayland.o: src/input_wayland.c src/input.h $(WL_DATA_H) $(WL_VK_H) | $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Isrc $(PKG_CFLAGS) -I$(PROTO_DIR) -c src/input_wayland.c -o $@

$(BUILD)/input_uinput.o: src/input_uinput.c src/input.h | $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Isrc -c src/input_uinput.c -o $@

$(BUILD)/test_input: tests/test_input.c $(INPUT_OBJS)
	$(CC) $(CFLAGS) $(WARN) -Isrc tests/test_input.c $(INPUT_OBJS) $(PKG_LIBS) -o $@

$(BUILD)/main.o: src/main.c src/audio.h src/asr.h src/input.h | $(BUILD)
	$(CC) $(CFLAGS) $(WARN) -Isrc -c src/main.c -o $@

ctinyasr: $(BUILD)/main.o $(BUILD)/audio.o $(BUILD)/asr.o $(EMBED_O) $(INPUT_OBJS) $(TINYASR_LIB)
	$(CC) $(CFLAGS) $(WARN) -Isrc $(BUILD)/main.o $(BUILD)/audio.o $(BUILD)/asr.o $(EMBED_O) $(INPUT_OBJS) $(TINYASR_LIB) $(PKG_LIBS) -lpthread -ldl -lm -o $@

test: ctinyasr $(BUILD)/test_audio $(FAKEBIN)/pw-record $(BUILD)/test_asr $(BUILD)/test_input
	./$(BUILD)/test_audio
	./$(BUILD)/test_asr
	./$(BUILD)/test_input
	sh tests/test_cli.sh ./ctinyasr build/fakebin

install: ctinyasr
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 0755 ctinyasr "$(DESTDIR)$(PREFIX)/bin/ctinyasr"

clean:
	rm -rf $(BUILD) ctinyasr

.PHONY: all check-deps test install clean
