//! Background build/run engine.
//!
//! Every compiler, cargo invocation and shell command runs on a worker thread
//! with piped stdio. The UI receives incremental [`JobEvent`]s over an mpsc
//! channel, can write to the child's stdin and can stop the whole process tree
//! without ever blocking the frame loop.
//!
//! On Windows every child is started with `CREATE_NO_WINDOW` so the IDE never
//! flashes console windows.

use crate::transpiler::{self, CrateDep, LineMap};
use std::collections::VecDeque;
use std::fs;
use std::io::{BufRead, BufReader, Read, Write};
use std::path::{Path, PathBuf};
use std::process::{ChildStdin, Command, Stdio};
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::{Duration, Instant};

pub const CREATE_NO_WINDOW: u32 = 0x0800_0000;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BuildProfile {
    Fast,
    Tiny,
    LowPower,
    Release,
}

impl BuildProfile {
    pub const ALL: [BuildProfile; 4] = [
        BuildProfile::Fast,
        BuildProfile::Tiny,
        BuildProfile::LowPower,
        BuildProfile::Release,
    ];

    pub fn label(self) -> &'static str {
        match self {
            BuildProfile::Fast => "Fast Dev",
            BuildProfile::Tiny => "Tiny Storage",
            BuildProfile::LowPower => "Low Energy",
            BuildProfile::Release => "Max Speed",
        }
    }

    pub fn slug(self) -> &'static str {
        match self {
            BuildProfile::Fast => "fast",
            BuildProfile::Tiny => "tiny",
            BuildProfile::LowPower => "lowpower",
            BuildProfile::Release => "release",
        }
    }

    pub fn rustc_flags(self) -> &'static [&'static str] {
        match self {
            BuildProfile::Fast => &["-C", "opt-level=1", "-C", "debuginfo=0", "-C", "panic=abort"],
            BuildProfile::Tiny => &["-C", "opt-level=z", "-C", "lto=fat", "-C", "codegen-units=1", "-C", "panic=abort", "-C", "strip=symbols", "-C", "debuginfo=0"],
            BuildProfile::LowPower => &["-C", "opt-level=s", "-C", "lto=thin", "-C", "panic=abort", "-C", "strip=symbols", "-C", "debuginfo=0"],
            BuildProfile::Release => &["-C", "opt-level=3", "-C", "lto=thin", "-C", "panic=abort", "-C", "strip=symbols", "-C", "debuginfo=0"],
        }
    }

    pub fn rustc_flags_for(self, allow_unwind: bool) -> Vec<&'static str> {
        let base = self.rustc_flags();
        if !allow_unwind {
            return base.to_vec();
        }
        let mut out = Vec::with_capacity(base.len());
        let mut i = 0;
        while i < base.len() {
            if i + 1 < base.len() && base[i] == "-C" && base[i + 1] == "panic=abort" {
                i += 2;
                continue;
            }
            out.push(base[i]);
            i += 1;
        }
        out
    }

    pub fn cargo_profile_toml(self, allow_unwind: bool) -> String {
        let panic_line = if allow_unwind { "" } else { "panic = \"abort\"\n" };
        match self {
            BuildProfile::Fast => format!("[profile.release]\nopt-level = 1\ndebug = false\n{panic_line}"),
            BuildProfile::Tiny => format!("[profile.release]\nopt-level = \"z\"\nlto = true\ncodegen-units = 1\nstrip = true\ndebug = false\n{panic_line}"),
            BuildProfile::LowPower => format!("[profile.release]\nopt-level = \"s\"\nlto = \"thin\"\nstrip = true\ndebug = false\n{panic_line}"),
            BuildProfile::Release => format!("[profile.release]\nopt-level = 3\nlto = \"thin\"\nstrip = true\ndebug = false\n{panic_line}"),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum JobKind {
    RunRx,
    RunRxAsm,
    BuildRx,
    ExportRx,
    CargoRun,
    CargoBuild,
    CargoTest,
    CargoCheck,
    CargoClippy,
    CargoFmt,
    CargoBench,
    Shell,
    CargoSearch,
    CargoAdd,
}

impl JobKind {
    pub fn is_cargo(self) -> bool {
        matches!(
            self,
            JobKind::CargoRun
                | JobKind::CargoBuild
                | JobKind::CargoTest
                | JobKind::CargoCheck
                | JobKind::CargoClippy
                | JobKind::CargoFmt
                | JobKind::CargoBench
        )
    }

    pub fn needs_json(self) -> bool {
        matches!(
            self,
            JobKind::CargoRun
                | JobKind::CargoBuild
                | JobKind::CargoTest
                | JobKind::CargoCheck
                | JobKind::CargoClippy
        )
    }
}

#[derive(Clone, Debug)]
pub struct JobSpec {
    pub kind: JobKind,
    pub cwd: PathBuf,
    pub path: Option<PathBuf>,
    /// Unsaved editor buffer for `.rx` scripts.
    pub source: Option<String>,
    pub command: String,
    pub args: Vec<String>,
    pub crate_name: String,
    pub release: bool,
    pub profile: BuildProfile,
    pub debug: bool,
    pub breakpoints: Vec<usize>,
    pub emit_asm: bool,
    pub export: bool,
    /// Where exported executables are copied. Defaults to `cwd`.
    pub export_root: Option<PathBuf>,
}

impl JobSpec {
    pub fn new(kind: JobKind, cwd: impl Into<PathBuf>) -> Self {
        Self {
            kind,
            cwd: cwd.into(),
            path: None,
            source: None,
            command: String::new(),
            args: Vec::new(),
            crate_name: String::new(),
            release: false,
            profile: BuildProfile::Fast,
            debug: false,
            breakpoints: Vec::new(),
            emit_asm: false,
            export: false,
            export_root: None,
        }
    }

    pub fn run_rx(path: PathBuf, cwd: PathBuf) -> Self {
        let mut s = Self::new(JobKind::RunRx, cwd);
        s.path = Some(path);
        s
    }

    pub fn debug_rx(path: PathBuf, cwd: PathBuf, breakpoints: Vec<usize>) -> Self {
        let mut s = Self::new(JobKind::RunRx, cwd);
        s.path = Some(path);
        s.debug = true;
        s.breakpoints = breakpoints;
        s
    }

    pub fn build_rx(path: PathBuf, cwd: PathBuf) -> Self {
        let mut s = Self::new(JobKind::BuildRx, cwd);
        s.path = Some(path);
        s
    }

    pub fn asm(path: PathBuf, cwd: PathBuf) -> Self {
        let mut s = Self::new(JobKind::RunRxAsm, cwd);
        s.path = Some(path);
        s.emit_asm = true;
        s
    }

    pub fn export_rx(path: PathBuf, cwd: PathBuf) -> Self {
        let mut s = Self::new(JobKind::ExportRx, cwd);
        s.path = Some(path);
        s.profile = BuildProfile::Tiny;
        s.export = true;
        s
    }

    pub fn cargo(kind: JobKind, project_dir: PathBuf, release: bool) -> Self {
        let mut s = Self::new(kind, project_dir);
        s.release = release;
        s
    }

    pub fn shell(cwd: PathBuf, line: impl Into<String>) -> Self {
        let mut s = Self::new(JobKind::Shell, cwd);
        s.command = line.into();
        s
    }

    pub fn cargo_search(cwd: PathBuf, query: impl Into<String>) -> Self {
        let mut s = Self::new(JobKind::CargoSearch, cwd);
        s.command = query.into();
        s
    }

    pub fn cargo_add(project_dir: PathBuf, crate_name: impl Into<String>) -> Self {
        let mut s = Self::new(JobKind::CargoAdd, project_dir);
        s.crate_name = crate_name.into();
        s
    }

    pub fn with_source(mut self, source: impl Into<String>) -> Self {
        self.source = Some(source.into());
        self
    }

    pub fn with_args(mut self, args: Vec<String>) -> Self {
        self.args = args;
        self
    }

    pub fn with_asm(mut self, emit: bool) -> Self {
        self.emit_asm = emit;
        self
    }

    pub fn with_export_root(mut self, root: impl Into<PathBuf>) -> Self {
        self.export_root = Some(root.into());
        self
    }

    pub fn with_export(mut self, export: bool) -> Self {
        self.export = export;
        self
    }

    pub fn with_profile(mut self, profile: BuildProfile) -> Self {
        self.profile = profile;
        self
    }

    fn out_root(&self) -> &Path {
        self.export_root.as_deref().unwrap_or(&self.cwd)
    }

    pub fn label(&self) -> String {
        match self.kind {
            JobKind::RunRx => format!(
                "run {}",
                self.path
                    .as_ref()
                    .and_then(|p| p.file_name())
                    .and_then(|s| s.to_str())
                    .unwrap_or("script")
            ),
            JobKind::RunRxAsm => "ASM".to_string(),
            JobKind::BuildRx => "build".to_string(),
            JobKind::ExportRx => "export".to_string(),
            JobKind::CargoRun => "cargo run".to_string(),
            JobKind::CargoBuild => "cargo build".to_string(),
            JobKind::CargoTest => "cargo test".to_string(),
            JobKind::CargoCheck => "cargo check".to_string(),
            JobKind::CargoClippy => "cargo clippy".to_string(),
            JobKind::CargoFmt => "cargo fmt".to_string(),
            JobKind::CargoBench => "cargo bench".to_string(),
            JobKind::Shell => format!("$ {}", truncate(&self.command, 42)),
            JobKind::CargoSearch => format!("cargo search {}", truncate(&self.command, 30)),
            JobKind::CargoAdd => format!("cargo add {}", self.crate_name),
        }
    }
}

fn truncate(s: &str, max: usize) -> String {
    let mut out = String::new();
    for c in s.chars().take(max) {
        out.push(c);
    }
    if s.chars().count() > max {
        out.push('…');
    }
    out
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stream {
    Stdout,
    Stderr,
}

#[derive(Clone, Debug)]
pub enum JobEvent {
    Started {
        label: String,
        pid: Option<u32>,
    },
    Line {
        stream: Stream,
        text: String,
    },
    Transpiled {
        rust: String,
        line_map: LineMap,
        source: String,
        crates: Vec<CrateDep>,
    },
    Asm {
        rust: String,
        asm: String,
        error: Option<String>,
    },
    Compiled {
        path: PathBuf,
        size: u64,
        compile_ms: u128,
        cached: bool,
    },
    Exported {
        path: PathBuf,
    },
    Finished {
        label: String,
        success: bool,
        code: Option<i32>,
        duration_ms: u128,
        stopped: bool,
    },
    Failed {
        message: String,
    },
}

/// Shared stop/stdin handle for a running job.
#[derive(Debug, Default)]
pub struct JobControl {
    pid: AtomicU32,
    stopped: AtomicBool,
    stdin: Mutex<Option<ChildStdin>>,
}

impl JobControl {
    pub fn stop(&self) {
        self.stopped.store(true, Ordering::SeqCst);
        let pid = self.pid.load(Ordering::SeqCst);
        if pid != 0 {
            kill_tree(pid);
        }
    }

    pub fn send_stdin(&self, line: &str) -> bool {
        let mut guard = match self.stdin.lock() {
            Ok(g) => g,
            Err(_) => return false,
        };
        if let Some(stdin) = guard.as_mut() {
            if stdin.write_all(line.as_bytes()).is_ok() && stdin.write_all(b"\n").is_ok() {
                return stdin.flush().is_ok();
            }
        }
        false
    }

    pub fn is_stopped(&self) -> bool {
        self.stopped.load(Ordering::SeqCst)
    }

    pub fn pid(&self) -> u32 {
        self.pid.load(Ordering::SeqCst)
    }

    fn clear(&self) {
        self.pid.store(0, Ordering::SeqCst);
        if let Ok(mut g) = self.stdin.lock() {
            *g = None;
        }
    }
}

#[derive(Debug)]
pub struct RunningJob {
    pub events: Receiver<JobEvent>,
    pub control: Arc<JobControl>,
    pub label: String,
    pub started: Instant,
}

pub struct Outcome {
    pub success: bool,
    pub code: Option<i32>,
    pub exported: Option<PathBuf>,
}

impl Outcome {
    fn ok(code: Option<i32>) -> Self {
        Self {
            success: true,
            code,
            exported: None,
        }
    }

    fn fail(code: Option<i32>) -> Self {
        Self {
            success: false,
            code,
            exported: None,
        }
    }
}

/// Start a job. Returns immediately; all work happens on the worker thread.
pub fn spawn(spec: JobSpec) -> RunningJob {
    let (tx, rx) = mpsc::channel();
    let control = Arc::new(JobControl::default());
    let label = spec.label();
    let worker_control = Arc::clone(&control);
    let worker_label = label.clone();
    thread::spawn(move || {
        let started = Instant::now();
        let _ = tx.send(JobEvent::Started {
            label: worker_label.clone(),
            pid: None,
        });
        let result = dispatch(&spec, &tx, &worker_control);
        match result {
            Ok(outcome) => {
                if let Some(path) = outcome.exported {
                    let _ = tx.send(JobEvent::Exported { path });
                }
                let _ = tx.send(JobEvent::Finished {
                    label: worker_label,
                    success: outcome.success,
                    code: outcome.code,
                    duration_ms: started.elapsed().as_millis(),
                    stopped: worker_control.is_stopped(),
                });
            }
            Err(message) => {
                let _ = tx.send(JobEvent::Failed {
                    message: message.clone(),
                });
                let _ = tx.send(JobEvent::Line {
                    stream: Stream::Stderr,
                    text: message,
                });
                let _ = tx.send(JobEvent::Finished {
                    label: worker_label,
                    success: false,
                    code: None,
                    duration_ms: started.elapsed().as_millis(),
                    stopped: worker_control.is_stopped(),
                });
            }
        }
        worker_control.clear();
    });
    RunningJob {
        events: rx,
        control,
        label,
        started: Instant::now(),
    }
}

fn dispatch(
    spec: &JobSpec,
    tx: &Sender<JobEvent>,
    control: &Arc<JobControl>,
) -> Result<Outcome, String> {
    match spec.kind {
        JobKind::RunRx | JobKind::RunRxAsm | JobKind::BuildRx | JobKind::ExportRx => {
            run_rx(spec, tx, control)
        }
        JobKind::Shell => run_shell(spec, tx, control),
        JobKind::CargoSearch => {
            let mut cmd = Command::new("cargo");
            cmd.arg("search").arg("--limit").arg("20").arg(&spec.command);
            cmd.current_dir(&spec.cwd);
            let (ok, code) = run_command(cmd, &spec.label(), tx, control)?;
            Ok(if ok { Outcome::ok(code) } else { Outcome::fail(code) })
        }
        JobKind::CargoAdd => {
            let mut cmd = Command::new("cargo");
            cmd.arg("add").arg(&spec.crate_name);
            cmd.current_dir(&spec.cwd);
            let (ok, code) = run_command(cmd, &spec.label(), tx, control)?;
            Ok(if ok { Outcome::ok(code) } else { Outcome::fail(code) })
        }
        kind if kind.is_cargo() => run_cargo(spec, tx, control),
        _ => Err("unsupported job".to_string()),
    }
}

fn run_shell(
    spec: &JobSpec,
    tx: &Sender<JobEvent>,
    control: &Arc<JobControl>,
) -> Result<Outcome, String> {
    let mut cmd = shell_command(&spec.command);
    cmd.current_dir(&spec.cwd);
    let (ok, code) = run_command(cmd, &spec.label(), tx, control)?;
    Ok(if ok { Outcome::ok(code) } else { Outcome::fail(code) })
}

fn shell_command(line: &str) -> Command {
    #[cfg(windows)]
    {
        let mut cmd = Command::new("cmd");
        cmd.arg("/C").arg(line);
        cmd
    }
    #[cfg(not(windows))]
    {
        let mut cmd = Command::new("sh");
        cmd.arg("-c").arg(line);
        cmd
    }
}

fn cargo_common(spec: &JobSpec) -> Command {
    let mut cmd = Command::new("cargo");
    let sub = match spec.kind {
        JobKind::CargoRun => "run",
        JobKind::CargoBuild => "build",
        JobKind::CargoTest => "test",
        JobKind::CargoCheck => "check",
        JobKind::CargoClippy => "clippy",
        JobKind::CargoFmt => "fmt",
        JobKind::CargoBench => "bench",
        _ => "build",
    };
    cmd.arg(sub);
    cmd.current_dir(&spec.cwd);
    if spec.release && matches!(spec.kind, JobKind::CargoRun | JobKind::CargoBuild) {
        cmd.arg("--release");
    }
    if spec.kind.needs_json() {
        cmd.arg("--message-format=json-render-diagnostics");
    }
    if spec.kind == JobKind::CargoCheck {
        cmd.arg("--all-targets");
    }
    if spec.kind == JobKind::CargoRun && !spec.args.is_empty() {
        cmd.arg("--");
        for arg in &spec.args {
            cmd.arg(arg);
        }
    }
    cmd.env("CARGO_TARGET_DIR", user_target_dir());
    cmd
}

fn run_cargo(
    spec: &JobSpec,
    tx: &Sender<JobEvent>,
    control: &Arc<JobControl>,
) -> Result<Outcome, String> {
    let mut cmd = cargo_common(spec);
    for arg in &spec.args {
        if spec.kind != JobKind::CargoRun {
            cmd.arg(arg);
        }
    }
    let (ok, code) = run_command(cmd, &spec.label(), tx, control)?;
    if !ok {
        return Ok(Outcome::fail(code));
    }
    let mut exported = None;
    if spec.kind == JobKind::CargoBuild && spec.export {
        if let Some(path) = find_cargo_binary(&spec.cwd, spec.release) {
            exported = Some(copy_to_out(&path, spec.out_root())?);
        }
    }
    Ok(Outcome {
        success: true,
        code,
        exported,
    })
}

fn run_rx(
    spec: &JobSpec,
    tx: &Sender<JobEvent>,
    control: &Arc<JobControl>,
) -> Result<Outcome, String> {
    let path = spec
        .path
        .clone()
        .ok_or_else(|| "missing .rx path".to_string())?;
    let source = match &spec.source {
        Some(s) => s.clone(),
        None => fs::read_to_string(&path)
            .map_err(|e| format!("cannot read {}: {e}", path.display()))?,
    };
    let source = source.replace("\r\n", "\n").replace('\r', "\n");
    let result = if spec.debug {
        let bp_set: std::collections::BTreeSet<usize> = spec.breakpoints.iter().copied().collect();
        transpiler::transpile_file_debug(&path, &source, &bp_set)
    } else {
        transpiler::transpile_file(&path, &source)
    };
    let _ = tx.send(JobEvent::Transpiled {
        rust: result.rust_code.clone(),
        line_map: result.line_map.clone(),
        source: source.clone(),
        crates: result.crates.clone(),
    });
    if result.has_errors() {
        for error in &result.errors {
            let _ = tx.send(JobEvent::Line {
                stream: Stream::Stderr,
                text: format!("RX line {}: {}", error.line, error.message),
            });
        }
        let _ = tx.send(JobEvent::Asm {
            rust: result.rust_code.clone(),
            asm: String::new(),
            error: Some("transpile failed".to_string()),
        });
        return Ok(Outcome::fail(Some(2)));
    }

    let (outcome, bin) = if result.crates.is_empty() {
        run_rx_direct(&result.rust_code, spec, tx, control)?
    } else {
        run_rx_cargo(&result, spec, tx, control)?
    };
    if !outcome.success {
        return Ok(outcome);
    }
    if spec.kind == JobKind::ExportRx || spec.export {
        let bin = bin.ok_or_else(|| "no binary to export".to_string())?;
        let target = copy_to_out(&bin, spec.out_root())?;
        return Ok(Outcome {
            success: true,
            code: outcome.code,
            exported: Some(target),
        });
    }
    Ok(outcome)
}

type RxRun = (Outcome, Option<PathBuf>);

fn run_rx_direct(
    rust: &str,
    spec: &JobSpec,
    tx: &Sender<JobEvent>,
    control: &Arc<JobControl>,
) -> Result<RxRun, String> {
    let cache = rx_cache_dir();
    fs::create_dir_all(&cache).map_err(|e| format!("cannot create cache dir: {e}"))?;
    let hash = source_hash(&format!(
        "{}\\x1f{}\\x1f{}\\x1f{}\\x1f{}\\x1f{}",
        rust,
        env!("CARGO_PKG_VERSION"),
        spec.args.join("\\x1e"),
        spec.release as u8,
        spec.profile.slug(),
        spec.debug as u8
    ));
    let stem = spec
        .path
        .as_ref()
        .and_then(|p| p.file_stem())
        .and_then(|s| s.to_str())
        .map(sanitize_name)
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| "runex".to_string());
    let rust_path = cache.join(format!("{stem}-{hash:016x}.rs"));
    let bin = cache.join(format!("{stem}-{hash:016x}{}", exe_suffix()));
    fs::write(&rust_path, rust).map_err(|e| format!("cannot write generated Rust: {e}"))?;

    let mut compile_ms = 0u128;
    let mut cached = true;
    if !bin.exists() {
        cached = false;
        let t0 = Instant::now();
        let allow_unwind = rust.contains("nx_try(||");
        let mut cmd = Command::new("rustc");
        cmd.arg("--edition")
            .arg("2021")
            .arg("--error-format=json")
            .args(spec.profile.rustc_flags_for(allow_unwind))
            .arg(&rust_path)
            .arg("-o")
            .arg(&bin);
        let (ok, code) = run_command(cmd, "rustc", tx, control)?;
        compile_ms = t0.elapsed().as_millis();
        if !ok || !bin.exists() {
            return Ok((Outcome::fail(code), None));
        }
    } else {
        let _ = tx.send(JobEvent::Line {
            stream: Stream::Stdout,
            text: format!(
                "(cached {} build {} — 0 ms compile)",
                spec.profile.slug(),
                bin.file_name().and_then(|s| s.to_str()).unwrap_or("")
            ),
        });
    }
    let size = fs::metadata(&bin).map(|m| m.len()).unwrap_or(0);
    let _ = tx.send(JobEvent::Compiled {
        path: bin.clone(),
        size,
        compile_ms,
        cached,
    });

    if spec.emit_asm || spec.kind == JobKind::RunRxAsm {
        match compile_asm_file(rust, &rust_path, &cache) {
            Ok(asm) => {
                let _ = tx.send(JobEvent::Asm {
                    rust: rust.to_string(),
                    asm,
                    error: None,
                });
            }
            Err(e) => {
                let _ = tx.send(JobEvent::Asm {
                    rust: rust.to_string(),
                    asm: String::new(),
                    error: Some(e),
                });
            }
        }
    }

    if matches!(spec.kind, JobKind::RunRxAsm | JobKind::BuildRx) {
        return Ok((Outcome::ok(Some(0)), Some(bin)));
    }
    let mut run = Command::new(&bin);
    run.args(&spec.args).current_dir(&spec.cwd);
    let (ok, code) = run_command(run, "program", tx, control)?;
    Ok((
        if ok { Outcome::ok(code) } else { Outcome::fail(code) },
        Some(bin),
    ))
}

fn run_rx_cargo(
    result: &transpiler::TranspileResult,
    spec: &JobSpec,
    tx: &Sender<JobEvent>,
    control: &Arc<JobControl>,
) -> Result<RxRun, String> {
    let hash = source_hash(&format!(
        "{}\\x1f{}",
        result.rust_code,
        env!("CARGO_PKG_VERSION")
    ));
    let root = cargo_cache_dir().join(format!("{hash:016x}"));
    fs::create_dir_all(root.join("src")).map_err(|e| format!("cannot create cargo cache: {e}"))?;
    let name = format!("rx_{hash:016x}");
    let allow_unwind = result.rust_code.contains("nx_try(||");
    let manifest = format!(
        "[package]\nname = \"{name}\"\nversion = \"0.1.0\"\nedition = \"2021\"\n\n[dependencies]\n{}\n{}",
        transpiler::format_deps_toml(&result.crates),
        spec.profile.cargo_profile_toml(allow_unwind)
    );
    fs::write(root.join("Cargo.toml"), manifest).map_err(|e| e.to_string())?;
    fs::write(root.join("src").join("main.rs"), &result.rust_code).map_err(|e| e.to_string())?;

    if spec.emit_asm || spec.kind == JobKind::RunRxAsm {
        match cargo_asm(&root, &result.rust_code, spec.release) {
            Ok(asm) => {
                let _ = tx.send(JobEvent::Asm {
                    rust: result.rust_code.clone(),
                    asm,
                    error: None,
                });
            }
            Err(e) => {
                let _ = tx.send(JobEvent::Asm {
                    rust: result.rust_code.clone(),
                    asm: String::new(),
                    error: Some(e),
                });
            }
        }
    }
    if spec.kind == JobKind::RunRxAsm {
        let bin = find_cargo_binary(&root, spec.release);
        return Ok((Outcome::ok(Some(0)), bin));
    }
    if spec.kind == JobKind::BuildRx {
        let mut cmd = Command::new("cargo");
        cmd.arg("build").arg("--quiet");
        if spec.release {
            cmd.arg("--release");
        }
        cmd.current_dir(&root);
        cmd.env("CARGO_TARGET_DIR", user_target_dir());
        let (ok, code) = run_command(cmd, "cargo build", tx, control)?;
        let bin = find_cargo_binary(&root, spec.release);
        return Ok((
            if ok {
                Outcome::ok(code)
            } else {
                Outcome::fail(code)
            },
            bin,
        ));
    }

    let mut cmd = Command::new("cargo");
    cmd.arg("run").arg("--quiet");
    if spec.release {
        cmd.arg("--release");
    }
    if !spec.args.is_empty() {
        cmd.arg("--");
        for a in &spec.args {
            cmd.arg(a);
        }
    }
    cmd.current_dir(&root);
    cmd.env("CARGO_TARGET_DIR", user_target_dir());
    let (ok, code) = run_command(cmd, "cargo run", tx, control)?;
    let bin = find_cargo_binary(&root, spec.release);
    if !ok {
        return Ok((Outcome::fail(code), bin));
    }
    Ok((Outcome::ok(code), bin))
}

fn compile_asm_file(_rust: &str, rust_path: &Path, cache: &Path) -> Result<String, String> {
    let asm_path = rust_path.with_extension("s");
    let mut cmd = Command::new("rustc");
    cmd.arg("--edition")
        .arg("2021")
        .arg("--emit=asm")
        .arg("-O")
        .arg("--crate-type")
        .arg("bin")
        .arg(rust_path)
        .arg("-o")
        .arg(&asm_path);
    hide_window(&mut cmd);
    let output = cmd.output().map_err(|e| format!("rustc not found: {e}"))?;
    if !output.status.success() {
        let err = String::from_utf8_lossy(&output.stderr).to_string();
        return Err(if err.trim().is_empty() {
            "rustc failed to emit assembly".to_string()
        } else {
            err
        });
    }
    if asm_path.exists() {
        return fs::read_to_string(&asm_path).map_err(|e| e.to_string());
    }
    // Some rustc versions append .s to the requested path.
    let alt = PathBuf::from(format!("{}.s", asm_path.display()));
    if alt.exists() {
        return fs::read_to_string(&alt).map_err(|e| e.to_string());
    }
    let _ = cache;
    Err("assembly file was not produced".to_string())
}

fn cargo_asm(root: &Path, _rust: &str, release: bool) -> Result<String, String> {
    let mut cmd = Command::new("cargo");
    cmd.arg("rustc").arg("--quiet");
    if release {
        cmd.arg("--release");
    }
    cmd.arg("--").arg("--emit=asm");
    cmd.current_dir(root);
    let target = user_target_dir();
    cmd.env("CARGO_TARGET_DIR", &target);
    hide_window(&mut cmd);
    let output = cmd.output().map_err(|e| e.to_string())?;
    if !output.status.success() {
        return Err(String::from_utf8_lossy(&output.stderr).to_string());
    }
    let dir = target.join(if release { "release" } else { "debug" }).join("deps");
    let newest = newest_asm(&dir).ok_or_else(|| "no assembly output found".to_string())?;
    fs::read_to_string(newest).map_err(|e| e.to_string())
}

fn newest_asm(dir: &Path) -> Option<PathBuf> {
    let mut best: Option<(std::time::SystemTime, PathBuf)> = None;
    let entries = fs::read_dir(dir).ok()?;
    for entry in entries.flatten() {
        let path = entry.path();
        if path.extension().and_then(|s| s.to_str()) == Some("s") {
            if let Ok(meta) = entry.metadata() {
                if let Ok(modified) = meta.modified() {
                    if best.as_ref().map(|(t, _)| modified > *t).unwrap_or(true) {
                        best = Some((modified, path));
                    }
                }
            }
        }
    }
    best.map(|(_, p)| p)
}

fn run_command(
    mut cmd: Command,
    label: &str,
    tx: &Sender<JobEvent>,
    control: &Arc<JobControl>,
) -> Result<(bool, Option<i32>), String> {
    cmd.stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());
    hide_window(&mut cmd);
    let mut child = cmd
        .spawn()
        .map_err(|e| format!("failed to start {label}: {e}"))?;
    let pid = child.id();
    control.pid.store(pid, Ordering::SeqCst);
    if let Some(stdin) = child.stdin.take() {
        if let Ok(mut guard) = control.stdin.lock() {
            *guard = Some(stdin);
        }
    }
    let _ = tx.send(JobEvent::Started {
        label: label.to_string(),
        pid: Some(pid),
    });
    let stdout_handle = child
        .stdout
        .take()
        .map(|out| pump(out, Stream::Stdout, tx.clone()));
    let stderr_handle = child
        .stderr
        .take()
        .map(|err| pump(err, Stream::Stderr, tx.clone()));
    let status = child.wait().map_err(|e| format!("{label} wait failed: {e}"))?;
    join_pump(stdout_handle);
    join_pump(stderr_handle);
    control.clear();
    let stopped = control.is_stopped();
    let success = status.success() && !stopped;
    Ok((success, status.code()))
}

fn join_pump(handle: Option<JoinHandle<()>>) {
    if let Some(handle) = handle {
        let _ = handle.join();
    }
}

fn pump<R: Read + Send + 'static>(
    reader: R,
    stream: Stream,
    tx: Sender<JobEvent>,
) -> JoinHandle<()> {
    thread::spawn(move || {
        let mut reader = BufReader::new(reader);
        let mut buf = Vec::with_capacity(256);
        loop {
            buf.clear();
            match reader.read_until(b'\n', &mut buf) {
                Ok(0) => break,
                Ok(_) => {
                    while matches!(buf.last(), Some(b'\n') | Some(b'\r')) {
                        buf.pop();
                    }
                    let text = String::from_utf8_lossy(&buf).to_string();
                    if tx.send(JobEvent::Line { stream, text }).is_err() {
                        break;
                    }
                }
                Err(_) => break,
            }
        }
    })
}

