# Build the Windows desktop wrapper

This builds the native Windows 10 desktop wrapper and its Files and Doom apps.
It uses Visual Studio/MSVC; **MinGW and MSYS2 are not required**.

## Requirements

- Windows 10
- Visual Studio 2022 or Build Tools with **Desktop development with C++**
  and the Windows 10 SDK
- Git for Windows and an internet connection for the first build

## Build and run

Open PowerShell in the repository root and run:

```powershell
.\apps\Windows\Desktop_Wrapper\build-windows.ps1
```

The script downloads and sets up vcpkg and SDL dependencies, builds the
applications, then runs the smoke tests. To skip the tests:

```powershell
.\apps\Windows\Desktop_Wrapper\build-windows.ps1 -SkipTests
```

When it finishes, launch:

```powershell
.\apps\Windows\Desktop_Wrapper\build\msvc\package\desktop-wrapper.exe
```

The package contains the app executables and required assets, including
Freedoom. The wrapper uses its package folder as its working directory, so you
can also launch the executable by its full path.

If PowerShell blocks the script, run it with a process-only policy override:

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File `
  .\apps\Windows\Desktop_Wrapper\build-windows.ps1
```

