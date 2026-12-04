# Building apps and services

This guide covers app layouts and system integration for VeRsitileOS.
Applications are built as part of the OS source tree or by the desktop wrapper
toolchains documented below. The host compiler packages are not distributed
with the apps directory.

## Choose the build environment

- `system/bin/vcc` is the experimental compiler that runs inside
  VeRsitileOS and supports a small subset of C.
- `apps/Linux/Desktop_Wraper` builds and launches desktop applications on Linux.
- `apps/Windows/Desktop_Wrapper` builds and launches desktop applications on
  Windows 10.
- Kernel code and kernel modules are built through `Kernel/Makefile`.

## Make a simple command

Create `apps/VeRsitileOS_APPS/hello/main.c`:

```c
#include <unistd.h>

int main(void)
{
    static const char message[] = "Hello from VeRsitileOS!\n";
    size_t written = 0;

    while (written < sizeof(message) - 1)
    {
        ssize_t count = write(
            STDOUT_FILENO,
            message + written,
            sizeof(message) - 1 - written);
        if (count <= 0)
            return 1;
        written += (size_t)count;
    }

    return 0;
}
```

Build the app package through the desktop wrapper or Kernel build targets that
own your app. The host compiler packages are not used by the desktop wrappers.

## Give the app its own Makefile

For a package that can be built independently, create
`apps/VeRsitileOS_APPS/hello/Makefile`:

The Makefile should use the build toolchain and output format selected by its
target platform. Keep source files, headers, assets, and the package output
inside the app's directory.

## Make a graphical app

Include `<os/gui.h>` to use the OS screen, drawing, keyboard, mouse, and other
system interfaces. For example, `os_screen_info`, `os_draw`,
`os_screen_blit_batch`, `os_keyboard_read`, and `os_mouse_read` are declared
there. Check the existing Files and Terminal sources for working examples of
using OS interfaces. Extra libraries are not linked automatically: link them
with options such as `-lx`, `-lfreetype`, `-lpng`, and `-lz`. The SDK library
directory is added to the linker search path automatically. Ensure required
libraries are available in the target system.

## Make a service

A user-space service is still a VeRsitileOS executable. A long-running program
should handle errors and yield while idle rather than busy-looping. Building
the executable does not register or start it automatically.

The current boot configuration in
`system/etc/system/systemd/main.cfg` configures the terminal, desktop, and
watchdog; it is not a general service-unit registry. To start a new service at
boot, integrate its executable with the existing startup code in
`system/src/systemd/systemd.c` and update the configuration/startup behavior as
needed. A kernel driver or other kernel component is different: use the kernel
build and module integration instead of this user-space compiler.

## Run it in VeRsitileOS

The output is a VeRsitileOS ELF and cannot be run as a Linux program. It does
not install itself or add itself to a boot image. The default ISO build lists
its built-in programs explicitly in `Kernel/Makefile`. To include a new app in
that ISO, add its build target to the `iso` dependencies and copy the resulting
executable into `$(ISO_ROOT)/bin` in the ISO recipe. Add separate
root-filesystem packaging steps if it should also be present in an installed
system.
