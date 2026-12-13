//! Background toolchain & environment probe for zero-setup onboarding.
use crate::runner::CREATE_NO_WINDOW;
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};

#[derive(Clone, Debug, Default)]
pub struct ToolchainStatus {
    pub rustc: Option<String>,
    pub cargo: Option<String>,
    pub rustup: Option<String>,
    pub runex_cli: Option<PathBuf>,
    pub on_path: bool,
    pub os_arch: String,
}

impl ToolchainStatus {
    pub fn ready(&self) -> bool {
        self.rustc.is_some() && self.cargo.is_some()
    }
}

fn cmd_first_line(program: &str, args: &[&str]) -> Option<String> {
    let mut cmd = Command::new(program);
    cmd.args(args)
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::null());
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        cmd.creation_flags(CREATE_NO_WINDOW);
    }
    let out = cmd.output().ok()?;
    if !out.status.success() {
        return None;
    }
    let text = String::from_utf8_lossy(&out.stdout);
    text.lines().next().map(|l| l.trim().to_string()).filter(|s| !s.is_empty())
}

pub fn find_runex_cli() -> Option<PathBuf> {
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            let sibling = dir.join(if cfg!(windows) { "runex.exe" } else { "runex" });
            if sibling.is_file() {
                return Some(sibling);
            }
        }
    }
    let build_cli = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .map(|p| p.join("build").join(if cfg!(windows) { "runex.exe" } else { "runex" }))?;
    if build_cli.is_file() { Some(build_cli) } else { None }
}

pub fn is_dir_on_path(dir: &Path) -> bool {
    let needle = dir.to_string_lossy().trim_end_matches(['\\', '/']).to_lowercase();
    if let Ok(path_var) = std::env::var("PATH") {
        if std::env::split_paths(&path_var).any(|p| {
            p.to_string_lossy().trim_end_matches(['\\', '/']).to_lowercase() == needle
        }) {
            return true;
        }
    }
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        if let Ok(out) = Command::new("reg")
            .args(["query", "HKCU\\Environment", "/v", "Path"])
            .creation_flags(CREATE_NO_WINDOW)
            .output()
        {
            if out.status.success() {
                let s = String::from_utf8_lossy(&out.stdout).to_lowercase();
                if s.split([';', '\r', '\n']).any(|seg| {
                    let t = seg.trim().trim_end_matches(['\\', '/']);
                    t == needle || t.ends_with(&format!(" {needle}")) || t.ends_with(&format!("\t{needle}"))
                }) {
                    return true;
                }
            }
        }
    }
    false
}

pub fn probe() -> ToolchainStatus {
    let runex_cli = find_runex_cli();
    let on_path = runex_cli
        .as_ref()
        .and_then(|p| p.parent())
        .map(is_dir_on_path)
        .unwrap_or(false);
    ToolchainStatus {
        rustc: cmd_first_line("rustc", &["--version"]),
        cargo: cmd_first_line("cargo", &["--version"]),
        rustup: cmd_first_line("rustup", &["--version"]),
        runex_cli,
        on_path,
        os_arch: format!("{} / {}", std::env::consts::OS, std::env::consts::ARCH),
    }
}

pub fn add_dir_to_user_path(dir: &Path) -> Result<String, String> {
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        let escaped = dir.to_string_lossy().replace('\'', "''");
        let ps = format!(
            "$d = '{escaped}'; $c = [Environment]::GetEnvironmentVariable('Path','User'); if(-not $c){{$c=''}}; $p = $c -split ';' | Where-Object {{$_ -ne ''}}; if($p -notcontains $d){{[Environment]::SetEnvironmentVariable('Path', (($p + $d) -join ';'), 'User'); 'ADDED'}} else {{'EXISTS'}}"
        );
        let out = Command::new("powershell")
            .args(["-NoProfile", "-Command", &ps])
            .creation_flags(CREATE_NO_WINDOW)
            .output()
            .map_err(|e| format!("PowerShell failed: {e}"))?;
        if !out.status.success() {
            return Err(String::from_utf8_lossy(&out.stderr).trim().to_string());
        }
        let s = String::from_utf8_lossy(&out.stdout);
        if s.contains("ADDED") {
            Ok(format!("Added {} to User PATH (open a new terminal to use `runex`).", dir.display()))
        } else {
            Ok(format!("{} is already in User PATH.", dir.display()))
        }
    }
    #[cfg(not(windows))]
    {
        Ok(format!("Add `export PATH=\"{}:$PATH\"` to your shell profile.", dir.display()))
    }
}

pub fn open_rustup_website() {
    #[cfg(windows)]
    { let _ = Command::new("cmd").args(["/C", "start", "", "https://rustup.rs"]).spawn(); }
    #[cfg(target_os = "macos")]
    { let _ = Command::new("open").arg("https://rustup.rs").spawn(); }
    #[cfg(all(unix, not(target_os = "macos")))]
    { let _ = Command::new("xdg-open").arg("https://rustup.rs").spawn(); }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn probe_runs_cleanly_without_panicking() {
        let st = probe();
        assert!(!st.os_arch.is_empty());
    }
}