param([Parameter(Mandatory)][string]$Dist, [Parameter(Mandatory)][string]$SetupExe, [Parameter(Mandatory)][string]$Out,
      [string]$Version, [hashtable]$Replace = @{})
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
if (Test-Path -LiteralPath $Out) { throw "$Out exists: choose a new name" }
$pay = Join-Path $Dist 'payload'
if (-not $Version) { $Version = (Get-Content -LiteralPath (Join-Path $pay 'RDRVR_version.txt') -TotalCount 1).Trim() }
$map = [ordered]@{}
foreach ($f in Get-Content -LiteralPath (Join-Path $pay 'RDRVR_files.txt')) {
    $f = "$f".Trim(); if (-not $f) { continue }
    $map["payload/$($f.Replace('\', '/'))"] = if ($Replace.ContainsKey($f)) { $Replace[$f] } else { Join-Path $pay (Split-Path $f -Leaf) }
}
foreach ($k in $Replace.Keys) { if (-not $map.Contains("payload/$($k.Replace('\', '/'))")) { throw "-Replace: $k is not one of the mod's files" } }
foreach ($d in 'LICENSE.txt', 'THIRD-PARTY-NOTICES.txt', 'CREDITS.txt', 'MODELS.txt') { $map["payload/John_Unchained_Licences/$d"] = Join-Path $Dist $d }
$models = @(Get-ChildItem -LiteralPath (Join-Path $Dist 'models') -Filter '*.wft' | Sort-Object Name)
if (-not $models.Count) { throw 'no models in the dist folder' }
foreach ($m in $models) { $map["models/$($m.Name)"] = $m.FullName }
$map['text/text_changes.tsv'] = Join-Path $Dist 'text\text_changes.tsv'

$ms = New-Object IO.MemoryStream
$zip = New-Object IO.Compression.ZipArchive($ms, [IO.Compression.ZipArchiveMode]::Create, $true)
foreach ($k in $map.Keys) { [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $map[$k], $k, [IO.Compression.CompressionLevel]::Optimal) }
$w = New-Object IO.StreamWriter($zip.CreateEntry('version.txt').Open()); $w.Write($Version); $w.Dispose()
$zip.Dispose()
$o = [IO.File]::Create($Out)
$exe = [IO.File]::ReadAllBytes($SetupExe); $o.Write($exe, 0, $exe.Length)
$ms.Position = 0; $ms.CopyTo($o)
$n = [BitConverter]::GetBytes([uint64]$ms.Length); $o.Write($n, 0, 8)
$t = [Text.Encoding]::ASCII.GetBytes('JUSETUP1'); $o.Write($t, 0, 8); $o.Dispose()
"{0}: {1} files, {2} models, {3:N1} MB, sha256 {4}" -f $Out, $map.Count, $models.Count, ((Get-Item $Out).Length / 1MB), (Get-FileHash -Algorithm SHA256 $Out).Hash.ToLower()
