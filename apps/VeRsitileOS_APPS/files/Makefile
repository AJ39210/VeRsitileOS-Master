CC ?= cc
CFLAGS ?= -std=gnu11 -O2 -Wall -Wextra
CPPFLAGS ?=
LDFLAGS ?=
LIBS ?=
CRT0 ?=
OUTPUT ?= build/files

.PHONY: all clean

all: $(OUTPUT)

$(OUTPUT): files.c
	mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $(CRT0) $< $(LIBS)

clean:
	rm -rf build
