# Kernel user-mode test program

[`elf_test.c`](../../../Kernel/User/elf_test.c) is a user-mode ELF integration test built by the kernel Makefile. It validates initialized data/BSS, syscall argument checks, anonymous `mmap`/`mprotect`/`munmap`, local Unix stream socket pairs and `poll`, libc allocation/string/formatting/sort/setjmp/file I/O behavior, and runtime initialization/use of FreeType, libpng, and zlib.

The build target is `build/user/elf_test`; the source and user compile/link flags are declared in [`Kernel/config.cfg`](../../../Kernel/config.cfg). It links against the project CRT and libc plus the graphics libraries configured for this test.

This is a test program, not the system shell or desktop environment. The ISO and installed-system user programs are built from their respective `system/src/` and `system2/src/` trees. Each terminal launches `/bin/sh`; the shell runs external commands from `/bin`, including `help`, `clear`, `exit`, and `echo`, while `help` also lists commands from `/sbin`. The system terminal is console-only. Both desktop variants read `Name` and `WM` from `/etc/system/desktop`; Neofetch displays those values as the desktop environment identity. Window focus follows clicks and pointer hover without changing tile positions. The test program assumes the runtime files and libraries expected by its checks are present in the system image.
