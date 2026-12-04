# Doom

The DoomGeneric application and VersitileOS video, input, and sound backend.
The backend uses the OS userland SDK; sound-effects playback uses the
VersitileOS audio interface. The package's default make target writes
`build/doom` and object files under `build/obj`.

Build with the VersitileOS compiler, C library, headers, and startup object:

```sh
make CC=<os-compiler> \
  CPPFLAGS="-I<os-include> -I<libc-include> -include doomgeneric_compat.h" \
  CFLAGS="<os-cflags>" \
  CRT0=<crt0-object> LIBS="-L<libc-dir> -lc" \
  OUTPUT=build/doom
```

The app executable expects Doom IWAD data to be installed at the runtime paths
configured by the OS backend; IWAD data is not included in this source package.
