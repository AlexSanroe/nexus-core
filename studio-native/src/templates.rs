//! Project and script templates for the scaffolding wizard.
//!
//! Templates are planned first (pure, testable strings), then written to disk
//! by [`create`]. Nothing here touches the network, and existing files are
//! never overwritten: a non-empty destination is a hard error so a wizard
//! mistake can never destroy user work.

use crate::transpiler;
use std::fs;
use std::path::PathBuf;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TemplateKind {
    RxHello,
    RxFullPower,
    RxWebServer,
    RxCli,
    RxData,
    CargoRustCli,
    CargoRustLib,
    CargoRxApp,
}

impl TemplateKind {
    pub const ALL: [TemplateKind; 8] = [
        TemplateKind::RxHello,
        TemplateKind::RxFullPower,
        TemplateKind::RxWebServer,
        TemplateKind::RxCli,
        TemplateKind::RxData,
        TemplateKind::CargoRustCli,
        TemplateKind::CargoRustLib,
        TemplateKind::CargoRxApp,
    ];

    pub fn label(self) -> &'static str {
        match self {
            TemplateKind::RxHello => "RUNEX script · Hello",
            TemplateKind::RxFullPower => "RUNEX · Full Rust++ Demo",
            TemplateKind::RxWebServer => "RUNEX · Native HTTP Server",
            TemplateKind::RxCli => "RUNEX script · CLI tasks",
            TemplateKind::RxData => "RUNEX script · Data crunch",
            TemplateKind::CargoRustCli => "Cargo project · Rust CLI",
            TemplateKind::CargoRustLib => "Cargo project · Rust library",
            TemplateKind::CargoRxApp => "Cargo project · RUNEX app",
        }
    }

    pub fn blurb(self) -> &'static str {
        match self {
            TemplateKind::RxHello => "A tiny .rx script that prints Unicode-safe output.",
            TemplateKind::RxFullPower => "Maps, parallel OS threads, try/catch, math, JSON & bench — zero raw Rust.",
            TemplateKind::RxWebServer => "Zero-crate native HTTP/TCP server & JSON response in ~15 lines.",
            TemplateKind::RxCli => "A command-line style .rx script with functions and loops.",
            TemplateKind::RxData => "A .rx worksheet using filters, select and benching.",
            TemplateKind::CargoRustCli => "A full Cargo binary crate emitting an executable in out/.",
            TemplateKind::CargoRustLib => "A documented Rust library crate with a unit test.",
            TemplateKind::CargoRxApp => "RUNEX source plus generated Rust in one Cargo project.",
        }
    }

    pub fn default_name(self) -> &'static str {
        match self {
            TemplateKind::RxHello => "hello",
            TemplateKind::RxFullPower => "rustpp-showcase",
            TemplateKind::RxWebServer => "http-server",
            TemplateKind::RxCli => "tasks",
            TemplateKind::RxData => "data-crunch",
            TemplateKind::CargoRustCli => "rust-cli",
            TemplateKind::CargoRustLib => "rust-lib",
            TemplateKind::CargoRxApp => "runex-app",
        }
    }

    pub fn extension(self) -> &'static str {
        match self {
            TemplateKind::RxHello | TemplateKind::RxFullPower | TemplateKind::RxWebServer | TemplateKind::RxCli | TemplateKind::RxData => "rx",
            _ => "toml",
        }
    }

    pub fn is_script(self) -> bool {
        matches!(
            self,
            TemplateKind::RxHello | TemplateKind::RxFullPower | TemplateKind::RxWebServer | TemplateKind::RxCli | TemplateKind::RxData
        )
    }

    pub fn is_cargo(self) -> bool {
        !self.is_script()
    }
}

#[derive(Clone, Debug)]
pub struct ProjectSpec {
    pub kind: TemplateKind,
    pub name: String,
    pub parent: PathBuf,
    pub gitignore: bool,
}

impl ProjectSpec {
    pub fn new(kind: TemplateKind, name: impl Into<String>, parent: impl Into<PathBuf>) -> Self {
        Self {
            kind,
            name: name.into(),
            parent: parent.into(),
            gitignore: true,
        }
    }

    pub fn normalized_name(&self) -> Result<String, String> {
        normalize_name(&self.name)
    }
}

#[derive(Clone, Debug)]
pub struct PlannedFile {
    pub relative: PathBuf,
    pub contents: String,
}

