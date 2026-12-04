# NT Desktop for Linux

This package is a Linux/SDL2 port of the VeRsitileOS desktop, not a generic
file-browser mockup. It reuses the desktop's drawing, menus, cursor, window
layout, and Files/Terminal/Doom actions. The desktop itself runs in a normal
resizable Linux window and starts directly in the desktop session; Linux handles
host login separately.

## Build and run

From the repository root:

```sh
make -C apps/Linux/Desktop_Wraper
make -C apps/Linux/Desktop_Wraper test
make -C apps/Linux/Desktop_Wraper run
```

Install the host dependencies first:

```sh
sudo apt install build-essential libsdl2-dev libsdl2-mixer-dev
```

The build produces Linux-native versions of the desktop and Files app under
`apps/Linux/Desktop_Wraper/build/`. Terminal opens the host's interactive Bash
shell (or `/bin/sh` if Bash is unavailable). Files starts in `$HOME` and hides
dotfiles. Clicking a non-executable file displays an error. Linux executables
open under the host window manager; supported VeRsitileOS app ports (Files,
Terminal, and Doom) open inside the wrapper's window manager. Other
VeRsitileOS ELF apps need a Linux port before they can run in this wrapper.

Doom renders inside a managed desktop window and receives keyboard focus from
the wrapper. It is rebuilt with SDL_mixer for host audio and uses the
repository's Freedoom IWAD by default; set `DOOMWADDIR` to another owned or
freely licensed IWAD directory if desired, or set `VOS_DOOM_IWAD` to an
explicit IWAD file path.

VeRsitileOS ELF binaries use the OS-specific syscall ABI and cannot be run
directly by Linux. This wrapper rebuilds supported app sources for Linux and
provides a small POSIX/SDL adapter; arbitrary VeRsitileOS ELF files cannot be
executed by Linux, while Linux-native executables are launched through the
host. Additional OS apps need a Linux build or adapter before they can run
inside the wrapper. SDL2 and SDL_mixer are linked through
the host development packages, while the desktop's Terminus font and cursor
are bundled in `assets/`.
