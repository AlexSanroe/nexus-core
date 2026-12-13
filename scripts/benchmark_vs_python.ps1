$ErrorActionPreference = "Stop"
Set-Location "$HOME\nexus-core"
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$benchDir = "$PWD\out\bench"
New-Item -ItemType Directory -Force -Path $benchDir | Out-Null

$rxLines = @(
    'bench "RUNEX v3.1 (10M sum + 200K dot + 192x192 multi-core mat.pmul)" {',
    '    total = 0',
    '    for i 1..=10M {',
    '        total += i',
    '    }',
    '    a = vec.range(0, 200K)',
    '    b = vec.ones(200K)',
    '    d = vec.dot(a, b)',
    '    m1 = mat.ones(192, 192)',
    '    m2 = mat.scale(mat.eye(192), 3.0)',
    '    mm = mat.pmul(m1, m2)',
    '    say "sum={total} dot={d} mm00={mm[0][0]}"',
    '}'
)
$rxFile = "$benchDir\arena_v31.rx"
[System.IO.File]::WriteAllText($rxFile, ($rxLines -join "`n") + "`n", $utf8NoBom)

Write-Host "`n=== RUNEX v3.1 MULTI-CORE vs PYTHON: BENCHMARK ARENA ==="
$prevEap = $ErrorActionPreference
$ErrorActionPreference = "Continue"
$maxOut = & "$PWD\build\runex.exe" build $rxFile --max 2>&1
$maxCode = $LASTEXITCODE
$ErrorActionPreference = $prevEap
if ($maxCode -ne 0) { throw "runex build --max failed: $maxOut" }

$rxExe = ($maxOut | Out-String -Stream | Select-String -Pattern 'exported binary:\s*(.+)$' | ForEach-Object { $_.Matches[0].Groups[1].Value.Trim() } | Select-Object -Last 1)
if (-not $rxExe -or -not (Test-Path $rxExe)) { throw "Could not locate exported binary: $maxOut" }

$sw = [System.Diagnostics.Stopwatch]::StartNew()
$rxRunOut = & $rxExe
$sw.Stop()
$rxRunOut | ForEach-Object { Write-Host $_ }
$rxWallMs = [math]::Round($sw.Elapsed.TotalMilliseconds, 2)
$rxBenchLine = ($rxRunOut | Select-String -Pattern ':\s*([0-9.]+)\s*ms' | Select-Object -Last 1)
$rxComputeMs = if ($rxBenchLine) { [double]$rxBenchLine.Matches[0].Groups[1].Value } else { $rxWallMs }
$rxMaxKb = [math]::Round((Get-Item $rxExe).Length / 1KB, 1)

$ErrorActionPreference = "Continue"
$tinyOut = & "$PWD\build\runex.exe" build $rxFile --tiny 2>&1
$ErrorActionPreference = $prevEap
$rxTinyExe = ($tinyOut | Out-String -Stream | Select-String -Pattern 'exported binary:\s*(.+)$' | ForEach-Object { $_.Matches[0].Groups[1].Value.Trim() } | Select-Object -Last 1)
$rxTinyKb = [math]::Round((Get-Item $rxTinyExe).Length / 1KB, 1)

Write-Host ("RUNEX v3.1     : compute {0} ms | wall {1} ms | binary {2} KB (--tiny {3} KB)" -f $rxComputeMs, $rxWallMs, $rxMaxKb, $rxTinyKb)

$pyCmd = Get-Command python -ErrorAction SilentlyContinue
if (-not $pyCmd) { $pyCmd = Get-Command python3 -ErrorAction SilentlyContinue }
if ($pyCmd) {
    $pyLines = @(
        'import time',
        't0 = time.perf_counter()',
        'total = 0',
        'for i in range(1, 10_000_001):',
        '    total += i',
        'a = [float(i) for i in range(200_000)]',
        'b = [1.0] * 200_000',
        'd = sum(x * y for x, y in zip(a, b))',
        'n = 192',
        'm1 = [[1.0] * n for _ in range(n)]',
        'm2 = [[3.0 if i == j else 0.0 for j in range(n)] for i in range(n)]',
        'mm = [[sum(m1[r][k] * m2[k][c] for k in range(n)) for c in range(n)] for r in range(n)]',
        'dt = (time.perf_counter() - t0) * 1000',
        'print(f"sum={total} dot={d} mm00={mm[0][0]}")',
        'print(f"PYTHON_MS={dt:.2f}")'
    )
    $pyFile = "$benchDir\arena_v31.py"
    [System.IO.File]::WriteAllText($pyFile, ($pyLines -join "`n") + "`n", $utf8NoBom)
    $pyOut = & $pyCmd.Source $pyFile
    $pyOut | ForEach-Object { Write-Host $_ }
    $pyMsLine = ($pyOut | Select-String -Pattern '^PYTHON_MS=([0-9.]+)$' | Select-Object -Last 1)
    if ($pyMsLine -and $rxComputeMs -gt 0) {
        $pyMs = [double]$pyMsLine.Matches[0].Groups[1].Value
        Write-Host ("COMPUTE SPEEDUP: RUNEX v3.1 is ~{0}x faster than pure Python (wall-clock: ~{1}x faster)" -f ([math]::Round($pyMs / $rxComputeMs, 1)), ([math]::Round($pyMs / $rxWallMs, 1)))
    }
}