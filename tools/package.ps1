$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$build = Join-Path $root 'build'
$version = (Get-Content -Raw (Join-Path $root 'vcpkg.json') | ConvertFrom-Json).version
$stage = Join-Path $build "dist\John-Unchained-$version"
$zip = Join-Path $build "dist\John-Unchained-$version.zip"
if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
$pay = Join-Path $stage 'payload'
New-Item -ItemType Directory -Force $pay | Out-Null
$map = [ordered]@{
    'dinput8.dll'            = Join-Path $build 'dinput8.dll'
    'RDRVR.Gameplay.red'     = Join-Path $build 'RDRVR.Gameplay.red'
    'RDRVR.ini'              = Join-Path $root 'config\RDRVR.ini'
    'RDRVR_click_revolver.wav' = Join-Path $root 'assets\sounds\revolver.wav'
    'RDRVR_click_rifle.wav'  = Join-Path $root 'assets\sounds\rifle.wav'
    'RDRVR_click_shotgun.wav' = Join-Path $root 'assets\sounds\shotgun.wav'
    'RDRVR_Converter\rdrvr_vi_convert.exe' = Join-Path $build 'rdrvr_vi_convert.exe'
    'RDRVR_Converter\rdrvr_dxcompiler.dll' = Join-Path $build 'rdrvr_dxcompiler.dll'
    'RDRVR_Launcher\RDRVR_Launcher.exe' = Join-Path $build 'RDRVR_Launcher.exe'
}
$map['RDRVR_Converter\rdrvr_watch_dial.exe'] = Join-Path $build 'watch_dial\rdrvr_watch_dial.exe'
$map['RDRVR_props.bin'] = Join-Path $root 'assets\props\RDRVR_props.bin'
foreach ($w in Get-ChildItem -LiteralPath (Join-Path $root 'assets\sounds\fx') -Filter 'RDRVR_fx_*.wav' | Sort-Object Name) { $map[$w.Name] = $w.FullName }
if (-not (Test-Path $map['RDRVR_Launcher\RDRVR_Launcher.exe'])) { & (Join-Path $PSScriptRoot 'launcher\build_launcher.ps1') }
if (-not (Test-Path $map['RDRVR_Converter\rdrvr_watch_dial.exe'])) { & (Join-Path $PSScriptRoot 'watch_dial\build_watch_dial.ps1') -OutDir (Join-Path $build 'watch_dial') }
foreach ($k in $map.Keys) {
    if (-not (Test-Path $map[$k])) { throw "missing $($map[$k]) (build with the RedHook SDK first: README)" }
    Copy-Item -LiteralPath $map[$k] -Destination (Join-Path $pay (Split-Path $k -Leaf))
}
Set-Content -LiteralPath (Join-Path $pay 'RDRVR_files.txt') -Value ($map.Keys -join "`r`n") -Encoding ascii
Set-Content -LiteralPath (Join-Path $pay 'RDRVR_version.txt') -Value $version -Encoding ascii
foreach ($f in 'install.ps1', 'uninstall.ps1', 'Install.cmd', 'Uninstall.cmd') { Copy-Item -LiteralPath (Join-Path $PSScriptRoot "installer\$f") -Destination $stage }
(Get-Content -Raw (Join-Path $PSScriptRoot 'installer\README.txt')).Replace('@VERSION@', $version) | Set-Content -LiteralPath (Join-Path $stage 'README.txt') -NoNewline
Copy-Item -LiteralPath (Join-Path $root 'LICENSE') -Destination (Join-Path $stage 'LICENSE.txt')
Copy-Item -LiteralPath (Join-Path $root 'THIRD-PARTY-NOTICES.md') -Destination (Join-Path $stage 'THIRD-PARTY-NOTICES.txt')
Copy-Item -LiteralPath (Join-Path $root 'CREDITS.md') -Destination (Join-Path $stage 'CREDITS.txt')
$models = Join-Path $build 'models'
if (Test-Path -LiteralPath $models) {
    $md = New-Item -ItemType Directory -Force (Join-Path $stage 'models')
    Get-ChildItem -LiteralPath $models -Filter '*.wft' | Sort-Object Name | ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $md.FullName }
    Copy-Item -LiteralPath (Join-Path $root 'MODELS.md') -Destination (Join-Path $stage 'MODELS.txt')
}
$text = Join-Path $root 'tools\text'
if (Test-Path -LiteralPath $text) {
    $td = New-Item -ItemType Directory -Force (Join-Path $stage 'text')
    foreach ($f in 'Install_Text.bat', 'Uninstall_Text.bat', 'apply_text.ps1', 'text_changes.tsv') {
        Copy-Item -LiteralPath (Join-Path $text $f) -Destination $td.FullName
    }
    Copy-Item -LiteralPath (Join-Path $text 'TEXT.md') -Destination (Join-Path $td.FullName 'TEXT.txt')
}
if (Test-Path $zip) { Remove-Item -Force $zip }
Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip
Write-Host "zip: $zip"
foreach ($k in $map.Keys) { Write-Host ("  {0,-38} {1}" -f $k, (Get-FileHash -Algorithm SHA256 (Join-Path $pay (Split-Path $k -Leaf))).Hash.ToLowerInvariant()) }
