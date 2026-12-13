param(
    [switch]$Zip
)
$ErrorActionPreference = "Stop"
Set-Location "$HOME\nexus-core"
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

$ver = "5.1.0"
$stage = "$PWD\dist\RUNEX-Studio-v$ver-ALL-IN-ONE-windows-x64"
$zipOut = "$PWD\dist\RUNEX-Studio-v$ver-ALL-IN-ONE-windows-x64.zip"

if (-not (Test-Path "$PWD\build\RUNEX-Studio.exe")) {
    & "$PWD\scripts\package_runex_studio.ps1"
}

if (Test-Path $stage) { Remove-Item -Recurse -Force $stage }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

# Copy RUNEX Studio, CLI, LSP, Upgrader & VS Code extension
Copy-Item -Force "$PWD\build\RUNEX-Studio.exe" "$stage\RUNEX-Studio.exe"
Copy-Item -Force "$PWD\build\runex.exe" "$stage\runex.exe"
Copy-Item -Force "$PWD\build\runex-lsp.exe" "$stage\runex-lsp.exe"
Copy-Item -Force "$PWD\scripts\Upgrade-RUNEX.ps1" "$stage\Upgrade-RUNEX.ps1"
Copy-Item -Force "$PWD\scripts\Upgrade-RUNEX.cmd" "$stage\Upgrade-RUNEX.cmd"
if (Test-Path "$PWD\studio-native\assets\runex.ico") { Copy-Item -Force "$PWD\studio-native\assets\runex.ico" "$stage\runex.ico" }
if (Test-Path "$PWD\scripts\install_shortcuts.ps1") { Copy-Item -Force "$PWD\scripts\install_shortcuts.ps1" "$stage\Install-Shortcuts.ps1" }
if (Test-Path "$PWD\editors\vscode-runex") { Copy-Item -Recurse -Force "$PWD\editors\vscode-runex" "$stage\vscode-runex" }

# Embed the active Rust compiler sysroot into stage\toolchain\
$sysroot = (& rustc --print sysroot).Trim()
$hostTriple = ((& rustc -vV) | Select-String '^host:\s*(.+)$').Matches[0].Groups[1].Value.Trim()
if (-not (Test-Path $sysroot)) { throw "Could not locate rustc sysroot: $sysroot" }

Write-Host "[ALL-IN-ONE] Embedding portable Rust engine ($hostTriple) from $sysroot ..."
$tcBin = "$stage\toolchain\bin"
$tcLib = "$stage\toolchain\lib\rustlib\$hostTriple"
New-Item -ItemType Directory -Force -Path $tcBin | Out-Null
New-Item -ItemType Directory -Force -Path $tcLib | Out-Null

foreach ($f in @("rustc.exe", "cargo.exe")) {
    $src = Join-Path "$sysroot\bin" $f
    if (Test-Path $src) { Copy-Item -Force $src (Join-Path $tcBin $f) }
}
Get-ChildItem "$sysroot\bin" -Filter "*.dll" | ForEach-Object {
    Copy-Item -Force $_.FullName (Join-Path $tcBin $_.Name)
}
Copy-Item -Recurse -Force "$sysroot\lib\rustlib\$hostTriple\*" $tcLib

$readme = @(
    "RUNEX Studio v$ver - ALL-IN-ONE Portable Bundle (Windows x64)",
    "=============================================================",
    "Everything included in ONE folder (zero extra RUNEX downloads needed):",
    "  - RUNEX-Studio.exe : Native GPU IDE",
    "  - runex.exe        : Standalone CLI (auto-uses built-in toolchain\)",
    "  - runex-lsp.exe    : Language Server",
    "  - toolchain\       : Built-in Rust + LLVM compiler engine ($hostTriple)",
    "  - vscode-runex\    : Optional VS Code extension ('runex install-vscode')",
    "  - Upgrade-RUNEX.cmd: 1-click fast upgrade (~3.3 MB; preserves toolchain\)",
    "",
    "Fast Upgrade Anytime:",
    "  Double-click Upgrade-RUNEX.cmd  OR  run:  .\runex.exe upgrade"
)
[System.IO.File]::WriteAllText("$stage\README.txt", ($readme -join "`r`n") + "`r`n", $utf8NoBom)

$folderMb = [math]::Round(((Get-ChildItem $stage -Recurse -File | Measure-Object -Property Length -Sum).Sum / 1MB), 1)
Write-Host "[OK] Built ALL-IN-ONE portable folder: $stage ($folderMb MB)"

if ($Zip) {
    if (Test-Path $zipOut) { Remove-Item -Force $zipOut }
    Write-Host "[ALL-IN-ONE] Compressing $zipOut ..."
    Compress-Archive -Path "$stage\*" -DestinationPath $zipOut -CompressionLevel Optimal -Force
    $zipMb = [math]::Round((Get-Item $zipOut).Length / 1MB, 1)
    Write-Host "[OK] Packaged ALL-IN-ONE single download: $zipOut ($zipMb MB)"
}