$ErrorActionPreference = "Stop"
Set-Location "$HOME\nexus-core"
$env:CARGO_TARGET_DIR = "$HOME\.nexus\rs-cache\studio-target"

Get-Process -Name "RUNEX-Studio","runex-studio","runex","runex-lsp" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

Write-Host "[1/5] Running complete cargo test suite..."
Push-Location "$PWD\studio-native"
try {
    & cargo test
    if ($LASTEXITCODE -ne 0) { throw "cargo test failed" }
} finally { Pop-Location }

Write-Host "`n[2/5] Building v5.1.0 release binaries (Studio + CLI + LSP) & Windows zip..."
& "$PWD\scripts\package_runex_studio.ps1"

Write-Host "`n[3/5] Generating dist\SHA256SUMS.txt..."
$targets = @(
    "$PWD\dist\RUNEX-Studio-v5.1.0-windows-x64.zip",
    "$PWD\build\RUNEX-Studio.exe",
    "$PWD\build\runex.exe",
    "$PWD\build\runex-lsp.exe"
)
$lines = foreach ($f in $targets) {
    $h = (Get-FileHash -Algorithm SHA256 $f).Hash.ToLower()
    $name = Split-Path -Leaf $f
    "$h  $name"
}
[System.IO.File]::WriteAllText("$PWD\dist\SHA256SUMS.txt", ($lines -join "`n") + "`n", (New-Object System.Text.UTF8Encoding($false)))
$lines | ForEach-Object { Write-Host "  $_" }

Write-Host "`n[4/5] Verifying standalone runex.exe CLI & flagship apps..."
& "$PWD\build\runex.exe" --version
& "$PWD\build\runex.exe" types "$PWD\workspace\v23_compiler_demo.rx"
if ($LASTEXITCODE -ne 0) { throw "runex types failed" }
& "$PWD\build\runex.exe" test "$PWD\workspace\flagship\ai_neural_net.rx"
if ($LASTEXITCODE -ne 0) { throw "ai_neural_net.rx failed" }
& "$PWD\build\runex.exe" test "$PWD\workspace\flagship\pulse_analytics.rx"
if ($LASTEXITCODE -ne 0) { throw "pulse_analytics.rx failed" }
& "$PWD\build\runex.exe" test "$PWD\workspace\flagship\ai_trainer_and_table.rx"
if ($LASTEXITCODE -ne 0) { throw "ai_trainer_and_table.rx failed" }
& "$PWD\build\runex.exe" test "$PWD\workspace\flagship\devops_and_charts.rx"
if ($LASTEXITCODE -ne 0) { throw "devops_and_charts.rx failed" }
& "$PWD\build\runex.exe" test "$PWD\workspace\flagship\workspace_automator.rx"
if ($LASTEXITCODE -ne 0) { throw "workspace_automator.rx failed" }
& "$PWD\build\runex.exe" test "$PWD\workspace\flagship\apex_v4_world_demo.rx"
if ($LASTEXITCODE -ne 0) { throw "apex_v4_world_demo.rx failed" }
& "$PWD\build\runex.exe" test "$PWD\workspace\flagship\omega_v5_complete.rx"
if ($LASTEXITCODE -ne 0) { throw "omega_v5_complete.rx failed" }
& "$PWD\build\runex.exe" test "$PWD\workspace\flagship\ultra_clean_v51.rx"
if ($LASTEXITCODE -ne 0) { throw "ultra_clean_v51.rx failed" }

Write-Host "`n[5/5] Verifying standalone runex-lsp.exe JSON-RPC server..."
& "$PWD\build\runex-lsp.exe" --version
$m1 = '{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}'
$m2 = '{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///smoke.rx","text":"x = [1, 2)\n"}}}'
$m3 = '{"jsonrpc":"2.0","id":2,"method":"shutdown","params":null}'
$m4 = '{"jsonrpc":"2.0","method":"exit","params":null}'
$payload = ""
foreach ($m in @($m1, $m2, $m3, $m4)) {
    $len = [System.Text.Encoding]::UTF8.GetByteCount($m)
    $payload += "Content-Length: $len`r`n`r`n$m"
}
$lspOut = ($payload | & "$PWD\build\runex-lsp.exe") -join ""
if (-not $lspOut.Contains('"hoverProvider":true')) { throw "runex-lsp missing hoverProvider: $lspOut" }
if (-not $lspOut.Contains('publishDiagnostics')) { throw "runex-lsp missing publishDiagnostics: $lspOut" }
Write-Host "[OK] runex-lsp.exe verified live"

Write-Host "`n[RELEASE GATE PASSED] Ready for Public GitHub Release v5.1.0:"
Write-Host "  git add studio-native editors scripts workspace README.md README_RUNEX.md .github/workflows/studio-release.yml"
Write-Host "  git commit -m `"Release RUNEX v5.1.0 - Multi-Core AI, Native ML Training, DataFrame Engine & Installers`""
Write-Host "  git tag -a studio-v5.1.0 -m `"RUNEX v5.1.0`" && git push origin main --tags"