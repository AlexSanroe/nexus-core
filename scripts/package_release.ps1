param(
    [string]$Version = "1.0.0",
    [switch]$Verify
)

$ErrorActionPreference = "Stop"
Set-Location (Split-Path -Parent $PSScriptRoot)
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

if ($Verify) {
    powershell -ExecutionPolicy Bypass -File .\scripts\verify_all.ps1
    if ($LASTEXITCODE -ne 0) { throw "verify_all.ps1 failed" }
}

$bins = @("build/nexus.exe", "build/nexus_self.exe", "build/nexusc.exe", "build/nexus-dyn.exe")
foreach ($b in $bins) {
    if (-not (Test-Path $b)) {
        throw "Missing required binary '$b'. Run scripts/verify_all.ps1 first or pass -Verify."
    }
}

$pkgName = "nexus-$Version-windows-x86_64"
$stageDir = Join-Path "$PWD\dist" $pkgName
$zipPath  = Join-Path "$PWD\dist" "$pkgName.zip"
$shaPath  = "$zipPath.sha256"

if (Test-Path $stageDir) { Remove-Item $stageDir -Recurse -Force }
if (Test-Path $zipPath)  { Remove-Item $zipPath -Force }
if (Test-Path $shaPath)  { Remove-Item $shaPath -Force }

New-Item -ItemType Directory -Force (Join-Path $stageDir "bin") | Out-Null

foreach ($b in $bins) {
    Copy-Item $b (Join-Path $stageDir "bin") -Force
}

foreach ($dir in @("std", "tools", "docs")) {
    if (Test-Path $dir) {
        Copy-Item $dir (Join-Path $stageDir $dir) -Recurse -Force
    }
}

foreach ($doc in @("LICENSE", "README.md")) {
    if (Test-Path $doc) {
        Copy-Item $doc $stageDir -Force
    }
}

$binChecksums = Get-ChildItem (Join-Path $stageDir "bin") -File | Sort-Object Name | ForEach-Object {
    $h = (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    "$h  bin/$($_.Name)"
}
[System.IO.File]::WriteAllText((Join-Path $stageDir "SHA256SUMS.txt"), ($binChecksums -join "`n") + "`n", $utf8NoBom)

Compress-Archive -Path $stageDir -DestinationPath $zipPath -CompressionLevel Optimal -Force

$zipItem = Get-Item $zipPath
$zipHash = (Get-FileHash $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
[System.IO.File]::WriteAllText($shaPath, "$zipHash  $pkgName.zip`n", $utf8NoBom)

$stagedFiles = (Get-ChildItem $stageDir -Recurse -File).Count
Write-Host "=== NEXUS Release Archive Built ==="
Write-Host ("  Archive : dist/{0}.zip ({1:N0} bytes, {2} files)" -f $pkgName, $zipItem.Length, $stagedFiles)
Write-Host ("  SHA-256 : {0}" -f $zipHash)
Write-Host "  Checksums inside bundle:"
$binChecksums | ForEach-Object { Write-Host "    $_" }