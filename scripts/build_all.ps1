Set-Location (Split-Path -Parent $PSScriptRoot)
New-Item -ItemType Directory -Force build | Out-Null

$nexuscSrcs = @(Get-ChildItem -Path "src" -Filter "*.c" |
    Where-Object {
        $_.Name -notin @("nexus_vm.c", "nexus_cli.c") -and
        ($_.Name -eq "main.c" -or ([System.IO.File]::ReadAllText($_.FullName) -notmatch '(?m)^\s*int\s+main\s*\('))
    } |
    Sort-Object Name |
    ForEach-Object { "src/$($_.Name)" })

Write-Host ("NEXUSC_SRCS (" + $nexuscSrcs.Count + "): " + ($nexuscSrcs -join " "))

& gcc -O3 -s -std=c11 -Wall -Wextra -Wno-format-truncation -Wno-unused-parameter @nexuscSrcs -o build/nexusc.exe -lm
if ($LASTEXITCODE -ne 0) {
    Get-ChildItem src | Sort-Object Name | Format-Table Name, Length -AutoSize
    throw "nexusc build failed"
}

& gcc -O3 -s -std=gnu11 -Wall -Wextra -Werror -Wno-format-truncation src/nexus_vm.c -o build/nexus-dyn.exe -lws2_32 -lwinhttp -luser32 -lgdi32 -lwinmm -lm
if ($LASTEXITCODE -ne 0) { throw "nexus-dyn build failed" }

& gcc -O3 -s -std=c11 -Wall -Wextra -Werror -Wno-format-truncation src/nexus_cli.c -o build/nexus.exe
if ($LASTEXITCODE -ne 0) { throw "nexus cli build failed" }

.\build\nexusc.exe --version
.\build\nexusc.exe build examples/linux_hello.nx --target linux-x64 -o build/_cross_linux.elf
if ($LASTEXITCODE -ne 0) { throw "linux-x64 build failed" }
.\build\nexusc.exe build examples/linux_hello.nx --target arm64 -o build/_cross_arm64.elf
if ($LASTEXITCODE -ne 0) { throw "arm64 build failed" }
.\build\nexusc.exe build tests/ir_opt_pass_test.nx --mode size --no-cache -o build/_dce_size.exe
if ($LASTEXITCODE -ne 0) { throw "ir_opt_pass_test size build failed" }
.\build\_dce_size.exe
if ($LASTEXITCODE -ne 0) { throw "ir_opt_pass_test run failed" }
Get-Item build/nexusc.exe, build/nexus-dyn.exe, build/nexus.exe, build/_cross_*.elf, build/_dce_size.exe | Select-Object Name, Length
.\build\nexusc.exe test

powershell -ExecutionPolicy Bypass -File .\scripts\bootstrap_selfhost.ps1
if ($LASTEXITCODE -ne 0) { throw "self-host bootstrap failed" }
