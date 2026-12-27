$ErrorActionPreference = 'Stop'

# Locate clang++ (from PATH or winget install location)
$clang = (Get-Command clang++ -ErrorAction SilentlyContinue).Source
if (-not $clang) {
    $pkgRoot = Join-Path $env:LOCALAPPDATA 'Microsoft\WinGet\Packages'
    $found = Get-ChildItem $pkgRoot -Filter 'clang++.exe' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($found) { $clang = $found.FullName }
}
if (-not $clang) {
    throw "clang++ not found. Install MartinStorsjo.LLVM-MinGW.UCRT via winget."
}

$binDir = Split-Path $clang -Parent
$windres = Join-Path $binDir 'windres.exe'
if (-not (Test-Path $windres)) { $windres = Join-Path $binDir 'llvm-windres.exe' }

Write-Host "Using compiler: $clang"
Write-Host "Compiling resources..."
& $windres -i app.rc -o app.res.o
if ($LASTEXITCODE -ne 0) { throw "windres failed ($LASTEXITCODE)" }

Write-Host "Compiling MacScreenViewer.exe..."
$argsList = @(
    '-std=c++20',
    '-O2',
    '-Wall',
    '-Wextra',
    '-Wno-unused-parameter',
    '-DUNICODE',
    '-D_UNICODE',
    '-D_WIN32_WINNT=0x0A00',
    '-DWINVER=0x0A00',
    '-municode',
    '-mwindows',
    '-static',
    'main.cpp',
    'app.res.o',
    '-o', 'MacScreenViewer.exe',
    '-lws2_32',
    '-ldnsapi',
    '-ld3d11',
    '-ldxgi',
    '-ld3dcompiler',
    '-ldwmapi',
    '-lmfplat',
    '-lmfuuid',
    '-lmf',
    '-lole32',
    '-luuid',
    '-lgdi32',
    '-luser32',
    '-lshell32',
    '-lwinmm',
    '-lcomctl32'
)
& $clang @argsList
if ($LASTEXITCODE -ne 0) { throw "clang++ failed ($LASTEXITCODE)" }

$exe = Get-Item 'MacScreenViewer.exe'
Write-Host ("SUCCESS: {0} ({1:N0} bytes)" -f $exe.FullName, $exe.Length)