fn hide_window(cmd: &mut Command) {
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        cmd.creation_flags(CREATE_NO_WINDOW);
    }
    #[cfg(not(windows))]
    {
        let _ = cmd;
    }
}

fn kill_tree(pid: u32) {
    if pid == 0 {
        return;
    }
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        let _ = Command::new("taskkill")
            .args(["/F", "/T", "/PID", &pid.to_string()])
            .creation_flags(CREATE_NO_WINDOW)
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .status();
    }
    #[cfg(not(windows))]
    {
        let _ = Command::new("kill")
            .args(["-9", &pid.to_string()])
            .stdout(Stdio::null())
            .stderr(Stdio::null())
            .status();
    }
}

// ---------------------------------------------------------------------------
// Paths, hashing, export
// ---------------------------------------------------------------------------

pub fn home_dir() -> PathBuf {
    if let Ok(home) = std::env::var("USERPROFILE") {
        if !home.is_empty() {
            return PathBuf::from(home);
        }
    }
    if let Ok(home) = std::env::var("HOME") {
        if !home.is_empty() {
            return PathBuf::from(home);
        }
    }
    PathBuf::from(".")
}

pub fn cache_root() -> PathBuf {
    home_dir().join(".nexus").join("rs-cache")
}

pub fn rx_cache_dir() -> PathBuf {
    cache_root().join("rx-bin")
}

