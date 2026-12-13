//! Zero-dependency `runex.toml` project & package manifest manager.
use std::fs;
use std::path::{Path, PathBuf};

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RunexManifest {
    pub name: String,
    pub version: String,
    pub entry: String,
    pub profile: String,
    pub deps: Vec<(String, String)>,
}

impl Default for RunexManifest {
    fn default() -> Self {
        Self {
            name: "runex-app".to_string(),
            version: "0.1.0".to_string(),
            entry: "src/main.rx".to_string(),
            profile: "fast".to_string(),
            deps: Vec::new(),
        }
    }
}

pub fn parse_manifest(src: &str) -> RunexManifest {
    let mut m = RunexManifest::default();
    let mut section = String::new();
    for raw in src.replace("\r\n", "\n").lines() {
        let line = raw.split('#').next().unwrap_or("").trim();
        if line.is_empty() { continue; }
        if line.starts_with('[') && line.ends_with(']') {
            section = line[1..line.len() - 1].trim().to_string();
            continue;
        }
        let Some((k, v)) = line.split_once('=') else { continue; };
        let key = k.trim();
        let val = v.trim().trim_matches('"').to_string();
        match section.as_str() {
            "project" | "" => match key {
                "name" => m.name = val,
                "version" => m.version = val,
                "entry" => m.entry = val,
                "profile" => m.profile = val,
                _ => {}
            },
            "deps" | "dependencies" => {
                if let Some(pos) = m.deps.iter().position(|(dk, _)| dk == key) {
                    m.deps[pos].1 = val;
                } else {
                    m.deps.push((key.to_string(), val));
                }
            }
            _ => {}
        }
    }
    m
}

pub fn render_manifest(m: &RunexManifest) -> String {
    let mut out = format!(
        "[project]\nname = {:?}\nversion = {:?}\nentry = {:?}\nprofile = {:?}\n\n[deps]\n",
        m.name, m.version, m.entry, m.profile
    );
    for (k, v) in &m.deps {
        out.push_str(&format!("{k} = {:?}\n", v));
    }
    out
}

pub fn load_manifest(path: &Path) -> Result<RunexManifest, String> {
    let raw = fs::read_to_string(path).map_err(|e| format!("Cannot read {}: {e}", path.display()))?;
    Ok(parse_manifest(&raw))
}

pub fn init_project(root: &Path, name: &str) -> Result<PathBuf, String> {
    init_project_template(root, name, "default")
}

pub fn init_project_template(root: &Path, name: &str, template: &str) -> Result<PathBuf, String> {
    let clean = name
        .trim()
        .chars()
        .map(|c| if c.is_ascii_alphanumeric() || c == '-' || c == '_' { c } else { '-' })
        .collect::<String>();
    let pkg_name = if clean.is_empty() { "runex-app".to_string() } else { clean };
    let src_dir = root.join("src");
    fs::create_dir_all(&src_dir).map_err(|e| format!("Cannot create {}: {e}", src_dir.display()))?;

    let manifest_path = root.join("runex.toml");
    if manifest_path.exists() {
        return Err(format!("{} already exists", manifest_path.display()));
    }
    let m = RunexManifest { name: pkg_name.clone(), ..RunexManifest::default() };
    fs::write(&manifest_path, render_manifest(&m)).map_err(|e| e.to_string())?;

    let main_rx = src_dir.join("main.rx");
    if !main_rx.exists() {
        let starter = match template {
            "ai" => format!(
                "# {pkg_name} - RUNEX v3.1 Native AI Starter\n\
                 xs = [[1.0, 1.0], [2.0, 1.0], [1.0, 2.0], [3.0, 2.0]]\n\
                 ys = [6.0, 8.0, 9.0, 13.0]\n\
                 w = ai.fit_linear(xs, ys, 0.05, 1K)\n\
                 say \"Trained weights: {{w}} | Predict [4, 3] = {{ai.predict_linear([4.0, 3.0], w)}}\"\n"
            ),
            "data" => format!(
                "# {pkg_name} - RUNEX v3.1 Native Table & CSV Starter\n\
                 rows = csv.p(\"team,score\\nalpha,92\\nbeta,85\\nalpha,98\")\n\
                 say \"Avg score: {{tbl.avg(rows, \"score\")}} | Alpha sum: {{tbl.sum(tbl.filter(rows, \"team\", \"alpha\"), \"score\")}}\"\n\
                 say \"Counts: {{tbl.count_by(rows, \"team\")}}\"\n"
            ),
            "web" => format!(
                "# {pkg_name} - RUNEX v3.1 Native HTTP API Starter\n\
                 routes = map {{ \"/\": \"{pkg_name} running on RUNEX v3.1\", \"/health\": \"{{\\\"ok\\\":true}}\" }}\n\
                 say \"Serving {pkg_name} on http://127.0.0.1:8080\"\n\
                 http.serve(8080, routes)\n"
            ),
            _ => format!(
                "# {pkg_name} - Compact RUNEX Project\n\
                 fn sq(x: int) = x * x\n\n\
                 say \"Hello from {pkg_name}! 12^2 = {{sq(12)}}\"\n\
                 nums = [10, 25, 40, 55]\n\
                 say \"Top doubled: {{nums |> where x >= 25 |> map x * 2}} | Mean: {{nums |> vmean}}\"\n"
            ),
        };
        fs::write(&main_rx, starter).map_err(|e| e.to_string())?;
    }
    Ok(manifest_path)
}

pub fn add_dep(manifest_path: &Path, crate_name: &str, version: &str) -> Result<RunexManifest, String> {
    let cname = crate_name.trim();
    if cname.is_empty() || !cname.chars().all(|c| c.is_ascii_alphanumeric() || c == '-' || c == '_') {
        return Err(format!("Invalid crate name `{cname}`"));
    }
    let mut m = load_manifest(manifest_path)?;
    let ver = if version.trim().is_empty() { "*".to_string() } else { version.trim().to_string() };
    if let Some(pos) = m.deps.iter().position(|(k, _)| k == cname) {
        m.deps[pos].1 = ver;
    } else {
        m.deps.push((cname.to_string(), ver));
    }
    fs::write(manifest_path, render_manifest(&m)).map_err(|e| e.to_string())?;
    Ok(m)
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn manifest_roundtrip_and_init_add() {
        let dir = std::env::temp_dir().join(format!("runex-proj-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let mp = init_project(&dir, "rocket_app").unwrap();
        let m = add_dep(&mp, "rayon", "1.10").unwrap();
        assert_eq!(m.name, "rocket_app");
        assert_eq!(m.entry, "src/main.rx");
        assert_eq!(m.deps, vec![("rayon".to_string(), "1.10".to_string())]);
        let reloaded = load_manifest(&mp).unwrap();
        assert_eq!(reloaded, m);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn init_templates_create_valid_ai_and_data_starters() {
        let dir = std::env::temp_dir().join(format!("runex-tpl-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        init_project_template(&dir.join("ai_demo"), "ai_demo", "ai").unwrap();
        init_project_template(&dir.join("data_demo"), "data_demo", "data").unwrap();
        assert!(fs::read_to_string(dir.join("ai_demo/src/main.rx")).unwrap().contains("ai.fit_linear"));
        assert!(fs::read_to_string(dir.join("data_demo/src/main.rx")).unwrap().contains("tbl.count_by"));
        let _ = fs::remove_dir_all(&dir);
    }
}