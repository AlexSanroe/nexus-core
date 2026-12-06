param(
    [string]$Version = "1.0.0",
    [switch]$RemoveBackupZip,
    [switch]$InitGit,
    [switch]$Commit
)

$ErrorActionPreference = "Stop"
Set-Location (Split-Path -Parent $PSScriptRoot)
$utf8NoBom = New-Object System.Text.UTF8Encoding($false)

$strayDashP = Join-Path $PWD.Path "-p"
if ([System.IO.Directory]::Exists($strayDashP)) {
    $entries = [System.IO.Directory]::GetFileSystemEntries($strayDashP)
    if ($entries.Length -eq 0) {
        [System.IO.Directory]::Delete($strayDashP)
        Write-Host "[CLEAN] Removed empty stray directory '-p'"
    } else {
        Write-Host "[WARN] Directory '-p' is not empty ($($entries.Length) item(s)); left untouched"
    }
}

$backupZip = Join-Path $PWD.Path ".github.zip"
if (Test-Path -LiteralPath $backupZip) {
    if ($RemoveBackupZip) {
        Remove-Item -LiteralPath $backupZip -Force
        Write-Host "[CLEAN] Removed .github.zip"
    } else {
        $giPath = Join-Path $PWD.Path ".gitignore"
        $gi = [System.IO.File]::ReadAllText($giPath).Replace("`r`n", "`n").TrimEnd()
        if ($gi -notmatch '(?m)^\.github\.zip$') {
            $gi = $gi + "`n.github.zip`n"
            [System.IO.File]::WriteAllText($giPath, $gi, $utf8NoBom)
            Write-Host "[CLEAN] Added .github.zip to .gitignore"
        }
    }
}

powershell -ExecutionPolicy Bypass -File .\scripts\package_release.ps1 -Version $Version
if ($LASTEXITCODE -ne 0) { throw "package_release.ps1 failed" }

$gitExe = $null
$gitCmd = Get-Command git -ErrorAction SilentlyContinue
if ($gitCmd) {
    $gitExe = $gitCmd.Source
} else {
    $candidates = @(
        (Join-Path $env:ProgramFiles "Git\cmd\git.exe"),
        (Join-Path ${env:ProgramFiles(x86)} "Git\cmd\git.exe"),
        (Join-Path $env:LOCALAPPDATA "Programs\Git\cmd\git.exe")
    ) | Where-Object { $_ -and (Test-Path -LiteralPath $_) }
    if ($candidates.Count -gt 0) { $gitExe = $candidates[0] }
}

if (-not $gitExe) {
    Write-Host "`n[INFO] Git is not installed on this machine."
    Write-Host "       Install via: winget install --id Git.Git -e --source winget"
    Write-Host "       Then open a new terminal and run: .\scripts\prepare_git_release.ps1 -InitGit -Commit"
    exit 0
}

Write-Host "`n[GIT] Using $gitExe"
& $gitExe --version

if ($InitGit -and -not (Test-Path ".git")) {
    & $gitExe init -b main
    if ($LASTEXITCODE -ne 0) { throw "git init failed" }
}

if (Test-Path ".git") {
    if ($Commit) {
        & $gitExe add -A
        if ($LASTEXITCODE -ne 0) { throw "git add failed" }
        & $gitExe commit -m "Release NEXUS $Version (self-hosted Stage-3 compiler + verified runtime)"
        if ($LASTEXITCODE -ne 0) { throw "git commit failed" }
    }
    Write-Host "`n=== Git Status ==="
    & $gitExe status -s | Select-Object -First 40
} else {
    Write-Host "[INFO] Repo not initialized yet. Run: .\scripts\prepare_git_release.ps1 -InitGit -Commit"
}
