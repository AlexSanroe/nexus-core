param(
    [string]$Repo = "",
    [string]$InstallDir = "$env:LOCALAPPDATA\RUNEX",
    [switch]$WithVsCode
)
$ErrorActionPreference = "Stop"
New-Item -ItemType Directory -Force -Path $InstallDir | Out-Null

$localZip = Join-Path (Split-Path -Parent $PSScriptRoot) "dist\RUNEX-Studio-v5.1.0-windows-x64.zip"
if ([string]::IsNullOrWhiteSpace($Repo) -and (Test-Path $localZip)) {
    Write-Host "[RUNEX] Installing locally from $localZip -> $InstallDir"
    Expand-Archive -Path $localZip -DestinationPath $InstallDir -Force
} elseif (-not [string]::IsNullOrWhiteSpace($Repo)) {
    $url = "https://github.com/$Repo/releases/latest/download/RUNEX-Studio-windows-x64.zip"
    $tmpZip = Join-Path $env:TEMP "runex-latest.zip"
    Write-Host "[RUNEX] Downloading $url ..."
    Invoke-WebRequest -Uri $url -OutFile $tmpZip
    Expand-Archive -Path $tmpZip -DestinationPath $InstallDir -Force
    Remove-Item -Force $tmpZip
} else {
    throw "Pass -Repo <owner/repo> to download from GitHub Releases, or run from a built nexus-core checkout."
}

$userPath = [Environment]::GetEnvironmentVariable("Path", "User")
if (-not ($userPath -split ';' | Where-Object { $_ -eq $InstallDir })) {
    [Environment]::SetEnvironmentVariable("Path", "$userPath;$InstallDir", "User")
    Write-Host "[RUNEX] Added $InstallDir to User PATH (open a new terminal to use 'runex' anywhere)."
}
if ($WithVsCode -and (Test-Path "$InstallDir\runex.exe")) {
    & "$InstallDir\runex.exe" install-vscode
}
Write-Host "[OK] RUNEX installed to $InstallDir"