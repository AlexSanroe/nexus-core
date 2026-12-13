$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
$exe = Join-Path $dir "RUNEX-Studio.exe"
$ico = Join-Path $dir "runex.ico"
$wsh = New-Object -ComObject WScript.Shell
foreach ($target in @(
    (Join-Path ([Environment]::GetFolderPath("Desktop")) "RUNEX Studio.lnk"),
    (Join-Path ([Environment]::GetFolderPath("Programs")) "RUNEX Studio.lnk")
)) {
    $sc = $wsh.CreateShortcut($target)
    $sc.TargetPath = $exe
    $sc.WorkingDirectory = $dir
    $sc.Description = "RUNEX Studio - Native Rust++ System IDE"
    if (Test-Path $ico) { $sc.IconLocation = "$ico,0" }
    $sc.Save()
}
Write-Host "[OK] Installed Desktop and Start Menu shortcuts for RUNEX Studio."