#[derive(Clone, Debug)]
pub struct Plan {
    pub root: PathBuf,
    pub files: Vec<PlannedFile>,
}

#[derive(Clone, Debug)]
pub struct Scaffold {
    pub root: PathBuf,
    pub files: Vec<PathBuf>,
}

/// Normalize a user-typed name into a legal Cargo package / file stem.
pub fn normalize_name(raw: &str) -> Result<String, String> {
    let trimmed = raw.trim();
    if trimmed.is_empty() {
        return Err("Give the project a name first.".to_string());
    }
    let mut out = String::with_capacity(trimmed.len());
    let mut last_dash = false;
    for ch in trimmed.chars() {
        let mapped = if ch.is_ascii_alphanumeric() {
            ch.to_ascii_lowercase()
        } else if ch == '_' || ch == '-' || ch == ' ' || ch == '.' {
            '-'
        } else if ch.is_alphanumeric() {
            // Cargo names are ASCII; transliterate simple accented letters.
            match ch {
                'á' | 'à' | 'â' | 'ä' | 'ã' | 'å' => 'a',
                'é' | 'è' | 'ê' | 'ë' => 'e',
                'í' | 'ì' | 'î' | 'ï' => 'i',
                'ó' | 'ò' | 'ô' | 'ö' | 'õ' => 'o',
                'ú' | 'ù' | 'û' | 'ü' => 'u',
                'ñ' => 'n',
                'ç' => 'c',
                _ => '-',
            }
        } else {
            '-'
        };
        if mapped == '-' {
            if !out.is_empty() && !last_dash {
                out.push('-');
                last_dash = true;
            }
        } else {
            out.push(mapped);
            last_dash = false;
        }
    }
    let out = out.trim_matches('-').to_string();
    if out.is_empty() {
        return Err("That name has no letters or digits in it.".to_string());
    }
    if out.len() > 64 {
        return Err("Keep the name under 64 characters.".to_string());
    }
    if out.chars().next().map(|c| c.is_ascii_digit()).unwrap_or(false) {
        Ok(format!("app-{out}"))
    } else {
        Ok(out)
    }
}

pub fn plan(spec: &ProjectSpec) -> Result<Plan, String> {
    let name = spec.normalized_name()?;
    if spec.kind.is_script() {
        let root = spec.parent.clone();
        let file = format!("{name}.rx");
        Ok(Plan {
            root,
            files: vec![PlannedFile {
                relative: PathBuf::from(file),
                contents: rx_script(spec.kind, &name),
            }],
        })
    } else {
        let root = spec.parent.join(&name);
        let mut files = Vec::new();
        match spec.kind {
            TemplateKind::CargoRustCli => {
                files.push(PlannedFile {
                    relative: PathBuf::from("Cargo.toml"),
                    contents: cargo_toml(&name, "A native Rust command-line application.", ""),
                });
                files.push(PlannedFile {
                    relative: PathBuf::from("src").join("main.rs"),
                    contents: rust_cli_source(&name),
                });
            }
            TemplateKind::CargoRustLib => {
                files.push(PlannedFile {
                    relative: PathBuf::from("Cargo.toml"),
                    contents: cargo_toml(&name, "A native Rust library.", ""),
                });
                files.push(PlannedFile {
                    relative: PathBuf::from("src").join("lib.rs"),
                    contents: rust_lib_source(&name),
                });
            }
            TemplateKind::CargoRxApp => {
                let rx = rx_script(TemplateKind::CargoRxApp, &name);
                let result = transpiler::transpile_nx(&rx);
                if result.has_errors() {
                    let details = result
                        .errors
                        .iter()
                        .map(|e| format!("line {}: {}", e.line, e.message))
                        .collect::<Vec<_>>()
                        .join("; ");
                    return Err(format!("template failed to transpile: {details}"));
                }
                files.push(PlannedFile {
                    relative: PathBuf::from("app.rx"),
                    contents: rx,
                });
                files.push(PlannedFile {
                    relative: PathBuf::from("Cargo.toml"),
                    contents: cargo_toml(
                        &name,
                        "A RUNEX application generated into Rust.",
                        &transpiler::format_deps_toml(&result.crates),
                    ),
                });
                files.push(PlannedFile {
                    relative: PathBuf::from("src").join("main.rs"),
                    contents: result.rust_code,
                });
            }
            _ => unreachable!("script templates handled above"),
        }
        files.push(PlannedFile {
            relative: PathBuf::from("README.md"),
            contents: readme(spec.kind, &name),
        });
        if spec.gitignore {
            files.push(PlannedFile {
                relative: PathBuf::from(".gitignore"),
                contents: "/target\n/out\n*.pdb\n".to_string(),
            });
        }
        Ok(Plan { root, files })
    }
}

