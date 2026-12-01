# System call interface

- [`syscall.c`](../../../../Kernel/Kernel/syscalls/syscall.c) installs the user-callable syscall gate and dispatches the ABI. It validates user memory, bounds I/O/path/screen requests, and routes operations to tasking, VFS, input, networking, DRM, and socket helpers.
- [`syscall.asm`](../../../../Kernel/Kernel/syscalls/syscall.asm) is the low-level syscall entry stub that saves state and enters the C dispatcher.

Implemented service areas include descriptor read/write/open and file operations, directory listing, keyboard/mouse input, process/task operations, drawing/screen-region access, networking calls, and local socket pairs/readiness. The exact numeric IDs, argument structures, and error conventions are defined by [`Include/syscall.h`](../../../../Kernel/Include/syscall.h), [`Include/user_syscall.h`](../../../../Kernel/Include/user_syscall.h), and the shared user headers under `libc/include`.

`SYS_SPAWN_TTY_COMMAND` starts an argument-aware TTY program with direct
console/input routing. It is used by systemd to start the TTY1 login terminal
without routing its output into a graphical app window.

The power-control syscall is restricted to effective UID 0. User commands in `/sbin` expose ACPI shutdown and reboot; shutdown reports an error if firmware power-off support is unavailable.

The separate Linux x86-64 compatibility dispatcher is implemented in [`linux_syscall.c`](../../../../Kernel/Kernel/syscalls/linux_syscall.c). Its current socket backend supports AF_UNIX pathname stream sockets, including bind/listen/connect/accept, socket names/options, shutdown, and send/receive calls, as well as local socket pairs. TCP/AF_INET, datagram sockets, ancillary message data, framebuffer/DRM and evdev ioctl interfaces, and framebuffer mmap are not implemented yet; unsupported operations return an error rather than simulating success.

Linux signal actions/masks, alternate signal stacks, basic signal delivery/return, `kill`/`tgkill`, `prlimit64`, `select`/`pselect6`, and both `getdents` record formats are implemented with the current task and descriptor model. `ppoll` does not yet support its temporary signal-mask argument. `ftruncate` returns `ENOTSUP` because the VFS has no operation to resize an already-open descriptor; `fchmodat`, `fchownat`, and `utimensat` return `ENOTSUP` because VFS metadata mutation is unavailable. Signal delivery is limited to the supported task model; process groups, thread groups, sender metadata, `SA_RESTART`, floating-point signal context, and full resource-limit enforcement are not provided.

Syscall handlers must validate all user pointers and lengths before copying or accessing memory. Follow the established `task_user_range_valid`, `task_copy_from_user`, and `task_copy_to_user` pattern.
