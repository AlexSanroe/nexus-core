$ErrorActionPreference = "Stop"
Set-Location "$HOME\nexus-core"
Get-Process -Name "RUNEX-Studio","runex-studio","runex","runex-lsp" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300
$env:CARGO_TARGET_DIR = "$HOME\.nexus\rs-cache\studio-target"

Push-Location "$PWD\studio-native"
try {
    & cargo build --release --bin runex-studio --bin runex --bin runex-lsp
    if ($LASTEXITCODE -ne 0) { throw "Release build failed" }
} finally { Pop-Location }

$relDir = "$HOME\.nexus\rs-cache\studio-target\release"
$stage = "$PWD\dist\RUNEX-Studio-v5.1.0-windows-x64"
$zipOut = "$PWD\dist\RUNEX-Studio-v5.1.0-windows-x64.zip"

New-Item -ItemType Directory -Force -Path "$PWD\build" | Out-Null
New-Item -ItemType Directory -Force -Path $stage | Out-Null
Copy-Item -Force "$relDir\runex-studio.exe" "$PWD\build\RUNEX-Studio.exe"
Copy-Item -Force "$relDir\runex.exe" "$PWD\build\runex.exe"
Copy-Item -Force "$relDir\runex-lsp.exe" "$PWD\build\runex-lsp.exe"
Copy-Item -Force "$relDir\runex-studio.exe" "$stage\RUNEX-Studio.exe"
Copy-Item -Force "$relDir\runex.exe" "$stage\runex.exe"
Copy-Item -Force "$relDir\runex-lsp.exe" "$stage\runex-lsp.exe"
if (Test-Path "$PWD\studio-native\assets\runex.ico") { Copy-Item -Force "$PWD\studio-native\assets\runex.ico" "$stage\runex.ico" }
if (Test-Path "$PWD\scripts\install_shortcuts.ps1") { Copy-Item -Force "$PWD\scripts\install_shortcuts.ps1" "$stage\Install-Shortcuts.ps1" }
Copy-Item -Force "$PWD\scripts\Upgrade-RUNEX.ps1" "$stage\Upgrade-RUNEX.ps1"
Copy-Item -Force "$PWD\scripts\Upgrade-RUNEX.cmd" "$stage\Upgrade-RUNEX.cmd"
if (Test-Path "$PWD\editors\vscode-runex") {
    if (Test-Path "$stage\vscode-runex") { Remove-Item -Recurse -Force "$stage\vscode-runex" }
    Copy-Item -Recurse -Force "$PWD\editors\vscode-runex" "$stage\vscode-runex"
}

$readmeLines = @(
    "RUNEX v5.1.0 - Native Compact Language, Multi-Core AI/Table Engine, GPU IDE, CLI & LSP",
    "======================================================================================",
    "Includes:",
    "- RUNEX-Studio.exe : Native GPU IDE (zero browser, zero WebView)",
    "- runex.exe        : CLI (init --ai/--data/--web, add, run, build, bench, test, types, ast, fmt, repl, install-vscode)",
    "- runex-lsp.exe    : Language Server for VS Code, Zed, and Neovim",
    "- vscode-runex/    : Zero-npm VS Code extension (install via 'runex install-vscode')"
)
[System.IO.File]::WriteAllText("$stage\README.txt", ($readmeLines -join "`r`n"), (New-Object System.Text.UTF8Encoding($false)))

if (Test-Path $zipOut) { Remove-Item -Force $zipOut }
Compress-Archive -Path "$stage\*" -DestinationPath $zipOut -Force
$zipMb = [math]::Round((Get-Item $zipOut).Length / 1MB, 2)
Write-Host "[OK] Packaged RUNEX v5.1.0 Studio + CLI + LSP bundle: $zipOut ($zipMb MB)"