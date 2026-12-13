$binDir = Join-Path "$HOME\nexus-core" "build"
$cur = [Environment]::GetEnvironmentVariable("Path", "User")
if (-not $cur) { $cur = "" }
$parts = $cur -split ';' | Where-Object { $_ -ne "" }
if ($parts -notcontains $binDir) {
    [Environment]::SetEnvironmentVariable("Path", (($parts + $binDir) -join ';'), "User")
    Write-Host "[OK] Added $binDir to User PATH. Open a new terminal to run 'runex' anywhere."
} else {
    Write-Host "[OK] $binDir is already in User PATH."
}