/// Write a planned scaffold. Refuses to overwrite existing files or write into
/// a non-empty project directory.
pub fn create(spec: &ProjectSpec) -> Result<Scaffold, String> {
    let plan = plan(spec)?;
    if plan.root.exists() {
        if spec.kind.is_cargo() {
            let mut entries = fs::read_dir(&plan.root)
                .map_err(|e| format!("cannot inspect {}: {e}", plan.root.display()))?;
            if entries.next().is_some() {
                return Err(format!(
                    "{} already exists and is not empty.",
                    plan.root.display()
                ));
            }
        }
    }
    for file in &plan.files {
        let target = plan.root.join(&file.relative);
        if target.exists() {
            return Err(format!("{} already exists.", target.display()));
        }
    }
    fs::create_dir_all(&plan.root)
        .map_err(|e| format!("cannot create {}: {e}", plan.root.display()))?;
    let mut written = Vec::new();
    for file in &plan.files {
        let target = plan.root.join(&file.relative);
        if let Some(parent) = target.parent() {
            fs::create_dir_all(parent)
                .map_err(|e| format!("cannot create {}: {e}", parent.display()))?;
        }
        fs::write(&target, &file.contents)
            .map_err(|e| format!("cannot write {}: {e}", target.display()))?;
        written.push(target);
    }
    Ok(Scaffold {
        root: plan.root,
        files: written,
    })
}

fn cargo_toml(name: &str, description: &str, extra_deps: &str) -> String {
    let mut deps = extra_deps.trim_end().to_string();
    if deps.is_empty() {
        deps = String::new();
    } else {
        deps.push('\n');
    }
    format!(
        "[package]\nname = \"{name}\"\nversion = \"0.1.0\"\nedition = \"2021\"\ndescription = \"{description}\"\nlicense = \"MIT\"\n\n[dependencies]\n{deps}\n[profile.release]\nopt-level = \"z\"\nlto = \"thin\"\npanic = \"abort\"\nstrip = true\n"
    )
}

fn rust_cli_source(name: &str) -> String {
    format!(
        "//! {name} — created by RUNEX Studio.\n\nfn main() {{\n    println!(\"Hello from {name}!\");\n}}\n"
    )
}

fn rust_lib_source(name: &str) -> String {
    format!(
        "//! {name} — created by RUNEX Studio.\n\n/// Add two integers without overflow surprises in debug builds.\npub fn add(left: i64, right: i64) -> i64 {{\n    left.saturating_add(right)\n}}\n\n#[cfg(test)]\nmod tests {{\n    use super::*;\n\n    #[test]\n    fn adds_small_numbers() {{\n        assert_eq!(add(2, 3), 5);\n    }}\n\n    #[test]\n    fn saturates_instead_of_wrapping() {{\n        assert_eq!(add(i64::MAX, 1), i64::MAX);\n    }}\n}}\n"
    )
}

fn readme(kind: TemplateKind, name: &str) -> String {
    if kind == TemplateKind::CargoRxApp {
        format!(
            "# {name}\n\nGenerated by RUNEX Studio.\n\n- `app.rx` is the RUNEX source.\n- `src/main.rs` is the generated Rust.\n\n```\ncargo run --release\n```\n\nRebuild the Rust from RUNEX with the Build menu or `Ctrl+Enter` on `app.rx`.\n"
        )
    } else if kind.is_script() {
        format!(
            "# {name}\n\nA RUNEX script. Open it in RUNEX Studio and press `Ctrl+Enter` (or use Build → Run RX).\n"
        )
    } else {
        format!(
            "# {name}\n\nGenerated by RUNEX Studio.\n\n```\ncargo run --release   # binaries\ncargo test            # libraries\n```\n"
        )
    }
}

