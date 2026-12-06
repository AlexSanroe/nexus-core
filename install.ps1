# NEXUS 1.0.0 Windows Installer
$ErrorActionPreference = "Stop"
$dest = "$HOME\.nexus\bin"
New-Item -ItemType Directory -Force $dest, "$HOME\.nexus\std", "$HOME\.nexus\studio", "$HOME\.nexus\tools\lsp" | Out-Null
Copy-Item "build\nexus.exe", "build\nexus-dyn.exe" $dest -Force
Copy-Item "build\nexusc.exe", "build\NEXUS-Studio.exe" $dest -Force -ErrorAction SilentlyContinue
Copy-Item "std\*.nxd" "$HOME\.nexus\std\" -Force
Copy-Item "tools\nexus-*.nxd" "$HOME\.nexus\tools\" -Force
Copy-Item "tools\studio\server.js", "tools\studio\index.html" "$HOME\.nexus\studio\" -Force -ErrorAction SilentlyContinue
Copy-Item "tools\lsp\nexus-lsp.js" "$HOME\.nexus\tools\lsp\" -Force -ErrorAction SilentlyContinue
Copy-Item "tools\c2nexus.js", "tools\nexus-pkg.js" "$HOME\.nexus\tools\" -Force -ErrorAction SilentlyContinue
$userPath = [Environment]::GetEnvironmentVariable("Path", "User")
if ($userPath -notlike "*$dest*") {
    [Environment]::SetEnvironmentVariable("Path", "$userPath;$dest", "User")
    Write-Host "Added $dest to User PATH (restart terminal to use 'nexus' globally)."
}
Write-Host "NEXUS 1.0.0 installed to $HOME\.nexus (11 std/ modules + 4 CLI devtools)"