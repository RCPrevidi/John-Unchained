param([string] $OutDir = (Join-Path $PSScriptRoot '..\..\build\watch_dial'),
      [string] $Vcpkg = $env:VCPKG_ROOT,
      [string] $VsRoot = 'C:\Program Files\Microsoft Visual Studio\2022\Community')
$ErrorActionPreference = 'Stop'
if (-not $Vcpkg) { throw 'set -Vcpkg or VCPKG_ROOT (zstd:x64-windows-static must be installed there)' }
$inc = Join-Path $Vcpkg 'installed\x64-windows-static\include'
$lib = Join-Path $Vcpkg 'installed\x64-windows-static\lib\zstd.lib'
if (-not (Test-Path $lib)) { throw "zstd not found: $lib (vcpkg install zstd:x64-windows-static)" }
Import-Module (Join-Path $VsRoot 'Common7\Tools\Microsoft.VisualStudio.DevShell.dll')
Enter-VsDevShell -VsInstallPath $VsRoot -SkipAutomaticLocation -DevCmdArguments '-arch=x64 -host_arch=x64' | Out-Null
New-Item -ItemType Directory -Force $OutDir | Out-Null
$src = Join-Path $PSScriptRoot 'watch_dial.cpp'
$exe = Join-Path $OutDir 'rdrvr_watch_dial.exe'
& cl.exe /nologo /O2 /MT /EHsc /std:c++17 /W3 /DUNICODE /D_UNICODE "/I$inc" $src "/Fe$exe" "/Fo$OutDir\\" /link $lib bcrypt.lib
if ($LASTEXITCODE -ne 0) { throw "cl failed ($LASTEXITCODE)" }
"built $exe  $((Get-Item $exe).Length) bytes"
