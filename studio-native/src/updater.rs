//! Built-in portable toolchain activation, automatic cache pruning, and fast self-upgrade engine.

use crate::runner;
use std::env;
use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

pub const DEFAULT_REPO: &str = "AlexSanroe/nexus-core";

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ReleaseInfo {
    pub tag: String,
    pub version: String,
    pub asset_name: String,
    pub download_url: String,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UpgradeReport {
    pub files_updated: usize,
    pub preserved_toolchain: bool,
    pub install_dir: PathBuf,
}

pub fn parse_semver(raw: &str) -> (u64, u64, u64) {
    let cleaned = raw
        .trim()
        .trim_start_matches("studio-")
        .trim_start_matches('v')
        .trim_start_matches('V');
    let mut parts = cleaned.split('.');
    let major = parts.next().and_then(|s| s.parse::<u64>().ok()).unwrap_or(0);
    let minor = parts.next().and_then(|s| s.parse::<u64>().ok()).unwrap_or(0);
    let patch = parts
        .next()
        .and_then(|s| s.split(|c: char| !c.is_ascii_digit()).next())
        .and_then(|s| s.parse::<u64>().ok())
        .unwrap_or(0);
    (major, minor, patch)
}

pub fn is_newer(remote: &str, current: &str) -> bool {
    parse_semver(remote) > parse_semver(current)
}

pub fn bundled_toolchain_dir() -> Option<PathBuf> {
    if let Ok(v) = env::var("RUNEX_BUNDLED_TOOLCHAIN") {
        let p = PathBuf::from(v);
        if p.is_dir() { return Some(p); }
    }
    let exe = env::current_exe().ok()?;
    let dir = exe.parent()?;
    let rustc_name = if cfg!(windows) { "rustc.exe" } else { "rustc" };
    for cand in [dir.join("toolchain"), dir.join("..").join("toolchain")] {
        if cand.join("bin").join(rustc_name).is_file() {
            return Some(cand);
        }
    }
    None
}

pub fn activate_bundled_toolchain() -> Option<PathBuf> {
    let tc = bundled_toolchain_dir()?;
    let bin_dir = tc.join("bin");
    let mut extra_paths: Vec<PathBuf> = vec![bin_dir.clone()];
    for sub in ["mingw64/bin", "mingw/bin", "llvm/bin", "bin"] {
        let p = tc.join(sub);
        if p.is_dir() && !extra_paths.contains(&p) {
            extra_paths.push(p);
        }
    }
    if let Ok(exe) = env::current_exe() {
        if let Some(ed) = exe.parent() {
            let ed_buf = ed.to_path_buf();
            if !extra_paths.contains(&ed_buf) { extra_paths.push(ed_buf); }
        }
    }
    let existing = env::var_os("PATH").unwrap_or_default();
    let mut paths: Vec<PathBuf> = extra_paths;
    for p in env::split_paths(&existing) {
        if !paths.contains(&p) { paths.push(p); }
    }
    if let Ok(joined) = env::join_paths(paths) {
        env::set_var("PATH", joined);
    }
    let rustc_bin = bin_dir.join(if cfg!(windows) { "rustc.exe" } else { "rustc" });
    let cargo_bin = bin_dir.join(if cfg!(windows) { "cargo.exe" } else { "cargo" });
    if rustc_bin.is_file() { env::set_var("RUSTC", &rustc_bin); }
    if cargo_bin.is_file() { env::set_var("CARGO", &cargo_bin); }
    env::set_var("RUNEX_BUNDLED_TOOLCHAIN", &tc);
    Some(tc)
}

pub fn cleanup_old_binaries() {
    let Ok(exe) = env::current_exe() else { return; };
    let Some(dir) = exe.parent() else { return; };
    let Ok(rd) = fs::read_dir(dir) else { return; };
    for entry in rd.flatten() {
        let p = entry.path();
        if let Some(name) = p.file_name().and_then(|s| s.to_str()) {
            if name.ends_with(".old") {
                let _ = fs::remove_file(&p);
            }
        }
    }
}

pub fn prune_rx_cache_dir(rx_bin_dir: &Path, max_keep: usize) -> (usize, u64) {
    let Ok(rd) = fs::read_dir(rx_bin_dir) else { return (0, 0); };
    let mut files: Vec<(PathBuf, std::time::SystemTime, u64)> = Vec::new();
    for entry in rd.flatten() {
        let p = entry.path();
        if p.is_file() {
            let meta = entry.metadata().ok();
            let modified = meta
                .as_ref()
                .and_then(|m| m.modified().ok())
                .unwrap_or(std::time::SystemTime::UNIX_EPOCH);
            let len = meta.as_ref().map(|m| m.len()).unwrap_or(0);
            files.push((p, modified, len));
        }
    }
    if files.len() <= max_keep {
        return (0, 0);
    }
    files.sort_by(|a, b| b.1.cmp(&a.1));
    let mut removed = 0usize;
    let mut freed = 0u64;
    for (p, _, len) in files.into_iter().skip(max_keep) {
        if fs::remove_file(&p).is_ok() {
            removed += 1;
            freed += len;
        }
    }
    (removed, freed)
}

pub fn prune_rx_cache(max_keep: usize) -> (usize, u64) {
    prune_rx_cache_dir(&runner::cache_root().join("rx-bin"), max_keep)
}

fn ps_quote(s: &str) -> String {
    format!("'{}'", s.replace('\'', "''"))
}

pub fn check_latest(repo: &str) -> Result<ReleaseInfo, String> {
    let url = format!("https://api.github.com/repos/{repo}/releases/latest");
    #[cfg(windows)]
    let output = {
        let script = format!(
            "$ProgressPreference='SilentlyContinue'; \
             $h=@{{'Accept'='application/vnd.github+json';'X-GitHub-Api-Version'='2026-03-10';'User-Agent'='RUNEX-Updater'}}; \
             $r=Invoke-RestMethod -Uri {} -Headers $h -TimeoutSec 15; \
             $a=$r.assets | Where-Object {{ $_.name -like '*windows-x64.zip' -and $_.name -notlike '*ALL-IN-ONE*' }} | Select-Object -First 1; \
             if (-not $a) {{ $a=$r.assets | Where-Object {{ $_.name -like '*.zip' }} | Select-Object -First 1 }}; \
             Write-Output ($r.tag_name + '|' + $(if($a){{$a.name}}else{{''}}) + '|' + $(if($a){{$a.browser_download_url}}else{{''}}))",
            ps_quote(&url)
        );
        Command::new("powershell")
            .args(["-NoProfile", "-NonInteractive", "-Command", &script])
            .output()
            .map_err(|e| format!("Failed to launch PowerShell: {e}"))?
    };
    #[cfg(not(windows))]
    let output = {
        let script = format!(
            "curl -fsSL -H 'Accept: application/vnd.github+json' -H 'X-GitHub-Api-Version: 2026-03-10' -H 'User-Agent: RUNEX-Updater' '{}'",
            url.replace('\'', "")
        );
        Command::new("sh")
            .args(["-c", &script])
            .output()
            .map_err(|e| format!("Failed to launch curl: {e}"))?
    };

    if !output.status.success() {
        let err = String::from_utf8_lossy(&output.stderr).trim().to_string();
        return Err(if err.is_empty() {
            "Could not reach GitHub Releases API (check internet or published releases).".into()
        } else {
            err
        });
    }
    let raw = String::from_utf8_lossy(&output.stdout).trim().to_string();
    #[cfg(windows)]
    {
        let mut parts = raw.splitn(3, '|');
        let tag = parts.next().unwrap_or("").trim().to_string();
        let asset_name = parts.next().unwrap_or("").trim().to_string();
        let download_url = parts.next().unwrap_or("").trim().to_string();
        if tag.is_empty() {
            return Err("No published release tag found on GitHub.".into());
        }
        let (maj, min, pat) = parse_semver(&tag);
        Ok(ReleaseInfo {
            tag,
            version: format!("{maj}.{min}.{pat}"),
            asset_name,
            download_url,
        })
    }
    #[cfg(not(windows))]
    {
        let tag = extract_json_str(&raw, "tag_name").ok_or("No tag_name in release JSON")?;
        let download_url = extract_json_str(&raw, "browser_download_url").unwrap_or_default();
        let asset_name = download_url.rsplit('/').next().unwrap_or("").to_string();
        let (maj, min, pat) = parse_semver(&tag);
        Ok(ReleaseInfo {
            tag,
            version: format!("{maj}.{min}.{pat}"),
            asset_name,
            download_url,
        })
    }
}

#[cfg(not(windows))]
fn extract_json_str(json: &str, key: &str) -> Option<String> {
    let needle = format!("\"{key}\"");
    let idx = json.find(&needle)?;
    let rest = &json[idx + needle.len()..];
    let colon = rest.find(':')?;
    let after = rest[colon + 1..].trim_start();
    let after = after.strip_prefix('"')?;
    let end = after.find('"')?;
    Some(after[..end].to_string())
}

fn copy_upgrade_tree(src: &Path, dst: &Path) -> Result<usize, String> {
    fs::create_dir_all(dst).map_err(|e| format!("Cannot create {}: {e}", dst.display()))?;
    let mut count = 0usize;
    let rd = fs::read_dir(src).map_err(|e| format!("Cannot read {}: {e}", src.display()))?;
    for entry in rd.flatten() {
        let name = entry.file_name();
        if name.to_string_lossy().eq_ignore_ascii_case("toolchain") {
            continue;
        }
        let sp = entry.path();
        let dp = dst.join(&name);
        if sp.is_dir() {
            count += copy_upgrade_tree(&sp, &dp)?;
        } else if sp.is_file() {
            if dp.exists() {
                if fs::copy(&sp, &dp).is_err() {
                    let backup = dp.with_extension(format!(
                        "{}.old",
                        dp.extension().and_then(|s| s.to_str()).unwrap_or("bin")
                    ));
                    let _ = fs::remove_file(&backup);
                    fs::rename(&dp, &backup).map_err(|e| {
                        format!("Cannot swap running file {} (close RUNEX Studio first): {e}", dp.display())
                    })?;
                    fs::copy(&sp, &dp).map_err(|e| format!("Cannot install {}: {e}", dp.display()))?;
                }
            } else {
                fs::copy(&sp, &dp).map_err(|e| format!("Cannot install {}: {e}", dp.display()))?;
            }
            count += 1;
        }
    }
    Ok(count)
}

pub fn upgrade_from_zip(zip_path: &Path, install_dir: &Path) -> Result<UpgradeReport, String> {
    if !zip_path.is_file() {
        return Err(format!("Upgrade archive not found: {}", zip_path.display()));
    }
    let stage = env::temp_dir().join(format!("runex-upgrade-{}", std::process::id()));
    let _ = fs::remove_dir_all(&stage);
    fs::create_dir_all(&stage).map_err(|e| e.to_string())?;

    #[cfg(windows)]
    let status = {
        let script = format!(
            "$ProgressPreference='SilentlyContinue'; Expand-Archive -Path {} -DestinationPath {} -Force",
            ps_quote(&zip_path.display().to_string()),
            ps_quote(&stage.display().to_string())
        );
        Command::new("powershell")
            .args(["-NoProfile", "-NonInteractive", "-Command", &script])
            .status()
            .map_err(|e| format!("Expand-Archive failed: {e}"))?
    };
    #[cfg(not(windows))]
    let status = Command::new("unzip")
        .args(["-o", "-q", &zip_path.display().to_string(), "-d", &stage.display().to_string()])
        .status()
        .map_err(|e| format!("unzip failed: {e}"))?;

    if !status.success() {
        let _ = fs::remove_dir_all(&stage);
        return Err("Failed to extract upgrade archive.".into());
    }

    let preserved_toolchain = install_dir.join("toolchain").is_dir();
    let files_updated = copy_upgrade_tree(&stage, install_dir)?;
    let _ = fs::remove_dir_all(&stage);
    Ok(UpgradeReport {
        files_updated,
        preserved_toolchain,
        install_dir: install_dir.to_path_buf(),
    })
}

pub fn upgrade_online(repo: &str, install_dir: &Path) -> Result<(ReleaseInfo, Option<UpgradeReport>), String> {
    let rel = check_latest(repo)?;
    let current = env!("CARGO_PKG_VERSION");
    if !is_newer(&rel.version, current) {
        return Ok((rel, None));
    }
    if rel.download_url.is_empty() {
        return Err(format!("Release {} has no downloadable zip asset yet.", rel.tag));
    }
    let tmp_zip = env::temp_dir().join(format!("runex-dl-{}.zip", std::process::id()));
    #[cfg(windows)]
    let dl = {
        let script = format!(
            "$ProgressPreference='SilentlyContinue'; Invoke-WebRequest -Uri {} -OutFile {} -TimeoutSec 60",
            ps_quote(&rel.download_url),
            ps_quote(&tmp_zip.display().to_string())
        );
        Command::new("powershell")
            .args(["-NoProfile", "-NonInteractive", "-Command", &script])
            .status()
            .map_err(|e| format!("Download failed: {e}"))?
    };
    #[cfg(not(windows))]
    let dl = Command::new("curl")
        .args(["-fsSL", &rel.download_url, "-o", &tmp_zip.display().to_string()])
        .status()
        .map_err(|e| format!("Download failed: {e}"))?;

    if !dl.success() {
        let _ = fs::remove_file(&tmp_zip);
        return Err(format!("Failed to download {}", rel.download_url));
    }
    let rep = upgrade_from_zip(&tmp_zip, install_dir)?;
    let _ = fs::remove_file(&tmp_zip);
    Ok((rel, Some(rep)))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn semver_parsing_and_comparison() {
        assert_eq!(parse_semver("studio-v5.1.0"), (5, 1, 0));
        assert_eq!(parse_semver("v5.2.3"), (5, 2, 3));
        assert!(is_newer("studio-v5.2.0", "5.1.0"));
        assert!(!is_newer("studio-v5.1.0", "5.1.0"));
        assert!(!is_newer("studio-v5.0.9", "5.1.0"));
    }

    #[test]
    fn prune_rx_cache_keeps_newest_files() {
        let dir = env::temp_dir().join(format!("runex-prune-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        fs::create_dir_all(&dir).unwrap();
        for i in 0..5 {
            fs::write(dir.join(format!("bin_{i}.exe")), vec![0u8; 64]).unwrap();
        }
        let (removed, freed) = prune_rx_cache_dir(&dir, 2);
        assert_eq!(removed, 3);
        assert_eq!(freed, 192);
        assert_eq!(fs::read_dir(&dir).unwrap().count(), 2);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn local_zip_upgrade_preserves_bundled_toolchain() {
        let base = env::temp_dir().join(format!("runex-upg-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&base);
        let install = base.join("install");
        let tc_bin = install.join("toolchain").join("bin");
        let pkg = base.join("pkg");
        fs::create_dir_all(&tc_bin).unwrap();
        fs::create_dir_all(&pkg).unwrap();
        fs::write(tc_bin.join("rustc.exe"), b"keep-me").unwrap();
        fs::write(pkg.join("README.txt"), b"RUNEX v5.1.0").unwrap();
        let zip_p = base.join("update.zip");

        #[cfg(windows)]
        {
            let script = format!(
                "Compress-Archive -Path {} -DestinationPath {} -Force",
                ps_quote(&format!("{}\\*", pkg.display())),
                ps_quote(&zip_p.display().to_string())
            );
            let st = Command::new("powershell")
                .args(["-NoProfile", "-NonInteractive", "-Command", &script])
                .status()
                .unwrap();
            assert!(st.success());
            let rep = upgrade_from_zip(&zip_p, &install).unwrap();
            assert!(rep.files_updated >= 1);
            assert!(rep.preserved_toolchain);
            assert_eq!(fs::read_to_string(install.join("README.txt")).unwrap(), "RUNEX v5.1.0");
            assert_eq!(fs::read(tc_bin.join("rustc.exe")).unwrap(), b"keep-me");
        }
        let _ = fs::remove_dir_all(&base);
    }
}