pub fn cargo_cache_dir() -> PathBuf {
    cache_root().join("rx-cargo")
}

/// Shared target directory for user projects (never inside the IDE target).
pub fn user_target_dir() -> PathBuf {
    cache_root().join("target")
}

fn dir_size(path: &Path) -> u64 {
    let mut total = 0u64;
    let mut stack = vec![path.to_path_buf()];
    while let Some(dir) = stack.pop() {
        let Ok(rd) = fs::read_dir(&dir) else { continue };
        for ent in rd.flatten() {
            let p = ent.path();
            if p.is_dir() {
                stack.push(p);
            } else if let Ok(m) = ent.metadata() {
                total += m.len();
            }
        }
    }
    total
}

/// Total size of shared user build caches (excluding the IDE's own studio-target).
pub fn cache_size_bytes() -> u64 {
    dir_size(&rx_cache_dir()) + dir_size(&cargo_cache_dir()) + dir_size(&user_target_dir())
}

/// Cleans shared user build caches and returns bytes freed.
pub fn clean_user_cache() -> u64 {
    let before = cache_size_bytes();
    for dir in [rx_cache_dir(), cargo_cache_dir(), user_target_dir()] {
        let _ = fs::remove_dir_all(&dir);
        let _ = fs::create_dir_all(&dir);
    }
    before
}