fn rx_script(kind: TemplateKind, name: &str) -> String {
    match kind {
        TemplateKind::RxHello => format!(
            "# RUNEX — {name}.rx\n# Press F5 to run this script.\n\nlet name = \"world\"\nsay \"Hello, {{name}}!\"\nsay \"This is RUNEX (Rust++): easy syntax backed by real compiled Rust.\"\n"
        ),
        TemplateKind::RxFullPower => format!(
            "# RUNEX (Rust++) Full Feature Showcase — {name}.rx\n# Zero raw Rust required: maps, parallel threads, try/catch, math, files, JSON & bench.\n\nprofile = map {{ \"lang\": \"RUNEX (Rust++)\", \"os\": os.name(), \"arch\": os.arch() }}\nsay \"Profile: {{profile}}\"\nsay \"CPU threads: {{os.cpus()}} | Random roll 1..100: {{math.rand(1, 100)}}\"\n\nscores = [82, 95, 74, 99, 88]\ntop = scores where s => s >= 90\nsay \"Top scores: {{top}} | Avg: {{avg(&scores)}} | Max: {{max_of(&scores)}}\"\nsay \"Hypotenuse(3, 4) = {{math.sqrt(math.pow(3, 2) + math.pow(4, 2))}}\"\n\ntry {{\n    say \"Testing safe error recovery...\"\n    fail \"simulated disk timeout\"\n}} catch err {{\n    say \"Recovered cleanly: {{err}}\"\n}}\n\nparallel for id in [1, 2, 3, 4] {{\n    say \"Parallel OS thread #{{id}} finished!\"\n}}\n\npayload = json.object([json.pair(\"status\", \"ok\"), json.pair(\"engine\", \"RUNEX\")])\nsay \"JSON: {{payload}}\"\n\nbench \"10M native Rust++ loop\" {{\n    total = 0 as i64\n    for i in 1..10000001 {{\n        total += i\n    }}\n    say \"Sum 1..10M = {{total}}\"\n}}\n"
        ),
        TemplateKind::RxWebServer => format!(
            "# RUNEX Native HTTP Server — {name}.rx\n# Binds 127.0.0.1:8088, serves one request, and prints the client info.\n\nbody = json.object([json.pair(\"service\", \"{name}\"), json.pair(\"engine\", \"RUNEX Rust++\")])\nsay \"Listening on http://127.0.0.1:8088 (open it in a browser or curl it)...\"\nreq = net.serve_once(8088, body)\nsay \"Served: {{req}}\"\n"
        ),
        TemplateKind::RxCli => format!(
            "# RUNEX — {name}.rx\n# Functions, lists and loops, compiled straight to Rust.\n\nfn heading(label: text) -> text {{\n    return \"== {{label}} ==\"\n}}\n\nlet tasks = [\"write code\", \"run the tests\", \"ship the build\"]\nsay heading(\"RUNEX tasks\")\nfor task in tasks {{\n    say \"- {{task}}\"\n}}\nlet done = 0\nfor task in tasks {{\n    done += 1\n}}\nsay \"finished {{done}} tasks\"\n"
        ),
        TemplateKind::RxData => format!(
            "# RUNEX — {name}.rx\n# Filters, projections and a tiny benchmark.\n\nlet sales = [12, 48, 7, 91, 33, 60]\nlet big = sales where s => s >= 40 select s * 2\nsay \"doubled big sales: {{big}}\"\n\nlet total = 0\nfor amount in sales {{\n    total += amount\n}}\nsay \"total: {{total}}\"\n\nbench \"sum loop\" {{\n    let counter = 0\n    repeat 10 {{\n        counter += 1\n    }}\n}}\n"
        ),
        TemplateKind::CargoRxApp => format!(
            "# RUNEX — {name}\n# This file is transpiled into src/main.rs by RUNEX Studio.\n\nstruct BuildInfo {{\n    name: text,\n    version: text,\n}}\n\nfn describe(info: BuildInfo) -> text {{\n    return \"{{info.name}} v{{info.version}}\"\n}}\n\nlet info = BuildInfo {{ name: String::from(\"{name}\"), version: String::from(\"0.1.0\") }}\nsay \"Starting {{describe(info)}}\"\nlet steps = 0\nrepeat 3 {{\n    steps += 1\n    say \"step {{steps}} ready\"\n}}\nsay \"Done.\"\n"
        ),
        _ => String::new(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

    fn temp_dir(tag: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!(
            "runex-templates-{}-{tag}",
            std::process::id()
        ));
        let _ = fs::remove_dir_all(&dir);
        let _ = fs::create_dir_all(&dir);
        dir
    }

    #[test]
    fn names_are_normalized_for_cargo() {
        assert_eq!(normalize_name("My Cool App").unwrap(), "my-cool-app");
        assert_eq!(normalize_name("  café_2  ").unwrap(), "cafe-2");
        assert_eq!(normalize_name("3d-engine").unwrap(), "app-3d-engine");
        assert!(normalize_name("!!!").is_err());
        assert!(normalize_name("").is_err());
        assert!(normalize_name(&"a".repeat(80)).is_err());
    }

    #[test]
    fn every_rx_template_transpiles_cleanly() {
        for kind in [
            TemplateKind::RxHello,
            TemplateKind::RxFullPower,
            TemplateKind::RxWebServer,
            TemplateKind::RxCli,
            TemplateKind::RxData,
            TemplateKind::CargoRxApp,
        ] {
            let source = rx_script(kind, "unit-test");
            let result = transpiler::transpile_nx(&source);
            assert!(
                result.errors.is_empty(),
                "{kind:?} failed: {:?}",
                result.errors
            );
            assert!(result.rust_code.contains("fn main()"));
        }
    }

    #[test]
    fn script_scaffold_writes_one_file_and_refuses_overwrite() {
        let dir = temp_dir("script");
        let spec = ProjectSpec::new(TemplateKind::RxHello, "hello world", &dir);
        let scaffold = create(&spec).expect("scaffold");
        assert_eq!(scaffold.root, dir);
        assert_eq!(scaffold.files.len(), 1);
        let file = &scaffold.files[0];
        assert_eq!(file.file_name().and_then(|s| s.to_str()), Some("hello-world.rx"));
        let text = fs::read_to_string(file).unwrap();
        assert!(text.contains("Hello, {name}!"));
        assert!(create(&spec).is_err(), "second create must not overwrite");
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn cargo_projects_plan_manifest_source_and_docs() {
        for kind in [
            TemplateKind::CargoRustCli,
            TemplateKind::CargoRustLib,
            TemplateKind::CargoRxApp,
        ] {
            let plan = plan(&ProjectSpec::new(kind, "Demo App", "C:\\work")).unwrap();
            assert_eq!(plan.root, PathBuf::from("C:\\work").join("demo-app"));
            let names: Vec<String> = plan
                .files
                .iter()
                .map(|f| f.relative.to_string_lossy().replace('\\', "/"))
                .collect();
            assert!(names.contains(&"Cargo.toml".to_string()));
            assert!(names.contains(&"README.md".to_string()));
            assert!(names.contains(&".gitignore".to_string()));
            let manifest = plan
                .files
                .iter()
                .find(|f| f.relative == Path::new("Cargo.toml"))
                .map(|f| f.contents.clone())
                .unwrap();
            assert!(manifest.contains("name = \"demo-app\""));
            assert!(manifest.contains("[profile.release]"));
            match kind {
                TemplateKind::CargoRustCli => assert!(names.contains(&"src/main.rs".to_string())),
                TemplateKind::CargoRustLib => assert!(names.contains(&"src/lib.rs".to_string())),
                TemplateKind::CargoRxApp => {
                    assert!(names.contains(&"src/main.rs".to_string()));
                    assert!(names.contains(&"app.rx".to_string()));
                }
                _ => {}
            }
        }
    }

    #[test]
    fn cargo_scaffold_writes_nested_directories() {
        let dir = temp_dir("cargo");
        let spec = ProjectSpec::new(TemplateKind::CargoRustLib, "math kit", &dir);
        let scaffold = create(&spec).expect("scaffold");
        assert!(scaffold.root.join("Cargo.toml").exists());
        let lib = fs::read_to_string(scaffold.root.join("src/lib.rs")).unwrap();
        assert!(lib.contains("pub fn add"));
        assert!(scaffold.files.iter().all(|f| f.exists()));
        // A non-empty project directory is protected.
        assert!(create(&spec).is_err());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn rx_cargo_app_bundles_source_and_generated_rust() {
        let plan = plan(&ProjectSpec::new(TemplateKind::CargoRxApp, "bundle", "C:\\x")).unwrap();
        let rx = plan
            .files
            .iter()
            .find(|f| f.relative == Path::new("app.rx"))
            .map(|f| f.contents.clone())
            .unwrap();
        let rs = plan
            .files
            .iter()
            .find(|f| f.relative == Path::new("src/main.rs"))
            .map(|f| f.contents.clone())
            .unwrap();
        assert!(rx.contains("struct BuildInfo"));
        assert!(rs.contains("fn main()"));
        assert!(rs.contains("fn __nx_top_level") || rs.contains("BuildInfo"));
        assert!(!rs.contains("say \""));
    }
}
