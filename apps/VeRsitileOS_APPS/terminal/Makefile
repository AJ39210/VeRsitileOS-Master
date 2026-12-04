CC ?= cc
CFLAGS ?= -std=gnu11 -O2 -Wall -Wextra
CPPFLAGS ?=
LDFLAGS ?=
LIBS ?=
CRT0 ?=
VARIANT ?= graphical
OUTPUT ?= build/$(VARIANT)-terminal

ifeq ($(VARIANT),graphical)
SOURCE = terminal.c
EXTRA_SOURCES =
else ifeq ($(VARIANT),login)
SOURCE = login.c
EXTRA_SOURCES = auth.c
else
$(error Unsupported VARIANT '$(VARIANT)'; choose graphical or login)
endif

.PHONY: all clean

all: $(OUTPUT)

$(OUTPUT): $(SOURCE) $(EXTRA_SOURCES) auth.h
	mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(CRT0) \
		$(SOURCE) $(EXTRA_SOURCES) $(LIBS)

clean:
	rm -rf build
