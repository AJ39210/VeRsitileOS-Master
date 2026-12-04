param(
    [switch]$SkipTests
)

$ErrorActionPreference = 'Stop'
$wrapperRoot = $PSScriptRoot
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'

if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
    throw 'Visual Studio 2022 with the Desktop development with C++ workload is required.'
}

$vsInstall = (& $vswhere -latest -products '*' `
    -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
    -property installationPath | Select-Object -First 1)
if ($LASTEXITCODE -ne 0 -or -not $vsInstall) {
    throw 'Install Visual Studio 2022 with the Desktop development with C++ workload and Windows 10 SDK.'
}

$cmake = Get-Command cmake -ErrorAction SilentlyContinue
if (-not $cmake) {
    $vsCmake = Join-Path $vsInstall 'Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
    if (Test-Path -LiteralPath $vsCmake -PathType Leaf) {
        $cmakePath = $vsCmake
    } else {
        throw 'CMake was not found. Add the C++ CMake tools component to Visual Studio 2022.'
    }
} else {
    $cmakePath = $cmake.Source
}

if (-not $env:VCPKG_ROOT) {
    $env:VCPKG_ROOT = Join-Path $env:LOCALAPPDATA 'VeRsitileOS\vcpkg'
}

$vcpkgBootstrap = Join-Path $env:VCPKG_ROOT 'bootstrap-vcpkg.bat'
if (-not (Test-Path -LiteralPath $vcpkgBootstrap -PathType Leaf)) {
    if (Test-Path -LiteralPath $env:VCPKG_ROOT) {
        throw "VCPKG_ROOT does not contain vcpkg: $env:VCPKG_ROOT"
    }
    $git = Get-Command git -ErrorAction SilentlyContinue
    if (-not $git) {
        throw 'Git is required to download vcpkg. Install Git for Windows or set VCPKG_ROOT.'
    }
    & $git.Source clone --depth 1 `
        https://github.com/microsoft/vcpkg.git $env:VCPKG_ROOT
    if ($LASTEXITCODE -ne 0) {
        throw 'Could not download vcpkg.'
    }
}

if (-not (Test-Path -LiteralPath (Join-Path $env:VCPKG_ROOT 'vcpkg.exe') -PathType Leaf)) {
    & $vcpkgBootstrap -disableMetrics
    if ($LASTEXITCODE -ne 0) {
        throw 'Could not bootstrap vcpkg.'
    }
}

$env:VCPKG_DISABLE_METRICS = '1'
Push-Location $wrapperRoot
try {
    & $cmakePath --preset windows-msvc
    if ($LASTEXITCODE -ne 0) {
        throw 'CMake configuration failed.'
    }

    & $cmakePath --build --preset windows-release --parallel
    if ($LASTEXITCODE -ne 0) {
        throw 'The native Windows build failed.'
    }

    $buildDirectory = Join-Path $wrapperRoot 'build\msvc'
    $packageDirectory = Join-Path $buildDirectory 'package'
    & $cmakePath --install $buildDirectory --config Release --prefix $packageDirectory
    if ($LASTEXITCODE -ne 0) {
        throw 'Could not create the Windows application bundle.'
    }

    if (-not $SkipTests) {
        $ctestPath = Join-Path (Split-Path -Parent $cmakePath) 'ctest.exe'
        if (-not (Test-Path -LiteralPath $ctestPath -PathType Leaf)) {
            $ctest = Get-Command ctest -ErrorAction SilentlyContinue
            if (-not $ctest) {
                throw 'CTest was not found alongside CMake.'
            }
            $ctestPath = $ctest.Source
        }
        & $ctestPath --test-dir $buildDirectory -C Release --output-on-failure
        if ($LASTEXITCODE -ne 0) {
            throw 'Windows smoke tests failed.'
        }
    }
} finally {
    Pop-Location
}

Write-Output "Windows bundle created at: $packageDirectory"
Write-Output 'Run desktop-wrapper.exe from that folder.'
