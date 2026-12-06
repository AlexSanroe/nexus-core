Set-Location (Split-Path -Parent $PSScriptRoot)
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

Write-Host "=== [1/5] Building C bootstrap + VM + CLI + 3-stage self-hosted compiler ==="
powershell -ExecutionPolicy Bypass -File .\scripts\build_all.ps1
if ($LASTEXITCODE -ne 0) { throw "build_all.ps1 failed" }

Write-Host "`n=== [2/5] Running Stage 3 self-hosted compiler suite (all *_test.nx) ==="
powershell -ExecutionPolicy Bypass -File .\scripts\test_selfhost.ps1
if ($LASTEXITCODE -ne 0) { throw "test_selfhost.ps1 failed" }

Write-Host "`n=== [3/5] Running full nexus test suite (C compiler + 24 Dynamic VM suites) ==="
.\build\nexus.exe test
if ($LASTEXITCODE -ne 0) { throw "nexus test failed" }

Write-Host "`n=== [4/5] Verifying cross-target binary headers (ELF64 + Mach-O + ARM64) ==="
.\build\nexus.exe build examples/linux_hello.nx --target linux-x64 -o build/_v_linux.elf
if ($LASTEXITCODE -ne 0) { throw "linux-x64 failed" }
.\build\nexus.exe build examples/linux_hello.nx --target macho-x64 -o build/_v_macos.macho
if ($LASTEXITCODE -ne 0) { throw "macho-x64 failed" }
.\build\nexus.exe build examples/linux_hello.nx --target arm64 -o build/_v_arm64.elf
if ($LASTEXITCODE -ne 0) { throw "arm64 failed" }

$mElf = (([System.IO.File]::ReadAllBytes("$PWD\build\_v_linux.elf"))[0..3] | ForEach-Object { $_.ToString("X2") }) -join " "
$mMac = (([System.IO.File]::ReadAllBytes("$PWD\build\_v_macos.macho"))[0..3] | ForEach-Object { $_.ToString("X2") }) -join " "
$mArm = (([System.IO.File]::ReadAllBytes("$PWD\build\_v_arm64.elf"))[0..3] | ForEach-Object { $_.ToString("X2") }) -join " "
if ($mElf -ne "7F 45 4C 46") { throw "Bad linux-x64 ELF magic: $mElf" }
if ($mMac -ne "CF FA ED FE") { throw "Bad macho-x64 Mach-O magic: $mMac" }
if ($mArm -ne "7F 45 4C 46") { throw "Bad arm64 ELF magic: $mArm" }
Remove-Item build/_v_linux.elf, build/_v_macos.macho, build/_v_arm64.elf -Force -ErrorAction SilentlyContinue
Write-Host "  [PASS] ELF64 ($mElf), Mach-O64 ($mMac), ARM64 ELF64 ($mArm)"

Write-Host "`n=== [5/5] Generating build/SHA256SUMS.txt ==="
$bins = @("build/nexus.exe", "build/nexus_self.exe", "build/nexusc.exe", "build/nexus-dyn.exe")
$lines = foreach ($b in $bins) {
    $h = (Get-FileHash $b -Algorithm SHA256).Hash.ToLowerInvariant()
    "$h  $b"
}
[System.IO.File]::WriteAllText("$PWD\build\SHA256SUMS.txt", ($lines -join "`n") + "`n", $utf8NoBom)
$lines | ForEach-Object { Write-Host "  $_" }
Write-Host "`n[PASS] NEXUS full verification gate succeeded."