param(
    [string]$Repo = "AlexSanroe/nexus-core",
    [string]$LocalZip = "",
    [switch]$Check
)
$ErrorActionPreference = "Stop"
$dir = $PSScriptRoot
$runex = Join-Path $dir "runex.exe"
if (-not (Test-Path $runex)) { throw "runex.exe not found in $dir" }

# Close running Studio so RUNEX-Studio.exe can be upgraded cleanly
Get-Process -Name "RUNEX-Studio","runex-studio" -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue
Start-Sleep -Milliseconds 300

$argsList = @("upgrade", "--repo", $Repo, "--dir", $dir)
if ($Check) { $argsList += "--check" }
if (-not [string]::IsNullOrWhiteSpace($LocalZip)) { $argsList += @("--local", $LocalZip) }

& $runex @argsList
exit $LASTEXITCODE