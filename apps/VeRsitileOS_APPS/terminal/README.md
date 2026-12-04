# Terminal

This package contains both terminal variants used by VersitileOS:

- `graphical` (default): launches a shell in the desktop terminal window.
- `login`: authenticates a user on the system2 text console before launching
  the shell.

Build with the OS toolchain and headers:

```sh
make CC=<os-compiler> VARIANT=graphical \
  CFLAGS="<os-cflags>" OUTPUT=build/terminal
make CC=<os-compiler> VARIANT=login \
  CFLAGS="<os-cflags>" OUTPUT=build/login-terminal
```

The login variant includes its auth implementation in this package. Build
variables `CC`, `CPPFLAGS`, `CFLAGS`, `LDFLAGS`, `LIBS`, `CRT0`, and `OUTPUT`
may be supplied by an integrating OS build.
