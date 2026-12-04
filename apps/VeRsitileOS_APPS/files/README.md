# Files

The VersitileOS graphical file manager.

Build with the OS toolchain and headers:

```sh
make CC=<os-compiler> \
  CFLAGS="<os-cflags>" \
  OUTPUT=build/files
```

`CC`, `CPPFLAGS`, `CFLAGS`, `LDFLAGS`, `LIBS`, `CRT0`, and `OUTPUT` can be
overridden by the integrating OS build. The default executable is written to
`build/files`.
