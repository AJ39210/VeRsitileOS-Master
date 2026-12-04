# VeRsitileOS Desktop Wrapper for Windows 10

This is a native Windows 10 port of the shared desktop UI. The desktop, Files,
Terminal, and Doom actions use the same `apps/Linux/Desktop_Wraper/src/main.c`
desktop code and remain managed windows. The Windows adapter uses Win32 APIs
for process creation, anonymous-pipe IPC, job objects, shared Doom frames, and
native directory/file operations.

## Build natively on Windows 10

Install Visual Studio 2022 or Build Tools with the **Desktop development with
C++** workload, the Windows 10 SDK, CMake tools, and Git for Windows. No
MSYS2, MinGW, or separately installed SDL runtime is required. The build
script bootstraps vcpkg on first use and builds SDL2/SDL2_mixer as static
libraries.

Run from PowerShell at the repository root:

```powershell
.\apps\Windows\Desktop_Wrapper\build-windows.ps1
```

The script configures the Visual Studio 2022 x64 toolchain, builds the
applications and smoke tests, then creates a self-contained bundle at
`apps\Windows\Desktop_Wrapper\build\msvc\package`. Run
`desktop-wrapper.exe` from that folder. The first run downloads vcpkg and the
SDL source dependencies; no third-party binaries are checked into this tree.

The test target checks the shared desktop window manager, then exercises the
Windows Files process and native-app launch path plus Doom's embedded
framebuffer, keyboard input, and managed process cleanup.

Use `-SkipTests` to create the bundle without running the smoke tests.

The wrapper starts in its SDL window. Files opens in `%USERPROFILE%`, hides
dotfiles, enumerates Windows directories natively, and starts `.exe`/`.com`
programs with `CreateProcess`. VOS `.elf` launch requests for the managed
Files, Terminal, and Doom ports stay inside the desktop. Other file types and
unported VOS executables produce an explicit Files error. Terminal runs
`cmd.exe` with redirected pipes; closing a managed process closes its Win32
job object and stops its child process tree.

Doom is built as a Windows SDL application and embedded through an inherited
`CreateFileMapping` mapping plus an inherited input pipe. The repository's
Freedoom IWAD is the default. Set `VOS_DOOM_IWAD` to an alternate IWAD path
before launching the wrapper to override it.

The desktop config, Terminus font, cursor, and Freedoom IWAD are bundled in the
package's `assets/` directory. The executables use the static MSVC runtime and
static SDL libraries, so the bundle does not need MinGW, MSYS2, or SDL DLLs at
runtime. Build outputs are kept under this directory's ignored `build/`.
