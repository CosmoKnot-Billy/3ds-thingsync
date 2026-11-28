# Mac build of the client (the test harness), using wolfSSL built from
# source with exactly the same feature list the 3DS uses
# (src/tls/user_settings.h).
#
#   make            build build/mac/st3ds
#   make test       run tests/sync.sh + tests/folders.sh against a throwaway Syncthing
#   make 3ds        build build/3ds/3DS-ThingSync.3dsx (normal settings)
#   make 3ds-test   same, with the hardware test Syncthing (TESTENV=hw) baked in
#   make send       send the .3dsx to a 3DS waiting in the Homebrew Launcher
#                   (press Y there first); the 3DS's log comes back here
#   make clean

WOLF  := third_party/wolfssl-5.9.4-stable
BUILD := build/mac

CFLAGS := -O2 -g -Wall -Wextra -Wno-unused-parameter \
          -DWOLFSSL_USER_SETTINGS -Isrc/tls -I$(WOLF)
WOLF_CFLAGS := -O2 -w -DWOLFSSL_USER_SETTINGS -Isrc/tls -I$(WOLF)

WOLF_SRC := $(addprefix $(WOLF)/src/, ssl.c internal.c tls.c tls13.c keys.c wolfio.c) \
            $(addprefix $(WOLF)/wolfcrypt/src/, aes.c asn.c chacha.c \
              chacha20_poly1305.c coding.c curve25519.c ecc.c ed25519.c \
              error.c fe_low_mem.c ge_low_mem.c hash.c hmac.c kdf.c logging.c \
              memory.c poly1305.c random.c sha.c sha256.c sha512.c signature.c \
              sp_int.c wc_encrypt.c wc_port.c wolfmath.c)
CORE_SRC := $(wildcard src/core/*.c)
MAC_SRC  := src/platform/posix/platform_posix.c src/mac/main.c

WOLF_OBJ := $(patsubst $(WOLF)/%.c,$(BUILD)/wolfssl/%.o,$(WOLF_SRC))
APP_OBJ  := $(patsubst src/%.c,$(BUILD)/%.o,$(CORE_SRC) $(MAC_SRC))
HEADERS  := $(wildcard src/*/*.h src/*/*/*.h)

.DEFAULT_GOAL := $(BUILD)/st3ds

src/core/webpage.c: web/index.html tools/embed.py
	python3 -I tools/embed.py web/index.html $@

$(BUILD)/st3ds: $(APP_OBJ) $(WOLF_OBJ)
	$(CC) -o $@ $^

$(BUILD)/wolfssl/%.o: $(WOLF)/%.c src/tls/user_settings.h
	@mkdir -p $(dir $@)
	$(CC) $(WOLF_CFLAGS) -c -o $@ $<

$(BUILD)/%.o: src/%.c $(HEADERS)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c -o $@ $<

test: $(BUILD)/st3ds
	tests/sync.sh
	tests/folders.sh
	tests/multi.sh

3ds:
	$(MAKE) -f Makefile.3ds

3ds-test:
	$(MAKE) -f Makefile.3ds DEV_PEER=$$(TESTENV=hw tools/testenv.sh id) \
	    DEV_HOST=$$(ipconfig getifaddr en0) DEV_PORT=22002 DEV_FOLDER=3ds-test DEV_TEST_FILE=1

send:
	/opt/devkitpro/tools/bin/3dslink -s build/3ds/3DS-ThingSync.3dsx

clean:
	rm -rf build

.PHONY: test clean 3ds 3ds-test send
