CC ?= gcc
MAKE ?= mingw32-make
PKG_CONFIG ?= pkg-config
ROOT := $(shell cygpath -m "$(abspath ../../..)")
HERE := $(shell cygpath -m "$(CURDIR)")
DOOM_DIR := $(ROOT)/apps/VeRsitileOS_APPS/doom
DESKTOP_SOURCE := $(ROOT)/apps/Linux/Desktop_Wraper/src/main.c
MANAGER_TEST_SOURCE := $(ROOT)/apps/Linux/Desktop_Wraper/tests/desktop_manager_smoke.c
FILES_SOURCE := $(ROOT)/apps/VeRsitileOS_APPS/files/files.c
OUTPUT := build/desktop-wrapper.exe
FILES_BINARY := $(HERE)/build/files.exe
DOOM_BINARY := $(HERE)/build/doom.exe
NATIVE_CHILD_BINARY := $(HERE)/build/native-child.exe
MANAGER_TEST := build/desktop-manager-smoke.exe
PROCESS_TEST := build/process-smoke.exe
PROCESS_TEST_OBJECT := build/platform-test.o
SDL_CFLAGS := $(shell $(PKG_CONFIG) --cflags sdl2 2>/dev/null)
SDL_LIBS := $(shell $(PKG_CONFIG) --libs sdl2 SDL2_mixer 2>/dev/null)
SDL_TEST_LIBS := $(filter-out -lSDL2main,$(SDL_LIBS))
CPPFLAGS += -Isrc/compat \
	-DDESKTOP_ASSET_ROOT='"$(HERE)/assets"' \
	-DVOS_FILES_BINARY='"$(FILES_BINARY)"' \
	-DVOS_DOOM_BINARY='"$(DOOM_BINARY)"' \
	-DVOS_DOOM_WADDIR='"$(ROOT)/system/usr/share/doom"' \
	-DVOS_DOOM_IWAD='"$(ROOT)/system/usr/share/doom/freedoom1.wad"' \
	-DVOS_DOOM_WORKDIR='"$(HERE)/build"' \
	-DVOS_NATIVE_CHILD_BINARY='"$(NATIVE_CHILD_BINARY)"'
CFLAGS ?= -std=gnu11 -O2 -Wall -Wextra -Wpedantic

.PHONY: all check-deps run test clean

all: $(OUTPUT) $(FILES_BINARY) doom

check-deps:
	@command -v cygpath >/dev/null || { echo "cygpath is required (MSYS2)." >&2; exit 1; }
	@command -v sdl2-config >/dev/null || { echo "sdl2-config is required (MSYS2 SDL2 package)." >&2; exit 1; }
	@$(PKG_CONFIG) --exists sdl2 SDL2_mixer || { \
		echo "SDL2 and SDL2_mixer development packages are required." >&2; \
		echo "Install mingw-w64-ucrt-x86_64-SDL2 and mingw-w64-ucrt-x86_64-SDL2_mixer in UCRT64." >&2; \
		exit 1; \
	}

$(OUTPUT): Makefile $(DESKTOP_SOURCE) src/platform_sdl_win.c \
		src/compat/unistd.h src/compat/os/gui.h \
		src/compat/os/doom_frame.h assets/desktop.conf \
		assets/terminus.psf assets/normal_cursor.cur | check-deps
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SDL_CFLAGS) -o $@ \
		$(DESKTOP_SOURCE) src/platform_sdl_win.c $(SDL_LIBS)

$(FILES_BINARY): Makefile $(FILES_SOURCE) src/files_compat_win.c \
		src/compat/unistd.h src/compat/os/gui.h | check-deps
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -DVOS_WINDOWS_DESKTOP -o $@ \
		$(FILES_SOURCE) src/files_compat_win.c

doom: | check-deps
	mkdir -p build
	$(MAKE) -C "$(DOOM_DIR)" -f Makefile.sdl \
		CC="$(CC)" \
		OBJDIR="$(HERE)/build/doom-embedded-obj" \
		OUTPUT="$(DOOM_BINARY)" \
		VOS_WINDOWS=1 \
		VOS_DESKTOP_EMBEDDED=1 \
		VOS_COMPAT_INCLUDE="$(HERE)/src/compat"

$(NATIVE_CHILD_BINARY): Makefile tests/native_child_win.c | check-deps
	mkdir -p build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ tests/native_child_win.c

$(MANAGER_TEST): Makefile $(DESKTOP_SOURCE) $(MANAGER_TEST_SOURCE) \
		src/compat/unistd.h src/compat/os/gui.h \
		src/compat/os/doom_frame.h assets/desktop.conf \
		assets/terminus.psf assets/normal_cursor.cur
	mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ \
		$(DESKTOP_SOURCE) $(MANAGER_TEST_SOURCE)

$(PROCESS_TEST_OBJECT): Makefile src/platform_sdl_win.c \
		src/compat/os/gui.h src/compat/os/doom_frame.h | check-deps
	mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SDL_CFLAGS) -ffunction-sections \
		-fdata-sections -DSDL_MAIN_HANDLED \
		-DVOS_WINDOWS_PROCESS_SMOKE_TEST \
		-c src/platform_sdl_win.c -o $@

$(PROCESS_TEST): Makefile tests/process_smoke_win.c \
		src/platform_sdl_win.c src/compat/os/gui.h \
		src/compat/os/doom_frame.h $(FILES_BINARY) \
		$(NATIVE_CHILD_BINARY) doom $(PROCESS_TEST_OBJECT) | check-deps
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SDL_CFLAGS) -ffunction-sections \
		-fdata-sections -Wl,--gc-sections -o $@ \
		tests/process_smoke_win.c $(PROCESS_TEST_OBJECT) $(SDL_TEST_LIBS)

test: $(MANAGER_TEST) $(PROCESS_TEST)
	./$(MANAGER_TEST)
	SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy ./$(PROCESS_TEST)

run: all
	./$(OUTPUT)

clean:
	rm -rf build
