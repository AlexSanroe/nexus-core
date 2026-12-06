Set-Location (Split-Path -Parent $PSScriptRoot)
New-Item -ItemType Directory -Force build | Out-Null

Write-Host "=== NEXUS 3-Stage Self-Hosting Bootstrap ==="
if (-not (Test-Path "build/nexusc.exe")) {
    Write-Host "[0/3] Building C bootstrap compiler (nexusc.exe)..."
    powershell -ExecutionPolicy Bypass -File .\scripts\build_all.ps1
    if ($LASTEXITCODE -ne 0) { throw "Bootstrap C build failed" }
}

Remove-Item build/nexus_self_s*.exe -Force -ErrorAction SilentlyContinue

Write-Host "[1/3] Stage 1: C bootstrap (nexusc.exe) -> build/nexus_self_s1.exe"
.\build\nexusc.exe build selfhost/nexus_self.nx --no-cache -o build/nexus_self_s1.exe
if ($LASTEXITCODE -ne 0) { throw "Stage 1 failed" }

Write-Host "[2/3] Stage 2: Stage 1 (nexus_self_s1.exe) -> build/nexus_self_s2.exe"
.\build\nexus_self_s1.exe build selfhost/nexus_self.nx --target native -o build/nexus_self_s2.exe
if ($LASTEXITCODE -ne 0) { throw "Stage 2 failed" }

Write-Host "[3/3] Stage 3: Stage 2 (nexus_self_s2.exe) -> build/nexus_self_s3.exe"
.\build\nexus_self_s2.exe build selfhost/nexus_self.nx --target native -o build/nexus_self_s3.exe
if ($LASTEXITCODE -ne 0) { throw "Stage 3 failed" }

$h1 = (Get-FileHash build/nexus_self_s1.exe -Algorithm SHA256).Hash
$h2 = (Get-FileHash build/nexus_self_s2.exe -Algorithm SHA256).Hash
$h3 = (Get-FileHash build/nexus_self_s3.exe -Algorithm SHA256).Hash

Write-Host "Stage 1 SHA256: $h1 ($((Get-Item build/nexus_self_s1.exe).Length) bytes)"
Write-Host "Stage 2 SHA256: $h2 ($((Get-Item build/nexus_self_s2.exe).Length) bytes)"
Write-Host "Stage 3 SHA256: $h3 ($((Get-Item build/nexus_self_s3.exe).Length) bytes)"

if ($h2 -ne $h3) {
    throw "BOOTSTRAP MISMATCH: Stage 2 and Stage 3 binaries differ!"
}

Copy-Item build/nexus_self_s3.exe build/nexus_self.exe -Force
Write-Host "[PASS] Fixed point reached (Stage 2 == Stage 3). Promoted to build/nexus_self.exe."