pub fn default_workspace() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR"))
        .parent()
        .map(|p| p.join("workspace"))
        .unwrap_or_else(|| PathBuf::from("workspace"))
}

pub fn out_dir(workspace: &Path) -> PathBuf {
    workspace.join("out")
}

pub fn exe_suffix() -> &'static str {
    if cfg!(windows) {
        ".exe"
    } else {
        ""
    }
}

pub fn source_hash(input: &str) -> u64 {
    let mut hash = 0xcbf2_9ce4_8422_2325u64;
    for &b in input.as_bytes() {
        hash ^= b as u64;
        hash = hash.wrapping_mul(0x1000_0000_01b3);
    }
    hash
}

fn sanitize_name(name: &str) -> String {
    let mut out = String::new();
    for c in name.chars() {
        if c.is_ascii_alphanumeric() || c == '_' || c == '-' {
            out.push(c);
        } else if c.is_alphanumeric() {
            out.push('_');
        } else {
            out.push('_');
        }
    }
    out
}

pub fn package_name(project_dir: &Path) -> Option<String> {
    let text = fs::read_to_string(project_dir.join("Cargo.toml")).ok()?;
    for line in text.lines() {
        let trimmed = line.trim();
        if let Some(rest) = trimmed.strip_prefix("name") {
            let rest = rest.trim_start();
            if let Some(rest) = rest.strip_prefix('=') {
                let value = rest.trim().trim_matches('"').trim_matches('\'');
                if !value.is_empty() {
                    return Some(value.to_string());
                }
            }
        }
    }
    None
}

/// Find the executable produced by `cargo build` for this project.
pub fn find_cargo_binary(project_dir: &Path, release: bool) -> Option<PathBuf> {
    let name = package_name(project_dir)?;
    let profile = if release { "release" } else { "debug" };
    let candidates = [
        user_target_dir().join(profile).join(format!("{name}{}", exe_suffix())),
        project_dir
            .join("target")
            .join(profile)
            .join(format!("{name}{}", exe_suffix())),
    ];
    candidates.into_iter().find(|p| p.exists())
}

fn copy_to_out(source: &Path, workspace: &Path) -> Result<PathBuf, String> {
    let stem = source
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("program");
    copy_to_out_named(source, workspace, stem)
}

fn copy_to_out_named(source: &Path, workspace: &Path, stem: &str) -> Result<PathBuf, String> {
    let out = out_dir(workspace);
    fs::create_dir_all(&out).map_err(|e| format!("cannot create {}: {e}", out.display()))?;
    let target = out.join(format!("{stem}{}", exe_suffix()));
    fs::copy(source, &target).map_err(|e| {
        format!(
            "cannot copy {} to {}: {e}",
            source.display(),
            target.display()
        )
    })?;
    Ok(target)
}

