Set-Location (Split-Path -Parent $PSScriptRoot)
New-Item -ItemType Directory -Force build | Out-Null

function Invoke-WithTimeout {
    param(
        [string]$FilePath,
        [string[]]$ArgumentList,
        [int]$TimeoutMs = 15000
    )
    $outF = "$PWD\build\_sh_stdout.tmp"
    $errF = "$PWD\build\_sh_stderr.tmp"
    Remove-Item $outF, $errF -Force -ErrorAction SilentlyContinue

    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $FilePath
    if ($ArgumentList -and $ArgumentList.Count -gt 0) {
        $psi.Arguments = ($ArgumentList | ForEach-Object { if ($_ -match '\s') { "`"$_`"" } else { $_ } }) -join " "
    }
    $psi.WorkingDirectory = $PWD.Path
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true

    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    [void]$p.Start()
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $errTask = $p.StandardError.ReadToEndAsync()

    $exited = $p.WaitForExit($TimeoutMs)
    if (-not $exited) {
        & taskkill /PID $p.Id /T /F 2>&1 | Out-Null
        return [pscustomobject]@{ TimedOut = $true; ExitCode = -1; Output = "TIMEOUT after $($TimeoutMs)ms" }
    }
    $p.WaitForExit()
    $text = ($outTask.Result + "`n" + $errTask.Result).Trim()
    return [pscustomobject]@{ TimedOut = $false; ExitCode = $p.ExitCode; Output = $text }
}

$tests = Get-ChildItem -Path "tests" -Filter "*_test.nx" | Sort-Object Name
$passed = 0
$failed = 0
$failures = @()

Write-Host "=== Testing Stage 3 Self-Hosted Compiler (15s timeout per step) ==="
foreach ($t in $tests) {
    $rel = "tests/$($t.Name)"
    $exe = "$PWD\build\_sh_test_tmp.exe"
    Remove-Item $exe -Force -ErrorAction SilentlyContinue

    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    $b = Invoke-WithTimeout -FilePath "$PWD\build\nexus_self.exe" -ArgumentList @("build", $rel, "--target", "native", "-o", $exe) -TimeoutMs 15000

    if ($b.TimedOut -or $b.ExitCode -ne 0 -or -not (Test-Path $exe)) {
        $sw.Stop()
        $failed++
        $tag = if ($b.TimedOut) { "TIMEOUT-BUILD" } else { "FAIL-BUILD" }
        $msg = (($b.Output -split "`r?`n") | Where-Object { $_.Trim() -ne "" } | Select-Object -First 2) -join " | "
        Write-Host ("  [{0,-13}] {1,-36} ({2} ms) :: {3}" -f $tag, $rel, $sw.ElapsedMilliseconds, $msg)
        $failures += "$rel ($tag): $msg"
        continue
    }

    $r = Invoke-WithTimeout -FilePath $exe -ArgumentList @() -TimeoutMs 15000
    $sw.Stop()
    Remove-Item $exe -Force -ErrorAction SilentlyContinue

    if (-not $r.TimedOut -and $r.ExitCode -eq 0) {
        $passed++
        Write-Host ("  [PASS         ] {0,-36} ({1} ms)" -f $rel, $sw.ElapsedMilliseconds)
    } else {
        $failed++
        $tag = if ($r.TimedOut) { "TIMEOUT-RUN" } else { "FAIL-RUN" }
        $msg = (($r.Output -split "`r?`n") | Where-Object { $_.Trim() -ne "" } | Select-Object -First 2) -join " | "
        Write-Host ("  [{0,-13}] {1,-36} (exit={2}, {3} ms) :: {4}" -f $tag, $rel, $r.ExitCode, $sw.ElapsedMilliseconds, $msg)
        $failures += "$rel ($tag exit=$($r.ExitCode)): $msg"
    }
}

Write-Host "`n[nexus_self test] Summary: $passed passed, $failed failed (total $($tests.Count))"
if ($failures.Count -gt 0) {
    Write-Host "`n=== Failure Details ==="
    $failures | ForEach-Object { Write-Host "  - $_" }
}
if ($failed -gt 0) { exit 1 }
