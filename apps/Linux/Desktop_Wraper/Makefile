CC ?= cc
PKG_CONFIG ?= pkg-config
ROOT := $(abspath ../../..)
ASSET_DIR := $(CURDIR)/assets
OUTPUT := build/desktop-wrap
FILES_BINARY := $(CURDIR)/build/files
DOOM_BINARY := $(CURDIR)/build/doom
PROCESS_TEST := build/process-smoke
MANAGER_TEST := build/desktop-manager-smoke
FILES_SOURCE := $(ROOT)/apps/VeRsitileOS_APPS/files/files.c
DOOM_DIR := $(ROOT)/apps/VeRsitileOS_APPS/doom

CPPFLAGS += -Isrc/compat \
	-DDESKTOP_ASSET_ROOT=\"$(ASSET_DIR)\" \
	-DVOS_FILES_BINARY=\"$(FILES_BINARY)\" \
	-DVOS_DOOM_BINARY=\"$(DOOM_BINARY)\" \
	-DVOS_DOOM_WADDIR=\"$(ROOT)/system/usr/share/doom\" \
	-DVOS_DOOM_IWAD=\"$(ROOT)/system/usr/share/doom/freedoom1.wad\" \
	-DVOS_DOOM_WORKDIR=\"$(CURDIR)/build\"
CFLAGS ?= -std=gnu11 -O2 -Wall -Wextra -Wpedantic
SDL_CFLAGS := $(shell $(PKG_CONFIG) --cflags sdl2 2>/dev/null)
SDL_LIBS := $(shell $(PKG_CONFIG) --libs sdl2 2>/dev/null)

.PHONY: all run test check-deps doom clean

all: $(OUTPUT) $(FILES_BINARY) doom

check-deps:
	@$(PKG_CONFIG) --exists sdl2 SDL2_mixer || { \
		echo "Desktop_Wraper requires SDL2 and SDL2_mixer development packages." >&2; \
		echo "Install libsdl2-dev and libsdl2-mixer-dev, then retry." >&2; \
		exit 1; \
	}

$(OUTPUT): Makefile src/main.c src/platform_sdl.c src/compat/os/gui.h \
		src/compat/os/doom_frame.h | check-deps
	mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SDL_CFLAGS) -o $@ \
		src/main.c src/platform_sdl.c $(SDL_LIBS) -lutil

$(FILES_BINARY): Makefile $(FILES_SOURCE) src/files_compat.c src/compat/os/gui.h | check-deps
	mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -DVOS_LINUX_DESKTOP -o $@ \
		$(FILES_SOURCE) src/files_compat.c

doom: | check-deps
	$(MAKE) -C $(DOOM_DIR) -f Makefile.sdl \
		CC="$(CC)" \
		OBJDIR="$(CURDIR)/build/doom-embedded-obj" \
		OUTPUT="$(DOOM_BINARY)" \
		VOS_DESKTOP_EMBEDDED=1 \
		VOS_COMPAT_INCLUDE="$(CURDIR)/src/compat"

$(PROCESS_TEST): Makefile tests/process_smoke.c src/platform_sdl.c \
		src/compat/os/gui.h src/compat/os/doom_frame.h $(FILES_BINARY) doom \
		| check-deps
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SDL_CFLAGS) -ffunction-sections \
		-fdata-sections -Dmain=desktop_platform_entry \
		-c src/platform_sdl.c -o build/platform-test.o
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SDL_CFLAGS) -ffunction-sections \
		-fdata-sections -Wl,--gc-sections -o $@ \
		tests/process_smoke.c build/platform-test.o $(SDL_LIBS) -lutil

$(MANAGER_TEST): Makefile tests/desktop_manager_smoke.c src/main.c \
		src/compat/os/gui.h src/compat/os/doom_frame.h assets/desktop.conf \
		assets/terminus.psf assets/normal_cursor.cur | check-deps
	mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ \
		src/main.c tests/desktop_manager_smoke.c

test: $(PROCESS_TEST) $(MANAGER_TEST)
	SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy ./$(PROCESS_TEST)
	./$(MANAGER_TEST)

run: all
	./$(OUTPUT)

clean:
	rm -rf build