/// Synchronously compile a Rust source string and run it. Used by tests and
/// by headless tooling; the IDE itself uses [`spawn`] with streaming events.
pub fn compile_and_run_rust(
    rust_source: &str,
    cwd: &Path,
    args: &[String],
) -> Result<(bool, String, String), String> {
    let dir = rx_cache_dir();
    fs::create_dir_all(&dir).map_err(|e| e.to_string())?;
    let hash = source_hash(rust_source);
    let src = dir.join(format!("test-{hash:016x}.rs"));
    let bin = dir.join(format!("test-{hash:016x}{}", exe_suffix()));
    fs::write(&src, rust_source).map_err(|e| e.to_string())?;
    if !bin.exists() {
        let mut cmd = Command::new("rustc");
        cmd.arg("--edition")
            .arg("2021")
            .arg("-O")
            .arg(&src)
            .arg("-o")
            .arg(&bin);
        hide_window(&mut cmd);
        let output = cmd.output().map_err(|e| e.to_string())?;
        if !output.status.success() {
            return Ok((
                false,
                String::from_utf8_lossy(&output.stdout).to_string(),
                String::from_utf8_lossy(&output.stderr).to_string(),
            ));
        }
    }
    let mut run = Command::new(&bin);
    run.args(args).current_dir(cwd);
    hide_window(&mut run);
    let output = run.output().map_err(|e| e.to_string())?;
    Ok((
        output.status.success(),
        String::from_utf8_lossy(&output.stdout).to_string(),
        String::from_utf8_lossy(&output.stderr).to_string(),
    ))
}

pub fn rustc_available() -> bool {
    let mut cmd = Command::new("rustc");
    cmd.arg("--version")
        .stdin(Stdio::null())
        .stdout(Stdio::null())
        .stderr(Stdio::null());
    hide_window(&mut cmd);
    cmd.status().map(|s| s.success()).unwrap_or(false)
}

/// Collect events until the job finishes (test/headless helper).
pub fn wait_for_job(job: RunningJob, timeout: Duration) -> (Vec<JobEvent>, bool) {
    let mut events = Vec::new();
    let deadline = Instant::now() + timeout;
    loop {
        if Instant::now() > deadline {
            job.control.stop();
            return (events, false);
        }
        let remaining = deadline.saturating_duration_since(Instant::now());
        match job.events.recv_timeout(remaining.min(Duration::from_millis(250))) {
            Ok(event) => {
                let finished = matches!(event, JobEvent::Finished { .. });
                events.push(event);
                if finished {
                    return (events, true);
                }
            }
            Err(mpsc::RecvTimeoutError::Timeout) => continue,
            Err(mpsc::RecvTimeoutError::Disconnected) => return (events, false),
        }
    }
}

/// Concatenate output lines for diagnostics.
pub fn collect_text(events: &[JobEvent]) -> (String, String) {
    let mut stdout = VecDeque::new();
    let mut stderr = String::new();
    for event in events {
        if let JobEvent::Line { stream, text } = event {
            match stream {
                Stream::Stdout => {
                    stdout.push_back(text.clone());
                    if stdout.len() > 5000 {
                        stdout.pop_front();
                    }
                }
                Stream::Stderr => {
                    stderr.push_str(text);
                    stderr.push('\n');
                }
            }
        }
    }
    (stdout.into_iter().collect::<Vec<_>>().join("\n"), stderr)
}

#[cfg(test)]
mod tests {
    use super::*;

    fn temp_workdir(name: &str) -> PathBuf {
        let dir = std::env::temp_dir().join(format!(
            "runex-runner-{}-{}",
            std::process::id(),
            name
        ));
        let _ = fs::create_dir_all(&dir);
        dir
    }

    #[test]
    fn hashing_is_stable_and_sensitive() {
        assert_eq!(source_hash("abc"), source_hash("abc"));
        assert_ne!(source_hash("abc"), source_hash("abd"));
        assert_eq!(exe_suffix(), if cfg!(windows) { ".exe" } else { "" });
    }

    #[test]
    fn real_rustc_compiles_and_runs_a_program() {
        if !rustc_available() {
            eprintln!("rustc not available - skipping real compile test");
            return;
        }
        let dir = temp_workdir("rustc");
        let source = "fn main() { println!(\"runner-✓-ok\"); }\n";
        let (ok, stdout, stderr) = compile_and_run_rust(source, &dir, &[]).expect("run");
        assert!(ok, "rustc failed: {stderr}");
        assert!(stdout.contains("runner-✓-ok"), "stdout: {stdout}");
    }

    #[test]
    fn rx_zero_code_plain_english_compiles_and_runs_cleanly() {
        if !rustc_available() {
            return;
        }
        let dir = temp_workdir("zerocode");
        let script = dir.join("zerocode.rx");
        let note = dir.join("note.txt").to_string_lossy().replace('\\', "/");
        let source = format!(
            "scores = [10, 30, 20]\n\
             say \"SORT={{sort(scores)}} AVG={{average(scores)}} BIG={{biggest(scores)}} LEN={{length(scores)}}\"\n\
             total = 0\n\
             count i from 1 to 5 {{\n\
                 total += i\n\
             }}\n\
             when total == 15 and not (total < 0) {{\n\
                 say \"COUNT_OK={{total}}\"\n\
             }} otherwise {{\n\
                 say \"COUNT_BAD\"\n\
             }}\n\
             repeat 2 times {{\n\
                 say \"REP\"\n\
             }}\n\
             info = map {{ \"app\": \"RUNEX\", \"easy\": \"yes\" }}\n\
             say \"JSON={{json.from(info)}}\"\n\
             save \"{note}\" with \"hello-zero\"\n\
             say \"FILE={{file.read(\"{note}\")}}\"\n\
             wait 1 ms\n"
        );
        fs::write(&script, &source).unwrap();
        let job = spawn(
            JobSpec::run_rx(script, dir.clone())
                .with_source(source)
                .with_profile(BuildProfile::Fast),
        );
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished, "zero-code job timed out");
        let (stdout, stderr) = collect_text(&events);
        assert!(stdout.contains("SORT=[10, 20, 30] AVG=20 BIG=30 LEN=3"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("COUNT_OK=15"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("JSON={\"app\": \"RUNEX\", \"easy\": \"yes\"}"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("FILE=hello-zero"), "stdout={stdout} stderr={stderr}");
        assert!(!stderr.contains("error"), "stderr={stderr}");
    }

    #[test]
    fn rx_v51_pipes_smart_ai_and_tbl_top_compile_and_run() {
        if !rustc_available() { return; }
        let dir = temp_workdir("v51-pipes");
        let entry = dir.join("v51.rx");
        let src = "\
xs = [[0.0, 0.0], [0.0, 1.0], [1.0, 0.0], [1.0, 1.0]]\n\
ys = [0.0, 1.0, 1.0, 0.0]\n\
net = ai.fit(xs, ys)\n\
p = [1.0, 0.0] |> ai.pred(net)\n\
km = [[0.0, 0.0], [0.1, 0.2], [9.9, 10.0], [10.1, 9.8]] |> ai.cluster(2)\n\
km_ok = km[0] == km[1] && km[2] == km[3] && km[0] != km[2]\n\
rows = csv.p(\"region,team,rev\\napac,a,1200\\nemea,b,800\\napac,c,2700\\napac,d,1500\")\n\
top2 = rows |> tbl.filter(\"region\", \"apac\") |> tbl.top(\"rev\", 2)\n\
top_sum = top2 |> tbl.sum(\"rev\")\n\
raw = \"RUNEX-PIPE-RUNEX-PIPE-RUNEX-PIPE-RUNEX-PIPE-RUNEX-PIPE\"\n\
roundtrip = raw |> zip.pack |> zip.unpack\n\
h = raw |> sec.sha256\n\
med = [10.0, 40.0, 20.0, 30.0] |> stat.median\n\
say \"PRED={p > 0.85} KM={km_ok} TOP={top2[1][1]} SUM={top_sum} ZIP={roundtrip == raw} SHA={h.len()} MED={med}\"\n";
        fs::write(&entry, src).unwrap();
        let job = spawn(JobSpec::run_rx(entry, dir.clone()).with_source(src).with_profile(BuildProfile::Fast));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        assert!(
            stdout.contains("PRED=true KM=true TOP=c SUM=4200 ZIP=true SHA=64 MED=25"),
            "stdout={stdout} stderr={stderr}"
        );
    }

    #[test]
    fn rx_v50_final_net_kv_zip_stat_and_task_compile_and_run() {
        if !rustc_available() { return; }
        use std::io::{Read, Write};
        use std::net::TcpListener;

        let listener = TcpListener::bind("127.0.0.1:0").unwrap();
        let port = listener.local_addr().unwrap().port();
        let srv = std::thread::spawn(move || {
            for _ in 0..3 {
                if let Ok((mut s, _)) = listener.accept() {
                    let _ = s.set_read_timeout(Some(Duration::from_secs(2)));
                    let mut buf = [0u8; 2048];
                    if let Ok(n) = s.read(&mut buf) {
                        if n == 0 { continue; }
                        let req = String::from_utf8_lossy(&buf[..n]);
                        let body = if req.starts_with("POST ") {
                            let payload = req.split("\r\n\r\n").nth(1).unwrap_or("");
                            format!("ECHO:{payload}")
                        } else {
                            "RUNEX-NET-OK".to_string()
                        };
                        let resp = format!(
                            "HTTP/1.1 200 OK\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{body}",
                            body.len()
                        );
                        let _ = s.write_all(resp.as_bytes());
                        let _ = s.flush();
                    }
                }
            }
        });

        let dir = temp_workdir("v50-final");
        let db_p = dir.join("store.kv").to_string_lossy().replace('\\', "/");
        let entry = dir.join("v50.rx");
        let src = format!(
            "ms = net.ping(\"127.0.0.1\", {port})\n\
             g = net.get(\"http://127.0.0.1:{port}/hello\")\n\
             p = net.post(\"http://127.0.0.1:{port}/echo\", \"v5-payload\")\n\
             db = \"{db_p}\"\n\
             k1 = kv.set(db, \"lang\", \"RUNEX\")\n\
             k2 = kv.set(db, \"ver\", \"5.0.0\")\n\
             v1 = kv.get(db, \"lang\")\n\
             ks = kv.keys(db)\n\
             kd = kv.del(db, \"ver\")\n\
             raw = \"RUNEX-NATIVE-ENGINE-RUNEX-NATIVE-ENGINE-RUNEX-NATIVE-ENGINE-RUNEX-NATIVE-ENGINE\"\n\
             packed = zip.pack(raw)\n\
             unpacked = zip.unpack(packed)\n\
             z_ok = unpacked == raw && packed.len() < raw.len()\n\
             med = stat.median([10.0, 40.0, 20.0, 30.0])\n\
             sd = stat.std([2.0, 4.0, 4.0, 4.0, 5.0, 5.0, 7.0, 9.0])\n\
             r = stat.corr([1.0, 2.0, 3.0, 4.0], [2.0, 4.0, 6.0, 8.0])\n\
             p90 = stat.pct([0.0, 10.0, 20.0, 30.0, 40.0, 50.0, 60.0, 70.0, 80.0, 90.0, 100.0], 90)\n\
             spec = stat.fft_mag([1.0, -1.0, 1.0, -1.0])\n\
             cores = task.cores()\n\
             ps = task.psum([1.0, 2.0, 3.0, 4.0, 5.0, 6.0, 7.0, 8.0])\n\
             pd = task.pdot([1.0, 2.0, 3.0, 4.0], [10.0, 20.0, 30.0, 40.0])\n\
             say \"PING={{ms >= 0.0}} GET={{g}} POST={{p}} KV={{k1}}:{{k2}}:{{v1}}:{{ks.len()}}:{{kd}} ZIP={{z_ok}} STAT={{med}}:{{sd}}:{{r > 0.999}}:{{p90}}:{{spec[2] > 3.9}} TASK={{cores >= 1}}:{{ps}}:{{pd}}\"\n"
        );
        fs::write(&entry, &src).unwrap();
        let job = spawn(JobSpec::run_rx(entry, dir.clone()).with_source(src).with_profile(BuildProfile::Fast));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        let _ = srv.join();
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        assert!(
            stdout.contains("PING=true GET=RUNEX-NET-OK POST=ECHO:v5-payload KV=true:true:RUNEX:2:true ZIP=true STAT=25:2:true:90:true TASK=true:36:300"),
            "stdout={stdout} stderr={stderr}"
        );
    }

    #[test]
    fn rx_v40_apex_mlp_kmeans_join_hmac_and_report_compile_and_run() {
        if !rustc_available() { return; }
        let dir = temp_workdir("v40-apex");
        let html_p = dir.join("dash.html").to_string_lossy().replace('\\', "/");
        let sub_p = dir.join("reuse_dir").to_string_lossy().replace('\\', "/");
        let entry = dir.join("v40.rx");
        let src = format!(
            "xs = [[0.0, 0.0], [0.0, 1.0], [1.0, 0.0], [1.0, 1.0]]\n\
             ys = [0.0, 1.0, 1.0, 0.0]\n\
             m = ai.mlp_train(xs, ys, 6, 0.12, 2000)\n\
             p00 = ai.mlp_predict([0.0, 0.0], m)\n\
             p01 = ai.mlp_predict([0.0, 1.0], m)\n\
             p10 = ai.mlp_predict([1.0, 0.0], m)\n\
             p11 = ai.mlp_predict([1.0, 1.0], m)\n\
             xor_ok = p00 < 0.15 && p01 > 0.85 && p10 > 0.85 && p11 < 0.15\n\
             km = ai.kmeans([[0.0, 0.0], [0.2, 0.1], [10.0, 10.0], [10.1, 9.8]], 2, 20)\n\
             km_ok = km[0] == km[1] && km[2] == km[3] && km[0] != km[2]\n\
             t1 = csv.p(\"id,team\\n1,alpha\\n2,beta\")\n\
             t2 = csv.p(\"id,rev\\n1,2700\\n2,900\")\n\
             joined = tbl.sort(tbl.join(t1, t2, \"id\"), \"rev\", true)\n\
             csv_txt = tbl.csv(joined)\n\
             mac = sec.hmac(\"Jefe\", \"what do ya want for nothing?\")\n\
             r1 = sec.rand_hex(16)\n\
             r2 = sec.rand_hex(16)\n\
             ok_rep = viz.report(\"{html_p}\", \"APEX Report\", [\"alpha\", \"beta\"], [2700.0, 900.0])\n\
             d = \"{sub_p}\"\n\
             f1 = fs.mkdir(d)\n\
             f2 = fs.exists(d)\n\
             f3 = fs.rm(d)\n\
             say \"XOR={{xor_ok}} KM={{km_ok}} TOP={{joined[1][1]}} MAC={{mac}} RAND={{r1.len()}}:{{r1 != r2}} REP={{ok_rep}} FS={{f1}}:{{f2}}:{{f3}}\"\n\
             say \"CSV={{csv_txt}}\"\n"
        );
        fs::write(&entry, &src).unwrap();
        let job = spawn(JobSpec::run_rx(entry, dir.clone()).with_source(src).with_profile(BuildProfile::Fast));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        assert!(
            stdout.contains("XOR=true KM=true TOP=alpha MAC=5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843 RAND=32:true REP=true FS=true:true:true"),
            "stdout={stdout} stderr={stderr}"
        );
        assert!(stdout.contains("1,alpha,2700"), "stdout={stdout}");
        let html = fs::read_to_string(dir.join("dash.html")).unwrap();
        assert!(html.contains("<!DOCTYPE html>") && html.contains("APEX Report"));
    }

    #[test]
    fn rx_v33_fs_and_env_compile_and_run() {
        if !rustc_available() { return; }
        let dir = temp_workdir("v33-fs-env");
        let sub = dir.join("nested").to_string_lossy().replace('\\', "/");
        let f1 = dir.join("nested/b.txt").to_string_lossy().replace('\\', "/");
        let f2 = dir.join("nested/a.txt").to_string_lossy().replace('\\', "/");
        let entry = dir.join("v33.rx");
        let src = format!(
            "ok_mk = fs.mkdir(\"{sub}\")\n\
             io.w(\"{f1}\", \"two\")\n\
             io.w(\"{f2}\", \"one\")\n\
             entries = fs.ls(\"{sub}\")\n\
             ex = fs.exists(\"{f2}\")\n\
             env.set(\"RUNEX_MODE\", \"global\")\n\
             m = sys.env(\"RUNEX_MODE\")\n\
             h = env.home()\n\
             say \"MK={{ok_mk}} LS={{entries}} EX={{ex}} MODE={{m}} HOME_OK={{h.len() > 0}}\"\n"
        );
        fs::write(&entry, &src).unwrap();
        let job = spawn(JobSpec::run_rx(entry, dir.clone()).with_source(src).with_profile(BuildProfile::Fast));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        assert!(stdout.contains("MK=true LS=[a.txt, b.txt] EX=true MODE=global HOME_OK=true"), "stdout={stdout} stderr={stderr}");
    }

    #[test]
    fn rx_v32_sec_time_sys_and_viz_compile_and_run() {
        if !rustc_available() { return; }
        let dir = temp_workdir("v32-sec-viz");
        let svg_bar = dir.join("bar.svg").to_string_lossy().replace('\\', "/");
        let svg_line = dir.join("line.svg").to_string_lossy().replace('\\', "/");
        let entry = dir.join("v32.rx");
        let src = format!(
            "h = sec.sha256(\"abc\")\n\
             enc = sec.b64e(\"RUNEX\")\n\
             dec = sec.b64d(enc)\n\
             uid = sec.uuid()\n\
             t0 = time.now()\n\
             out = sys.exec(\"echo runex_ok\")\n\
             ok1 = viz.bar(\"{svg_bar}\", \"Speed\", [\"RUNEX\", \"Py\"], [100.0, 10.0])\n\
             ok2 = viz.line(\"{svg_line}\", \"Trend\", [1.0, 4.0, 9.0])\n\
             say \"SHA={{h}} B64={{enc}}:{{dec}} UID={{uid.len()}} T={{t0 > 0}} EXEC={{out}} VIZ={{ok1}}:{{ok2}}\"\n"
        );
        fs::write(&entry, &src).unwrap();
        let job = spawn(JobSpec::run_rx(entry, dir.clone()).with_source(src).with_profile(BuildProfile::Fast));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        assert!(stdout.contains("SHA=ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("B64=UlVORVg=:RUNEX UID=36 T=true EXEC=runex_ok VIZ=true:true"), "stdout={stdout} stderr={stderr}");
        assert!(fs::read_to_string(dir.join("bar.svg")).unwrap().contains("<svg"));
        assert!(fs::read_to_string(dir.join("line.svg")).unwrap().contains("<polyline"));
    }

    #[test]
    fn rx_v31_multicore_ai_training_knn_and_tbl_compile_and_run() {
        if !rustc_available() { return; }
        let dir = temp_workdir("v31-beyond");
        let entry = dir.join("v31.rx");
        let src = "\
xs = [[1.0, 1.0], [2.0, 1.0], [1.0, 2.0], [3.0, 2.0]]\n\
ys = [6.0, 8.0, 9.0, 13.0]\n\
w = ai.fit_linear(xs, ys, 0.05, 1K)\n\
pred = ai.predict_linear([4.0, 3.0], w)\n\
ok_pred = pred > 17.9 && pred < 18.1\n\
corpus = [[1.0, 0.0], [0.0, 1.0], [0.95, 0.05]]\n\
nn = ai.knn([1.0, 0.02], corpus, 2)\n\
pm = mat.pmul(mat.ones(8, 8), mat.scale(mat.eye(8), 4.0))\n\
rows = csv.p(\"team,score\\nalpha,10\\nbeta,20\\nalpha,30\")\n\
a_sum = tbl.sum(tbl.filter(rows, \"team\", \"alpha\"), \"score\")\n\
cnt = tbl.count_by(rows, \"team\")\n\
pnums = pat.nums(\"node-04 temp=-2.5 ok=7\")\n\
say \"FIT={ok_pred} KNN={nn} PM={pm[0][0]} ASUM={a_sum} CNT={cnt.len()} PN={pnums}\"\n";
        fs::write(&entry, src).unwrap();
        let job = spawn(JobSpec::run_rx(entry, dir.clone()).with_source(src).with_profile(BuildProfile::Fast));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        assert!(stdout.contains("FIT=true KNN=[0, 2] PM=4 ASUM=40 CNT=3 PN=[4, -2.5, 7]"), "stdout={stdout} stderr={stderr}");
    }

    #[test]
    fn rx_v30_ai_and_matrix_engine_compile_and_run() {
        if !rustc_available() { return; }
        let dir = temp_workdir("v30-ai");
        let entry = dir.join("ai_test.rx");
        let src = "\
a = [[1.0, 2.0], [3.0, 4.0]]\n\
b = mat.eye(2)\n\
p = mat.mul(a, b)\n\
t = mat.t(a)\n\
w = [[0.2, 0.8], [0.9, -0.4]]\n\
bias = [0.0, 0.1]\n\
x = [1.0, 2.0]\n\
probs = ai.linear(x, w, bias) |> relu |> softmax\n\
cls = probs |> argmax\n\
cos = ai.cosine([1.0, 0.0], [1.0, 0.0])\n\
say \"SH={mat.shape(p)} T01={t[0][1]} CLS={cls} COS={cos}\"\n";
        fs::write(&entry, src).unwrap();
        let job = spawn(JobSpec::run_rx(entry, dir.clone()).with_source(src).with_profile(BuildProfile::Fast));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        assert!(stdout.contains("SH=[2, 2] T01=3 CLS=0 COS=1"), "stdout={stdout} stderr={stderr}");
    }

    #[test]
    fn rx_native_type_checker_rejects_bad_types_before_rustc() {
        let dir = temp_workdir("v23-typeerr");
        let entry = dir.join("bad_types.rx");
        let src = "fn greet(who: text) = \"Hi {who}\"\nsay greet(99)\n";
        fs::write(&entry, src).unwrap();
        let job = spawn(JobSpec::run_rx(entry, dir.clone()).with_source(src));
        let (events, finished) = wait_for_job(job, Duration::from_secs(30));
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        let combined = format!("{stdout}\n{stderr}");
        assert!(combined.contains("expects `text`, got `int`"), "output={combined}");
        assert!(events.iter().any(|e| matches!(e, JobEvent::Finished { success: false, .. })));
    }

    #[test]
    fn rx_beyond_python_csv_vec_and_pat_compile_and_run() {
        if !rustc_available() { return; }
        let dir = temp_workdir("v21-pykiller");
        let csv_p = dir.join("sales.csv").to_string_lossy().replace('\\', "/");
        let entry = dir.join("v21.rx");
        let src = format!(
            "a = [1.0, 2.0, 3.0]\n\
             b = [4.0, 5.0, 6.0]\n\
             c = vec.add(a, b)\n\
             say \"DOT={{vec.dot(a, b)}} SUM={{c |> vsum}} NORM={{vec.norm([3.0, 4.0])}}\"\n\
             rows = csv.p(\"item,qty\\napple,12\\n\\\"ban,ana\\\",8\")\n\
             csv.w(\"{csv_p}\", rows)\n\
             back = csv.r(\"{csv_p}\")\n\
             say \"CSV={{back.len()}}:{{back[2][0]}}={{back[2][1]}}\"\n\
             nums = pat.nums(\"CPU=8 cores, RAM=16.5GB, v2026\")\n\
             say \"PAT={{pat.match(\"runex-v21\", \"runex-v##\")}} NUMS={{nums}} SUB={{pat.sub(\"hi py\", \"py\", \"rx\")}}\"\n"
        );
        fs::write(&entry, &src).unwrap();
        let job = spawn(JobSpec::run_rx(entry, dir.clone()).with_source(src).with_profile(BuildProfile::Fast));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        assert!(stdout.contains("DOT=32 SUM=21 NORM=5"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("CSV=3:ban,ana=8"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("PAT=true NUMS=[8, 16.5, 2026] SUB=hi rx"), "stdout={stdout} stderr={stderr}");
    }

    #[test]
    fn rx_compact_syntax_compiles_and_runs() {
        if !rustc_available() { return; }
        let dir = temp_workdir("compact-rx");
        let note = dir.join("c.txt").to_string_lossy().replace('\\', "/");
        let entry = dir.join("compact.rx");
        let src = format!(
            "fn sq(x) = x * x\n\
             fn hi(who: text) = \"HI_{{who}}\"\n\
             nums = [3, 12, 7, 25, 18]\n\
             res = nums |> where x > 10 |> map x * 2 |> sort\n\
             say \"SQ={{sq(9)}} {{hi(\"RX\")}} PIPE={{res}} AVG={{nums |> avg}}\"\n\
             total = 0\n\
             for i 1..=1K {{\n    total += i\n}}\n\
             n = 0\n\
             rep 3 {{\n    n += 1\n}}\n\
             par j in [1, 2] {{\n    say \"PAR={{j}}\"\n}}\n\
             cfg = map {{ \"k\": \"fast\" }}\n\
             io.w(\"{note}\", cfg |> json)\n\
             say \"SUM={{total}} REP={{n}} IO={{json.p(io.r(\"{note}\")).get(\"k\").as_text()}} J={{json.p(\"{{\\\"ok\\\":true}}\").get(\"ok\").as_bool()}}\"\n"
        );
        fs::write(&entry, &src).unwrap();
        let job = spawn(JobSpec::run_rx(entry, dir.clone()).with_source(src).with_profile(BuildProfile::Fast));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        assert!(stdout.contains("SQ=81 HI_RX PIPE=[24, 36, 50]"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("SUM=500500 REP=3 IO=fast J=true"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("PAR=1") && stdout.contains("PAR=2"), "stdout={stdout} stderr={stderr}");
    }

    #[test]
    fn rx_live_debugger_pauses_steps_and_traces_variables() {
        if !rustc_available() { return; }
        let dir = temp_workdir("m3-dbg");
        let entry = dir.join("dbg.rx");
        let src = "x = 10\ny = x + 5\nx += 20\nsay \"FINAL={x},{y}\"\n";
        fs::write(&entry, src).unwrap();
        let job = spawn(JobSpec::debug_rx(entry, dir.clone(), vec![2]).with_source(src));
        let mut paused_lines = Vec::new();
        let mut var_events = Vec::new();
        let mut saw_final = false;
        let deadline = Instant::now() + Duration::from_secs(180);
        while Instant::now() < deadline {
            match job.events.recv_timeout(Duration::from_millis(200)) {
                Ok(JobEvent::Line { text, .. }) => {
                    if let Some(rest) = text.strip_prefix("@@DBG_PAUSE@@") {
                        if let Ok(ln) = rest.trim().parse::<usize>() {
                            paused_lines.push(ln);
                            if paused_lines.len() == 1 {
                                job.control.send_stdin("step");
                            } else {
                                job.control.send_stdin("continue");
                            }
                        }
                    } else if let Some(rest) = text.strip_prefix("@@DBG_VAR@@") {
                        var_events.push(rest.to_string());
                    } else if text.contains("FINAL=30,15") {
                        saw_final = true;
                    }
                }
                Ok(JobEvent::Finished { success, .. }) => {
                    assert!(success, "debug job failed");
                    break;
                }
                Err(mpsc::RecvTimeoutError::Timeout) => continue,
                _ => {}
            }
        }
        assert!(paused_lines.contains(&2), "expected pause at line 2, got {:?}", paused_lines);
        assert!(paused_lines.contains(&3), "expected step pause at line 3, got {:?}", paused_lines);
        assert!(var_events.iter().any(|v| v.contains("|x|30")), "vars={:?}", var_events);
        assert!(saw_final, "expected FINAL=30,15");
    }

    #[test]
    fn rx_milestone2_ast_choice_match_db_and_test_compile_and_run() {
        if !rustc_available() { return; }
        let dir = temp_workdir("m2-full");
        let db_file = dir.join("store.rxdb").to_string_lossy().replace('\\', "/");
        let entry = dir.join("m2.rx");
        let src = format!(
            "choice JobState {{\n    Idle,\n    Done(text),\n}}\n\
             cfg = map {{\n    \"role\": \"admin\",\n    \"tier\": \"pro\",\n}}\n\
             role = \"admin\"\n\
             match role {{\n    case \"admin\" => say \"MATCH_STR=ADMIN\"\n    default => say \"MATCH_STR=OTHER\"\n}}\n\
             st = JobState::Done(\"finished\")\n\
             match st {{\n    case JobState::Done(msg) => say \"MATCH_CHOICE={{msg}}\"\n    default => say \"IDLE\"\n}}\n\
             store = db.open(\"{db_file}\")\n\
             store.set(\"users\", \"alex\", json.from(cfg))\n\
             reloaded = db.open(\"{db_file}\")\n\
             say \"DB_COUNT={{reloaded.count(\"users\")}} DB_ROLE={{json.parse(reloaded.get(\"users\", \"alex\")).get(\"role\").as_text()}}\"\n\
             test \"math and db\" {{\n    assert 2 + 2 == 4\n    assert reloaded.has(\"users\", \"alex\")\n}}\n"
        );
        fs::write(&entry, &src).unwrap();
        let job = spawn(JobSpec::run_rx(entry, dir.clone()).with_source(src).with_profile(BuildProfile::Fast));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        assert!(stdout.contains("MATCH_STR=ADMIN"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("MATCH_CHOICE=finished"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("DB_COUNT=1 DB_ROLE=admin"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("[PASS] math and db"), "stdout={stdout} stderr={stderr}");
    }

    #[test]
    fn rx_native_ui_links_cleanly_compile_only() {
        if !rustc_available() { return; }
        let dir = temp_workdir("m2-ui");
        let entry = dir.join("ui_check.rx");
        let src = "when false {\n    ui.alert(\"Hi\", \"Body\")\n    ok = ui.confirm(\"Confirm\", \"Proceed?\")\n    ui.window(\"RUNEX\", 420, 240, \"Native window\")\n    say ok\n}\n";
        fs::write(&entry, src).unwrap();
        let job = spawn(JobSpec::build_rx(entry, dir.clone()).with_source(src).with_profile(BuildProfile::Fast));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished);
        let (stdout, stderr) = collect_text(&events);
        assert!(events.iter().any(|e| matches!(e, JobEvent::Finished { success: true, .. })), "stdout={stdout} stderr={stderr}");
    }

    #[test]
    fn rx_multifile_model_json_parse_and_bytes_compile_and_run() {
        if !rustc_available() {
            return;
        }
        let dir = temp_workdir("full-m1");
        fs::write(
            dir.join("models.rx"),
            "model Player {\n    name: text,\n    score: int,\n}\non Player {\n    fn label(self) -> text {\n        return \"{self.name}:{self.score}\"\n    }\n    fn add_points(mut self, pts: int) {\n        self.score += pts\n    }\n}\n",
        ).unwrap();
        let entry = dir.join("app.rx");
        let src = "import \"models.rx\"\n\
                   p = Player::new(\"Alex\", 10)\n\
                   p.add_points(32)\n\
                   say \"PLAYER={p.label()}\"\n\
                   parsed = json.parse(\"{\\\"user\\\":{\\\"name\\\":\\\"Ada\\\",\\\"rank\\\":1},\\\"tags\\\":[\\\"fast\\\",\\\"safe\\\"]}\")\n\
                   say \"JSON={parsed.get(\"user\").get(\"name\").as_text()}:{parsed.get(\"user\").get(\"rank\").as_int()}:{parsed.get(\"tags\").at(1).as_text()}\"\n\
                   say \"HASH={bytes.hash(\"runex\")}\"\n";
        fs::write(&entry, src).unwrap();
        let job = spawn(
            JobSpec::run_rx(entry, dir.clone())
                .with_source(src)
                .with_profile(BuildProfile::Fast),
        );
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished, "milestone 1 integration test timed out");
        let (stdout, stderr) = collect_text(&events);
        assert!(stdout.contains("PLAYER=Alex:42"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("JSON=Ada:1:safe"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("HASH="), "stdout={stdout} stderr={stderr}");
    }

    #[test]
    fn rx_rustpp_try_catch_map_and_parallel_compile_and_run() {
        if !rustc_available() {
            return;
        }
        let dir = temp_workdir("rustpp");
        let script = dir.join("rustpp.rx");
        let source = r#"
user = map { "name": "Alex", "role": "admin" }
say "MAP={user}"
say "MATH={math.sqrt(25)}"
try {
    fail "expected-boom"
} catch err {
    say "CAUGHT={err}"
}
parallel for x in [10, 20] {
    say "PAR={x}"
}
"#;
        fs::write(&script, source).unwrap();
        let job = spawn(
            JobSpec::run_rx(script, dir.clone())
                .with_source(source)
                .with_profile(BuildProfile::Fast),
        );
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished, "rustpp job timed out");
        let (stdout, stderr) = collect_text(&events);
        assert!(stdout.contains("MAP={name: Alex, role: admin}"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("MATH=5"), "stdout={stdout} stderr={stderr}");
        assert!(stdout.contains("CAUGHT=expected-boom"), "stdout={stdout} stderr={stderr}");
        assert!(!stderr.contains("panicked at"), "caught panic leaked to stderr: {stderr}");
        assert!(stdout.contains("PAR=10") && stdout.contains("PAR=20"), "stdout={stdout} stderr={stderr}");
    }

    #[test]
    fn rx_job_transpiles_compiles_and_streams_output() {
        if !rustc_available() {
            eprintln!("rustc not available - skipping RX job test");
            return;
        }
        let dir = temp_workdir("rx");
        let script = dir.join("hello.rx");
        fs::write(&script, "say \"hello from runex ✓\"\n").expect("write");
        let job = spawn(
            JobSpec::run_rx(script, dir.clone()).with_source("say \"hello from runex ✓\"\n"),
        );
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished, "job did not finish");
        let (stdout, stderr) = collect_text(&events);
        assert!(stdout.contains("hello from runex ✓"), "stdout: {stdout} stderr: {stderr}");
        let success = events.iter().any(|e| {
            matches!(
                e,
                JobEvent::Finished {
                    success: true,
                    stopped: false,
                    ..
                }
            )
        });
        assert!(success, "job failed: {events:?}");
        assert!(events
            .iter()
            .any(|e| matches!(e, JobEvent::Transpiled { .. })));
    }

    #[test]
    fn transpile_errors_finish_with_failure() {
        let dir = temp_workdir("bad");
        let script = dir.join("bad.rx");
        fs::write(&script, "say \"unterminated\n").unwrap();
        let job = spawn(JobSpec::run_rx(script, dir.clone()));
        let (events, finished) = wait_for_job(job, Duration::from_secs(20));
        assert!(finished);
        assert!(events.iter().any(|e| {
            matches!(
                e,
                JobEvent::Finished {
                    success: false,
                    ..
                }
            )
        }));
    }

    #[test]
    fn shell_job_streams_stdout_and_stops() {
        let dir = temp_workdir("shell");
        let command = if cfg!(windows) {
            "echo shell-ok"
        } else {
            "echo shell-ok"
        };
        let job = spawn(JobSpec::shell(dir, command));
        let (events, finished) = wait_for_job(job, Duration::from_secs(20));
        assert!(finished);
        let (stdout, _) = collect_text(&events);
        assert!(stdout.contains("shell-ok"));
    }

    #[test]
    fn build_rx_compiles_without_running_the_program() {
        if !rustc_available() {
            eprintln!("rustc not available - skipping build-only test");
            return;
        }
        let dir = temp_workdir("build-only");
        let script = dir.join("build-only.rx");
        let source = "say \"BUILD-ONLY-MARKER-SHOULD-NOT-RUN\"\n";
        fs::write(&script, source).unwrap();
        let job = spawn(JobSpec::build_rx(script, dir.clone()).with_source(source));
        let (events, finished) = wait_for_job(job, Duration::from_secs(180));
        assert!(finished, "build job did not finish");
        let (stdout, stderr) = collect_text(&events);
        assert!(!stdout.contains("SHOULD-NOT-RUN"), "program ran: {stdout}");
        let success = events.iter().any(|e| {
            matches!(
                e,
                JobEvent::Finished {
                    success: true,
                    stopped: false,
                    ..
                }
            )
        });
        assert!(success, "build failed: stdout {stdout} stderr {stderr}");
    }

    #[test]
    fn export_root_overrides_cwd() {
        let spec = JobSpec::new(JobKind::BuildRx, PathBuf::from("C:\\project"))
            .with_export_root(PathBuf::from("C:\\workspace"));
        assert_eq!(spec.out_root(), Path::new("C:\\workspace"));
        let plain = JobSpec::new(JobKind::BuildRx, PathBuf::from("C:\\project"));
        assert_eq!(plain.out_root(), Path::new("C:\\project"));
    }

    #[test]
    fn asm_helper_emits_text_for_simple_program() {        if !rustc_available() {
            eprintln!("rustc not available - skipping ASM test");
            return;
        }
        let dir = temp_workdir("asm");
        let src = dir.join("asm-test.rs");
        let rust = "fn main() { let x = 41 + 1; println!(\"{}\", x); }\n";
        fs::write(&src, rust).unwrap();
        let asm = compile_asm_file(rust, &src, &dir).expect("asm");
        assert!(!asm.is_empty());
        assert!(asm.contains(".text") || asm.contains("main"));
    }
}
