//! RUNEX Studio application shell.
//!
//! The whole desktop IDE is native Rust: egui/eframe paints every pixel on the
//! GPU, and all filesystem, compiler and process work happens on worker threads.
//! The UI thread only receives values through channels, so opening a folder,
//! building a project or searching crates.io can never freeze a frame.

use crate::dialogs::{self, FileFilter, PromptAction, TextPrompt};
use crate::doctor::{self, Diagnostic, DoctorEntry, DoctorReport, Severity};
use crate::editor::{self, Document};
use crate::highlighter::Language;
use crate::icons::{self, Icon};
use crate::inspector;
use crate::logo;
use crate::rea::{self, BinaryInfo, ReaReport};
use crate::runner::{self, BuildProfile, JobEvent, JobKind, JobSpec, RunningJob, Stream};
use crate::templates::{self, ProjectSpec, TemplateKind};
use crate::theme::{ThemeKind, ThemePalette};
use crate::toolchain::{self, ToolchainStatus};
use crate::transpiler::LineMap;
use crate::widgets;

use eframe::egui;
use egui::{
    Align, Align2, Color32, FontId, Frame, Id, Key, Label, Layout, Margin, Modifiers, Order, Pos2,
    Rect, RichText, Rounding, ScrollArea, Sense, Stroke, TextEdit, Ui, Vec2, ViewportCommand,
};
use std::collections::{HashMap, HashSet};
use std::fs;
use std::path::{Path, PathBuf};
use std::sync::mpsc::{self, Receiver, Sender};
use std::thread;
use std::time::{Duration, Instant};

const OUTPUT_LIMIT: usize = 6000;
const TEXT_FILE_LIMIT: u64 = 8 * 1024 * 1024;
const SCAN_FILE_LIMIT: usize = 4000;

// ---------------------------------------------------------------------------
// Small shared types
// ---------------------------------------------------------------------------

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum SidebarTab {
    Explorer,
    Search,
    Outline,
    Variables,
    Crates,
    Templates,
    Binary,
    Settings,
}

impl SidebarTab {
    const ALL: [SidebarTab; 8] = [
        SidebarTab::Explorer,
        SidebarTab::Search,
        SidebarTab::Outline,
        SidebarTab::Variables,
        SidebarTab::Crates,
        SidebarTab::Templates,
        SidebarTab::Binary,
        SidebarTab::Settings,
    ];

    fn title(self) -> &'static str {
        match self {
            SidebarTab::Explorer => "Explorer",
            SidebarTab::Search => "Search files",
            SidebarTab::Outline => "Outline",
            SidebarTab::Variables => "Variables",
            SidebarTab::Crates => "crates.io",
            SidebarTab::Templates => "Blocks & Templates",
            SidebarTab::Binary => "Binary (REA)",
            SidebarTab::Settings => "Settings",
        }
    }

    fn icon(self) -> Icon {
        match self {
            SidebarTab::Explorer => Icon::Explorer,
            SidebarTab::Search => Icon::Search,
            SidebarTab::Outline => Icon::Outline,
            SidebarTab::Variables => Icon::Variables,
            SidebarTab::Crates => Icon::Crates,
            SidebarTab::Templates => Icon::Templates,
            SidebarTab::Binary => Icon::Binary,
            SidebarTab::Settings => Icon::Settings,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum BenchTab {
    Terminal,
    Debug,
    Problems,
    Asm,
    Binary,
}

impl BenchTab {
    fn title(self) -> &'static str {
        match self {
            BenchTab::Terminal => "Terminal",
            BenchTab::Debug => "Debug",
            BenchTab::Problems => "Problems",
            BenchTab::Asm => "ASM",
            BenchTab::Binary => "Binary",
        }
    }

    fn icon(self) -> Icon {
        match self {
            BenchTab::Terminal => Icon::Terminal,
            BenchTab::Debug => Icon::Cpu,
            BenchTab::Problems => Icon::Bug,
            BenchTab::Asm => Icon::Asm,
            BenchTab::Binary => Icon::Binary,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum OutputKind {
    Stdout,
    Stderr,
    Info,
    Command,
    Success,
    Warning,
    Error,
}

impl OutputKind {
    fn color(self, pal: &ThemePalette) -> Color32 {
        match self {
            OutputKind::Stdout => pal.text,
            OutputKind::Stderr => pal.warning,
            OutputKind::Info => pal.text_dim,
            OutputKind::Command => pal.accent,
            OutputKind::Success => pal.success,
            OutputKind::Warning => pal.warning,
            OutputKind::Error => pal.danger,
        }
    }
}

#[derive(Clone, Debug)]
struct OutputLine {
    text: String,
    kind: OutputKind,
}

#[derive(Clone, Debug)]
struct FsEntry {
    path: PathBuf,
    name: String,
    is_dir: bool,
    size: u64,
}

#[derive(Clone, Debug)]
struct RxSnapshot {
    source: String,
    line_map: LineMap,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum JobPurpose {
    Primary,
    CrateSearch,
    CrateAdd,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum CargoAction {
    Run,
    Build,
    Test,
    Check,
    Clippy,
    Fmt,
    Bench,
    BuildRelease,
    Export,
}

impl CargoAction {
    fn kind(self) -> JobKind {
        match self {
            CargoAction::Run => JobKind::CargoRun,
            CargoAction::Build | CargoAction::BuildRelease | CargoAction::Export => {
                JobKind::CargoBuild
            }
            CargoAction::Test => JobKind::CargoTest,
            CargoAction::Check => JobKind::CargoCheck,
            CargoAction::Clippy => JobKind::CargoClippy,
            CargoAction::Fmt => JobKind::CargoFmt,
            CargoAction::Bench => JobKind::CargoBench,
        }
    }

    fn release(self) -> bool {
        matches!(
            self,
            CargoAction::BuildRelease | CargoAction::Export
        )
    }

    fn export(self) -> bool {
        matches!(self, CargoAction::Export)
    }

    fn label(self) -> &'static str {
        match self {
            CargoAction::Run => "cargo run",
            CargoAction::Build => "cargo build",
            CargoAction::Test => "cargo test",
            CargoAction::Check => "cargo check",
            CargoAction::Clippy => "cargo clippy",
            CargoAction::Fmt => "cargo fmt",
            CargoAction::Bench => "cargo bench",
            CargoAction::BuildRelease => "cargo build --release",
            CargoAction::Export => "export release binary",
        }
    }
}

struct ActiveJob {
    id: u64,
    job: RunningJob,
    purpose: JobPurpose,
    kind: JobKind,
    doc_id: Option<u64>,
    json_cargo: bool,
    json_rustc: bool,
    compiler: String,
    search_lines: String,
    finished: bool,
}

#[derive(Clone, Debug)]
enum Action {
    NewFile,
    NewProject(Option<TemplateKind>),
    OpenFile,
    OpenFolder,
    Save,
    SaveAs,
    SaveToPath(PathBuf),
    CloseTab,
    CloseDoc(u64),
    ActivateDoc(u64),
    Exit,
    Undo,
    Redo,
    Cut,
    Copy,
    Paste,
    SelectAll,
    Find,
    Replace,
    ToggleComment,
    GoToLinePrompt,
    GotoLine(usize),
    ToggleSidebar,
    ToggleWorkbench,
    ShowTerminal,
    ShowProblems,
    ShowAsm,
    ShowBinary,
    FocusSidebar(SidebarTab),
    CommandPalette,
    QuickOpen,
    About,
    Shortcuts,
    Theme(ThemeKind),
    Run,
    Build,
    Export,
    EmitAsm,
    Cargo(CargoAction),
    AnalyzeBinary(Option<PathBuf>),
    AnalyzePath(PathBuf),
    ExportRea,
    OpenPath(PathBuf),
    NewFileIn(PathBuf),
    NewFolderIn(PathBuf),
    RenamePath(PathBuf),
    DeletePath(PathBuf),
    CopyPath(PathBuf),
    RefreshExplorer,
    CollapseExplorer,
    SetWorkspace(PathBuf),
    SearchCrates,
    AddCrate(String),
    SendTerminal,
    StopJob,
    ClearOutput,
    FontDelta(f32),
    FontReset,
    JumpProblem(usize),
    ConvertToCargo,
    CleanCache,
    OpenOutFolder,
    InsertSnippet(&'static str),
    OpenZeroCodeTour,
    DebugRun,
    ToggleBreakpoint,
    DebugContinue,
    DebugStep,
    OpenToolchain,
    ProbeToolchain,
    AddCliToPath,
}

impl Action {
    fn label(&self) -> &'static str {
        match self {
            Action::NewFile => "New file",
            Action::NewProject(_) => "New project…",
            Action::OpenFile => "Open file…",
            Action::OpenFolder => "Open folder…",
            Action::Save => "Save",
            Action::SaveAs => "Save as…",
            Action::SaveToPath(_) => "Save to path",
            Action::CloseTab => "Close tab",
            Action::CloseDoc(_) => "Close tab",
            Action::ActivateDoc(_) => "Activate tab",
            Action::Exit => "Exit",
            Action::Undo => "Undo",
            Action::Redo => "Redo",
            Action::Cut => "Cut",
            Action::Copy => "Copy",
            Action::Paste => "Paste",
            Action::SelectAll => "Select all",
            Action::Find => "Find",
            Action::Replace => "Replace",
            Action::ToggleComment => "Toggle comment",
            Action::GoToLinePrompt => "Go to line…",
            Action::GotoLine(_) => "Go to line",
            Action::ToggleSidebar => "Toggle sidebar",
            Action::ToggleWorkbench => "Toggle workbench",
            Action::ShowTerminal => "Show terminal",
            Action::ShowProblems => "Show problems",
            Action::ShowAsm => "Show Rust / LLVM ASM",
            Action::ShowBinary => "Show binary workbench",
            Action::FocusSidebar(_) => "Focus sidebar",
            Action::CommandPalette => "Command palette",
            Action::QuickOpen => "Quick open file",
            Action::About => "About RUNEX Studio",
            Action::Shortcuts => "Keyboard shortcuts",
            Action::Theme(_) => "Change theme",
            Action::Run => "Run",
            Action::Build => "Build",
            Action::Export => "Export binary",
            Action::EmitAsm => "Emit ASM",
            Action::Cargo(_) => "Cargo",
            Action::AnalyzeBinary(_) => "Analyze binary (REA)",
            Action::AnalyzePath(_) => "Analyze binary (REA)",
            Action::ExportRea => "Export REA report",
            Action::OpenPath(_) => "Open path",
            Action::NewFileIn(_) => "New file",
            Action::NewFolderIn(_) => "New folder",
            Action::RenamePath(_) => "Rename…",
            Action::DeletePath(_) => "Delete…",
            Action::CopyPath(_) => "Copy path",
            Action::RefreshExplorer => "Refresh explorer",
            Action::CollapseExplorer => "Collapse folders",
            Action::SetWorkspace(_) => "Use folder",
            Action::SearchCrates => "Search crates.io",
            Action::AddCrate(_) => "Add crate",
            Action::SendTerminal => "Send terminal input",
            Action::StopJob => "Stop",
            Action::ClearOutput => "Clear terminal",
            Action::FontDelta(_) => "Change font size",
            Action::FontReset => "Reset font size",
            Action::JumpProblem(_) => "Jump to problem",
            Action::ConvertToCargo => "Convert active .rx -> Cargo project",
            Action::CleanCache => "Clean shared build cache",
            Action::OpenOutFolder => "Open output folder (workspace/out)",
            Action::InsertSnippet(_) => "Insert Easy Block",
            Action::OpenZeroCodeTour => "Open Zero-Code Tour (0-coding starter)",
            Action::DebugRun => "Debug active file (Shift+F5)",
            Action::ToggleBreakpoint => "Toggle breakpoint on current line (F9)",
            Action::DebugContinue => "Debug: Continue (F5)",
            Action::DebugStep => "Debug: Step next line (F10)",
            Action::OpenToolchain => "Toolchain & Setup Wizard...",
            Action::ProbeToolchain => "Re-check Rust toolchain",
            Action::AddCliToPath => "Add `runex` CLI to User PATH",
        }
    }

    fn shortcut(&self) -> &'static str {
        match self {
            Action::NewFile => "Ctrl+N",
            Action::NewProject(_) => "Ctrl+Shift+N",
            Action::OpenFile => "Ctrl+O",
            Action::OpenFolder => "Ctrl+Shift+O",
            Action::Save => "Ctrl+S",
            Action::SaveAs => "Ctrl+Shift+S",
            Action::CloseTab => "Ctrl+W",
            Action::Exit => "Alt+F4",
            Action::Undo => "Ctrl+Z",
            Action::Redo => "Ctrl+Y",
            Action::Find => "Ctrl+F",
            Action::Replace => "Ctrl+H",
            Action::ToggleComment => "Ctrl+/",
            Action::GoToLinePrompt => "Ctrl+G",
            Action::ToggleSidebar => "Ctrl+Alt+B",
            Action::ToggleWorkbench => "Ctrl+J",
            Action::ShowProblems => "Ctrl+Shift+M",
            Action::ShowAsm => "Ctrl+Shift+A",
            Action::CommandPalette => "Ctrl+Shift+P",
            Action::QuickOpen => "Ctrl+P",
            Action::Run => "F5",
            Action::Build => "Ctrl+B",
            Action::Export => "Ctrl+Shift+E",
            Action::EmitAsm => "Ctrl+Shift+K",
            Action::FontReset => "Ctrl+0",
            _ => "",
        }
    }

    fn palette_commands() -> Vec<Action> {
        let mut out = vec![
            Action::NewFile,
            Action::NewProject(None),
            Action::OpenFile,
            Action::OpenFolder,
            Action::Save,
            Action::SaveAs,
            Action::Run,
            Action::Build,
            Action::Export,
            Action::EmitAsm,
            Action::DebugRun,
            Action::ToggleBreakpoint,
            Action::OpenToolchain,
            Action::OpenZeroCodeTour,
            Action::ConvertToCargo,
            Action::CleanCache,
            Action::OpenOutFolder,
            Action::ShowTerminal,
            Action::ShowProblems,
            Action::ShowAsm,
            Action::ShowBinary,
            Action::Cargo(CargoAction::Run),
            Action::Cargo(CargoAction::Build),
            Action::Cargo(CargoAction::Test),
            Action::Cargo(CargoAction::Check),
            Action::Cargo(CargoAction::Clippy),
            Action::Cargo(CargoAction::Fmt),
            Action::Cargo(CargoAction::Bench),
            Action::Cargo(CargoAction::BuildRelease),
            Action::FocusSidebar(SidebarTab::Explorer),
            Action::FocusSidebar(SidebarTab::Outline),
            Action::FocusSidebar(SidebarTab::Variables),
            Action::FocusSidebar(SidebarTab::Crates),
            Action::FocusSidebar(SidebarTab::Templates),
            Action::FocusSidebar(SidebarTab::Binary),
            Action::FocusSidebar(SidebarTab::Settings),
            Action::ToggleSidebar,
            Action::ToggleWorkbench,
            Action::QuickOpen,
            Action::Shortcuts,
            Action::About,
        ];
        for theme in ThemeKind::ALL {
            out.push(Action::Theme(theme));
        }
        out
    }
}

struct InspectorCache {
    doc_id: u64,
    hash: u64,
    symbols: Vec<inspector::Symbol>,
    variables: Vec<inspector::Variable>,
}

struct PaletteState {
    quick_open: bool,
    query: String,
    selected: usize,
    focus: bool,
}

struct WizardState {
    kind: TemplateKind,
    name: String,
    parent: String,
    gitignore: bool,
    error: Option<String>,
    busy: bool,
}

impl WizardState {
    fn new(kind: TemplateKind, workspace: &Path) -> Self {
        Self {
            kind,
            name: kind.default_name().to_string(),
            parent: workspace.to_string_lossy().to_string(),
            gitignore: true,
            error: None,
            busy: false,
        }
    }
}

struct PathPromptState {
    action: PromptAction,
    value: String,
    error: Option<String>,
    rename_from: Option<PathBuf>,
    title: String,
}

impl PathPromptState {
    fn new(action: PromptAction, base: &Path, title: &str) -> Self {
        let prompt = TextPrompt::new(action, Some(base));
        Self {
            action,
            value: prompt.value,
            error: None,
            rename_from: None,
            title: title.to_string(),
        }
    }

    fn with_value(action: PromptAction, value: String, title: &str) -> Self {
        Self {
            action,
            value,
            error: None,
            rename_from: None,
            title: title.to_string(),
        }
    }
}

#[derive(Default)]
struct CrateState {
    query: String,
    hits: Vec<CrateHit>,
    busy: bool,
    message: Option<String>,
}

#[derive(Clone, Debug)]
struct CrateHit {
    name: String,
    version: String,
    description: String,
}

#[derive(Default)]
struct ReaState {
    info: Option<BinaryInfo>,
    error: Option<String>,
    source: Option<PathBuf>,
    pending: bool,
}

// ---------------------------------------------------------------------------
// Worker I/O
// ---------------------------------------------------------------------------

enum IoRequest {
    CreateDir(PathBuf),
    ReadText { token: u64, path: PathBuf },
    WriteText { token: u64, path: PathBuf, text: String },
    ListDir { path: PathBuf },
    Create { path: PathBuf, dir: bool },
    Rename { from: PathBuf, to: PathBuf },
    Delete { path: PathBuf },
    Scaffold(ProjectSpec),
    ScanWorkspace { root: PathBuf },
    Analyze { path: PathBuf },
    ProbeToolchain,
    FindProject { token: u64, start: PathBuf },
    ExportText { path: PathBuf, text: String },
}

enum IoResult {
    Listed {
        path: PathBuf,
        entries: Vec<FsEntry>,
        error: Option<String>,
    },
    Loaded {
        token: u64,
        path: PathBuf,
        text: String,
    },
    LoadFailed {
        token: u64,
        path: PathBuf,
        error: String,
    },
    Saved {
        token: u64,
        path: PathBuf,
        text: String,
    },
    SaveFailed {
        token: u64,
        error: String,
    },
    Created {
        path: PathBuf,
        dir: bool,
    },
    Renamed {
        from: PathBuf,
        to: PathBuf,
    },
    Deleted {
        path: PathBuf,
    },
    OpDone {
        ok: bool,
        message: String,
    },
    Scaffolded {
        root: PathBuf,
        main: Option<PathBuf>,
        error: Option<String>,
    },
    Scanned {
        root: PathBuf,
        files: Vec<PathBuf>,
    },
    Analyzed {
        path: PathBuf,
        report: ReaReport,
    },
    Toolchain(ToolchainStatus),
    Project {
        token: u64,
        root: Option<PathBuf>,
    },
}

struct IoWorker {
    tx: Sender<IoRequest>,
    rx: Receiver<IoResult>,
}

fn start_io(ctx: egui::Context) -> IoWorker {
    let (req_tx, req_rx) = mpsc::channel::<IoRequest>();
    let (res_tx, res_rx) = mpsc::channel::<IoResult>();
    thread::spawn(move || {
        while let Ok(request) = req_rx.recv() {
            let result = handle_io(request);
            if res_tx.send(result).is_err() {
                break;
            }
            ctx.request_repaint();
        }
    });
    IoWorker {
        tx: req_tx,
        rx: res_rx,
    }
}

fn handle_io(request: IoRequest) -> IoResult {
    match request {
        IoRequest::CreateDir(path) => {
            let result = fs::create_dir_all(&path);
            IoResult::OpDone {
                ok: result.is_ok(),
                message: match result {
                    Ok(()) => format!("Ready: {}", path.display()),
                    Err(e) => format!("Cannot create {}: {e}", path.display()),
                },
            }
        }
        IoRequest::ReadText { token, path } => match read_text_limited(&path) {
            Ok(text) => IoResult::Loaded { token, path, text },
            Err(error) => IoResult::LoadFailed { token, path, error },
        },
        IoRequest::WriteText { token, path, text } => {
            let result = write_text(&path, &text);
            match result {
                Ok(()) => IoResult::Saved { token, path, text },
                Err(error) => IoResult::SaveFailed { token, error },
            }
        }
        IoRequest::ListDir { path } => match list_dir(&path) {
            Ok(entries) => IoResult::Listed {
                path,
                entries,
                error: None,
            },
            Err(error) => IoResult::Listed {
                path,
                entries: Vec::new(),
                error: Some(error),
            },
        },
        IoRequest::Create { path, dir } => {
            let result = if path.exists() {
                Err(format!("{} already exists.", path.display()))
            } else if let Some(parent) = path.parent() {
                fs::create_dir_all(parent)
                    .map_err(|e| format!("Cannot create {}: {e}", parent.display()))
                    .and_then(|_| {
                        if dir {
                            fs::create_dir(&path)
                                .map_err(|e| format!("Cannot create {}: {e}", path.display()))
                        } else {
                            fs::OpenOptions::new()
                                .write(true)
                                .create_new(true)
                                .open(&path)
                                .map(|_| ())
                                .map_err(|e| format!("Cannot create {}: {e}", path.display()))
                        }
                    })
            } else {
                Err("That path has no parent folder.".to_string())
            };
            match result {
                Ok(()) => IoResult::Created { path, dir },
                Err(message) => IoResult::OpDone { ok: false, message },
            }
        }
        IoRequest::Rename { from, to } => {
            let result = if to.exists() {
                Err(format!("{} already exists.", to.display()))
            } else if let Some(parent) = to.parent() {
                fs::create_dir_all(parent)
                    .map_err(|e| format!("Cannot create {}: {e}", parent.display()))
                    .and_then(|_| {
                        fs::rename(&from, &to)
                            .map_err(|e| format!("Cannot rename {}: {e}", from.display()))
                    })
            } else {
                Err("The new path has no parent folder.".to_string())
            };
            match result {
                Ok(()) => IoResult::Renamed { from, to },
                Err(message) => IoResult::OpDone { ok: false, message },
            }
        }
        IoRequest::Delete { path } => {
            let is_dir = fs::metadata(&path).map(|m| m.is_dir()).unwrap_or(false);
            let result = if is_dir {
                fs::remove_dir_all(&path)
            } else {
                fs::remove_file(&path)
            };
            match result {
                Ok(()) => IoResult::Deleted { path },
                Err(e) => IoResult::OpDone {
                    ok: false,
                    message: format!("Cannot delete {}: {e}", path.display()),
                },
            }
        }
        IoRequest::Scaffold(spec) => {
            let parent = spec.parent.clone();
            match templates::create(&spec) {
                Ok(scaffold) => {
                    let main = scaffold
                        .files
                        .iter()
                        .find(|p| {
                            p.file_name().and_then(|s| s.to_str()) == Some("app.rx")
                        })
                        .or_else(|| {
                            scaffold.files.iter().find(|p| {
                                p.file_name().and_then(|s| s.to_str()) == Some("main.rs")
                            })
                        })
                        .or_else(|| {
                            scaffold.files.iter().find(|p| {
                                p.file_name().and_then(|s| s.to_str()) == Some("lib.rs")
                            })
                        })
                        .or_else(|| scaffold.files.first())
                        .cloned();
                    IoResult::Scaffolded {
                        root: scaffold.root,
                        main,
                        error: None,
                    }
                }
                Err(error) => IoResult::Scaffolded {
                    root: parent,
                    main: None,
                    error: Some(error),
                },
            }
        }
        IoRequest::ScanWorkspace { root } => {
            let mut files = Vec::new();
            scan_files(&root, 0, &mut files);
            files.sort();
            IoResult::Scanned { root, files }
        }
        IoRequest::Analyze { path } => {
            let report = rea::analyze_file(&path);
            IoResult::Analyzed { path, report }
        }
        IoRequest::ProbeToolchain => IoResult::Toolchain(toolchain::probe()),
        IoRequest::FindProject { token, start } => {
            IoResult::Project {
                token,
                root: find_project_root(&start),
            }
        }
        IoRequest::ExportText { path, text } => {
            let result = write_text(&path, &text);
            IoResult::OpDone {
                ok: result.is_ok(),
                message: match result {
                    Ok(()) => format!("Report written to {}", path.display()),
                    Err(error) => error,
                },
            }
        }
    }
}

fn read_text_limited(path: &Path) -> Result<String, String> {
    let meta = fs::metadata(path)
        .map_err(|e| format!("Cannot read {}: {e}", path.display()))?;
    if meta.len() > TEXT_FILE_LIMIT {
        return Err(format!(
            "{} is {:.1} MB. Files over {} MB are treated as binary; use Analyze (REA).",
            path.display(),
            meta.len() as f64 / (1024.0 * 1024.0),
            TEXT_FILE_LIMIT / (1024 * 1024)
        ));
    }
    fs::read_to_string(path)
        .map_err(|e| format!("{} is not readable UTF-8 text ({e}).", path.display()))
}

fn write_text(path: &Path, text: &str) -> Result<(), String> {
    if let Some(parent) = path.parent() {
        fs::create_dir_all(parent)
            .map_err(|e| format!("Cannot create {}: {e}", parent.display()))?;
    }
    fs::write(path, text).map_err(|e| format!("Cannot write {}: {e}", path.display()))
}

fn list_dir(path: &Path) -> Result<Vec<FsEntry>, String> {
    let mut entries = Vec::new();
    let read = fs::read_dir(path).map_err(|e| format!("Cannot list {}: {e}", path.display()))?;
    for entry in read.flatten() {
        let name = entry.file_name().to_string_lossy().to_string();
        if name.starts_with('.') {
            continue;
        }
        let Ok(meta) = entry.metadata() else { continue };
        entries.push(FsEntry {
            path: entry.path(),
            name,
            is_dir: meta.is_dir(),
            size: meta.len(),
        });
    }
    entries.sort_by(|a, b| {
        b.is_dir
            .cmp(&a.is_dir)
            .then_with(|| a.name.to_lowercase().cmp(&b.name.to_lowercase()))
            .then_with(|| a.name.cmp(&b.name))
    });
    Ok(entries)
}

fn scan_files(dir: &Path, depth: usize, out: &mut Vec<PathBuf>) {
    if depth > 8 || out.len() >= SCAN_FILE_LIMIT {
        return;
    }
    let Ok(read) = fs::read_dir(dir) else { return };
    for entry in read.flatten() {
        if out.len() >= SCAN_FILE_LIMIT {
            return;
        }
        let name = entry.file_name().to_string_lossy().to_string();
        if name.starts_with('.') {
            continue;
        }
        let Ok(file_type) = entry.file_type() else { continue };
        if file_type.is_dir() {
            let lower = name.to_ascii_lowercase();
            if matches!(
                lower.as_str(),
                "target" | "node_modules" | "out" | "dist" | "build"
            ) {
                continue;
            }
            scan_files(&entry.path(), depth + 1, out);
        } else if file_type.is_file() {
            out.push(entry.path());
        }
    }
}

fn find_project_root(start: &Path) -> Option<PathBuf> {
    let mut current = if start.is_dir() {
        start.to_path_buf()
    } else {
        start.parent()?.to_path_buf()
    };
    for _ in 0..12 {
        if current.join("Cargo.toml").is_file() {
            return Some(current);
        }
        match current.parent() {
            Some(parent) if parent != current => current = parent.to_path_buf(),
            _ => break,
        }
    }
    None
}

// ---------------------------------------------------------------------------
// Pure helpers
// ---------------------------------------------------------------------------

/// Fuzzy file matching used by quick open and the sidebar file search.
fn fuzzy_score(query: &str, candidate: &str) -> Option<i32> {
    if query.is_empty() {
        return Some(0);
    }
    let q = query.to_lowercase();
    let c = candidate.to_lowercase();
    if let Some(pos) = c.find(&q) {
        return Some(2000 - pos as i32 + if pos == 0 { 500 } else { 0 });
    }
    let mut score = 0i32;
    let mut last = 0usize;
    let mut chars = c.char_indices();
    for qc in q.chars() {
        let mut found = None;
        for (idx, cc) in chars.by_ref() {
            if cc == qc {
                found = Some(idx);
                break;
            }
        }
        let idx = found?;
        score += 10 - ((idx.saturating_sub(last)) as i32).min(9);
        last = idx + 1;
    }
    Some(score)
}

fn parse_cargo_search_line(line: &str) -> Option<CrateHit> {
    let line = line.trim();
    if line.is_empty() || line.starts_with("...") || line.starts_with("Updating") {
        return None;
    }
    let (left, rest) = line.split_once('=')?;
    let name = left.trim();
    if name.is_empty() || !name.chars().all(|c| c.is_alphanumeric() || c == '_' || c == '-') {
        return None;
    }
    let rest = rest.trim_start();
    let version = rest.trim_start_matches('"').split('"').next()?.to_string();
    if version.is_empty() {
        return None;
    }
    let description = rest
        .split_once('#')
        .map(|(_, d)| d.trim().to_string())
        .unwrap_or_default();
    Some(CrateHit {
        name: name.to_string(),
        version,
        description,
    })
}

fn path_crumbs(workspace: &Path, path: &Path) -> Vec<String> {
    let relative = path.strip_prefix(workspace).unwrap_or(path);
    let mut parts: Vec<String> = relative
        .components()
        .map(|c| c.as_os_str().to_string_lossy().to_string())
        .filter(|s| !s.is_empty() && s != ".")
        .collect();
    if parts.is_empty() {
        parts.push(
            workspace
                .file_name()
                .map(|s| s.to_string_lossy().to_string())
                .unwrap_or_else(|| workspace.display().to_string()),
        );
    }
    if parts.len() > 5 {
        let tail = parts.split_off(parts.len() - 4);
        parts = vec!["…".to_string()];
        parts.extend(tail);
    }
    parts
}

fn fit_text(ui: &egui::Ui, text: &str, font: &FontId, max_width: f32) -> String {
    let width = |candidate: &str| {
        ui.fonts(|f| {
            f.layout_no_wrap(
                candidate.to_string(),
                font.clone(),
                Color32::WHITE,
            )
            .size()
            .x
        })
    };
    if width(text) <= max_width {
        return text.to_string();
    }
    let mut out = String::new();
    for ch in text.chars() {
        let mut candidate = out.clone();
        candidate.push(ch);
        candidate.push('…');
        if width(&candidate) > max_width {
            break;
        }
        out.push(ch);
    }
    out.push('…');
    out
}

fn format_rea_report(info: &BinaryInfo) -> String {
    let mut out = String::new();
    out.push_str("RUNEX Studio — REA binary report\n");
    out.push_str("================================\n");
    out.push_str(&format!("File:        {}\n", info.path));
    out.push_str(&format!("Format:      {}\n", info.format.label()));
    out.push_str(&format!("Arch:        {}\n", info.arch));
    out.push_str(&format!("Size:        {} bytes\n", info.size));
    out.push_str(&format!("Entry:       0x{:X}\n", info.entry));
    out.push_str(&format!("Image base:  0x{:X}\n", info.image_base));
    out.push_str(&format!("SHA-256:     {}\n", info.sha256));
    out.push_str(&format!("Entropy:     {:.4} bits/byte\n", info.entropy));
    out.push_str(&format!("Code sections: {}\n", info.code_sections()));
    out.push_str(&format!("High entropy sections: {}\n", info.high_entropy_sections()));
    out.push('\n');
    out.push_str("Sections\n--------\n");
    for section in &info.sections {
        out.push_str(&format!(
            "{:<10} addr 0x{:<10X} size {:<10} entropy {:.3}  {}\n",
            section.name, section.address, section.size, section.entropy, section.flags
        ));
    }
    out.push('\n');
    out.push_str("Strings\n-------\n");
    for s in info.strings.iter().take(500) {
        out.push_str(&format!("0x{:08X}  {}\n", s.offset, s.value));
    }
    if info.notes.is_empty() {
        out.push_str("\nNotes: none\n");
    } else {
        out.push_str("\nNotes\n-----\n");
        for note in &info.notes {
            out.push_str(&format!("- {note}\n"));
        }
    }
    out
}

fn plain_diagnostics(raw: &str, line_map: Option<&LineMap>, source: &str) -> DoctorReport {
    let mut diagnostics = Vec::new();
    let mut rx_diagnostics = Vec::new();
    let mut lines = raw.lines().peekable();
    while let Some(line) = lines.next() {
        let trimmed = line.trim();
        if let Some(rest) = trimmed.strip_prefix("RX line ") {
            if let Some((number, message)) = rest.split_once(':') {
                if let Ok(n) = number.trim().parse::<usize>() {
                    rx_diagnostics.push(Diagnostic {
                        severity: Some(Severity::Error),
                        code: None,
                        message: message.trim().to_string(),
                        file: None,
                        line: Some(n),
                        column: None,
                        end_line: None,
                        rendered: trimmed.to_string(),
                        children: Vec::new(),
                        suggestion: None,
                    });
                    continue;
                }
            }
        }
        let (severity, rest) = if let Some(rest) = trimmed.strip_prefix("error[") {
            (Severity::Error, rest)
        } else if let Some(rest) = trimmed.strip_prefix("warning[") {
            (Severity::Warning, rest)
        } else if let Some(rest) = trimmed.strip_prefix("error:") {
            (Severity::Error, rest)
        } else if let Some(rest) = trimmed.strip_prefix("warning:") {
            (Severity::Warning, rest)
        } else {
            continue;
        };
        let (code, message) = if severity == Severity::Error || severity == Severity::Warning {
            if let Some((code, tail)) = rest.split_once("]:") {
                (Some(code.to_string()), tail.trim().to_string())
            } else {
                (None, rest.trim().to_string())
            }
        } else {
            (None, rest.trim().to_string())
        };
        let mut file = None;
        let mut line_no = None;
        let mut column = None;
        if let Some(next) = lines.peek() {
            if let Some(location) = next.trim().strip_prefix("--> ") {
                let location = location.trim();
                let mut parts = location.rsplitn(3, ':');
                if let (Some(col), Some(row), Some(path)) =
                    (parts.next(), parts.next(), parts.next())
                {
                    column = col.trim().parse::<usize>().ok();
                    line_no = row.trim().parse::<usize>().ok();
                    file = Some(path.to_string());
                }
            }
        }
        if message.is_empty() {
            continue;
        }
        diagnostics.push(Diagnostic {
            severity: Some(severity),
            code,
            message,
            file,
            line: line_no,
            column,
            end_line: None,
            rendered: trimmed.to_string(),
            children: Vec::new(),
            suggestion: None,
        });
    }
    let mut report = doctor::build_report(&diagnostics, raw, line_map, source);
    let rx_report = doctor::build_report(&rx_diagnostics, raw, None, source);
    report.entries.extend(rx_report.entries);
    report.entries.sort_by_key(|e| {
        (
            e.severity() != Severity::Error,
            e.nx_line.unwrap_or(usize::MAX),
        )
    });
    if report.entries.is_empty() {
        let tail: String = raw
            .lines()
            .rev()
            .take(6)
            .collect::<Vec<_>>()
            .into_iter()
            .rev()
            .collect::<Vec<_>>()
            .join("\n");
        report.entries.push(DoctorEntry {
            severity: Some(Severity::Error),
            code: None,
            source_line: None,
            nx_line: None,
            column: None,
            title: "The build did not finish".to_string(),
            body: if tail.trim().is_empty() {
                "The compiler stopped without a recognisable diagnostic.".to_string()
            } else {
                tail
            },
            fix: "Open the Terminal tab and check the last lines of output.".to_string(),
            raw: raw.to_string(),
            file: None,
        });
    }
    report
}

// ---------------------------------------------------------------------------
// Application state
// ---------------------------------------------------------------------------

pub struct StudioApp {
    theme: ThemeKind,
    palette: ThemePalette,

    workspace: PathBuf,
    docs: Vec<Document>,
    active: usize,
    next_id: u64,
    untitled: HashSet<u64>,
    close_after_save: Option<u64>,
    font_size: f32,
    last_title: String,

    sidebar_tab: SidebarTab,
    sidebar_visible: bool,
    expanded: HashSet<PathBuf>,
    listings: HashMap<PathBuf, Vec<FsEntry>>,
    listing_pending: HashSet<PathBuf>,
    listing_errors: HashMap<PathBuf, String>,
    selected_path: Option<PathBuf>,
    sidebar_search: String,
    workspace_files: Option<(PathBuf, Vec<PathBuf>)>,
    scan_pending: bool,

    workbench_visible: bool,
    workbench_max: bool,
    bench_tab: BenchTab,
    workbench_h: f32,
    profile: BuildProfile,
    last_compile: Option<(u128, bool)>,
    last_bin_size: Option<u64>,
    cache_bytes: u64,
    templates_blocks_mode: bool,
    debug_active: bool,
    debug_paused_line: Option<usize>,
    debug_vars: std::collections::BTreeMap<String, (usize, String)>,
    debug_trace: Vec<(usize, String, String)>,
    toolchain: Option<ToolchainStatus>,
    toolchain_open: bool,
    toolchain_note: Option<String>,
    output: Vec<OutputLine>,
    follow_output: bool,
    terminal_input: String,
    terminal_history: Vec<String>,
    terminal_history_index: Option<usize>,

    jobs: Vec<ActiveJob>,
    next_job_id: u64,
    last_job_cwd: Option<PathBuf>,
    last_rx: Option<RxSnapshot>,
    last_export: Option<PathBuf>,

    asm_rust: String,
    asm_text: String,
    asm_error: Option<String>,

    doctor: DoctorReport,
    problems_doc: Option<PathBuf>,

    rea: ReaState,
    crates: CrateState,

    project_cache: HashMap<u64, Option<PathBuf>>,
    project_pending: HashSet<u64>,
    pending_cargo: Option<(u64, CargoAction)>,
    pending_crate_add: Option<String>,

    pending_open: Vec<(u64, PathBuf)>,
    reload_ids: HashSet<u64>,
    after_open_goto: Option<(PathBuf, usize)>,
    exit_after_saves: Option<usize>,
    inspector_cache: Option<InspectorCache>,

    io: IoWorker,
    pending_actions: Vec<Action>,
    pending_editor_keys: Vec<(Key, Modifiers)>,

    command_palette: Option<PaletteState>,
    wizard: Option<WizardState>,
    goto_text: Option<String>,
    path_prompt: Option<PathPromptState>,
    delete_confirm: Option<PathBuf>,
    close_confirm: Option<u64>,
    exit_confirm: bool,
    allow_close: bool,
    about_open: bool,
    shortcuts_open: bool,

    status: String,
    status_kind: OutputKind,
    started: Instant,
}

impl StudioApp {
    pub fn new(cc: &eframe::CreationContext<'_>) -> Self {
        let theme = ThemeKind::RunexObsidian;
        let palette = theme.palette();
        palette.apply(&cc.egui_ctx);
        let workspace = runner::default_workspace();
        let io = start_io(cc.egui_ctx.clone());
        let _ = io.tx.send(IoRequest::CreateDir(workspace.clone()));
        let _ = io.tx.send(IoRequest::ListDir {
            path: workspace.clone(),
        });
        let _ = io.tx.send(IoRequest::ScanWorkspace {
            root: workspace.clone(),
        });
        let _ = io.tx.send(IoRequest::ProbeToolchain);
        let mut listing_pending = HashSet::new();
        listing_pending.insert(workspace.clone());
        let mut expanded = HashSet::new();
        expanded.insert(workspace.clone());
        Self {
            theme,
            palette,
            workspace,
            docs: Vec::new(),
            active: 0,
            next_id: 1,
            untitled: HashSet::new(),
            close_after_save: None,
            font_size: 13.5,
            last_title: String::new(),
            sidebar_tab: SidebarTab::Explorer,
            sidebar_visible: true,
            expanded,
            listings: HashMap::new(),
            listing_pending,
            listing_errors: HashMap::new(),
            selected_path: None,
            sidebar_search: String::new(),
            workspace_files: None,
            scan_pending: true,
            workbench_visible: true,
            workbench_max: false,
            bench_tab: BenchTab::Terminal,
            workbench_h: widgets::WORKBENCH_DEFAULT,
            profile: BuildProfile::Fast,
            last_compile: None,
            last_bin_size: None,
            cache_bytes: runner::cache_size_bytes(),
            templates_blocks_mode: true,
            debug_active: false,
            debug_paused_line: None,
            debug_vars: std::collections::BTreeMap::new(),
            debug_trace: Vec::new(),
            toolchain: None,
            toolchain_open: false,
            toolchain_note: None,
            output: vec![
                OutputLine {
                    text: "RUNEX Studio native terminal".to_string(),
                    kind: OutputKind::Command,
                },
                OutputLine {
                    text: "Type a shell command, or run a file / project. Input is sent to a running program when one is active (prefix with ! to force a shell command).".to_string(),
                    kind: OutputKind::Info,
                },
            ],
            follow_output: true,
            terminal_input: String::new(),
            terminal_history: Vec::new(),
            terminal_history_index: None,
            jobs: Vec::new(),
            next_job_id: 1,
            last_job_cwd: None,
            last_rx: None,
            last_export: None,
            asm_rust: String::new(),
            asm_text: String::new(),
            asm_error: None,
            doctor: DoctorReport::default(),
            problems_doc: None,
            rea: ReaState::default(),
            crates: CrateState::default(),
            project_cache: HashMap::new(),
            project_pending: HashSet::new(),
            pending_cargo: None,
            pending_crate_add: None,
            pending_open: Vec::new(),
            reload_ids: HashSet::new(),
            after_open_goto: None,
            exit_after_saves: None,
            inspector_cache: None,
            io,
            pending_actions: Vec::new(),
            pending_editor_keys: Vec::new(),
            command_palette: None,
            wizard: None,
            goto_text: None,
            path_prompt: None,
            delete_confirm: None,
            close_confirm: None,
            exit_confirm: false,
            allow_close: false,
            about_open: false,
            shortcuts_open: false,
            status: "Ready".to_string(),
            status_kind: OutputKind::Info,
            started: Instant::now(),
        }
    }

    // -- documents ----------------------------------------------------------

    fn active_doc(&self) -> Option<&Document> {
        self.docs.get(self.active)
    }

    fn active_doc_mut(&mut self) -> Option<&mut Document> {
        self.docs.get_mut(self.active)
    }

    fn doc_index_by_id(&self, id: u64) -> Option<usize> {
        self.docs.iter().position(|d| d.id == id)
    }

    fn active_doc_id(&self) -> Option<u64> {
        self.active_doc().map(|d| d.id)
    }

    fn active_path(&self) -> Option<PathBuf> {
        self.active_doc().map(|d| d.path.clone())
    }

    fn set_status(&mut self, text: impl Into<String>, kind: OutputKind) {
        self.status = text.into();
        self.status_kind = kind;
    }

    fn push_output(&mut self, kind: OutputKind, text: impl Into<String>) {
        let text = text.into();
        if self.output.len() >= OUTPUT_LIMIT {
            let keep = OUTPUT_LIMIT / 2;
            self.output.drain(0..keep);
        }
        self.output.push(OutputLine { text, kind });
    }

    fn insert_snippet(&mut self, snippet: &str) {
        if self.docs.is_empty() {
            self.untitled_doc();
        }
        let idx = self.active.min(self.docs.len().saturating_sub(1));
        let doc = &mut self.docs[idx];
        let byte = editor::byte_of_char(&doc.text, doc.cursor);
        let prefix = if byte > 0 && !doc.text[..byte].ends_with('\n') { "\n" } else { "" };
        let suffix = if byte < doc.text.len() && !doc.text[byte..].starts_with('\n') { "\n" } else { "" };
        let piece = format!("{prefix}{snippet}{suffix}");
        doc.text.insert_str(byte, &piece);
        let new_caret = doc.cursor + piece.chars().count();
        doc.cursor = new_caret;
        doc.pending_goto = Some((new_caret, new_caret));
        doc.mark_dirty();
        self.inspector_cache = None;
        self.set_status("Inserted block — press F5 to run.", OutputKind::Success);
    }

    fn untitled_doc(&mut self) {
        let id = self.next_id;
        self.next_id += 1;
        let path = self.workspace.join(format!("untitled-{id}.rx"));
        let mut doc = Document::new(id, path, String::new());
        doc.mark_dirty();
        self.docs.push(doc);
        self.untitled.insert(id);
        self.active = self.docs.len() - 1;
        self.inspector_cache = None;
        self.set_status("New RUNEX buffer — press Ctrl+S to choose a location.", OutputKind::Info);
    }

    fn begin_open(&mut self, path: PathBuf) {
        if self.docs.iter().any(|d| d.path == path) {
            if let Some(index) = self.docs.iter().position(|d| d.path == path) {
                self.active = index;
            }
            return;
        }
        if self.pending_open.iter().any(|(_, p)| p == &path) {
            self.set_status(format!("Opening {}…", path.display()), OutputKind::Info);
            return;
        }
        let ext = path
            .extension()
            .and_then(|s| s.to_str())
            .map(|s| s.to_ascii_lowercase())
            .unwrap_or_default();
        if matches!(
            ext.as_str(),
            "exe" | "dll" | "so" | "dylib" | "o" | "a" | "lib" | "bin" | "sys"
        ) {
            self.begin_analyze(path);
            return;
        }
        let token = self.next_id;
        self.next_id += 1;
        self.pending_open.push((token, path.clone()));
        let _ = self.io.tx.send(IoRequest::ReadText {
            token,
            path: path.clone(),
        });
        self.set_status(format!("Opening {}…", path.display()), OutputKind::Info);
    }

    fn begin_analyze(&mut self, path: PathBuf) {
        self.rea.pending = true;
        self.rea.error = None;
        self.rea.source = Some(path.clone());
        let _ = self.io.tx.send(IoRequest::Analyze { path: path.clone() });
        self.bench_tab = BenchTab::Binary;
        self.workbench_visible = true;
        self.set_status(format!("Analyzing {}…", path.display()), OutputKind::Info);
    }

    fn close_doc(&mut self, id: u64, force: bool) {
        let Some(index) = self.doc_index_by_id(id) else { return };
        if !force && self.docs[index].dirty {
            self.close_confirm = Some(id);
            return;
        }
        let doc = self.docs.remove(index);
        self.untitled.remove(&id);
        self.project_cache.remove(&id);
        self.project_pending.remove(&id);
        if self.inspector_cache.as_ref().map(|c| c.doc_id) == Some(id) {
            self.inspector_cache = None;
        }
        if self.active >= self.docs.len() {
            self.active = self.docs.len().saturating_sub(1);
        }
        self.set_status(format!("Closed {}", doc.title()), OutputKind::Info);
    }

    fn save_active(&mut self, save_as: bool) {
        let Some(doc) = self.active_doc() else {
            self.set_status("There is no file to save.", OutputKind::Error);
            return;
        };
        let id = doc.id;
        let path = doc.path.clone();
        let suggested = doc.title();
        let untitled = self.untitled.contains(&id);
        if save_as || untitled {
            let filters = [
                FileFilter::runex(),
                FileFilter::new("Rust", &["rs"]),
                FileFilter::new("Text", &["txt", "md", "toml", "json"]),
                FileFilter::all(),
            ];
            if dialogs::NATIVE_DIALOGS {
                let result = dialogs::save_file(
                    "Save file",
                    &filters,
                    Some(&self.workspace),
                    Some(&suggested),
                );
                if let Some(path) = result.path {
                    self.save_active_to(path);
                } else if let Some(error) = result.error {
                    self.set_status(error, OutputKind::Error);
                    self.close_after_save = None;
                } else {
                    self.set_status("Save cancelled.", OutputKind::Info);
                    self.close_after_save = None;
                }
            } else {
                self.path_prompt = Some(PathPromptState::with_value(
                    PromptAction::SaveFile,
                    path.to_string_lossy().to_string(),
                    "Save file as",
                ));
            }
            return;
        }
        self.save_active_to(path);
    }

    fn save_active_to(&mut self, path: PathBuf) {
        let Some(doc) = self.active_doc_mut() else {
            return;
        };
        let id = doc.id;
        let path = if path.extension().is_none() && doc.language == Language::Runex {
            path.with_extension("rx")
        } else {
            path
        };
        doc.path = path.clone();
        doc.language = Language::from_path(&path);
        let text = doc.text.clone();
        self.untitled.remove(&id);
        let _ = self.io.tx.send(IoRequest::WriteText {
            token: id,
            path: path.clone(),
            text,
        });
        self.set_status(format!("Saving {}…", path.display()), OutputKind::Info);
    }

    fn open_find(&mut self, replace: bool) {
        if let Some(doc) = self.active_doc_mut() {
            doc.find.open = true;
            doc.find.replace_mode = replace;
            doc.find.focus_query = true;
        } else {
            self.set_status("Open a file first.", OutputKind::Error);
        }
    }

    fn inject_editor_key(&mut self, ctx: &egui::Context, key: Key, modifiers: Modifiers) {
        if self.active_doc_id().is_none() {
            self.set_status("Open a file first.", OutputKind::Error);
            return;
        }
        // Events appended after the editor has already been drawn would be
        // discarded. Queue them for the next frame instead, where they are
        // replayed before the editor consumes input.
        self.pending_editor_keys.push((key, modifiers));
        ctx.request_repaint();
    }

    fn flush_editor_keys(&mut self, ctx: &egui::Context) {
        if self.pending_editor_keys.is_empty() {
            return;
        }
        let Some(id) = self.active_doc_id() else {
            self.pending_editor_keys.clear();
            return;
        };
        ctx.memory_mut(|m| m.request_focus(Id::new(("runex-editor", id))));
        let keys = std::mem::take(&mut self.pending_editor_keys);
        ctx.input_mut(|i| {
            for (key, modifiers) in keys {
                i.events.push(egui::Event::Key {
                    key,
                    physical_key: None,
                    pressed: true,
                    repeat: false,
                    modifiers,
                });
                i.events.push(egui::Event::Key {
                    key,
                    physical_key: None,
                    pressed: false,
                    repeat: false,
                    modifiers,
                });
            }
        });
    }

    fn ensure_project(&mut self, doc_id: u64, path: &Path) {
        if self.project_cache.contains_key(&doc_id) || self.project_pending.contains(&doc_id) {
            return;
        }
        self.project_pending.insert(doc_id);
        let _ = self.io.tx.send(IoRequest::FindProject {
            token: doc_id,
            start: path.to_path_buf(),
        });
    }

    fn project_for_active(&self) -> Option<Option<PathBuf>> {
        let id = self.active_doc_id()?;
        self.project_cache.get(&id).cloned()
    }

    fn refresh_dir(&mut self, path: PathBuf) {
        self.listings.remove(&path);
        self.listing_errors.remove(&path);
        if !self.listing_pending.contains(&path) {
            self.listing_pending.insert(path.clone());
            let _ = self.io.tx.send(IoRequest::ListDir { path });
        }
    }

    fn refresh_explorer(&mut self) {
        self.listings.clear();
        self.listing_errors.clear();
        self.listing_pending.clear();
        self.expanded.insert(self.workspace.clone());
        let _ = self.io.tx.send(IoRequest::ListDir {
            path: self.workspace.clone(),
        });
        self.listing_pending.insert(self.workspace.clone());
        self.workspace_files = None;
        self.scan_pending = true;
        let _ = self.io.tx.send(IoRequest::ScanWorkspace {
            root: self.workspace.clone(),
        });
        self.set_status("Explorer refreshed.", OutputKind::Info);
    }

    fn set_workspace(&mut self, path: PathBuf) {
        if !path.is_dir() {
            self.set_status(format!("{} is not a folder.", path.display()), OutputKind::Error);
            return;
        }
        self.workspace = path;
        self.project_cache.clear();
        self.project_pending.clear();
        self.inspector_cache = None;
        self.refresh_explorer();
        self.sidebar_tab = SidebarTab::Explorer;
        self.sidebar_visible = true;
        self.set_status(format!("Workspace: {}", self.workspace.display()), OutputKind::Success);
    }

    fn ensure_scan(&mut self) {
        if self.scan_pending {
            return;
        }
        if self
            .workspace_files
            .as_ref()
            .map(|(root, _)| root != &self.workspace)
            .unwrap_or(true)
        {
            self.scan_pending = true;
            let _ = self.io.tx.send(IoRequest::ScanWorkspace {
                root: self.workspace.clone(),
            });
        }
    }

    fn reload_clean_docs(&mut self) {
        let docs: Vec<(u64, PathBuf)> = self
            .docs
            .iter()
            .filter(|d| !d.dirty && !self.untitled.contains(&d.id))
            .map(|d| (d.id, d.path.clone()))
            .collect();
        for (id, path) in docs {
            self.reload_ids.insert(id);
            let _ = self.io.tx.send(IoRequest::ReadText { token: id, path });
        }
    }

    // -- jobs ---------------------------------------------------------------

    fn primary_job(&self) -> Option<&ActiveJob> {
        self.jobs
            .iter()
            .find(|j| j.purpose == JobPurpose::Primary && !j.finished)
    }

    fn is_running(&self) -> bool {
        self.primary_job().is_some()
    }

    fn start_primary(&mut self, spec: JobSpec, doc_id: Option<u64>) {
        if self.primary_job().is_some() {
            self.set_status(
                "A job is already running. Stop it before starting another.",
                OutputKind::Error,
            );
            return;
        }
        let label = spec.label();
        let kind = spec.kind;
        let json_cargo = kind.is_cargo() && kind.needs_json();
        let json_rustc = matches!(kind, JobKind::RunRx | JobKind::RunRxAsm | JobKind::BuildRx | JobKind::ExportRx);
        self.last_job_cwd = Some(spec.cwd.clone());
        if matches!(
            kind,
            JobKind::RunRx | JobKind::RunRxAsm | JobKind::BuildRx | JobKind::ExportRx
        ) {
            self.last_rx = None;
            self.problems_doc = None;
        }
        self.push_output(OutputKind::Command, format!("> {label}"));
        self.follow_output = true;
        self.bench_tab = BenchTab::Terminal;
        self.workbench_visible = true;
        let id = self.next_job_id;
        self.next_job_id += 1;
        let job = runner::spawn(spec);
        self.jobs.push(ActiveJob {
            id,
            job,
            purpose: JobPurpose::Primary,
            kind,
            doc_id,
            json_cargo,
            json_rustc,
            compiler: String::new(),
            search_lines: String::new(),
            finished: false,
        });
        self.set_status(format!("Running {label}…"), OutputKind::Info);
    }

    fn stop_primary(&mut self) {
        let jobs: Vec<&ActiveJob> = self
            .jobs
            .iter()
            .filter(|j| j.purpose == JobPurpose::Primary && !j.finished)
            .collect();
        if jobs.is_empty() {
            self.set_status("Nothing is running.", OutputKind::Info);
            return;
        }
        for job in jobs {
            job.job.control.stop();
        }
        self.push_output(OutputKind::Error, "Stopping the running job…");
        self.set_status("Stopping the running job…", OutputKind::Error);
    }

    fn request_cargo(&mut self, action: CargoAction) {
        let Some(doc) = self.active_doc() else {
            self.set_status("Open a file inside a Cargo project first.", OutputKind::Error);
            return;
        };
        let id = doc.id;
        let path = doc.path.clone();
        self.ensure_project(id, &path);
        match self.project_cache.get(&id).cloned() {
            Some(Some(root)) => self.start_cargo(root, action),
            Some(None) => self.set_status(
                format!("No Cargo.toml found above {}.", path.display()),
                OutputKind::Error,
            ),
            None => {
                self.pending_cargo = Some((id, action));
                self.set_status(
                    format!("Locating the Cargo project for {}…", action.label()),
                    OutputKind::Info,
                );
            }
        }
    }

    fn start_cargo(&mut self, root: PathBuf, action: CargoAction) {
        let mut spec = if action.export() {
            JobSpec::cargo(JobKind::CargoBuild, root, true)
                .with_export(true)
                .with_export_root(self.workspace.clone())
        } else {
            JobSpec::cargo(action.kind(), root, action.release())
                .with_export_root(self.workspace.clone())
        };
        if action == CargoAction::Export {
            spec.release = true;
            spec.export = true;
        }
        self.start_primary(spec, self.active_doc_id());
    }

    fn debug_active_file(&mut self) {
        let Some((id, lang, path, text, bps)) = self.active_doc().map(|doc| {
            (
                doc.id,
                doc.language,
                doc.path.clone(),
                doc.text.clone(),
                doc.breakpoints.iter().copied().collect::<Vec<usize>>(),
            )
        }) else {
            self.set_status("Open a RUNEX (.rx/.nx) file to debug.", OutputKind::Error);
            return;
        };
        if lang != Language::Runex {
            self.set_status("Live breakpoint debugging works on .rx / .nx files.", OutputKind::Error);
            return;
        }
        self.debug_active = true;
        self.debug_paused_line = None;
        self.debug_vars.clear();
        self.debug_trace.clear();
        for d in &mut self.docs { d.paused_line = None; }
        let spec = JobSpec::debug_rx(path, self.workspace.clone(), bps)
            .with_source(text)
            .with_profile(BuildProfile::Fast)
            .with_export_root(self.workspace.clone());
        self.start_primary(spec, Some(id));
        self.bench_tab = BenchTab::Debug;
        self.workbench_visible = true;
    }

    fn debug_send_cmd(&mut self, cmd: &str) {
        let sent = self.primary_job().map(|j| j.job.control.send_stdin(cmd)).unwrap_or(false);
        if sent {
            self.debug_paused_line = None;
            for d in &mut self.docs { d.paused_line = None; }
            self.set_status(format!("Debugger: {cmd}"), OutputKind::Info);
        }
    }

    fn run_active(&mut self) {
        let Some(doc) = self.active_doc() else {
            self.set_status("Open a RUNEX file or Cargo project first.", OutputKind::Error);
            return;
        };
        if doc.language == Language::Runex {
            let id = doc.id;
            let spec = JobSpec::run_rx(doc.path.clone(), self.workspace.clone())
                .with_source(doc.text.clone())
                .with_profile(self.profile)
                .with_export_root(self.workspace.clone());
            self.start_primary(spec, Some(id));
        } else {
            self.request_cargo(CargoAction::Run);
        }
    }

    fn build_active(&mut self) {
        let Some(doc) = self.active_doc() else {
            self.set_status("Open a RUNEX file or Cargo project first.", OutputKind::Error);
            return;
        };
        if doc.language == Language::Runex {
            let id = doc.id;
            let spec = JobSpec::build_rx(doc.path.clone(), self.workspace.clone())
                .with_source(doc.text.clone())
                .with_profile(self.profile)
                .with_export_root(self.workspace.clone());
            self.start_primary(spec, Some(id));
        } else {
            self.request_cargo(CargoAction::Build);
        }
    }

    fn export_active(&mut self) {
        let Some(doc) = self.active_doc() else {
            self.set_status("Open a RUNEX file or Cargo project first.", OutputKind::Error);
            return;
        };
        if doc.language == Language::Runex {
            let id = doc.id;
            let spec = JobSpec::export_rx(doc.path.clone(), self.workspace.clone())
                .with_source(doc.text.clone())
                .with_profile(self.profile)
                .with_export_root(self.workspace.clone());
            self.start_primary(spec, Some(id));
        } else {
            self.request_cargo(CargoAction::Export);
        }
    }

    fn emit_asm_active(&mut self) {
        let Some(doc) = self.active_doc() else {
            self.set_status("Open a RUNEX file first.", OutputKind::Error);
            return;
        };
        if doc.language != Language::Runex {
            self.set_status(
                "ASM view is generated from RUNEX source. Open a .rx file.",
                OutputKind::Error,
            );
            return;
        }
        let id = doc.id;
        let spec = JobSpec::asm(doc.path.clone(), self.workspace.clone())
            .with_source(doc.text.clone())
            .with_export_root(self.workspace.clone());
        self.start_primary(spec, Some(id));
        self.bench_tab = BenchTab::Asm;
    }

    fn send_terminal(&mut self) {
        let input = self.terminal_input.trim().to_string();
        if input.is_empty() {
            return;
        }
        self.terminal_input.clear();
        self.terminal_history.push(input.clone());
        self.terminal_history_index = None;
        let lower = input.to_ascii_lowercase();
        if lower == "clear" || lower == "cls" {
            self.output.clear();
            self.push_output(OutputKind::Info, "Terminal cleared.");
            return;
        }
        if let Some(rest) = input.strip_prefix("cd ") {
            let target = PathBuf::from(rest.trim());
            let target = if target.is_absolute() {
                target
            } else {
                self.workspace.join(target)
            };
            self.set_workspace(target);
            return;
        }
        if self.is_running() && !input.starts_with('!') {
            let sent = self
                .primary_job()
                .map(|j| j.job.control.send_stdin(&input))
                .unwrap_or(false);
            self.push_output(OutputKind::Command, format!("> {input}"));
            if !sent {
                self.push_output(
                    OutputKind::Error,
                    "The running program is not reading stdin.",
                );
                self.set_status("No running program is reading stdin.", OutputKind::Error);
            }
            return;
        }
        let command = input.strip_prefix('!').unwrap_or(&input).trim().to_string();
        if command.is_empty() {
            return;
        }
        self.push_output(OutputKind::Command, format!("$ {command}"));
        let spec = JobSpec::shell(self.workspace.clone(), command.clone());
        self.start_primary(spec, None);
    }

    fn start_crate_search(&mut self) {
        if self.crates.query.trim().is_empty() {
            self.crates.message = Some("Type a crate name to search crates.io.".to_string());
            return;
        }
        if self.crates.busy {
            self.set_status("A crate search is already running.", OutputKind::Info);
            return;
        }
        let query = self.crates.query.trim().to_string();
        let spec = JobSpec::cargo_search(self.workspace.clone(), query.clone());
        let id = self.next_job_id;
        self.next_job_id += 1;
        let label = spec.label();
        let job = runner::spawn(spec);
        self.jobs.push(ActiveJob {
            id,
            job,
            purpose: JobPurpose::CrateSearch,
            kind: JobKind::CargoSearch,
            doc_id: None,
            json_cargo: false,
            json_rustc: false,
            compiler: String::new(),
            search_lines: String::new(),
            finished: false,
        });
        self.crates.busy = true;
        self.crates.hits.clear();
        self.crates.message = Some(format!("Searching crates.io for “{query}”…"));
        self.set_status(format!("Running {label}…"), OutputKind::Info);
    }

    fn start_crate_add(&mut self, name: String) {
        let root = match self.project_for_active() {
            Some(Some(root)) => root,
            Some(None) => {
                self.set_status("No Cargo project is open.", OutputKind::Error);
                return;
            }
            None => {
                if let Some(doc) = self.active_doc() {
                    let id = doc.id;
                    let path = doc.path.clone();
                    self.ensure_project(id, &path);
                }
                self.pending_crate_add = Some(name);
                self.set_status("Locating the Cargo project…", OutputKind::Info);
                return;
            }
        };
        let spec = JobSpec::cargo_add(root, name.clone());
        let id = self.next_job_id;
        self.next_job_id += 1;
        let label = spec.label();
        let job = runner::spawn(spec);
        self.jobs.push(ActiveJob {
            id,
            job,
            purpose: JobPurpose::CrateAdd,
            kind: JobKind::CargoAdd,
            doc_id: None,
            json_cargo: false,
            json_rustc: false,
            compiler: String::new(),
            search_lines: String::new(),
            finished: false,
        });
        self.set_status(format!("Adding crate {name}…"), OutputKind::Info);
        let _ = label;
    }

    // -- polling ------------------------------------------------------------

    fn poll_io(&mut self, ctx: &egui::Context) {
        let results: Vec<IoResult> = self.io.rx.try_iter().collect();
        if results.is_empty() {
            return;
        }
        for result in results {
            self.handle_io_result(result, ctx);
        }
        ctx.request_repaint();
    }

    fn handle_io_result(&mut self, result: IoResult, ctx: &egui::Context) {
        match result {
            IoResult::Listed {
                path,
                entries,
                error,
            } => {
                self.listing_pending.remove(&path);
                match error {
                    Some(error) => {
                        self.listing_errors.insert(path, error);
                    }
                    None => {
                        self.listings.insert(path.clone(), entries);
                        self.listing_errors.remove(&path);
                    }
                }
            }
            IoResult::Loaded { token, path, text } => {
                self.pending_open.retain(|(id, _)| *id != token);
                if self.reload_ids.remove(&token) {
                    if let Some(index) = self.doc_index_by_id(token) {
                        let doc = &mut self.docs[index];
                        doc.text = text;
                        doc.mark_saved();
                        doc.cursor = doc.cursor.min(editor::char_count(&doc.text));
                        doc.pending_goto = None;
                        doc.scroll_target = None;
                    }
                    self.set_status(format!("Reloaded {}", path.display()), OutputKind::Success);
                } else if self.docs.iter().any(|d| d.path == path) {
                    // The same file was requested twice while it was loading.
                } else {
                    let mut doc = Document::new(token, path.clone(), text);
                    doc.mark_saved();
                    self.docs.push(doc);
                    self.active = self.docs.len() - 1;
                    self.inspector_cache = None;
                    self.ensure_project(token, &path);
                    if let Some((target, line)) = self.after_open_goto.clone() {
                        if target == path {
                            if let Some(index) = self.doc_index_by_id(token) {
                                self.docs[index].goto_line(line);
                            }
                            self.after_open_goto = None;
                        }
                    }
                    self.set_status(format!("Opened {}", path.display()), OutputKind::Success);
                }
            }
            IoResult::LoadFailed { token, path, error } => {
                self.pending_open.retain(|(id, _)| *id != token);
                self.reload_ids.remove(&token);
                self.set_status(error, OutputKind::Error);
                if path.exists() {
                    self.push_output(
                        OutputKind::Error,
                        format!("Could not open {}: not a text file.", path.display()),
                    );
                }
            }
            IoResult::Saved { token, path, text } => {
                if let Some(index) = self.doc_index_by_id(token) {
                    let close = self.close_after_save == Some(token);
                    let unchanged = self.docs[index].text == text;
                    if unchanged {
                        self.docs[index].mark_saved();
                    }
                    if close {
                        self.close_after_save = None;
                        if unchanged {
                            self.close_doc(token, true);
                        } else {
                            self.set_status(
                                "The file changed while saving; close cancelled.",
                                OutputKind::Error,
                            );
                        }
                    } else if unchanged {
                        self.set_status(
                            format!("Saved {}", path.display()),
                            OutputKind::Success,
                        );
                    } else {
                        self.set_status(
                            format!("Saved a snapshot of {}; newer edits are unsaved.", path.display()),
                            OutputKind::Warning,
                        );
                    }
                }
                if let Some(parent) = path.parent() {
                    self.refresh_dir(parent.to_path_buf());
                }
                if let Some(remaining) = self.exit_after_saves {
                    if remaining <= 1 {
                        self.exit_after_saves = None;
                        self.allow_close = true;
                        ctx.send_viewport_cmd(ViewportCommand::Close);
                    } else {
                        self.exit_after_saves = Some(remaining - 1);
                    }
                }
            }
            IoResult::SaveFailed { token, error } => {
                if self.close_after_save == Some(token) {
                    self.close_after_save = None;
                }
                self.exit_after_saves = None;
                self.set_status(error.clone(), OutputKind::Error);
                self.push_output(OutputKind::Error, error);
            }
            IoResult::Created { path, dir } => {
                if let Some(parent) = path.parent() {
                    self.refresh_dir(parent.to_path_buf());
                }
                if dir {
                    self.expanded.insert(path.clone());
                    self.refresh_dir(path.clone());
                    self.set_status(
                        format!("Created folder {}", path.display()),
                        OutputKind::Success,
                    );
                } else {
                    self.set_status(
                        format!("Created {}", path.display()),
                        OutputKind::Success,
                    );
                    self.begin_open(path);
                }
            }
            IoResult::Renamed { from, to } => {
                for doc in &mut self.docs {
                    if doc.path == from {
                        doc.path = to.clone();
                        doc.language = Language::from_path(&to);
                    }
                }
                if self.problems_doc.as_ref() == Some(&from) {
                    self.problems_doc = Some(to.clone());
                }
                if let Some(parent) = from.parent() {
                    self.refresh_dir(parent.to_path_buf());
                }
                if let Some(parent) = to.parent() {
                    if Some(parent.to_path_buf()) != from.parent().map(Path::to_path_buf) {
                        self.refresh_dir(parent.to_path_buf());
                    }
                }
                self.set_status(
                    format!("Renamed to {}", to.display()),
                    OutputKind::Success,
                );
            }
            IoResult::Deleted { path } => {
                let ids: Vec<u64> = self
                    .docs
                    .iter()
                    .filter(|d| d.path == path || d.path.starts_with(&path))
                    .map(|d| d.id)
                    .collect();
                for id in ids {
                    self.close_doc(id, true);
                }
                if let Some(parent) = path.parent() {
                    self.refresh_dir(parent.to_path_buf());
                }
                self.set_status(
                    format!("Deleted {}", path.display()),
                    OutputKind::Success,
                );
            }
            IoResult::OpDone { ok, message } => {
                self.set_status(
                    message.clone(),
                    if ok {
                        OutputKind::Success
                    } else {
                        OutputKind::Error
                    },
                );
                if !ok {
                    self.push_output(OutputKind::Error, message);
                }
            }
            IoResult::Scaffolded { root, main, error } => {
                if let Some(wizard) = self.wizard.as_mut() {
                    wizard.busy = false;
                    if let Some(error) = &error {
                        wizard.error = Some(error.clone());
                    }
                }
                match error {
                    Some(error) => {
                        self.set_status(error, OutputKind::Error);
                    }
                    None => {
                        self.wizard = None;
                        self.workspace = root.clone();
                        self.refresh_explorer();
                        if let Some(main) = main {
                            self.begin_open(main);
                        }
                        self.set_status(
                            format!("Created project in {}", root.display()),
                            OutputKind::Success,
                        );
                    }
                }
            }
            IoResult::Scanned { root, files } => {
                if root == self.workspace {
                    self.scan_pending = false;
                    self.workspace_files = Some((root, files));
                }
            }
            IoResult::Analyzed { path, report } => {
                self.rea.pending = false;
                self.rea.source = Some(path.clone());
                match (report.info, report.error) {
                    (Some(info), _) => {
                        self.rea.error = None;
                        self.rea.info = Some(info);
                        self.set_status(
                            format!("REA analyzed {}", path.display()),
                            OutputKind::Success,
                        );
                        self.bench_tab = BenchTab::Binary;
                        self.workbench_visible = true;
                    }
                    (None, error) => {
                        self.rea.info = None;
                        self.rea.error = error.clone();
                        self.set_status(
                            error.unwrap_or_else(|| "REA analysis failed.".to_string()),
                            OutputKind::Error,
                        );
                    }
                }
            }
            IoResult::Toolchain(st) => {
                let missing = !st.ready();
                let first = self.toolchain.is_none();
                self.toolchain = Some(st);
                if first && missing {
                    self.toolchain_open = true;
                    self.set_status("Rust toolchain not detected — open Toolchain Setup.", OutputKind::Warning);
                }
            }
            IoResult::Project { token, root } => {
                self.project_pending.remove(&token);
                self.project_cache.insert(token, root.clone());
                if let Some((pending_doc, action)) = self.pending_cargo.take() {
                    if pending_doc == token {
                        match root.clone() {
                            Some(root) => self.start_cargo(root, action),
                            None => self.set_status(
                                "No Cargo.toml found. Create a Cargo project first.",
                                OutputKind::Error,
                            ),
                        }
                    }
                }
                if let Some(name) = self.pending_crate_add.take() {
                    if token == self.active_doc_id().unwrap_or(0) {
                        match root {
                            Some(_) => self.start_crate_add(name),
                            None => self.set_status(
                                "No Cargo project is open.",
                                OutputKind::Error,
                            ),
                        }
                    }
                }
            }
        }
    }

    fn poll_jobs(&mut self, ctx: &egui::Context) {
        let mut events: Vec<(u64, JobEvent)> = Vec::new();
        let mut disconnected: Vec<u64> = Vec::new();
        for active in &self.jobs {
            loop {
                match active.job.events.try_recv() {
                    Ok(event) => events.push((active.id, event)),
                    Err(mpsc::TryRecvError::Empty) => break,
                    Err(mpsc::TryRecvError::Disconnected) => {
                        disconnected.push(active.id);
                        break;
                    }
                }
            }
        }
        if events.is_empty() && disconnected.is_empty() {
            return;
        }
        for (id, event) in events {
            self.handle_job_event(id, event);
        }
        for id in disconnected {
            if let Some(active) = self.jobs.iter_mut().find(|j| j.id == id) {
                if !active.finished {
                    active.finished = true;
                    self.push_output(
                        OutputKind::Error,
                        "The worker channel closed before the job reported a result.",
                    );
                }
            }
        }
        self.jobs.retain(|j| !j.finished);
        ctx.request_repaint();
    }

    fn handle_job_event(&mut self, id: u64, event: JobEvent) {
        let Some(pos) = self.jobs.iter().position(|j| j.id == id) else { return };
        match event {
            JobEvent::Started { label, pid } => {
                self.jobs[pos].job.label = label.clone();
                if let Some(pid) = pid {
                    self.push_output(OutputKind::Info, format!("{label} · pid {pid}"));
                }
                self.set_status(format!("Running {label}…"), OutputKind::Info);
            }
            JobEvent::Line { stream, text } => {
                let purpose = self.jobs[pos].purpose;
                if purpose == JobPurpose::CrateSearch {
                    self.jobs[pos].search_lines.push_str(&text);
                    self.jobs[pos].search_lines.push('\n');
                    return;
                }
                let is_json = (self.jobs[pos].json_cargo || self.jobs[pos].json_rustc)
                    && text.trim_start().starts_with('{');
                if is_json {
                    self.jobs[pos].compiler.push_str(&text);
                    self.jobs[pos].compiler.push('\n');
                    if let Ok(value) = serde_json::from_str::<serde_json::Value>(text.trim()) {
                        let msg = if value.get("reason").and_then(|v| v.as_str()) == Some("compiler-message") {
                            value.get("message")
                        } else if value.get("$message_type").and_then(|v| v.as_str()) == Some("diagnostic") {
                            Some(&value)
                        } else {
                            None
                        };
                        if let Some(message) = msg {
                            if let Some(rendered) = message.get("rendered").and_then(|v| v.as_str()) {
                                let cleaned = doctor::strip_ansi(rendered);
                                for line in cleaned.lines() {
                                    self.push_output(OutputKind::Stderr, line);
                                }
                            } else if let Some(text) = message.get("message").and_then(|v| v.as_str()) {
                                self.push_output(OutputKind::Stderr, text);
                            }
                        }
                    }
                    return;
                }
                if purpose == JobPurpose::Primary && self.debug_active {
                    if let Some(rest) = text.strip_prefix("@@DBG_VAR@@") {
                        let mut parts = rest.splitn(3, '|');
                        if let (Some(ln_s), Some(name), Some(val)) = (parts.next(), parts.next(), parts.next()) {
                            let ln = ln_s.parse::<usize>().unwrap_or(0);
                            self.debug_vars.insert(name.to_string(), (ln, val.to_string()));
                            if self.debug_trace.len() > 250 { self.debug_trace.remove(0); }
                            self.debug_trace.push((ln, name.to_string(), val.to_string()));
                        }
                        return;
                    }
                    if let Some(rest) = text.strip_prefix("@@DBG_PAUSE@@") {
                        if let Ok(ln) = rest.trim().parse::<usize>() {
                            self.debug_paused_line = Some(ln);
                            if let Some(doc_id) = self.jobs[pos].doc_id {
                                if let Some(idx) = self.doc_index_by_id(doc_id) {
                                    self.active = idx;
                                    self.docs[idx].paused_line = Some(ln);
                                    self.docs[idx].goto_line(ln);
                                }
                            }
                            self.bench_tab = BenchTab::Debug;
                            self.workbench_visible = true;
                            self.set_status(format!("Debugger paused at line {ln} — F5 Continue / F10 Step"), OutputKind::Warning);
                        }
                        return;
                    }
                }
                if purpose == JobPurpose::Primary {
                    self.jobs[pos].compiler.push_str(&text);
                    self.jobs[pos].compiler.push('\n');
                }
                let kind = match stream {
                    Stream::Stdout => OutputKind::Stdout,
                    Stream::Stderr => OutputKind::Stderr,
                };
                if purpose == JobPurpose::CrateAdd {
                    self.push_output(OutputKind::Info, text);
                } else {
                    self.push_output(kind, text);
                }
            }
            JobEvent::Transpiled {
                rust,
                line_map,
                source,
                crates,
            } => {
                let rust_lines = rust.lines().count();
                let dep_count = crates.len();
                self.last_rx = Some(RxSnapshot { source, line_map });
                self.push_output(
                    OutputKind::Info,
                    format!(
                        "RUNEX transpiled to Rust ({rust_lines} lines, {dep_count} crate deps, line map ready)."
                    ),
                );
            }
            JobEvent::Asm { rust, asm, error } => {
                self.asm_rust = rust;
                self.asm_text = asm;
                self.asm_error = error;
                self.bench_tab = BenchTab::Asm;
                self.workbench_visible = true;
                self.set_status("LLVM assembly ready.", OutputKind::Success);
            }
            JobEvent::Compiled { path, size, compile_ms, cached } => {
                self.last_export = Some(path);
                self.last_compile = Some((compile_ms, cached));
                self.last_bin_size = Some(size);
                self.cache_bytes = runner::cache_size_bytes();
            }
            JobEvent::Exported { path } => {
                self.last_export = Some(path.clone());
                self.push_output(
                    OutputKind::Success,
                    format!("Exported {}", path.display()),
                );
            }
            JobEvent::Finished {
                label,
                success,
                code,
                duration_ms,
                stopped,
            } => {
                let purpose = self.jobs[pos].purpose;
                let kind = self.jobs[pos].kind;
                let doc_id = self.jobs[pos].doc_id;
                self.jobs[pos].finished = true;
                let duration = widgets::pretty_ms(duration_ms);
                if stopped {
                    self.set_status(format!("{label} stopped after {duration}."), OutputKind::Error);
                    self.push_output(OutputKind::Error, format!("[STOP] {label}"));
                } else if success {
                    self.set_status(format!("{label} finished in {duration}."), OutputKind::Success);
                    self.push_output(
                        OutputKind::Success,
                        format!(
                            "[OK] {label} finished in {duration}{}",
                            code.map(|c| format!(" (exit {c})")).unwrap_or_default()
                        ),
                    );
                } else {
                    self.set_status(
                        format!(
                            "{label} failed in {duration}{}.",
                            code.map(|c| format!(" (exit {c})")).unwrap_or_default()
                        ),
                        OutputKind::Error,
                    );
                    self.push_output(
                        OutputKind::Error,
                        format!(
                            "[FAIL] {label} failed in {duration}{}",
                            code.map(|c| format!(" (exit {c})")).unwrap_or_default()
                        ),
                    );
                }
                match purpose {
                    JobPurpose::Primary => {
                        if self.debug_active {
                            self.debug_active = false;
                            self.debug_paused_line = None;
                            for d in &mut self.docs { d.paused_line = None; }
                        }
                        let diagnostics_job = kind.is_cargo()
                            || matches!(
                                kind,
                                JobKind::RunRx
                                    | JobKind::RunRxAsm
                                    | JobKind::BuildRx
                                    | JobKind::ExportRx
                            );
                        if diagnostics_job {
                            self.finish_diagnostics(id, doc_id, kind, success);
                        }
                        if success && kind == JobKind::CargoFmt {
                            self.reload_clean_docs();
                        }
                    }
                    JobPurpose::CrateSearch => {
                        self.crates.busy = false;
                        let lines = self.jobs[pos].search_lines.clone();
                        let mut hits = Vec::new();
                        for line in lines.lines() {
                            if let Some(hit) = parse_cargo_search_line(line) {
                                hits.push(hit);
                            }
                        }
                        if success && !hits.is_empty() {
                            self.crates.message =
                                Some(format!("{} crates found.", hits.len()));
                        } else if success {
                            self.crates.message =
                                Some("No matching crates were returned.".to_string());
                        } else {
                            self.crates.message =
                                Some("cargo search failed. Check the network connection.".to_string());
                        }
                        self.crates.hits = hits;
                    }
                    JobPurpose::CrateAdd => {
                        if success {
                            self.crates.message =
                                Some("Crate added to Cargo.toml.".to_string());
                            if let Some(root) = self.project_for_active().flatten() {
                                self.refresh_dir(root);
                            }
                        } else {
                            self.crates.message =
                                Some("cargo add failed. See the terminal.".to_string());
                        }
                    }
                }
            }
            JobEvent::Failed { message } => {
                self.jobs[pos].compiler.push_str(&message);
                self.jobs[pos].compiler.push('\n');
                self.push_output(OutputKind::Error, message.clone());
                self.set_status(message, OutputKind::Error);
            }
        }
    }

    fn finish_diagnostics(
        &mut self,
        job_id: u64,
        doc_id: Option<u64>,
        kind: JobKind,
        success: bool,
    ) {
        let Some(pos) = self.jobs.iter().position(|j| j.id == job_id) else {
            return;
        };
        let raw = self.jobs[pos].compiler.clone();
        if raw.trim().is_empty() {
            return;
        }
        let snapshot = if matches!(
            kind,
            JobKind::RunRx | JobKind::RunRxAsm | JobKind::BuildRx | JobKind::ExportRx
        ) {
            self.last_rx.clone()
        } else {
            None
        };
        let report = match &snapshot {
            Some(snap) => doctor::diagnose_rust_output(&raw, Some(&snap.line_map), &snap.source),
            None => doctor::diagnose_rust_output(&raw, None, ""),
        };
        let report = if report.entries.is_empty() && !success {
            let (map, source) = snapshot
                .as_ref()
                .map(|s| (Some(&s.line_map), s.source.as_str()))
                .unwrap_or((None, ""));
            plain_diagnostics(&raw, map, source)
        } else {
            report
        };
        if !report.entries.is_empty() {
            let fallback = snapshot.as_ref().and_then(|_| self.active_path());
            let target_doc = doc_id
                .and_then(|id| self.doc_index_by_id(id).map(|i| self.docs[i].path.clone()))
                .or(fallback);
            let mut report = report;
            if snapshot.is_some() {
                if let Some(name) = target_doc.as_ref().and_then(|p| p.file_name()).and_then(|s| s.to_str()) {
                    for entry in &mut report.entries {
                        if entry.nx_line.is_some() {
                            entry.file = Some(name.to_string());
                        }
                    }
                }
            }
            self.doctor = report;
            self.problems_doc = target_doc;
            if !success {
                self.bench_tab = BenchTab::Problems;
                self.workbench_visible = true;
            }
        } else if success {
            self.doctor = DoctorReport::default();
            self.problems_doc = None;
        }
        if self.doctor.errors() > 0 {
            self.set_status(
                format!(
                    "{} error{} — see Problems for plain-English fixes.",
                    self.doctor.errors(),
                    if self.doctor.errors() == 1 { "" } else { "s" }
                ),
                OutputKind::Error,
            );
        }
    }

    // -- actions ------------------------------------------------------------

    fn handle_shortcuts(&mut self, ctx: &egui::Context) {
        if self.modal_open() {
            return;
        }
        let mut chosen: Vec<Action> = Vec::new();
        ctx.input_mut(|i| {
            if i.consume_key(Modifiers::CTRL | Modifiers::SHIFT, Key::P) {
                chosen.push(Action::CommandPalette);
            } else if i.consume_key(Modifiers::CTRL, Key::P) {
                chosen.push(Action::QuickOpen);
            }
            if i.consume_key(Modifiers::CTRL | Modifiers::SHIFT, Key::S) {
                chosen.push(Action::SaveAs);
            } else if i.consume_key(Modifiers::CTRL, Key::S) {
                chosen.push(Action::Save);
            }
            if i.consume_key(Modifiers::CTRL | Modifiers::SHIFT, Key::N) {
                chosen.push(Action::NewProject(None));
            } else if i.consume_key(Modifiers::CTRL, Key::N) {
                chosen.push(Action::NewFile);
            }
            if i.consume_key(Modifiers::CTRL | Modifiers::SHIFT, Key::O) {
                chosen.push(Action::OpenFolder);
            } else if i.consume_key(Modifiers::CTRL, Key::O) {
                chosen.push(Action::OpenFile);
            }
            if i.consume_key(Modifiers::CTRL, Key::W) {
                chosen.push(Action::CloseTab);
            }
            if i.consume_key(Modifiers::CTRL, Key::J) {
                chosen.push(Action::ToggleWorkbench);
            }
            if i.consume_key(Modifiers::CTRL | Modifiers::ALT, Key::B) {
                chosen.push(Action::ToggleSidebar);
            }
            if i.consume_key(Modifiers::CTRL | Modifiers::SHIFT, Key::M) {
                chosen.push(Action::ShowProblems);
            }
            if i.consume_key(Modifiers::CTRL | Modifiers::SHIFT, Key::A) {
                chosen.push(Action::ShowAsm);
            }
            if i.consume_key(Modifiers::CTRL | Modifiers::SHIFT, Key::E) {
                chosen.push(Action::Export);
            }
            if i.consume_key(Modifiers::CTRL | Modifiers::SHIFT, Key::K) {
                chosen.push(Action::EmitAsm);
            }
            if i.consume_key(Modifiers::CTRL, Key::F) {
                chosen.push(Action::Find);
            }
            if i.consume_key(Modifiers::CTRL, Key::H) {
                chosen.push(Action::Replace);
            }
            if i.consume_key(Modifiers::CTRL, Key::G) {
                chosen.push(Action::GoToLinePrompt);
            }
            let (mut f5_hit, mut f5_shift, mut f9_hit, mut f10_hit) = (false, false, false, false);
            i.events.retain(|ev| {
                if let egui::Event::Key {
                    key,
                    physical_key,
                    pressed: true,
                    repeat: false,
                    modifiers,
                } = ev
                {
                    if *key == Key::F5 || *physical_key == Some(Key::F5) {
                        f5_hit = true;
                        f5_shift = modifiers.shift;
                        return false;
                    }
                    if *key == Key::F9 || *physical_key == Some(Key::F9) {
                        f9_hit = true;
                        return false;
                    }
                    if *key == Key::F10 || *physical_key == Some(Key::F10) {
                        f10_hit = true;
                        return false;
                    }
                }
                true
            });
            if f5_hit {
                if self.debug_paused_line.is_some() {
                    chosen.push(Action::DebugContinue);
                } else if f5_shift {
                    chosen.push(Action::DebugRun);
                } else {
                    chosen.push(Action::Run);
                }
            }
            if f9_hit { chosen.push(Action::ToggleBreakpoint); }
            if f10_hit && self.debug_paused_line.is_some() { chosen.push(Action::DebugStep); }
            if i.consume_key(Modifiers::CTRL, Key::B) {
                chosen.push(Action::Build);
            }
            if i.consume_key(Modifiers::CTRL, Key::Enter) {
                chosen.push(Action::Run);
            }
            if i.consume_key(Modifiers::CTRL, Key::Equals) {
                chosen.push(Action::FontDelta(1.0));
            }
            if i.consume_key(Modifiers::CTRL, Key::Minus) {
                chosen.push(Action::FontDelta(-1.0));
            }
            if i.consume_key(Modifiers::CTRL, Key::Num0) {
                chosen.push(Action::FontReset);
            }
        });
        if !chosen.is_empty() {
            self.pending_actions.extend(chosen);
            ctx.request_repaint();
        }
    }

    fn modal_open(&self) -> bool {
        self.command_palette.is_some()
            || self.wizard.is_some()
            || self.goto_text.is_some()
            || self.path_prompt.is_some()
            || self.delete_confirm.is_some()
            || self.close_confirm.is_some()
            || self.exit_confirm
            || self.about_open
            || self.shortcuts_open
            || self.toolchain_open
    }

    fn run_actions(&mut self, ctx: &egui::Context) {
        let actions = std::mem::take(&mut self.pending_actions);
        for action in actions {
            self.perform(action, ctx);
        }
    }

    fn perform(&mut self, action: Action, ctx: &egui::Context) {
        match action {
            Action::NewFile => self.untitled_doc(),
            Action::NewProject(kind) => {
                let kind = kind.unwrap_or(TemplateKind::CargoRxApp);
                self.wizard = Some(WizardState::new(kind, &self.workspace));
            }
            Action::OpenFile => {
                let filters = [
                    FileFilter::runex(),
                    FileFilter::rx_only(),
                    FileFilter::new("Rust", &["rs"]),
                    FileFilter::all(),
                ];
                let result = dialogs::open_file("Open file", &filters, Some(&self.workspace));
                if let Some(path) = result.path {
                    self.begin_open(path);
                } else if let Some(error) = result.error {
                    self.set_status(error, OutputKind::Error);
                }
            }
            Action::OpenFolder => {
                let result = dialogs::pick_folder("Open workspace folder", Some(&self.workspace));
                if let Some(path) = result.path {
                    self.set_workspace(path);
                } else if let Some(error) = result.error {
                    self.set_status(error, OutputKind::Error);
                }
            }
            Action::Save => self.save_active(false),
            Action::SaveAs => self.save_active(true),
            Action::SaveToPath(path) => self.save_active_to(path),
            Action::CloseTab => {
                if let Some(id) = self.active_doc_id() {
                    self.close_doc(id, false);
                }
            }
            Action::CloseDoc(id) => self.close_doc(id, false),
            Action::ActivateDoc(id) => {
                if let Some(index) = self.doc_index_by_id(id) {
                    self.active = index;
                    self.inspector_cache = None;
                }
            }
            Action::Exit => {
                if self.docs.iter().any(|d| d.dirty) {
                    self.exit_confirm = true;
                } else {
                    self.allow_close = true;
                    ctx.send_viewport_cmd(ViewportCommand::Close);
                }
            }
            Action::Undo => self.inject_editor_key(ctx, Key::Z, Modifiers::CTRL),
            Action::Redo => self.inject_editor_key(ctx, Key::Y, Modifiers::CTRL),
            Action::Cut => self.inject_editor_key(ctx, Key::X, Modifiers::CTRL),
            Action::Copy => self.inject_editor_key(ctx, Key::C, Modifiers::CTRL),
            Action::Paste => self.inject_editor_key(ctx, Key::V, Modifiers::CTRL),
            Action::SelectAll => self.inject_editor_key(ctx, Key::A, Modifiers::CTRL),
            Action::ToggleComment => self.inject_editor_key(ctx, Key::Slash, Modifiers::CTRL),
            Action::Find => self.open_find(false),
            Action::Replace => self.open_find(true),
            Action::GoToLinePrompt => {
                if self.active_doc().is_some() {
                    self.goto_text = Some(String::new());
                } else {
                    self.set_status("Open a file first.", OutputKind::Error);
                }
            }
            Action::GotoLine(line) => {
                if let Some(doc) = self.active_doc_mut() {
                    doc.goto_line(line.max(1));
                }
            }
            Action::ToggleSidebar => self.sidebar_visible = !self.sidebar_visible,
            Action::ToggleWorkbench => {
                self.workbench_visible = !self.workbench_visible;
            }
            Action::ShowTerminal => {
                self.workbench_visible = true;
                self.bench_tab = BenchTab::Terminal;
            }
            Action::ShowProblems => {
                self.workbench_visible = true;
                self.bench_tab = BenchTab::Problems;
            }
            Action::ShowAsm => {
                self.workbench_visible = true;
                self.bench_tab = BenchTab::Asm;
            }
            Action::ShowBinary => {
                self.workbench_visible = true;
                self.bench_tab = BenchTab::Binary;
            }
            Action::FocusSidebar(tab) => {
                self.sidebar_tab = tab;
                self.sidebar_visible = true;
            }
            Action::CommandPalette => {
                self.command_palette = Some(PaletteState {
                    quick_open: false,
                    query: String::new(),
                    selected: 0,
                    focus: true,
                });
            }
            Action::QuickOpen => {
                self.ensure_scan();
                self.command_palette = Some(PaletteState {
                    quick_open: true,
                    query: String::new(),
                    selected: 0,
                    focus: true,
                });
            }
            Action::About => self.about_open = true,
            Action::Shortcuts => self.shortcuts_open = true,
            Action::Theme(theme) => {
                self.theme = theme;
                self.palette = theme.palette();
                self.palette.apply(ctx);
                self.set_status(format!("Theme: {}", theme.name()), OutputKind::Success);
            }
            Action::Run => self.run_active(),
            Action::Build => self.build_active(),
            Action::Export => self.export_active(),
            Action::EmitAsm => self.emit_asm_active(),
            Action::Cargo(action) => self.request_cargo(action),
            Action::AnalyzeBinary(Some(path)) => self.begin_analyze(path),
            Action::AnalyzeBinary(None) => {
                let filters = [
                    FileFilter::new("Executables", &["exe", "dll", "so", "dylib"]),
                    FileFilter::all(),
                ];
                let result = dialogs::open_file("Analyze binary with REA", &filters, Some(&self.workspace));
                if let Some(path) = result.path {
                    self.begin_analyze(path);
                } else if let Some(error) = result.error {
                    self.set_status(error, OutputKind::Error);
                }
            }
            Action::AnalyzePath(path) => self.begin_analyze(path),
            Action::ExportRea => {
                if let Some(info) = self.rea.info.clone() {
                    let stem = info
                        .file_name
                        .trim_end_matches(".exe")
                        .trim_end_matches(".dll")
                        .to_string();
                    let path = self
                        .workspace
                        .join("out")
                        .join(format!("{stem}.rea.txt"));
                    let _ = self.io.tx.send(IoRequest::ExportText {
                        path: path.clone(),
                        text: format_rea_report(&info),
                    });
                    self.set_status(format!("Writing {}…", path.display()), OutputKind::Info);
                } else {
                    self.set_status("Analyze a binary first.", OutputKind::Error);
                }
            }
            Action::OpenPath(path) => self.begin_open(path),
            Action::NewFileIn(dir) => {
                let mut prompt = PathPromptState::new(PromptAction::NewFile, &dir, "New file");
                prompt.value = dir
                    .join("untitled.rx")
                    .to_string_lossy()
                    .to_string();
                self.path_prompt = Some(prompt);
            }
            Action::NewFolderIn(dir) => {
                let mut prompt = PathPromptState::new(PromptAction::NewFolder, &dir, "New folder");
                prompt.value = dir
                    .join("new-folder")
                    .to_string_lossy()
                    .to_string();
                self.path_prompt = Some(prompt);
            }
            Action::RenamePath(path) => {
                let mut prompt = PathPromptState::with_value(
                    PromptAction::NewFile,
                    path.to_string_lossy().to_string(),
                    "Rename",
                );
                prompt.rename_from = Some(path);
                self.path_prompt = Some(prompt);
            }
            Action::DeletePath(path) => self.delete_confirm = Some(path),
            Action::CopyPath(path) => {
                let text = path.to_string_lossy().to_string();
                ctx.copy_text(text.clone());
                self.set_status(format!("Copied {text}"), OutputKind::Success);
            }
            Action::RefreshExplorer => self.refresh_explorer(),
            Action::CollapseExplorer => {
                self.expanded.clear();
                self.expanded.insert(self.workspace.clone());
                self.set_status("Folded the explorer.", OutputKind::Info);
            }
            Action::SetWorkspace(path) => self.set_workspace(path),
            Action::SearchCrates => self.start_crate_search(),
            Action::AddCrate(name) => self.start_crate_add(name),
            Action::SendTerminal => self.send_terminal(),
            Action::StopJob => self.stop_primary(),
            Action::ClearOutput => {
                self.output.clear();
                self.push_output(OutputKind::Info, "Terminal cleared.");
            }
            Action::FontDelta(delta) => {
                self.font_size = (self.font_size + delta).clamp(9.0, 22.0);
                self.set_status(
                    format!("Editor font: {:.1} px", self.font_size),
                    OutputKind::Info,
                );
            }
            Action::FontReset => {
                self.font_size = 13.5;
                self.set_status("Editor font reset.", OutputKind::Info);
            }
            Action::ConvertToCargo => {
                let Some(doc) = self.active_doc().cloned() else {
                    self.set_status("Open a .rx/.nx file first.", OutputKind::Error);
                    return;
                };
                if doc.language != Language::Runex {
                    self.set_status("Active file is not a RUNEX (.rx/.nx) file.", OutputKind::Error);
                    return;
                }
                match crate::transpiler::convert_to_cargo_project(&doc.path, &doc.text, &self.workspace) {
                    Ok(proj_dir) => {
                        self.refresh_explorer();
                        self.begin_open(proj_dir.join("src").join("main.rs"));
                        self.push_output(
                            OutputKind::Success,
                            format!("Converted {} -> Cargo project at {}", doc.title(), proj_dir.display()),
                        );
                        self.set_status(format!("Cargo project created: {}", proj_dir.display()), OutputKind::Success);
                    }
                    Err(e) => {
                        self.push_output(OutputKind::Error, format!("Convert failed: {e}"));
                        self.set_status(format!("Convert failed: {e}"), OutputKind::Error);
                    }
                }
            }
            Action::CleanCache => {
                let freed = runner::clean_user_cache();
                self.cache_bytes = runner::cache_size_bytes();
                let msg = format!("Cleaned shared cache — freed {}", widgets::pretty_bytes(freed));
                self.push_output(OutputKind::Success, msg.clone());
                self.set_status(msg, OutputKind::Success);
            }
            Action::OpenOutFolder => {
                let out = runner::out_dir(&self.workspace);
                let _ = fs::create_dir_all(&out);
                #[cfg(windows)]
                {
                    let _ = std::process::Command::new("explorer").arg(&out).spawn();
                }
                #[cfg(target_os = "macos")]
                {
                    let _ = std::process::Command::new("open").arg(&out).spawn();
                }
                #[cfg(all(unix, not(target_os = "macos")))]
                {
                    let _ = std::process::Command::new("xdg-open").arg(&out).spawn();
                }
                self.set_status(format!("Opened {}", out.display()), OutputKind::Info);
            }
            Action::InsertSnippet(code) => {
                self.insert_snippet(code);
            }
            Action::OpenZeroCodeTour => {
                let tour = self.workspace.join("zero_code_tour.rx");
                if !tour.exists() {
                    let starter = "# Zero-Code RUNEX Tour — Press F5 to run!\nsay \"Hello from RUNEX (Rust++)!\"\n";
                    let _ = fs::write(&tour, starter);
                    self.refresh_explorer();
                }
                self.begin_open(tour);
            }
            Action::DebugRun => self.debug_active_file(),
            Action::ToggleBreakpoint => {
                if let Some(doc) = self.active_doc_mut() {
                    let ln = doc.cursor_line.max(1);
                    let added = doc.toggle_breakpoint(ln);
                    self.set_status(
                        if added { format!("Breakpoint set on line {ln}") } else { format!("Breakpoint removed on line {ln}") },
                        OutputKind::Info,
                    );
                }
            }
            Action::DebugContinue => self.debug_send_cmd("continue"),
            Action::DebugStep => self.debug_send_cmd("step"),
            Action::OpenToolchain => {
                self.toolchain_open = true;
                let _ = self.io.tx.send(IoRequest::ProbeToolchain);
            }
            Action::ProbeToolchain => {
                let _ = self.io.tx.send(IoRequest::ProbeToolchain);
                self.set_status("Checking Rust toolchain...", OutputKind::Info);
            }
            Action::AddCliToPath => {
                if let Some(cli_dir) = self.toolchain.as_ref().and_then(|t| t.runex_cli.as_ref()).and_then(|p| p.parent()).map(Path::to_path_buf) {
                    match toolchain::add_dir_to_user_path(&cli_dir) {
                        Ok(msg) => { self.toolchain_note = Some(msg.clone()); self.set_status(msg, OutputKind::Success); let _ = self.io.tx.send(IoRequest::ProbeToolchain); }
                        Err(e) => { self.toolchain_note = Some(e.clone()); self.set_status(e, OutputKind::Error); }
                    }
                } else {
                    self.toolchain_note = Some("Build runex.exe first so it exists in build/.".into());
                }
            }
            Action::JumpProblem(index) => {
                let Some(entry) = self.doctor.entries.get(index).cloned() else {
                    return;
                };
                let line = entry.nx_line.unwrap_or(1);
                // A RUNEX job maps generated Rust positions back to the .rx
                // source; Cargo jobs should jump to the file rustc reported.
                let rx_target = self.problems_doc.as_ref().and_then(|doc| {
                    if matches!(doc.extension().and_then(|e| e.to_str()), Some("rx" | "runex" | "nx")) {
                        Some(doc.clone())
                    } else {
                        None
                    }
                });
                let mut target = rx_target;
                if target.is_none() {
                    if let Some(file) = entry.file.clone() {
                        let mut path = PathBuf::from(&file);
                        if path.is_relative() {
                            if let Some(cwd) = &self.last_job_cwd {
                                path = cwd.join(path);
                            }
                        }
                        target = Some(path);
                    }
                }
                if target.is_none() {
                    target = self.problems_doc.clone();
                }
                let Some(path) = target else {
                    return;
                };
                if let Some(doc_index) = self.docs.iter().position(|d| d.path == path) {
                    self.active = doc_index;
                    self.docs[doc_index].goto_line(line);
                } else {
                    self.begin_open(path);
                    self.open_goto_after_load(line);
                }
            }
        }
    }

    fn open_goto_after_load(&mut self, line: usize) {
        if self.pending_open.is_empty() {
            return;
        }
        let target_path = self.pending_open.last().map(|(_, p)| p.clone());
        if let Some(path) = target_path {
            if let Some(doc_index) = self.docs.iter().position(|d| d.path == path) {
                self.docs[doc_index].goto_line(line);
            } else {
                self.after_open_goto = Some((path, line));
            }
        }
    }

    // -- frame --------------------------------------------------------------

    fn handle_close_request(&mut self, ctx: &egui::Context) {
        if ctx.input(|i| i.viewport().close_requested())
            && !self.allow_close
            && self.docs.iter().any(|d| d.dirty)
        {
            ctx.send_viewport_cmd(ViewportCommand::CancelClose);
            self.exit_confirm = true;
        }
    }

    fn update_title(&mut self, ctx: &egui::Context) {
        let title = match self.active_doc() {
            Some(doc) => format!(
                "{} — RUNEX Studio{}",
                doc.title(),
                if doc.dirty { " *" } else { "" }
            ),
            None => "RUNEX Studio — native Rust++ IDE".to_string(),
        };
        if title != self.last_title {
            ctx.send_viewport_cmd(ViewportCommand::Title(title.clone()));
            self.last_title = title;
        }
    }
}

// ===========================================================================
// UI
// ===========================================================================

fn menu_item(ui: &mut Ui, label: &str, shortcut: &str, enabled: bool) -> bool {
    let response = ui.add_enabled(
        enabled,
        egui::Button::new(RichText::new(label).size(12.5))
            .shortcut_text(RichText::new(shortcut).size(11.0)),
    );
    if response.clicked() {
        ui.close_menu();
    }
    response.clicked()
}

fn menu_check(ui: &mut Ui, label: &str, checked: bool) -> bool {
    let text = if checked {
        format!("[x] {label}")
    } else {
        format!("[ ] {label}")
    };
    let response = ui.add(egui::Button::new(RichText::new(text).size(12.5)));
    if response.clicked() {
        ui.close_menu();
    }
    response.clicked()
}

fn workspace_name(path: &Path) -> String {
    path.file_name()
        .map(|s| s.to_string_lossy().to_string())
        .unwrap_or_else(|| path.display().to_string())
}

fn relative_display(root: &Path, path: &Path) -> String {
    path.strip_prefix(root)
        .unwrap_or(path)
        .to_string_lossy()
        .replace('\\', "/")
}

impl StudioApp {
    fn running_label(&self) -> Option<String> {
        self.primary_job().map(|job| job.job.label.clone())
    }

    // -- menu bar -----------------------------------------------------------

    fn draw_menu_bar(&mut self, ctx: &egui::Context) {
        let pal = self.palette;
        let has_doc = !self.docs.is_empty();
        let running = self.running_label();
        let last_export = self.last_export.clone();
        let has_rea = self.rea.info.is_some();
        let mut actions: Vec<Action> = Vec::new();
        egui::TopBottomPanel::top("runex-menubar")
            .exact_height(widgets::MENUBAR_HEIGHT)
            .frame(
                egui::Frame::none()
                    .fill(pal.menubar_bg)
                    .inner_margin(Margin::symmetric(8.0, 0.0)),
            )
            .show(ctx, |ui| {
                ui.horizontal_centered(|ui| {
                    let (rect, _) = ui.allocate_exact_size(Vec2::splat(18.0), Sense::hover());
                    logo::paint_logo(ui.painter(), rect);
                    ui.add_space(3.0);
                    ui.label(
                        RichText::new("RUNEX Studio")
                            .size(12.5)
                            .strong()
                            .color(pal.text),
                    );
                    ui.add_space(8.0);
                    ui.separator();
                    ui.add_space(4.0);
                    egui::menu::bar(ui, |ui| {
                        ui.menu_button("File", |ui| {
                            if menu_item(ui, "New file", "Ctrl+N", true) {
                                actions.push(Action::NewFile);
                            }
                            if menu_item(ui, "New project…", "Ctrl+Shift+N", true) {
                                actions.push(Action::NewProject(None));
                            }
                            if menu_item(ui, "Open file…", "Ctrl+O", true) {
                                actions.push(Action::OpenFile);
                            }
                            if menu_item(ui, "Open folder…", "Ctrl+Shift+O", true) {
                                actions.push(Action::OpenFolder);
                            }
                            ui.separator();
                            if menu_item(ui, "Save", "Ctrl+S", has_doc) {
                                actions.push(Action::Save);
                            }
                            if menu_item(ui, "Save as…", "Ctrl+Shift+S", has_doc) {
                                actions.push(Action::SaveAs);
                            }
                            ui.separator();
                            if menu_item(ui, "Close tab", "Ctrl+W", has_doc) {
                                actions.push(Action::CloseTab);
                            }
                            if menu_item(ui, "Exit", "Alt+F4", true) {
                                actions.push(Action::Exit);
                            }
                        });
                        ui.menu_button("Edit", |ui| {
                            if menu_item(ui, "Undo", "Ctrl+Z", has_doc) {
                                actions.push(Action::Undo);
                            }
                            if menu_item(ui, "Redo", "Ctrl+Y", has_doc) {
                                actions.push(Action::Redo);
                            }
                            ui.separator();
                            if menu_item(ui, "Cut", "Ctrl+X", has_doc) {
                                actions.push(Action::Cut);
                            }
                            if menu_item(ui, "Copy", "Ctrl+C", has_doc) {
                                actions.push(Action::Copy);
                            }
                            if menu_item(ui, "Paste", "Ctrl+V", has_doc) {
                                actions.push(Action::Paste);
                            }
                            if menu_item(ui, "Select all", "Ctrl+A", has_doc) {
                                actions.push(Action::SelectAll);
                            }
                            ui.separator();
                            if menu_item(ui, "Find", "Ctrl+F", has_doc) {
                                actions.push(Action::Find);
                            }
                            if menu_item(ui, "Replace", "Ctrl+H", has_doc) {
                                actions.push(Action::Replace);
                            }
                            if menu_item(ui, "Toggle comment", "Ctrl+/", has_doc) {
                                actions.push(Action::ToggleComment);
                            }
                            if menu_item(ui, "Go to line…", "Ctrl+G", has_doc) {
                                actions.push(Action::GoToLinePrompt);
                            }
                        });
                        ui.menu_button("View", |ui| {
                            if menu_item(ui, "Terminal", "Ctrl+J", true) {
                                actions.push(Action::ShowTerminal);
                            }
                            if menu_item(ui, "Problems", "Ctrl+Shift+M", true) {
                                actions.push(Action::ShowProblems);
                            }
                            if menu_item(ui, "Rust / LLVM ASM", "Ctrl+Shift+A", true) {
                                actions.push(Action::ShowAsm);
                            }
                            if menu_item(ui, "Binary workbench", "", true) {
                                actions.push(Action::ShowBinary);
                            }
                            ui.separator();
                            if menu_check(ui, "Sidebar", self.sidebar_visible) {
                                actions.push(Action::ToggleSidebar);
                            }
                            if menu_check(ui, "Workbench panel", self.workbench_visible) {
                                actions.push(Action::ToggleWorkbench);
                            }
                            ui.separator();
                            if menu_item(ui, "Command palette", "Ctrl+Shift+P", true) {
                                actions.push(Action::CommandPalette);
                            }
                            if menu_item(ui, "Quick open file", "Ctrl+P", true) {
                                actions.push(Action::QuickOpen);
                            }
                            ui.separator();
                            if menu_item(ui, "Zoom in", "Ctrl++", true) {
                                actions.push(Action::FontDelta(1.0));
                            }
                            if menu_item(ui, "Zoom out", "Ctrl+-", true) {
                                actions.push(Action::FontDelta(-1.0));
                            }
                            if menu_item(ui, "Reset zoom", "Ctrl+0", true) {
                                actions.push(Action::FontReset);
                            }
                        });
                        ui.menu_button("Project", |ui| {
                            if menu_item(ui, "New RUNEX script", "", true) {
                                actions.push(Action::NewProject(Some(TemplateKind::RxHello)));
                            }
                            if menu_item(ui, "New RUNEX Cargo app", "", true) {
                                actions.push(Action::NewProject(Some(TemplateKind::CargoRxApp)));
                            }
                            if menu_item(ui, "New Rust CLI project", "", true) {
                                actions.push(Action::NewProject(Some(TemplateKind::CargoRustCli)));
                            }
                            ui.separator();
                            if menu_item(ui, "Project wizard…", "Ctrl+Shift+N", true) {
                                actions.push(Action::NewProject(None));
                            }
                            ui.separator();
                            if menu_item(ui, "Refresh explorer", "", true) {
                                actions.push(Action::RefreshExplorer);
                            }
                            if menu_item(ui, "Collapse folders", "", true) {
                                actions.push(Action::CollapseExplorer);
                            }
                            if menu_item(ui, "Change workspace folder…", "", true) {
                                actions.push(Action::OpenFolder);
                            }
                        });
                        ui.menu_button("Build", |ui| {
                            if menu_item(ui, "Run", "F5", has_doc) {
                                actions.push(Action::Run);
                            }
                            if menu_item(ui, "Build", "Ctrl+B", has_doc) {
                                actions.push(Action::Build);
                            }
                            if menu_item(ui, "Export binary", "Ctrl+Shift+E", has_doc) {
                                actions.push(Action::Export);
                            }
                            if menu_item(ui, "Emit Rust / LLVM ASM", "Ctrl+Shift+K", has_doc) {
                                actions.push(Action::EmitAsm);
                            }
                            ui.separator();
                            if menu_item(ui, "Stop running job", "", running.is_some()) {
                                actions.push(Action::StopJob);
                            }
                            if menu_item(ui, "Clear terminal", "", true) {
                                actions.push(Action::ClearOutput);
                            }
                            if menu_item(ui, "Clean shared build cache", "", true) {
                                actions.push(Action::CleanCache);
                            }
                            if menu_item(ui, "Open output folder (out/)", "", true) {
                                actions.push(Action::OpenOutFolder);
                            }
                            ui.separator();
                            if menu_item(ui, "Cargo run", "", has_doc) {
                                actions.push(Action::Cargo(CargoAction::Run));
                            }
                            if menu_item(ui, "Cargo build", "", has_doc) {
                                actions.push(Action::Cargo(CargoAction::Build));
                            }
                            if menu_item(ui, "Cargo test", "", has_doc) {
                                actions.push(Action::Cargo(CargoAction::Test));
                            }
                            if menu_item(ui, "Cargo check", "", has_doc) {
                                actions.push(Action::Cargo(CargoAction::Check));
                            }
                            if menu_item(ui, "Cargo clippy", "", has_doc) {
                                actions.push(Action::Cargo(CargoAction::Clippy));
                            }
                            if menu_item(ui, "Cargo fmt", "", has_doc) {
                                actions.push(Action::Cargo(CargoAction::Fmt));
                            }
                            if menu_item(ui, "Cargo bench", "", has_doc) {
                                actions.push(Action::Cargo(CargoAction::Bench));
                            }
                        });
                        ui.menu_button("Cargo", |ui| {
                            if menu_item(ui, "Crates.io manager", "", true) {
                                actions.push(Action::FocusSidebar(SidebarTab::Crates));
                            }
                            if menu_item(ui, "Search crates.io", "", true) {
                                actions.push(Action::FocusSidebar(SidebarTab::Crates));
                                actions.push(Action::SearchCrates);
                            }
                            ui.separator();
                            if menu_item(ui, "Build release", "", has_doc) {
                                actions.push(Action::Cargo(CargoAction::BuildRelease));
                            }
                            if menu_item(ui, "Export release binary", "", has_doc) {
                                actions.push(Action::Export);
                            }
                            ui.separator();
                            if menu_item(ui, "Convert active .rx -> Cargo project", "", has_doc) {
                                actions.push(Action::ConvertToCargo);
                            }
                            if menu_item(ui, "Add crate to project…", "", has_doc) {
                                actions.push(Action::FocusSidebar(SidebarTab::Crates));
                            }
                        });
                        ui.menu_button("Analyze (REA)", |ui| {
                            if menu_item(ui, "Analyze binary…", "", true) {
                                actions.push(Action::AnalyzeBinary(None));
                            }
                            if menu_item(
                                ui,
                                "Analyze last export",
                                "",
                                last_export.is_some(),
                            ) {
                                if let Some(path) = last_export.clone() {
                                    actions.push(Action::AnalyzePath(path));
                                }
                            }
                            ui.separator();
                            if menu_item(ui, "Export REA report", "", has_rea) {
                                actions.push(Action::ExportRea);
                            }
                            if menu_item(ui, "Open binary workbench", "", true) {
                                actions.push(Action::ShowBinary);
                            }
                            if menu_item(ui, "Refresh REA analysis", "", last_export.is_some()) {
                                if let Some(path) = last_export.clone() {
                                    actions.push(Action::AnalyzePath(path));
                                }
                            }
                        });
                        ui.menu_button("Themes", |ui| {
                            for theme in ThemeKind::ALL {
                                if menu_check(ui, theme.name(), self.theme == theme) {
                                    actions.push(Action::Theme(theme));
                                }
                            }
                        });
                        ui.menu_button("Help", |ui| {
                            if menu_item(ui, "Keyboard shortcuts", "", true) {
                                actions.push(Action::Shortcuts);
                            }
                            if menu_item(ui, "Command palette", "Ctrl+Shift+P", true) {
                                actions.push(Action::CommandPalette);
                            }
                            ui.separator();
                            if menu_item(ui, "Toolchain & Setup Wizard...", "", true) {
                                actions.push(Action::OpenToolchain);
                            }
                            ui.separator();
                            if menu_item(ui, "About RUNEX Studio", "", true) {
                                actions.push(Action::About);
                            }
                        });
                    });
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        if running.is_some() {
                            ui.spinner();
                            ui.label(
                                RichText::new("working")
                                    .size(10.5)
                                    .color(pal.orange),
                            );
                        } else {
                            ui.label(
                                RichText::new("native · GPU")
                                    .size(10.5)
                                    .color(pal.text_dim),
                            );
                        }
                    });
                });
            });
        self.pending_actions.extend(actions);
    }

    // -- toolbar ------------------------------------------------------------

    fn draw_toolbar(&mut self, ctx: &egui::Context) {
        let pal = self.palette;
        let has_doc = !self.docs.is_empty();
        let running = self.running_label();
        let ws = workspace_name(&self.workspace);
        let mut actions: Vec<Action> = Vec::new();
        egui::TopBottomPanel::top("runex-toolbar")
            .exact_height(widgets::TOOLBAR_HEIGHT)
            .frame(
                egui::Frame::none()
                    .fill(pal.toolbar_bg)
                    .inner_margin(Margin::symmetric(12.0, 0.0)),
            )
            .show(ctx, |ui| {
                ui.horizontal_centered(|ui| {
                    let (rect, _) = ui.allocate_exact_size(Vec2::splat(30.0), Sense::hover());
                    logo::paint_logo(ui.painter(), rect);
                    ui.add_space(4.0);
                    ui.vertical(|ui| {
                        ui.spacing_mut().item_spacing.y = 0.0;
                        ui.label(
                            RichText::new("RUNEX STUDIO")
                                .size(12.5)
                                .strong()
                                .color(pal.text),
                        );
                        let short = fit_text(
                            ui,
                            &ws,
                            &FontId::proportional(10.5),
                            190.0,
                        );
                        ui.label(RichText::new(short).size(10.5).color(pal.text_dim))
                            .on_hover_text(self.workspace.display().to_string());
                    });
                    ui.add_space(14.0);
                    widgets::toolbar_separator(ui);
                    ui.add_space(6.0);
                    if widgets::segment(ui, Icon::Run, "Run", false).clicked() {
                        actions.push(Action::Run);
                    }
                    if widgets::segment(ui, Icon::Cpu, "Debug", self.debug_active).clicked() {
                        actions.push(Action::DebugRun);
                    }
                    if widgets::segment(ui, Icon::Build, "Build", false).clicked() {
                        actions.push(Action::Build);
                    }
                    if widgets::segment(ui, Icon::Package, "Export", false).clicked() {
                        actions.push(Action::Export);
                    }
                    if widgets::segment(ui, Icon::Asm, "ASM", false).clicked() {
                        actions.push(Action::EmitAsm);
                    }
                    let stop = widgets::icon_button(ui, Icon::Stop, "Stop", Some(pal.danger), running.is_some());
                    if stop.clicked() {
                        actions.push(Action::StopJob);
                    }
                    stop.on_hover_text("Stop the running job");
                    widgets::toolbar_separator(ui);
                    egui::ComboBox::from_id_salt("runex-profile")
                        .selected_text(self.profile.label())
                        .width(114.0)
                        .show_ui(ui, |ui| {
                            for p in BuildProfile::ALL {
                                ui.selectable_value(&mut self.profile, p, p.label());
                            }
                        });
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        let help = widgets::icon_only_button(ui, Icon::Help, None, true);
                        if help.clicked() {
                            actions.push(Action::Shortcuts);
                        }
                        help.on_hover_text("Keyboard shortcuts");
                        let about = widgets::icon_only_button(ui, Icon::Sparkle, None, true);
                        if about.clicked() {
                            actions.push(Action::About);
                        }
                        about.on_hover_text("About RUNEX Studio");
                        widgets::toolbar_separator(ui);
                        if ui.add(egui::Button::new(RichText::new("A+").size(11.0)).small()).on_hover_text("Zoom in (Ctrl++)").clicked() {
                            actions.push(Action::FontDelta(1.0));
                        }
                        if ui.add(egui::Button::new(RichText::new("A-").size(11.0)).small()).on_hover_text("Zoom out (Ctrl+-)").clicked() {
                            actions.push(Action::FontDelta(-1.0));
                        }
                        let find = widgets::icon_only_button(ui, Icon::Find, None, has_doc);
                        if find.clicked() {
                            actions.push(Action::Find);
                        }
                        find.on_hover_text("Find in file");
                        let quick = widgets::icon_only_button(ui, Icon::Search, None, true);
                        if quick.clicked() {
                            actions.push(Action::QuickOpen);
                        }
                        quick.on_hover_text("Quick open (Ctrl+P)");
                        let palette =
                            widgets::icon_only_button(ui, Icon::Command, Some(pal.orange), true);
                        if palette.clicked() {
                            actions.push(Action::CommandPalette);
                        }
                        palette.on_hover_text("Command palette (Ctrl+Shift+P)");
                    });
                });
            });
        self.pending_actions.extend(actions);
    }
}

fn tab_chip(
    ui: &mut Ui,
    pal: &ThemePalette,
    title: &str,
    dirty: bool,
    active: bool,
) -> (bool, bool) {
    let mut open = false;
    let mut close = false;
    let frame = egui::Frame::none()
        .fill(if active { pal.tab_active_bg } else { Color32::TRANSPARENT })
        .rounding(Rounding::same(6.0))
        .inner_margin(Margin::symmetric(8.0, 3.0))
        .stroke(Stroke::new(
            1.0_f32,
            if active { pal.border } else { Color32::TRANSPARENT },
        ));
    frame.show(ui, |ui| {
        ui.spacing_mut().item_spacing.x = 5.0;
        let (icon_rect, _) = ui.allocate_exact_size(Vec2::splat(13.0), Sense::hover());
        icons::paint(
            ui.painter(),
            Icon::File,
            icon_rect.center(),
            12.0,
            if active { pal.orange } else { pal.text_dim },
        );
        let font = FontId::proportional(12.0);
        let label = fit_text(ui, title, &font, 150.0);
        let text = ui.add(
            Label::new(RichText::new(label).size(12.0).color(if active {
                pal.text
            } else {
                pal.text_muted
            }))
            .sense(Sense::click()),
        );
        if text.clicked() {
            open = true;
        }
        if dirty {
            let (dot_rect, _) = ui.allocate_exact_size(Vec2::splat(7.0), Sense::hover());
            ui.painter()
                .circle_filled(dot_rect.center(), 3.0, pal.orange);
        }
        let close_resp = ui.add(
            Label::new(RichText::new("×").size(13.0).color(pal.text_dim))
                .sense(Sense::click()),
        );
        if close_resp.clicked() {
            close = true;
        }
        close_resp.on_hover_text("Close tab");
    });
    (open, close)
}

fn status_sep(ui: &mut Ui, pal: &ThemePalette) {
    let (rect, _) = ui.allocate_exact_size(Vec2::new(6.0, 12.0), Sense::hover());
    ui.painter().line_segment(
        [
            Pos2::new(rect.center().x, rect.top() + 1.0),
            Pos2::new(rect.center().x, rect.bottom() - 1.0),
        ],
        Stroke::new(1.0_f32, pal.border_soft),
    );
}

impl StudioApp {
    // -- tabs + breadcrumb --------------------------------------------------

    fn draw_tabs(&mut self, ctx: &egui::Context) {
        let pal = self.palette;
        let tabs: Vec<(u64, String, bool, bool)> = self
            .docs
            .iter()
            .enumerate()
            .map(|(i, d)| (d.id, d.title(), d.dirty, i == self.active))
            .collect();
        let active = self.active_doc().map(|d| {
            (
                path_crumbs(&self.workspace, &d.path),
                d.cursor_line,
                d.cursor_col,
                d.selection,
                d.language.label(),
                d.dirty,
                d.read_only,
            )
        });
        let workspace = workspace_name(&self.workspace);
        let mut actions: Vec<Action> = Vec::new();
        egui::TopBottomPanel::top("runex-tabs")
            .exact_height(widgets::TABBAR_HEIGHT + widgets::BREADCRUMB_HEIGHT)
            .frame(
                egui::Frame::none()
                    .fill(pal.tabbar_bg)
                    .inner_margin(Margin::symmetric(10.0, 2.0)),
            )
            .show(ctx, |ui| {
                ui.spacing_mut().item_spacing.y = 0.0;
                ui.allocate_ui_with_layout(
                    Vec2::new(ui.available_width(), widgets::TABBAR_HEIGHT - 4.0),
                    Layout::left_to_right(Align::Center),
                    |ui| {
                        let plus_space = 32.0;
                        let width = (ui.available_width() - plus_space).max(80.0);
                        ui.allocate_ui_with_layout(
                            Vec2::new(width, 30.0),
                            Layout::left_to_right(Align::Center),
                            |ui| {
                                ScrollArea::horizontal()
                                    .id_salt("runex-tab-scroll")
                                    .max_height(30.0)
                                    .auto_shrink([false, false])
                                    .show(ui, |ui| {
                                        ui.spacing_mut().item_spacing.x = 3.0;
                                        for (id, title, dirty, is_active) in &tabs {
                                            let (open, close) = tab_chip(
                                                ui,
                                                &pal,
                                                title,
                                                *dirty,
                                                *is_active,
                                            );
                                            if open {
                                                actions.push(Action::ActivateDoc(*id));
                                            }
                                            if close {
                                                actions.push(Action::CloseDoc(*id));
                                            }
                                        }
                                        if tabs.is_empty() {
                                            ui.label(
                                                RichText::new("No files open")
                                                    .size(11.5)
                                                    .italics()
                                                    .color(pal.text_dim),
                                            );
                                        }
                                    });
                            },
                        );
                        if widgets::icon_only_button(ui, Icon::Plus, None, true).clicked() {
                            actions.push(Action::NewFile);
                        }
                    },
                );
                ui.allocate_ui_with_layout(
                    Vec2::new(ui.available_width(), widgets::BREADCRUMB_HEIGHT),
                    Layout::left_to_right(Align::Center),
                    |ui| {
                        let (rect, _) =
                            ui.allocate_exact_size(Vec2::splat(12.0), Sense::hover());
                        icons::paint(
                            ui.painter(),
                            Icon::FolderOpen,
                            rect.center(),
                            12.0,
                            pal.orange,
                        );
                        ui.label(
                            RichText::new(workspace)
                                .size(11.0)
                                .color(pal.text_muted),
                        );
                        if let Some((crumbs, line, col, selection, lang, dirty, ro)) = &active {
                            for crumb in crumbs {
                                let (crumb_rect, _) = ui
                                    .allocate_exact_size(Vec2::splat(12.0), Sense::hover());
                                icons::paint(
                                    ui.painter(),
                                    Icon::ChevronRight,
                                    crumb_rect.center(),
                                    10.0,
                                    pal.text_dim,
                                );
                                ui.label(
                                    RichText::new(crumb)
                                        .size(11.0)
                                        .color(pal.text_dim),
                                );
                            }
                            if *dirty {
                                let (dot, _) = ui.allocate_exact_size(
                                    Vec2::splat(6.0),
                                    Sense::hover(),
                                );
                                ui.painter().circle_filled(dot.center(), 2.5, pal.orange);
                            }
                            ui.with_layout(
                                Layout::right_to_left(Align::Center),
                                |ui| {
                                    ui.label(
                                        RichText::new(format!(
                                            "Ln {line}, Col {col}"
                                        ))
                                        .size(10.5)
                                        .color(pal.text_dim),
                                    );
                                    if *selection > 0 {
                                        ui.label(
                                            RichText::new(format!(
                                                "Sel {selection}"
                                            ))
                                            .size(10.5)
                                            .color(pal.text_dim),
                                        );
                                    }
                                    ui.label(
                                        RichText::new(*lang)
                                            .size(10.5)
                                            .strong()
                                            .color(pal.accent),
                                    );
                                    if *ro {
                                        ui.label(
                                            RichText::new("read-only")
                                                .size(10.5)
                                                .color(pal.warning),
                                        );
                                    }
                                },
                            );
                        } else {
                            ui.with_layout(
                                Layout::right_to_left(Align::Center),
                                |ui| {
                                    ui.label(
                                        RichText::new("Ctrl+N new · Ctrl+O open · Ctrl+P quick open")
                                            .size(10.5)
                                            .color(pal.text_dim),
                                    );
                                },
                            );
                        }
                    },
                );
            });
        self.pending_actions.extend(actions);
    }

    // -- status bar ---------------------------------------------------------

    fn draw_status(&mut self, ctx: &egui::Context) {
        let pal = self.palette;
        let status = self.status.clone();
        let kind = self.status_kind;
        let running = self.running_label();
        let errors = self.doctor.errors();
        let warnings = self.doctor.warnings();
        let errors_text = if errors > 0 {
            format!("{errors} error{}", if errors == 1 { "" } else { "s" })
        } else if warnings > 0 {
            format!("{warnings} warning{}", if warnings == 1 { "" } else { "s" })
        } else {
            "0 problems".to_string()
        };
        let (line, col) = self
            .active_doc()
            .map(|d| (d.cursor_line, d.cursor_col))
            .unwrap_or((1, 1));
        let doc_count = self.docs.len();
        let theme = self.theme.name();
        let ws = workspace_name(&self.workspace);
        egui::TopBottomPanel::bottom("runex-status")
            .exact_height(widgets::STATUS_HEIGHT)
            .frame(
                egui::Frame::none()
                    .fill(pal.status_bg)
                    .inner_margin(Margin::symmetric(10.0, 0.0)),
            )
            .show(ctx, |ui| {
                ui.horizontal_centered(|ui| {
                    let (dot, _) = ui.allocate_exact_size(Vec2::splat(8.0), Sense::hover());
                    ui.painter()
                        .circle_filled(dot.center(), 3.5, kind.color(&pal));
                    let text = fit_text(
                        ui,
                        &status,
                        &FontId::proportional(11.0),
                        (ui.available_width() - 430.0).max(120.0),
                    );
                    ui.label(RichText::new(text).size(11.0).color(pal.status_fg))
                        .on_hover_text(status);
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        ui.label(
                            RichText::new(concat!("v", env!("CARGO_PKG_VERSION")))
                                .size(10.0)
                                .color(pal.status_fg_muted()),
                        );
                        status_sep(ui, &pal);
                        ui.label(
                            RichText::new(theme)
                                .size(10.0)
                                .color(pal.status_fg_muted()),
                        );
                        status_sep(ui, &pal);
                        ui.label(
                            RichText::new(format!("{doc_count} tab{}", if doc_count == 1 { "" } else { "s" }))
                                .size(10.0)
                                .color(pal.status_fg_muted()),
                        );
                        status_sep(ui, &pal);
                        ui.label(
                            RichText::new(ws)
                                .size(10.0)
                                .color(pal.status_fg_muted()),
                        );
                        status_sep(ui, &pal);
                        let (sev_color, sev_icon) = if errors > 0 {
                            (pal.danger, Icon::Error)
                        } else if warnings > 0 {
                            (pal.warning, Icon::Warning)
                        } else {
                            (pal.success, Icon::Check)
                        };
                        let (ico, _) = ui.allocate_exact_size(Vec2::splat(11.0), Sense::hover());
                        icons::paint(ui.painter(), sev_icon, ico.center(), 10.0, sev_color);
                        ui.label(
                            RichText::new(errors_text)
                                .size(10.0)
                                .color(sev_color),
                        );
                        status_sep(ui, &pal);
                        if let Some(label) = &running {
                            ui.spinner();
                            ui.label(
                                RichText::new(fit_text(ui, label, &FontId::proportional(10.0), 160.0))
                                    .size(10.0)
                                    .color(pal.orange),
                            );
                        } else {
                            ui.label(
                                RichText::new(format!("Ln {line}, Col {col}"))
                                    .size(10.0)
                                    .color(pal.status_fg_muted()),
                            );
                        }
                        status_sep(ui, &pal);
                        ui.label(
                            RichText::new("UTF-8")
                                .size(10.0)
                                .color(pal.status_fg_muted()),
                        );
                    });
                });
            });
    }

    // -- activity rail ------------------------------------------------------

    fn draw_activity(&mut self, ctx: &egui::Context) {
        let pal = self.palette;
        let mut actions: Vec<Action> = Vec::new();
        egui::SidePanel::left("runex-activity")
            .exact_width(48.0)
            .resizable(false)
            .frame(
                egui::Frame::none()
                    .fill(pal.activity_bg)
                    .inner_margin(Margin::symmetric(3.0, 6.0)),
            )
            .show(ctx, |ui| {
                ui.vertical_centered(|ui| {
                    ui.spacing_mut().item_spacing.y = 2.0;
                    for tab in SidebarTab::ALL {
                        if tab == SidebarTab::Settings {
                            continue;
                        }
                        let active = self.sidebar_visible && self.sidebar_tab == tab;
                        let resp = widgets::activity_button(ui, tab.icon(), active, tab.title());
                        if resp.clicked() {
                            if active {
                                actions.push(Action::ToggleSidebar);
                            } else {
                                actions.push(Action::FocusSidebar(tab));
                            }
                        }
                    }
                    let remaining = ui.available_height() - 38.0;
                    if remaining > 0.0 {
                        ui.add_space(remaining);
                    }
                    let settings_active =
                        self.sidebar_visible && self.sidebar_tab == SidebarTab::Settings;
                    let resp = widgets::activity_button(
                        ui,
                        Icon::Settings,
                        settings_active,
                        "Settings",
                    );
                    if resp.clicked() {
                        if settings_active {
                            actions.push(Action::ToggleSidebar);
                        } else {
                            actions.push(Action::FocusSidebar(SidebarTab::Settings));
                        }
                    }
                });
            });
        self.pending_actions.extend(actions);
    }

    // -- sidebar ------------------------------------------------------------

    fn draw_sidebar(&mut self, ctx: &egui::Context) {
        if !self.sidebar_visible {
            return;
        }
        let pal = self.palette;
        let mut actions: Vec<Action> = Vec::new();
        egui::SidePanel::left("runex-sidebar")
            .resizable(true)
            .default_width(260.0)
            .width_range(180.0..=420.0)
            .frame(
                egui::Frame::none()
                    .fill(pal.sidebar_bg)
                    .inner_margin(Margin::symmetric(8.0, 6.0)),
            )
            .show(ctx, |ui| {
                ui.horizontal(|ui| {
                    let (rect, _) = ui.allocate_exact_size(Vec2::splat(14.0), Sense::hover());
                    icons::paint(
                        ui.painter(),
                        self.sidebar_tab.icon(),
                        rect.center(),
                        13.0,
                        pal.orange,
                    );
                    ui.label(
                        RichText::new(self.sidebar_tab.title())
                            .size(11.5)
                            .strong()
                            .color(pal.text),
                    );
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        if widgets::icon_only_button(ui, Icon::Close, None, true).clicked() {
                            self.sidebar_visible = false;
                        }
                    });
                });
                ui.add_space(4.0);
                ui.separator();
                ui.add_space(4.0);
                match self.sidebar_tab {
                    SidebarTab::Explorer => self.draw_explorer(ui, &mut actions),
                    SidebarTab::Search => self.draw_search(ui, &mut actions),
                    SidebarTab::Outline => self.draw_outline(ui, &mut actions),
                    SidebarTab::Variables => self.draw_variables(ui, &mut actions),
                    SidebarTab::Crates => self.draw_crates(ui, &mut actions),
                    SidebarTab::Templates => self.draw_templates(ui, &mut actions),
                    SidebarTab::Binary => self.draw_rea_panel(ui, &mut actions),
                    SidebarTab::Settings => self.draw_settings(ui, &mut actions),
                }
            });
        self.pending_actions.extend(actions);
    }

    fn ensure_listing(&mut self, path: &Path) {
        if self.listings.contains_key(path)
            || self.listing_pending.contains(path)
            || self.listing_errors.contains_key(path)
        {
            return;
        }
        self.listing_pending.insert(path.to_path_buf());
        let _ = self.io.tx.send(IoRequest::ListDir {
            path: path.to_path_buf(),
        });
    }

    fn draw_explorer(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        let pal = self.palette;
        let ws = self.workspace.clone();
        ui.horizontal(|ui| {
            let new_file = widgets::icon_only_button(ui, Icon::NewFile, None, true);
            if new_file.clicked() {
                actions.push(Action::NewFileIn(ws.clone()));
            }
            new_file.on_hover_text("New file");
            let new_folder = widgets::icon_only_button(ui, Icon::Plus, None, true);
            if new_folder.clicked() {
                actions.push(Action::NewFolderIn(ws.clone()));
            }
            new_folder.on_hover_text("New folder");
            let refresh = widgets::icon_only_button(ui, Icon::Refresh, None, true);
            if refresh.clicked() {
                actions.push(Action::RefreshExplorer);
            }
            refresh.on_hover_text("Refresh explorer");
            let collapse = widgets::icon_only_button(ui, Icon::ChevronUp, None, true);
            if collapse.clicked() {
                actions.push(Action::CollapseExplorer);
            }
            collapse.on_hover_text("Collapse all folders");
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                let max_w = ui.available_width();
                let path = ws.to_string_lossy();
                ui.label(
                    RichText::new(fit_text(
                        ui,
                        &path,
                        &FontId::proportional(9.5),
                        max_w,
                    ))
                    .size(9.5)
                    .color(pal.text_dim),
                )
                .on_hover_text(ws.display().to_string());
            });
        });
        ui.add_space(5.0);
        let search = TextEdit::singleline(&mut self.sidebar_search)
            .id(Id::new("explorer-filter"))
            .hint_text("Filter files by name…")
            .desired_width(f32::INFINITY);
        ui.add(search);
        ui.add_space(4.0);
        let root = self.workspace.clone();
        ScrollArea::vertical()
            .id_salt("explorer-scroll")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                ui.spacing_mut().item_spacing.y = 0.0;
                self.draw_tree_dir(ui, &root, 0, actions);
            });
    }

    fn draw_tree_dir(
        &mut self,
        ui: &mut Ui,
        dir: &Path,
        depth: usize,
        actions: &mut Vec<Action>,
    ) {
        let pal = self.palette;
        let entries = self.listings.get(dir).cloned();
        match entries {
            None => {
                if let Some(error) = self.listing_errors.get(dir).cloned() {
                    ui.label(
                        RichText::new(format!("Cannot list folder: {error}"))
                            .size(10.5)
                            .color(pal.danger),
                    );
                } else {
                    self.ensure_listing(dir);
                    ui.horizontal(|ui| {
                        ui.add_space(6.0 + depth as f32 * 12.0);
                        ui.spinner();
                        ui.label(
                            RichText::new("Reading…")
                                .size(10.5)
                                .color(pal.text_dim),
                        );
                    });
                }
            }
            Some(entries) => {
                if entries.is_empty() {
                    ui.horizontal(|ui| {
                        ui.add_space(16.0 + depth as f32 * 12.0);
                        ui.label(
                            RichText::new("empty folder")
                                .size(10.0)
                                .italics()
                                .color(pal.text_dim),
                        );
                    });
                }
                let filter = self.sidebar_search.trim().to_lowercase();
                for entry in entries {
                    if !filter.is_empty()
                        && !entry.is_dir
                        && !entry.name.to_lowercase().contains(&filter)
                    {
                        continue;
                    }
                    self.draw_entry_row(ui, &entry, depth, actions);
                    if entry.is_dir && self.expanded.contains(&entry.path) {
                        self.draw_tree_dir(ui, &entry.path, depth + 1, actions);
                    }
                }
            }
        }
    }

    fn draw_entry_row(
        &mut self,
        ui: &mut Ui,
        entry: &FsEntry,
        depth: usize,
        actions: &mut Vec<Action>,
    ) {
        let pal = self.palette;
        let selected = self.selected_path.as_deref() == Some(entry.path.as_path());
        let row_h = 21.0;
        let (rect, response) =
            ui.allocate_exact_size(Vec2::new(ui.available_width(), row_h), Sense::click());
        if selected {
            ui.painter()
                .rect_filled(rect, Rounding::same(5.0), pal.selected_bg);
        } else if response.hovered() {
            ui.painter()
                .rect_filled(rect, Rounding::same(5.0), pal.hover_bg);
        }
        let mut x = rect.left() + 4.0 + depth as f32 * 12.0;
        let expanded = entry.is_dir && self.expanded.contains(&entry.path);
        if entry.is_dir {
            icons::paint(
                ui.painter(),
                if expanded {
                    Icon::ChevronDown
                } else {
                    Icon::ChevronRight
                },
                Pos2::new(x + 6.0, rect.center().y),
                10.0,
                pal.text_dim,
            );
            x += 14.0;
        }
        let icon = if entry.is_dir {
            if expanded {
                Icon::FolderOpen
            } else {
                Icon::Folder
            }
        } else {
            Icon::File
        };
        let icon_color = if entry.is_dir {
            pal.orange
        } else {
            match entry
                .path
                .extension()
                .and_then(|s| s.to_str())
                .unwrap_or("")
            {
                "rx" | "runex" | "nx" => pal.orange,
                "rs" => pal.accent,
                "toml" => pal.warning,
                "exe" | "dll" | "so" => pal.danger,
                _ => pal.text_dim,
            }
        };
        icons::paint(
            ui.painter(),
            icon,
            Pos2::new(x + 7.0, rect.center().y),
            13.0,
            icon_color,
        );
        x += 19.0;
        let font = FontId::proportional(12.0);
        let name = fit_text(ui, &entry.name, &font, (rect.right() - x - 5.0).max(24.0));
        ui.painter().text(
            Pos2::new(x, rect.center().y),
            Align2::LEFT_CENTER,
            name,
            font,
            if entry.is_dir { pal.text } else { pal.text_muted },
        );
        if response.clicked() {
            self.selected_path = Some(entry.path.clone());
            if entry.is_dir {
                if !self.expanded.remove(&entry.path) {
                    self.expanded.insert(entry.path.clone());
                    self.ensure_listing(&entry.path);
                }
            } else {
                actions.push(Action::OpenPath(entry.path.clone()));
            }
        }
        let response = if entry.is_dir {
            response.on_hover_text(entry.path.display().to_string())
        } else {
            response.on_hover_text(format!(
                "{} · {}",
                entry.path.display(),
                widgets::pretty_bytes(entry.size)
            ))
        };
        response.context_menu(|ui| {
            if !entry.is_dir && ui.button("Open").clicked() {
                actions.push(Action::OpenPath(entry.path.clone()));
                ui.close_menu();
            }
            if entry.is_dir {
                if ui.button("New file here…").clicked() {
                    actions.push(Action::NewFileIn(entry.path.clone()));
                    ui.close_menu();
                }
                if ui.button("New folder here…").clicked() {
                    actions.push(Action::NewFolderIn(entry.path.clone()));
                    ui.close_menu();
                }
                if ui.button("Use as workspace").clicked() {
                    actions.push(Action::SetWorkspace(entry.path.clone()));
                    ui.close_menu();
                }
            }
            if !entry.is_dir && ui.button("Analyze with REA").clicked() {
                actions.push(Action::AnalyzePath(entry.path.clone()));
                ui.close_menu();
            }
            ui.separator();
            if ui.button("Rename…").clicked() {
                actions.push(Action::RenamePath(entry.path.clone()));
                ui.close_menu();
            }
            if ui
                .button(RichText::new("Delete…").color(pal.danger))
                .clicked()
            {
                actions.push(Action::DeletePath(entry.path.clone()));
                ui.close_menu();
            }
            if ui.button("Copy path").clicked() {
                actions.push(Action::CopyPath(entry.path.clone()));
                ui.close_menu();
            }
        });
    }
}

impl StudioApp {
    fn refresh_inspector(&mut self) {
        let Some(doc) = self.active_doc() else {
            self.inspector_cache = None;
            return;
        };
        let hash = runner::source_hash(&doc.text);
        if let Some(cache) = &self.inspector_cache {
            if cache.doc_id == doc.id && cache.hash == hash {
                return;
            }
        }
        let doc_id = doc.id;
        let symbols = inspector::outline(&doc.text);
        let variables = inspector::variables(&doc.text);
        self.inspector_cache = Some(InspectorCache {
            doc_id,
            hash,
            symbols,
            variables,
        });
    }

    fn draw_search(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        let pal = self.palette;
        self.ensure_scan();
        let query = self.sidebar_search.trim().to_string();
        let indexed = self.workspace_files.clone();
        if self.scan_pending {
            ui.horizontal(|ui| {
                ui.spinner();
                ui.label(
                    RichText::new("Indexing workspace…")
                        .size(10.5)
                        .color(pal.text_dim),
                );
            });
        }
        let Some((root, files)) = indexed else {
            ui.label(
                RichText::new("The workspace index is not ready yet.")
                    .size(10.5)
                    .color(pal.text_dim),
            );
            return;
        };
        let mut hits: Vec<(PathBuf, String, i32)> = files
            .iter()
            .filter_map(|path| {
                let rel = relative_display(&root, path);
                let score = fuzzy_score(&query, &rel)?;
                Some((path.clone(), rel, score))
            })
            .collect();
        if query.is_empty() {
            hits.truncate(80);
        } else {
            hits.sort_by(|a, b| b.2.cmp(&a.2).then_with(|| a.1.cmp(&b.1)));
            hits.truncate(80);
        }
        ui.label(
            RichText::new(format!("{} of {} files", hits.len(), files.len()))
                .size(10.0)
                .color(pal.text_dim),
        );
        ui.add_space(3.0);
        ScrollArea::vertical()
            .id_salt("search-results")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                for (path, rel, _) in hits {
                    let name = path
                        .file_name()
                        .map(|s| s.to_string_lossy().to_string())
                        .unwrap_or_else(|| rel.clone());
                    let resp = ui
                        .horizontal(|ui| {
                            let (rect, _) =
                                ui.allocate_exact_size(Vec2::splat(13.0), Sense::hover());
                            icons::paint(
                                ui.painter(),
                                Icon::File,
                                rect.center(),
                                12.0,
                                pal.text_dim,
                            );
                            let resp = ui.add(
                                Label::new(
                                    RichText::new(name).size(11.5).color(pal.text),
                                )
                                .sense(Sense::click()),
                            );
                            ui.label(
                                RichText::new(rel)
                                    .size(9.5)
                                    .color(pal.text_dim),
                            );
                            resp
                        })
                        .inner;
                    if resp.clicked() {
                        actions.push(Action::OpenPath(path));
                    }
                }
            });
    }

    fn draw_outline(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        let pal = self.palette;
        self.refresh_inspector();
        let symbols = self
            .inspector_cache
            .as_ref()
            .map(|c| c.symbols.clone())
            .unwrap_or_default();
        if symbols.is_empty() {
            ui.label(
                RichText::new("No symbols yet. Write a function, struct or impl.")
                    .size(10.5)
                    .color(pal.text_dim),
            );
            return;
        }
        ui.label(
            RichText::new(format!("{} symbols", symbols.len()))
                .size(10.0)
                .color(pal.text_dim),
        );
        ui.add_space(2.0);
        ScrollArea::vertical()
            .id_salt("outline-scroll")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                for symbol in symbols {
                    let color = match symbol.kind {
                        inspector::SymbolKind::Function => pal.success,
                        inspector::SymbolKind::Struct | inspector::SymbolKind::Enum => {
                            pal.accent
                        }
                        inspector::SymbolKind::Trait | inspector::SymbolKind::Impl => {
                            pal.warning
                        }
                        inspector::SymbolKind::Macro => pal.orange,
                        _ => pal.text_muted,
                    };
                    let indent = 3.0 + symbol.depth as f32 * 10.0;
                    let resp = ui
                        .horizontal(|ui| {
                            ui.add_space(indent);
                            ui.label(
                                RichText::new(symbol.kind.label())
                                    .size(9.5)
                                    .strong()
                                    .color(color),
                            );
                            let resp = ui.add(
                                Label::new(
                                    RichText::new(&symbol.name)
                                        .size(11.5)
                                        .color(pal.text),
                                )
                                .sense(Sense::click()),
                            );
                            ui.label(
                                RichText::new(symbol.line.to_string())
                                    .size(9.0)
                                    .color(pal.text_dim),
                            );
                            resp
                        })
                        .inner;
                    if resp.clicked() {
                        actions.push(Action::GotoLine(symbol.line));
                    }
                    if !symbol.detail.is_empty() {
                        ui.horizontal(|ui| {
                            ui.add_space(indent + 12.0);
                            ui.label(
                                RichText::new(fit_text(
                                    ui,
                                    &symbol.detail,
                                    &FontId::proportional(9.0),
                                    ui.available_width(),
                                ))
                                .size(9.0)
                                .color(pal.text_dim),
                            );
                        });
                    }
                }
            });
    }

    fn draw_variables(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        let pal = self.palette;
        self.refresh_inspector();
        let vars = self
            .inspector_cache
            .as_ref()
            .map(|c| c.variables.clone())
            .unwrap_or_default();
        if vars.is_empty() {
            ui.label(
                RichText::new("No variables found in this file.")
                    .size(10.5)
                    .color(pal.text_dim),
            );
            return;
        }
        ui.label(
            RichText::new(format!("{} variables", vars.len()))
                .size(10.0)
                .color(pal.text_dim),
        );
        ui.add_space(2.0);
        ScrollArea::vertical()
            .id_salt("variables-scroll")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                for var in vars {
                    let sig = var.signature();
                    let resp = Frame::none()
                        .fill(pal.card_bg)
                        .rounding(Rounding::same(5.0))
                        .inner_margin(Margin::symmetric(6.0, 4.0))
                        .show(ui, |ui| {
                            let resp = ui
                                .add(
                                    Label::new(
                                        RichText::new(&sig)
                                            .monospace()
                                            .size(10.5)
                                            .color(pal.text),
                                    )
                                    .sense(Sense::click()),
                                )
                                .on_hover_text(format!(
                                    "line {} · {} · {}",
                                    var.line,
                                    var.container,
                                    var.kind.label()
                                ));
                            if !var.value_preview.is_empty() {
                                ui.label(
                                    RichText::new(fit_text(
                                        ui,
                                        &var.value_preview,
                                        &FontId::monospace(9.5),
                                        ui.available_width(),
                                    ))
                                    .monospace()
                                    .size(9.5)
                                    .color(pal.success),
                                );
                            }
                            resp
                        })
                        .inner;
                    if resp.clicked() {
                        actions.push(Action::GotoLine(var.line));
                    }
                    ui.add_space(2.0);
                }
            });
    }

    fn draw_crates(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        let pal = self.palette;
        ui.label(
            RichText::new("Search crates.io and add a dependency to the open Cargo project.")
                .size(10.0)
                .color(pal.text_dim),
        );
        ui.add_space(4.0);
        ui.add(
            TextEdit::singleline(&mut self.crates.query)
                .id(Id::new("crate-query"))
                .hint_text("crate name, e.g. serde")
                .desired_width(f32::INFINITY),
        );
        ui.add_space(3.0);
        ui.horizontal(|ui| {
            let resp = widgets::primary_button(ui, Icon::Search, "Search crates.io", pal.orange);
            if resp.clicked() {
                actions.push(Action::SearchCrates);
            }
        });
        if let Some(message) = &self.crates.message {
            ui.add_space(3.0);
            ui.label(RichText::new(message).size(10.0).color(pal.text_muted));
        }
        if self.crates.busy {
            ui.horizontal(|ui| {
                ui.spinner();
                ui.label(
                    RichText::new("Talking to crates.io…")
                        .size(10.0)
                        .color(pal.text_dim),
                );
            });
        }
        let hits = self.crates.hits.clone();
        ui.add_space(4.0);
        ScrollArea::vertical()
            .id_salt("crate-results")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                for hit in hits {
                    Frame::none()
                        .fill(pal.card_bg)
                        .rounding(Rounding::same(6.0))
                        .inner_margin(Margin::symmetric(7.0, 5.0))
                        .show(ui, |ui| {
                            ui.horizontal(|ui| {
                                ui.label(
                                    RichText::new(&hit.name)
                                        .size(11.5)
                                        .strong()
                                        .color(pal.accent),
                                );
                                ui.label(
                                    RichText::new(&hit.version)
                                        .size(9.5)
                                        .color(pal.success),
                                );
                                ui.with_layout(
                                    Layout::right_to_left(Align::Center),
                                    |ui| {
                                        if ui
                                            .add(
                                                egui::Button::new(
                                                    RichText::new("Add")
                                                        .size(10.5),
                                                )
                                                .small(),
                                            )
                                            .clicked()
                                        {
                                            actions.push(Action::AddCrate(
                                                hit.name.clone(),
                                            ));
                                        }
                                    },
                                );
                            });
                            if !hit.description.is_empty() {
                                ui.label(
                                    RichText::new(fit_text(
                                        ui,
                                        &hit.description,
                                        &FontId::proportional(9.5),
                                        ui.available_width(),
                                    ))
                                    .size(9.5)
                                    .color(pal.text_dim),
                                );
                            }
                        });
                    ui.add_space(3.0);
                }
            });
    }

    fn draw_templates(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        let pal = self.palette;
        ui.horizontal(|ui| {
            if widgets::segment(ui, Icon::Sparkle, "Easy Blocks", self.templates_blocks_mode).clicked() {
                self.templates_blocks_mode = true;
            }
            if widgets::segment(ui, Icon::Templates, "Projects", !self.templates_blocks_mode).clicked() {
                self.templates_blocks_mode = false;
            }
        });
        ui.add_space(4.0);
        if self.templates_blocks_mode {
            ui.label(
                RichText::new("Zero coding needed: click any block to insert working RUNEX code, then press F5.")
                    .size(10.0)
                    .color(pal.text_dim),
            );
            ui.add_space(5.0);
            const BLOCKS: &[(&str, &str, &str)] = &[
                ("Print Message", "Show text or variables in the terminal", "say \"Hello! Welcome to RUNEX.\""),
                ("Ask the User", "Read text or a yes/no answer from keyboard", "name = ask(\"What is your name? \")\nsay \"Nice to meet you, {name}!\""),
                ("Decision (When / Otherwise)", "Run code only when a condition is true", "score = 85\nwhen score >= 80 and score <= 100 {\n    say \"Great score: {score}\"\n} otherwise {\n    say \"Keep trying!\"\n}"),
                ("One-Line Function", "Shorter than Python, compiled to native Rust", "fn sq(x) = x * x\nfn hi(who: text) = \"Hello {who}!\"\nsay \"{hi(\"RUNEX\")} 9^2 = {sq(9)}\""),
                ("Fast Loop (1..=10M)", "Compact range loop with K/M/B suffixes", "total = 0\nfor i 1..=10M {\n    total += i\n}\nsay \"Sum 1..10M = {total}\""),
                ("Repeat N Times", "Ultra-short repeat loop", "rep 3 {\n    say \"Fast native Rust!\"\n}"),
                ("Pipe Chain (|>)", "Filter, transform, sort & average in 1 line", "scores = [72, 95, 88, 64, 99]\ntop = scores |> where x >= 85 |> sort\nsay \"Top: {top} | Avg: {scores |> avg} | Max: {scores |> max}\""),
                ("Multi-Core CPU (par)", "Parallel OS threads in 3 lines", "par id in [1, 2, 3, 4] {\n    say \"Core task #{id} done\"\n}"),
                ("Dictionary / Map + JSON", "Store named fields and export real JSON in 1 line", "user = map { \"name\": \"Alex\", \"role\": \"creator\" }\nsay \"JSON: {json.from(user)}\""),
                ("Save & Read File", "Plain-English file writing and reading", "save \"workspace/note.txt\" with \"Saved by RUNEX!\"\nsay \"File says: {file.read(\"workspace/note.txt\")}\""),
                ("Safe Try / Catch", "Recover cleanly from errors without crashing", "try {\n    fail \"something went wrong\"\n} catch problem {\n    say \"Handled safely: {problem}\"\n}"),
                ("Use All CPU Cores", "Run tasks in parallel across real OS threads", "parallel for job in [1, 2, 3, 4] {\n    say \"Finished job #{job} on a real CPU thread\"\n}"),
                ("Start Local Web Server", "Serve JSON on 127.0.0.1:8088 with zero crates", "info = map { \"app\": \"RUNEX\", \"status\": \"online\" }\nsay \"Open http://127.0.0.1:8088 in your browser...\"\nreq = web.serve(8088, json.from(info))\nsay \"Served: {req}\""),
                ("Model + Methods", "Structured data model with clean methods", "model Note {\n    title: text,\n    views: int,\n}\non Note {\n    fn label(self) -> text {\n        return \"{self.title} ({self.views} views)\"\n    }\n}\nn = Note::new(\"RUNEX\", 1)\nsay n.label()"),
                ("Choice + Pattern Match", "Handle states safely with match", "choice State {\n    Idle,\n    Ready(text),\n}\ns = State::Ready(\"all systems go\")\nmatch s {\n    case State::Ready(msg) => say \"Ready: {msg}\"\n    default => say \"Waiting\"\n}"),
                ("Persistent Database (db)", "Save & query records on disk (zero setup)", "store = db.open(\"workspace/my_app.rxdb\")\nstore.set(\"users\", \"alex\", json.from(map { \"role\": \"admin\" }))\nsay \"Users: {store.count(\"users\")} | Alex: {store.get(\"users\", \"alex\")}\""),
                ("Native Desktop Window (ui)", "Open a real native OS desktop window", "ui.window(\"RUNEX Native App\", 440, 220, \"Built with pure RUNEX (Rust++) - zero browser!\")"),
                ("Unit Test Block", "Verify logic with test + assert", "test \"basic math\" {\n    assert 2 + 2 == 4\n    assert biggest([3, 9, 5]) == 9\n}"),
                ("Speed Benchmark", "Measure exact millisecond execution speed", "bench \"10 million count\" {\n    total = 0\n    count i from 1 to 10000000 {\n        total += i\n    }\n    say \"Total = {total}\"\n}"),
            ];
            ScrollArea::vertical()
                .id_salt("easy-blocks-list")
                .auto_shrink([false, false])
                .show(ui, |ui| {
                    for (title, desc, code) in BLOCKS {
                        Frame::none()
                            .fill(pal.card_bg)
                            .rounding(Rounding::same(7.0))
                            .stroke(Stroke::new(1.0_f32, pal.border_soft))
                            .inner_margin(Margin::symmetric(8.0, 6.0))
                            .show(ui, |ui| {
                                ui.horizontal(|ui| {
                                    ui.label(RichText::new(*title).size(11.0).strong().color(pal.text));
                                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                                        if ui
                                            .add(egui::Button::new(RichText::new("+ Insert").size(10.0)).small())
                                            .clicked()
                                        {
                                            actions.push(Action::InsertSnippet(code));
                                        }
                                    });
                                });
                                ui.label(RichText::new(*desc).size(9.5).color(pal.text_dim));
                            });
                        ui.add_space(4.0);
                    }
                });
            return;
        }
        ui.label(
            RichText::new("Scaffold a RUNEX script or a complete Cargo project.")
                .size(10.5)
                .color(pal.text_dim),
        );
        ui.add_space(5.0);
        ScrollArea::vertical()
            .id_salt("template-list")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                for kind in TemplateKind::ALL {
                    Frame::none()
                        .fill(pal.card_bg)
                        .rounding(Rounding::same(7.0))
                        .stroke(Stroke::new(1.0_f32, pal.border_soft))
                        .inner_margin(Margin::symmetric(8.0, 7.0))
                        .show(ui, |ui| {
                            ui.horizontal(|ui| {
                                ui.label(
                                    RichText::new(kind.label())
                                        .size(11.5)
                                        .strong()
                                        .color(pal.text),
                                );
                                ui.with_layout(
                                    Layout::right_to_left(Align::Center),
                                    |ui| {
                                        widgets::badge(
                                            ui,
                                            &format!(".{}", kind.extension()),
                                            pal.orange,
                                            pal.selected_bg,
                                        );
                                    },
                                );
                            });
                            ui.label(
                                RichText::new(kind.blurb())
                                    .size(9.5)
                                    .color(pal.text_dim),
                            );
                            ui.add_space(3.0);
                            if ui
                                .add(
                                    egui::Button::new(
                                        RichText::new(format!(
                                            "Create {}",
                                            kind.default_name()
                                        ))
                                        .size(10.0),
                                    )
                                    .small(),
                                )
                                .clicked()
                            {
                                actions.push(Action::NewProject(Some(kind)));
                            }
                        });
                    ui.add_space(4.0);
                }
            });
    }

    fn draw_rea_panel(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        let pal = self.palette;
        ui.horizontal(|ui| {
            if ui
                .add(
                    egui::Button::new(RichText::new("Analyze binary…").size(10.5)).small(),
                )
                .clicked()
            {
                actions.push(Action::AnalyzeBinary(None));
            }
            if self.rea.info.is_some()
                && ui
                    .add(
                        egui::Button::new(
                            RichText::new("Export report").size(10.5),
                        )
                        .small(),
                    )
                    .clicked()
            {
                actions.push(Action::ExportRea);
            }
        });
        ui.add_space(4.0);
        if self.rea.pending {
            ui.horizontal(|ui| {
                ui.spinner();
                ui.label(
                    RichText::new("Parsing headers, sections and entropy…")
                        .size(10.0)
                        .color(pal.text_dim),
                );
            });
            return;
        }
        if let Some(error) = &self.rea.error {
            ui.label(RichText::new(error).size(10.5).color(pal.danger));
            return;
        }
        let Some(info) = self.rea.info.clone() else {
            ui.label(
                RichText::new("Open a PE32+, ELF64 or Mach-O 64 binary to inspect it.")
                    .size(10.0)
                    .color(pal.text_dim),
            );
            return;
        };
        ScrollArea::vertical()
            .id_salt("rea-sidebar")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                Frame::none()
                    .fill(pal.card_bg)
                    .rounding(Rounding::same(7.0))
                    .inner_margin(Margin::symmetric(8.0, 7.0))
                    .show(ui, |ui| {
                        ui.horizontal(|ui| {
                            ui.label(
                                RichText::new(&info.file_name)
                                    .size(11.5)
                                    .strong()
                                    .color(pal.text),
                            );
                            ui.with_layout(
                                Layout::right_to_left(Align::Center),
                                |ui| {
                                    widgets::badge(
                                        ui,
                                        info.format.label(),
                                        pal.accent,
                                        pal.selected_bg,
                                    );
                                },
                            );
                        });
                        ui.label(
                            RichText::new(format!(
                                "{} · {} · {}",
                                info.arch,
                                info.format.label(),
                                widgets::pretty_bytes(info.size)
                            ))
                            .size(9.5)
                            .color(pal.text_dim),
                        );
                        ui.label(
                            RichText::new(format!(
                                "entry 0x{:X} · base 0x{:X}",
                                info.entry, info.image_base
                            ))
                            .size(9.5)
                            .color(pal.text_dim),
                        );
                        ui.label(
                            RichText::new(format!(
                                "entropy {:.3} bits/byte",
                                info.entropy
                            ))
                            .size(9.5)
                            .color(if info.entropy > 7.2 {
                                pal.warning
                            } else {
                                pal.success
                            }),
                        );
                    });
                ui.add_space(5.0);
                ui.label(
                    RichText::new(format!("SHA-256  {}", &info.sha256[..16.min(info.sha256.len())]))
                        .monospace()
                        .size(9.0)
                        .color(pal.text_dim),
                )
                .on_hover_text(&info.sha256);
                ui.add_space(6.0);
                ui.label(
                    RichText::new("Sections")
                        .size(10.0)
                        .strong()
                        .color(pal.text),
                );
                for section in info.sections.iter().take(12) {
                    ui.horizontal(|ui| {
                        ui.label(
                            RichText::new(fit_text(
                                ui,
                                &section.name,
                                &FontId::monospace(9.5),
                                82.0,
                            ))
                            .monospace()
                            .size(9.5)
                            .color(pal.text_muted),
                        );
                        let (bar, _) = ui.allocate_exact_size(
                            Vec2::new((ui.available_width() - 46.0).max(20.0), 6.0),
                            Sense::hover(),
                        );
                        ui.painter()
                            .rect_filled(bar, Rounding::same(3.0), pal.input_bg);
                        let ratio = (section.entropy / 8.0).clamp(0.0, 1.0);
                        let mut filled = bar;
                        filled.set_width(bar.width() * ratio);
                        ui.painter().rect_filled(
                            filled,
                            Rounding::same(3.0),
                            if section.entropy > 7.2 {
                                pal.warning
                            } else {
                                pal.accent
                            },
                        );
                        ui.label(
                            RichText::new(format!("{:.2}", section.entropy))
                                .size(9.0)
                                .color(pal.text_dim),
                        );
                    });
                }
                if info.sections.len() > 12 {
                    ui.label(
                        RichText::new(format!(
                            "… {} more sections in the Binary workbench",
                            info.sections.len() - 12
                        ))
                        .size(9.0)
                        .color(pal.text_dim),
                    );
                }
                ui.add_space(6.0);
                if ui
                    .add(
                        egui::Button::new(
                            RichText::new("Open full workbench").size(10.0),
                        )
                        .small(),
                    )
                    .clicked()
                {
                    actions.push(Action::ShowBinary);
                }
            });
    }

    fn draw_settings(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        let pal = self.palette;
        ScrollArea::vertical()
            .id_salt("settings-scroll")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                widgets::section_label(ui, "Theme");
                for theme in ThemeKind::ALL {
                    let p = theme.palette();
                    let selected = self.theme == theme;
                    let resp = Frame::none()
                        .fill(if selected { pal.selected_bg } else { pal.card_bg })
                        .rounding(Rounding::same(6.0))
                        .stroke(Stroke::new(
                            1.0_f32,
                            if selected { pal.accent } else { pal.border_soft },
                        ))
                        .inner_margin(Margin::symmetric(7.0, 5.0))
                        .show(ui, |ui| {
                            ui.horizontal(|ui| {
                                let (swatch, _) = ui
                                    .allocate_exact_size(Vec2::new(26.0, 16.0), Sense::hover());
                                ui.painter()
                                    .rect_filled(swatch, Rounding::same(4.0), p.app_bg);
                                let mut accent = swatch;
                                accent.set_width(8.0);
                                ui.painter().rect_filled(
                                    accent,
                                    Rounding::same(4.0),
                                    p.orange,
                                );
                                ui.label(
                                    RichText::new(theme.name())
                                        .size(11.0)
                                        .color(pal.text),
                                );
                                if selected {
                                    ui.with_layout(
                                        Layout::right_to_left(Align::Center),
                                        |ui| {
                                            let (check, _) = ui.allocate_exact_size(
                                                Vec2::splat(12.0),
                                                Sense::hover(),
                                            );
                                            icons::paint(
                                                ui.painter(),
                                                Icon::Check,
                                                check.center(),
                                                11.0,
                                                pal.success,
                                            );
                                        },
                                    );
                                }
                            });
                        })
                        .response;
                    if resp.interact(Sense::click()).clicked() {
                        actions.push(Action::Theme(theme));
                    }
                    ui.add_space(2.0);
                }
                ui.add_space(6.0);
                widgets::section_label(ui, "Editor");
                let mut font = self.font_size;
                if ui
                    .add(
                        egui::Slider::new(&mut font, 9.0..=22.0)
                            .text("font size")
                            .step_by(0.5),
                    )
                    .changed()
                {
                    self.font_size = font;
                }
                if ui
                    .add(
                        egui::Button::new(RichText::new("Reset to 13.5 px").size(10.0))
                            .small(),
                    )
                    .clicked()
                {
                    actions.push(Action::FontReset);
                }
                ui.checkbox(&mut self.follow_output, "Follow terminal output");
                ui.add_space(6.0);
                widgets::section_label(ui, "Workspace");
                ui.label(
                    RichText::new(self.workspace.display().to_string())
                        .size(9.5)
                        .color(pal.text_muted),
                );
                if ui
                    .add(
                        egui::Button::new(
                            RichText::new("Change folder…").size(10.0),
                        )
                        .small(),
                    )
                    .clicked()
                {
                    actions.push(Action::OpenFolder);
                }
                ui.add_space(6.0);
                widgets::section_label(ui, "Shared Build Cache");
                ui.label(
                    RichText::new(format!(
                        "{} used in ~/.nexus/rs-cache",
                        widgets::pretty_bytes(self.cache_bytes)
                    ))
                    .size(9.5)
                    .color(pal.text_muted),
                );
                ui.horizontal(|ui| {
                    if ui
                        .add(egui::Button::new(RichText::new("Clean cache").size(10.0)).small())
                        .clicked()
                    {
                        actions.push(Action::CleanCache);
                    }
                    if ui
                        .add(egui::Button::new(RichText::new("Open out/").size(10.0)).small())
                        .clicked()
                    {
                        actions.push(Action::OpenOutFolder);
                    }
                });
                ui.add_space(6.0);
                widgets::section_label(ui, "About");
                ui.label(
                    RichText::new(format!(
                        "RUNEX Studio v{} · native eframe/egui · GPU painted",
                        env!("CARGO_PKG_VERSION")
                    ))
                    .size(9.5)
                    .color(pal.text_dim),
                );
                ui.horizontal(|ui| {
                    if ui
                        .add(
                            egui::Button::new(
                                RichText::new("Shortcuts").size(10.0),
                            )
                            .small(),
                        )
                        .clicked()
                    {
                        actions.push(Action::Shortcuts);
                    }
                    if ui
                        .add(
                            egui::Button::new(
                                RichText::new("About RUNEX Studio").size(10.0),
                            )
                            .small(),
                        )
                        .clicked()
                    {
                        actions.push(Action::About);
                    }
                });
            });
    }
}

impl StudioApp {
    // -- central editor -----------------------------------------------------

    fn draw_central(&mut self, ctx: &egui::Context) {
        let pal = self.palette;
        egui::CentralPanel::default()
            .frame(Frame::none().fill(pal.editor_bg))
            .show(ctx, |ui| {
                if self.docs.is_empty() {
                    self.draw_welcome(ui);
                } else {
                    let active = self.active.min(self.docs.len() - 1);
                    let font = self.font_size;
                    let stats = editor::show(ui, &mut self.docs[active], &pal, font);
                    if stats.changed {
                        self.inspector_cache = None;
                    }
                }
            });
    }

    fn draw_welcome(&mut self, ui: &mut Ui) {
        let pal = self.palette;
        let mut actions: Vec<Action> = Vec::new();
        ScrollArea::vertical()
            .id_salt("runex-welcome-scroll")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                let avail = ui.available_width();
                let card_w = 760.0_f32.min((avail - 48.0).max(320.0));
                let inner_w = (card_w - 40.0).max(280.0);
                ui.add_space(24.0);
                ui.vertical_centered(|ui| {
                    let (rect, _) =
                        ui.allocate_exact_size(Vec2::splat(104.0), Sense::hover());
                    logo::paint_logo(ui.painter(), rect);
                    ui.add_space(14.0);
                    ui.label(
                        RichText::new("RUNEX Studio")
                            .size(30.0)
                            .strong()
                            .color(pal.text),
                    );
                    ui.label(
                        RichText::new("Native Rust++ workbench for RUNEX and Rust")
                            .size(13.0)
                            .color(pal.text_muted),
                    );
                    ui.add_space(6.0);
                    ui.label(
                        RichText::new(format!("Workspace · {}", self.workspace.display()))
                            .size(10.5)
                            .color(pal.text_dim),
                    );
                    ui.add_space(18.0);
                    Frame::none()
                        .fill(pal.card_bg)
                        .rounding(Rounding::same(10.0))
                        .stroke(Stroke::new(1.0_f32, pal.border_soft))
                        .inner_margin(Margin::symmetric(20.0, 16.0))
                        .show(ui, |ui| {
                            ui.set_min_width(inner_w);
                            ui.set_max_width(inner_w);
                            ui.label(
                                RichText::new("Start")
                                    .size(11.0)
                                    .strong()
                                    .color(pal.orange),
                            );
                            ui.add_space(7.0);
                            ui.horizontal_wrapped(|ui| {
                                if widgets::primary_button(
                                    ui,
                                    Icon::Sparkle,
                                    "Zero-Code Tour",
                                    pal.orange,
                                )
                                .clicked()
                                {
                                    actions.push(Action::OpenZeroCodeTour);
                                }
                                if widgets::icon_button(
                                    ui,
                                    Icon::NewFile,
                                    "New RUNEX file",
                                    None,
                                    true,
                                )
                                .clicked()
                                {
                                    actions.push(Action::NewFile);
                                }
                                if widgets::icon_button(
                                    ui,
                                    Icon::OpenFolder,
                                    "Open file…",
                                    None,
                                    true,
                                )
                                .clicked()
                                {
                                    actions.push(Action::OpenFile);
                                }
                                if widgets::icon_button(
                                    ui,
                                    Icon::Templates,
                                    "New project…",
                                    None,
                                    true,
                                )
                                .clicked()
                                {
                                    actions.push(Action::NewProject(None));
                                }
                                if widgets::icon_button(
                                    ui,
                                    Icon::FolderOpen,
                                    "Open folder…",
                                    None,
                                    true,
                                )
                                .clicked()
                                {
                                    actions.push(Action::OpenFolder);
                                }
                            });
                            ui.add_space(14.0);
                            ui.separator();
                            ui.add_space(10.0);
                            ui.label(
                                RichText::new("Quick keys")
                                    .size(11.0)
                                    .strong()
                                    .color(pal.text),
                            );
                            ui.add_space(5.0);
                            for (keys, what) in [
                                ("Ctrl+Shift+P", "Command palette"),
                                ("Ctrl+P", "Quick open a file"),
                                ("F5", "Run the active file or project"),
                                ("Ctrl+B", "Build without running"),
                                ("Ctrl+Shift+K", "Rust + LLVM assembly"),
                                ("Ctrl+Shift+M", "Plain-English problems"),
                            ] {
                                ui.horizontal_wrapped(|ui| {
                                    widgets::badge(ui, keys, pal.text, pal.input_bg);
                                    ui.label(
                                        RichText::new(what)
                                            .size(10.5)
                                            .color(pal.text_dim),
                                    );
                                });
                                ui.add_space(2.0);
                            }
                        });
                    ui.add_space(12.0);
                    ui.label(
                        RichText::new(
                            "Everything is drawn by Rust on the GPU: no WebView, no browser, no Electron.",
                        )
                        .size(10.0)
                        .color(pal.text_dim),
                    );
                    ui.add_space(18.0);
                });
            });
        self.pending_actions.extend(actions);
    }

    // -- workbench ----------------------------------------------------------

    fn draw_workbench(&mut self, ctx: &egui::Context) {
        if !self.workbench_visible {
            return;
        }
        let pal = self.palette;
        let running = self.running_label();
        let screen_h = ctx.screen_rect().height();
        let max_h = widgets::workbench_max_height(screen_h);
        let height = if self.workbench_max {
            max_h
        } else {
            widgets::clamp_workbench_height(self.workbench_h, screen_h)
        };
        if !self.workbench_max {
            self.workbench_h = height;
        }
        let mut actions: Vec<Action> = Vec::new();
        egui::TopBottomPanel::bottom("runex-workbench")
            .exact_height(height)
            .frame(
                Frame::none()
                    .fill(pal.terminal_bg)
                    .inner_margin(Margin::symmetric(10.0, 0.0)),
            )
            .show(ctx, |ui| {
                let (handle, _) = ui.allocate_exact_size(
                    Vec2::new(ui.available_width(), 10.0),
                    Sense::hover(),
                );
                let response = ui.interact(
                    handle,
                    Id::new("runex-wb-resize"),
                    Sense::click_and_drag(),
                );
                let active_drag = response.hovered() || response.dragged();
                ui.painter().line_segment(
                    [
                        Pos2::new(handle.left(), handle.top() + 1.0),
                        Pos2::new(handle.right(), handle.top() + 1.0),
                    ],
                    Stroke::new(1.0_f32, if active_drag { pal.accent } else { pal.border }),
                );
                ui.painter().rect_filled(
                    Rect::from_center_size(
                        handle.center(),
                        Vec2::new(if active_drag { 84.0 } else { 52.0 }, if active_drag { 3.5 } else { 2.5 }),
                    ),
                    Rounding::same(2.0),
                    if active_drag { pal.accent } else { pal.text_dim },
                );
                if active_drag {
                    ui.ctx().set_cursor_icon(egui::CursorIcon::ResizeVertical);
                }
                if response.dragged() {
                    if let Some(pos) = ctx.pointer_interact_pos() {
                        let bottom = ctx.screen_rect().bottom() - widgets::STATUS_HEIGHT;
                        let desired = bottom - pos.y + 5.0;
                        self.workbench_max = false;
                        self.workbench_h = widgets::clamp_workbench_height(desired, screen_h);
                    }
                    ctx.request_repaint();
                }
                if response.double_clicked() {
                    self.workbench_max = false;
                    self.workbench_h = widgets::WORKBENCH_DEFAULT;
                }
                let header_h = 27.0;
                ui.allocate_ui_with_layout(
                    Vec2::new(ui.available_width(), header_h),
                    Layout::left_to_right(Align::Center),
                    |ui| {
                        ui.spacing_mut().item_spacing.x = 3.0;
                        for tab in [
                            BenchTab::Terminal,
                            BenchTab::Debug,
                            BenchTab::Problems,
                            BenchTab::Asm,
                            BenchTab::Binary,
                        ] {
                            let count = match tab {
                                BenchTab::Problems => self.doctor.entries.len(),
                                BenchTab::Asm => {
                                    if self.asm_text.is_empty() {
                                        0
                                    } else {
                                        1
                                    }
                                }
                                _ => 0,
                            };
                            let label = if count > 0 {
                                format!("{} {}", tab.title(), count)
                            } else {
                                tab.title().to_string()
                            };
                            if widgets::segment(
                                ui,
                                tab.icon(),
                                &label,
                                self.bench_tab == tab,
                            )
                            .clicked()
                            {
                                self.bench_tab = tab;
                            }
                        }
                        ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                            if ui
                                .add(egui::Button::new(RichText::new(if self.workbench_max { "Restore" } else { "Max" }).size(10.0)).small())
                                .on_hover_text("Maximize / restore panel")
                                .clicked()
                            {
                                self.workbench_max = !self.workbench_max;
                            }
                            let stop = widgets::icon_button(
                                ui,
                                Icon::Stop,
                                "Stop",
                                Some(pal.danger),
                                running.is_some(),
                            );
                            if stop.clicked() {
                                actions.push(Action::StopJob);
                            }
                            stop.on_hover_text("Stop the running job");
                            let clear = widgets::icon_button(
                                ui,
                                Icon::Trash,
                                "Clear",
                                None,
                                true,
                            );
                            if clear.clicked() {
                                actions.push(Action::ClearOutput);
                            }
                            clear.on_hover_text("Clear the terminal");
                            let follow = ui.checkbox(
                                &mut self.follow_output,
                                RichText::new("Follow").size(10.0),
                            );
                            follow.on_hover_text("Scroll to the newest output");
                            ui.separator();
                            if let Some(label) = &running {
                                ui.spinner();
                                ui.label(
                                    RichText::new(fit_text(
                                        ui,
                                        label,
                                        &FontId::proportional(10.0),
                                        170.0,
                                    ))
                                    .size(10.0)
                                    .color(pal.orange),
                                );
                            } else {
                                if let Some(bytes) = self.last_bin_size {
                                    widgets::badge(ui, &widgets::pretty_bytes(bytes), pal.success, pal.card_bg);
                                }
                                if let Some((ms, is_cached)) = self.last_compile {
                                    let lbl = if is_cached { "0 ms cached".to_string() } else { widgets::pretty_ms(ms) };
                                    widgets::badge(ui, &lbl, pal.warning, pal.card_bg);
                                }
                                ui.label(
                                    RichText::new("idle")
                                        .size(10.0)
                                        .color(pal.text_dim),
                                );
                            }
                        });
                    },
                );
                ui.separator();
                match self.bench_tab {
                    BenchTab::Terminal => self.draw_terminal(ui, running.is_some()),
                    BenchTab::Debug => self.draw_debug_bench(ui, &mut actions),
                    BenchTab::Problems => self.draw_problems(ui),
                    BenchTab::Asm => self.draw_asm(ui, &mut actions),
                    BenchTab::Binary => self.draw_binary_bench(ui, &mut actions),
                }
            });
        self.pending_actions.extend(actions);
    }

    fn draw_terminal(&mut self, ui: &mut Ui, running: bool) {
        let pal = self.palette;
        let follow = self.follow_output;
        let output_h = (ui.available_height() - 34.0).max(34.0);
        ui.allocate_ui_with_layout(
            Vec2::new(ui.available_width(), output_h),
            Layout::top_down(Align::Min),
            |ui| {
                ScrollArea::both()
                    .id_salt("terminal-scroll")
                    .stick_to_bottom(follow)
                    .auto_shrink([false, false])
                    .show(ui, |ui| {
                        ui.spacing_mut().item_spacing.y = 0.0;
                        for line in &self.output {
                            ui.horizontal(|ui| {
                                ui.spacing_mut().item_spacing.x = 0.0;
                                ui.add(
                                    Label::new(
                                        RichText::new(&line.text)
                                            .monospace()
                                            .size(11.0)
                                            .color(line.kind.color(&pal)),
                                    )
                                    .selectable(true),
                                );
                            });
                        }
                        if self.output.is_empty() {
                            ui.label(
                                RichText::new(
                                    "Terminal is empty. Press F5 to run, or type a shell command below.",
                                )
                                .size(11.0)
                                .color(pal.text_dim),
                            );
                        }
                    });
            },
        );
        let mut submit = false;
        Frame::none()
            .fill(pal.input_bg)
            .rounding(Rounding::same(6.0))
            .stroke(Stroke::new(1.0_f32, pal.border_soft))
            .inner_margin(Margin::symmetric(8.0, 3.0))
            .show(ui, |ui| {
                ui.horizontal_centered(|ui| {
                    ui.label(
                        RichText::new("›")
                            .monospace()
                            .size(14.0)
                            .strong()
                            .color(pal.orange),
                    );
                    let hint = if running {
                        "stdin to the running program · prefix ! for a shell command"
                    } else {
                        "shell command · or run a file with F5"
                    };
                    let response = ui.add(
                        TextEdit::singleline(&mut self.terminal_input)
                            .id(Id::new("runex-terminal-input"))
                            .hint_text(hint)
                            .font(FontId::monospace(11.5))
                            .desired_width((ui.available_width() - 118.0).max(120.0)),
                    );
                    if response.has_focus() {
                        let up = ui.input_mut(|i| {
                            i.consume_key(Modifiers::CTRL, Key::ArrowUp)
                        });
                        let down = ui.input_mut(|i| {
                            i.consume_key(Modifiers::CTRL, Key::ArrowDown)
                        });
                        if up || down {
                            if self.terminal_history.is_empty() {
                                self.terminal_history_index = None;
                            } else {
                                let index = match (self.terminal_history_index, up) {
                                    (None, true) => Some(self.terminal_history.len() - 1),
                                    (Some(0), true) => Some(0),
                                    (Some(i), true) => Some(i - 1),
                                    (Some(i), false) => {
                                        if i + 1 < self.terminal_history.len() {
                                            Some(i + 1)
                                        } else {
                                            None
                                        }
                                    }
                                    (None, false) => None,
                                };
                                self.terminal_history_index = index;
                                self.terminal_input = index
                                    .map(|i| self.terminal_history[i].clone())
                                    .unwrap_or_default();
                            }
                        }
                        let enter = ui.input_mut(|i| {
                            i.consume_key(Modifiers::NONE, Key::Enter)
                        });
                        if enter {
                            submit = true;
                            response.request_focus();
                        }
                    }
                    if ui
                        .add(
                            egui::Button::new(
                                RichText::new("Send").size(10.5),
                            )
                            .small(),
                        )
                        .clicked()
                    {
                        submit = true;
                    }
                    if running
                        && ui
                            .add(
                                egui::Button::new(
                                    RichText::new("Stop").size(10.5),
                                )
                                .small(),
                            )
                            .clicked()
                    {
                        self.pending_actions.push(Action::StopJob);
                    }
                });
            });
        if submit && !self.terminal_input.trim().is_empty() {
            self.pending_actions.push(Action::SendTerminal);
        }
    }
}

impl StudioApp {
    // -- live debugger workbench --------------------------------------------

    fn draw_debug_bench(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        let pal = self.palette;
        let paused = self.debug_paused_line;
        ui.horizontal(|ui| {
            if widgets::icon_button(ui, Icon::Cpu, "Debug (Shift+F5)", Some(pal.orange), !self.is_running()).clicked() {
                actions.push(Action::DebugRun);
            }
            if widgets::icon_button(ui, Icon::Run, "Continue (F5)", Some(pal.success), paused.is_some()).clicked() {
                actions.push(Action::DebugContinue);
            }
            if widgets::icon_button(ui, Icon::ChevronRight, "Step (F10)", Some(pal.accent), paused.is_some()).clicked() {
                actions.push(Action::DebugStep);
            }
            if ui.add(egui::Button::new(RichText::new("Breakpoint (F9)").size(10.0)).small()).clicked() {
                actions.push(Action::ToggleBreakpoint);
            }
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if let Some(ln) = paused {
                    widgets::badge(ui, &format!("PAUSED L{ln}"), pal.warning, pal.card_bg);
                } else if self.debug_active {
                    widgets::badge(ui, "DEBUG RUNNING", pal.accent, pal.card_bg);
                } else {
                    ui.label(RichText::new("Click any line number in the gutter or press F9 to set breakpoints").size(9.5).color(pal.text_dim));
                }
            });
        });
        ui.add_space(4.0);
        let bps: Vec<usize> = self.active_doc().map(|d| d.breakpoints.iter().copied().collect()).unwrap_or_default();
        ui.columns(2, |cols| {
            cols[0].label(RichText::new(format!("Live Runtime Variables ({})", self.debug_vars.len())).size(10.5).strong().color(pal.text));
            ScrollArea::vertical().id_salt("dbg-vars-scroll").auto_shrink([false, false]).show(&mut cols[0], |ui| {
                if self.debug_vars.is_empty() {
                    ui.label(RichText::new("Press Shift+F5 (or Debug) to inspect live values as your program runs.").size(10.0).color(pal.text_dim));
                } else {
                    egui::Grid::new("dbg-vars-grid").striped(true).spacing([12.0, 3.0]).show(ui, |ui| {
                        ui.label(RichText::new("Name").size(9.5).color(pal.text_dim));
                        ui.label(RichText::new("Line").size(9.5).color(pal.text_dim));
                        ui.label(RichText::new("Live Value").size(9.5).color(pal.text_dim));
                        ui.end_row();
                        for (name, (ln, val)) in &self.debug_vars {
                            if ui.add(Label::new(RichText::new(name).monospace().size(10.5).color(pal.accent)).sense(Sense::click())).clicked() {
                                actions.push(Action::GotoLine(*ln));
                            }
                            ui.label(RichText::new(format!("L{ln}")).monospace().size(9.5).color(pal.text_dim));
                            ui.label(RichText::new(val).monospace().size(10.5).color(pal.success));
                            ui.end_row();
                        }
                    });
                }
            });

            cols[1].horizontal_wrapped(|ui| {
                ui.label(RichText::new("Breakpoints:").size(10.5).strong().color(pal.text));
                if bps.is_empty() {
                    ui.label(RichText::new("none").size(10.0).color(pal.text_dim));
                } else {
                    for ln in &bps {
                        if ui.add(egui::Button::new(RichText::new(format!("L{ln}")).size(9.5).color(pal.danger)).small()).clicked() {
                            actions.push(Action::GotoLine(*ln));
                        }
                    }
                }
            });
            cols[1].label(RichText::new(format!("Execution Trace ({})", self.debug_trace.len())).size(10.0).color(pal.text_muted));
            ScrollArea::vertical().id_salt("dbg-trace-scroll").stick_to_bottom(true).auto_shrink([false, false]).show(&mut cols[1], |ui| {
                for (ln, name, val) in self.debug_trace.iter().rev().take(60).rev() {
                    ui.label(RichText::new(format!("L{ln:<3}  {name} = {val}")).monospace().size(9.5).color(pal.text_muted));
                }
            });
        });
    }

    // -- problems -----------------------------------------------------------

    fn draw_problems(&mut self, ui: &mut Ui) {
        let pal = self.palette;
        let entries = self.doctor.entries.clone();
        let doc = self.problems_doc.clone();
        ui.horizontal(|ui| {
            let errors = self.doctor.errors();
            let warnings = self.doctor.warnings();
            ui.label(
                RichText::new(format!(
                    "{} error{} · {} warning{}",
                    errors,
                    if errors == 1 { "" } else { "s" },
                    warnings,
                    if warnings == 1 { "" } else { "s" }
                ))
                .size(10.5)
                .color(if errors > 0 { pal.danger } else { pal.success }),
            );
            if let Some(doc) = &doc {
                ui.label(
                    RichText::new(format!("· {}", doc.display()))
                        .size(9.5)
                        .color(pal.text_dim),
                );
            }
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if ui
                    .add(
                        egui::Button::new(
                            RichText::new("Clear").size(10.0),
                        )
                        .small(),
                    )
                    .clicked()
                {
                    self.doctor = DoctorReport::default();
                    self.problems_doc = None;
                }
            });
        });
        ui.add_space(3.0);
        if entries.is_empty() {
            ui.vertical_centered(|ui| {
                ui.add_space(10.0);
                ui.label(
                    RichText::new("No problems. Build or run a file to fill this panel.")
                        .size(11.0)
                        .color(pal.text_dim),
                );
            });
            return;
        }
        ScrollArea::vertical()
            .id_salt("problems-scroll")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                for (index, entry) in entries.iter().enumerate() {
                    let severity = entry.severity();
                    let color = match severity {
                        Severity::Error => pal.danger,
                        Severity::Warning => pal.warning,
                        Severity::Help => pal.accent,
                        _ => pal.text_dim,
                    };
                    Frame::none()
                        .fill(pal.card_bg)
                        .rounding(Rounding::same(7.0))
                        .stroke(Stroke::new(1.0_f32, pal.border_soft))
                        .inner_margin(Margin::symmetric(9.0, 6.0))
                        .show(ui, |ui| {
                            ui.horizontal(|ui| {
                                let (icon_rect, _) = ui
                                    .allocate_exact_size(Vec2::splat(13.0), Sense::hover());
                                icons::paint(
                                    ui.painter(),
                                    match severity {
                                        Severity::Error => Icon::Error,
                                        Severity::Warning => Icon::Warning,
                                        _ => Icon::Info,
                                    },
                                    icon_rect.center(),
                                    12.0,
                                    color,
                                );
                                let title = ui.add(
                                    Label::new(
                                        RichText::new(&entry.title)
                                            .size(11.5)
                                            .strong()
                                            .color(color),
                                    )
                                    .sense(Sense::click()),
                                );
                                if title.clicked() {
                                    ui.ctx().memory_mut(|m| {
                                        m.data.insert_temp(
                                            Id::new("runex-jump"),
                                            index,
                                        )
                                    });
                                    self.pending_actions
                                        .push(Action::JumpProblem(index));
                                }
                                ui.with_layout(
                                    Layout::right_to_left(Align::Center),
                                    |ui| {
                                        if ui
                                            .add(
                                                egui::Button::new(
                                                    RichText::new("Open")
                                                        .size(9.5),
                                                )
                                                .small(),
                                            )
                                            .clicked()
                                        {
                                            self.pending_actions.push(
                                                Action::JumpProblem(index),
                                            );
                                        }
                                        if ui
                                            .add(
                                                egui::Button::new(
                                                    RichText::new("Copy")
                                                        .size(9.5),
                                                )
                                                .small(),
                                            )
                                            .clicked()
                                        {
                                            ui.ctx().copy_text(entry.raw.clone());
                                        }
                                    },
                                );
                            });
                            ui.label(
                                RichText::new(entry.location())
                                    .size(9.5)
                                    .color(pal.text_dim),
                            );
                            if let Some(line) = &entry.source_line {
                                ui.label(
                                    RichText::new(fit_text(
                                        ui,
                                        line,
                                        &FontId::monospace(9.5),
                                        ui.available_width(),
                                    ))
                                    .monospace()
                                    .size(9.5)
                                    .color(pal.text_muted),
                                );
                            }
                            if !entry.body.is_empty() {
                                ui.add_space(2.0);
                                ui.label(
                                    RichText::new(&entry.body)
                                        .size(10.5)
                                        .color(pal.text_muted),
                                );
                            }
                            if !entry.fix.is_empty() {
                                ui.add_space(2.0);
                                ui.label(
                                    RichText::new(format!("Fix  {}", entry.fix))
                                        .size(10.5)
                                        .color(pal.success),
                                );
                            }
                            if !entry.raw.is_empty() {
                                ui.collapsing(
                                    RichText::new("Compiler output")
                                        .size(9.5)
                                        .color(pal.text_dim),
                                    |ui| {
                                        ScrollArea::vertical()
                                            .id_salt(("raw", index))
                                            .max_height(110.0)
                                            .auto_shrink([false, false])
                                            .show(ui, |ui| {
                                                ui.add(
                                                    Label::new(
                                                        RichText::new(&entry.raw)
                                                            .monospace()
                                                            .size(9.0)
                                                            .color(pal.text_dim),
                                                    )
                                                    .selectable(true),
                                                );
                                            });
                                    },
                                );
                            }
                        });
                    ui.add_space(4.0);
                }
            });
    }

    // -- ASM split view -----------------------------------------------------

    fn draw_asm(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        let pal = self.palette;
        ui.horizontal(|ui| {
            ui.label(
                RichText::new("Transpiled Rust and LLVM assembly for the active RUNEX file")
                    .size(10.0)
                    .color(pal.text_dim),
            );
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if ui
                    .add(
                        egui::Button::new(
                            RichText::new("Refresh").size(10.0),
                        )
                        .small(),
                    )
                    .clicked()
                {
                    actions.push(Action::EmitAsm);
                }
                if !self.asm_rust.is_empty()
                    && ui
                        .add(
                            egui::Button::new(
                                RichText::new("Copy Rust").size(10.0),
                            )
                            .small(),
                        )
                        .clicked()
                {
                    ui.ctx().copy_text(self.asm_rust.clone());
                }
                if !self.asm_text.is_empty()
                    && ui
                        .add(
                            egui::Button::new(
                                RichText::new("Copy ASM").size(10.0),
                            )
                            .small(),
                        )
                        .clicked()
                {
                    ui.ctx().copy_text(self.asm_text.clone());
                }
            });
        });
        if let Some(error) = &self.asm_error {
            ui.label(RichText::new(error).size(10.5).color(pal.danger));
            return;
        }
        if self.asm_text.is_empty() {
            ui.vertical_centered(|ui| {
                ui.add_space(14.0);
                ui.label(
                    RichText::new(
                        "Press Ctrl+Shift+K or click Emit on a .rx file to build the Rust and LLVM view.",
                    )
                    .size(10.5)
                    .color(pal.text_dim),
                );
                if widgets::primary_button(
                    ui,
                    Icon::Asm,
                    "Emit Rust + ASM",
                    pal.orange,
                )
                .clicked()
                {
                    actions.push(Action::EmitAsm);
                }
            });
            return;
        }
        ui.add_space(3.0);
        let height = ui.available_height();
        ui.columns(2, |cols| {
            asm_pane(
                &mut cols[0],
                "Generated Rust",
                &self.asm_rust,
                &pal,
                "asm-rust",
                height,
            );
            asm_pane(
                &mut cols[1],
                "LLVM assembly",
                &self.asm_text,
                &pal,
                "asm-llvm",
                height,
            );
        });
    }

    // -- binary workbench ---------------------------------------------------

    fn draw_binary_bench(&mut self, ui: &mut Ui, actions: &mut Vec<Action>) {
        let pal = self.palette;
        ui.horizontal(|ui| {
            if ui
                .add(
                    egui::Button::new(
                        RichText::new("Analyze binary…").size(10.0),
                    )
                    .small(),
                )
                .clicked()
            {
                actions.push(Action::AnalyzeBinary(None));
            }
            if let Some(path) = &self.last_export {
                if ui
                    .add(
                        egui::Button::new(
                            RichText::new("Analyze last export").size(10.0),
                        )
                        .small(),
                    )
                    .clicked()
                {
                    actions.push(Action::AnalyzePath(path.clone()));
                }
            }
            if self.rea.info.is_some()
                && ui
                    .add(
                        egui::Button::new(
                            RichText::new("Export REA report").size(10.0),
                        )
                        .small(),
                    )
                    .clicked()
            {
                actions.push(Action::ExportRea);
            }
            ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                if self.rea.pending {
                    ui.spinner();
                }
            });
        });
        if let Some(error) = &self.rea.error {
            ui.label(RichText::new(error).size(10.5).color(pal.danger));
        }
        let Some(info) = self.rea.info.clone() else {
            if self.rea.pending {
                ui.label(
                    RichText::new("Parsing binary headers and sections…")
                        .size(10.5)
                        .color(pal.text_dim),
                );
            } else if self.rea.error.is_none() {
                ui.vertical_centered(|ui| {
                    ui.add_space(10.0);
                    ui.label(
                        RichText::new(
                            "REA inspects PE32+, ELF64 and Mach-O 64: headers, sections, entropy, SHA-256, strings and hex.",
                        )
                        .size(10.5)
                        .color(pal.text_dim),
                    );
                });
            }
            return;
        };
        ui.add_space(3.0);
        ScrollArea::vertical()
            .id_salt("rea-workbench")
            .auto_shrink([false, false])
            .show(ui, |ui| {
                Frame::none()
                    .fill(pal.card_bg)
                    .rounding(Rounding::same(7.0))
                    .stroke(Stroke::new(1.0_f32, pal.border_soft))
                    .inner_margin(Margin::symmetric(10.0, 7.0))
                    .show(ui, |ui| {
                        ui.horizontal_wrapped(|ui| {
                            widgets::badge(
                                ui,
                                info.format.label(),
                                pal.orange,
                                pal.selected_bg,
                            );
                            widgets::badge(
                                ui,
                                &info.arch,
                                pal.accent,
                                pal.selected_bg,
                            );
                            widgets::badge(
                                ui,
                                &widgets::pretty_bytes(info.size),
                                pal.text,
                                pal.input_bg,
                            );
                            widgets::badge(
                                ui,
                                &format!("entropy {:.3}", info.entropy),
                                if info.entropy > 7.2 {
                                    pal.warning
                                } else {
                                    pal.success
                                },
                                pal.input_bg,
                            );
                            widgets::badge(
                                ui,
                                &format!("{} sections", info.sections.len()),
                                pal.text_muted,
                                pal.input_bg,
                            );
                        });
                        ui.add_space(4.0);
                        ui.horizontal(|ui| {
                            ui.label(
                                RichText::new(&info.file_name)
                                    .size(11.5)
                                    .strong()
                                    .color(pal.text),
                            );
                            ui.label(
                                RichText::new(format!(
                                    "entry 0x{:X} · image base 0x{:X}",
                                    info.entry, info.image_base
                                ))
                                .size(9.5)
                                .color(pal.text_dim),
                            );
                        });
                        ui.horizontal(|ui| {
                            ui.label(
                                RichText::new("SHA-256")
                                    .size(9.5)
                                    .color(pal.text_dim),
                            );
                            ui.add(
                                Label::new(
                                    RichText::new(&info.sha256)
                                        .monospace()
                                        .size(9.0)
                                        .color(pal.text_muted),
                                )
                                .selectable(true),
                            );
                            if ui
                                .add(
                                    egui::Button::new(
                                        RichText::new("Copy").size(9.0),
                                    )
                                    .small(),
                                )
                                .clicked()
                            {
                                ui.ctx().copy_text(info.sha256.clone());
                            }
                        });
                    });
                ui.add_space(6.0);
                ui.label(
                    RichText::new("Sections")
                        .size(10.5)
                        .strong()
                        .color(pal.text),
                );
                egui::Grid::new("rea-section-grid")
                    .striped(true)
                    .spacing([10.0, 3.0])
                    .show(ui, |ui| {
                        for heading in [
                            "name", "address", "size", "entropy", "flags",
                        ] {
                            ui.label(
                                RichText::new(heading)
                                    .size(9.0)
                                    .color(pal.text_dim),
                            );
                        }
                        ui.end_row();
                        for section in &info.sections {
                            ui.label(
                                RichText::new(fit_text(
                                    ui,
                                    &section.name,
                                    &FontId::monospace(9.5),
                                    100.0,
                                ))
                                .monospace()
                                .size(9.5)
                                .color(pal.text_muted),
                            );
                            ui.label(
                                RichText::new(format!("0x{:X}", section.address))
                                    .monospace()
                                    .size(9.5)
                                    .color(pal.text_dim),
                            );
                            ui.label(
                                RichText::new(widgets::pretty_bytes(section.size))
                                    .size(9.5)
                                    .color(pal.text_dim),
                            );
                            let (bar, _) = ui.allocate_exact_size(
                                Vec2::new(74.0, 7.0),
                                Sense::hover(),
                            );
                            ui.painter().rect_filled(
                                bar,
                                Rounding::same(3.0),
                                pal.input_bg,
                            );
                            let mut fill = bar;
                            fill.set_width(
                                bar.width()
                                    * (section.entropy / 8.0).clamp(0.0, 1.0),
                            );
                            ui.painter().rect_filled(
                                fill,
                                Rounding::same(3.0),
                                if section.entropy > 7.2 {
                                    pal.warning
                                } else {
                                    pal.accent
                                },
                            );
                            ui.label(
                                RichText::new(fit_text(
                                    ui,
                                    &section.flags,
                                    &FontId::proportional(9.0),
                                    220.0,
                                ))
                                .size(9.0)
                                .color(pal.text_dim),
                            );
                            ui.end_row();
                        }
                    });
                ui.add_space(8.0);
                ui.label(
                    RichText::new(format!(
                        "Strings · {} found",
                        info.string_count()
                    ))
                    .size(10.5)
                    .strong()
                    .color(pal.text),
                );
                for string in info.strings.iter().take(40) {
                    ui.horizontal(|ui| {
                        ui.label(
                            RichText::new(format!("0x{:08X}", string.offset))
                                .monospace()
                                .size(9.0)
                                .color(pal.text_dim),
                        );
                        ui.add(
                            Label::new(
                                RichText::new(fit_text(
                                    ui,
                                    &string.value,
                                    &FontId::monospace(9.5),
                                    (ui.available_width() - 10.0).max(40.0),
                                ))
                                .monospace()
                                .size(9.5)
                                .color(pal.text_muted),
                            )
                            .selectable(true),
                        );
                    });
                }
                if info.strings.len() > 40 {
                    ui.label(
                        RichText::new(format!(
                            "… {} more strings in the exported report",
                            info.strings.len() - 40
                        ))
                        .size(9.0)
                        .color(pal.text_dim),
                    );
                }
                ui.add_space(8.0);
                ui.label(
                    RichText::new("Hex preview")
                        .size(10.5)
                        .strong()
                        .color(pal.text),
                );
                for row in info.preview.iter().take(24) {
                    ui.add(
                        Label::new(
                            RichText::new(format!(
                                "{:08X}  {:<47}  {}",
                                row.offset,
                                row.hex(),
                                row.ascii
                            ))
                            .monospace()
                            .size(9.0)
                            .color(pal.text_muted),
                        )
                        .selectable(true),
                    );
                }
                ui.add_space(8.0);
                if !info.notes.is_empty() {
                    ui.label(
                        RichText::new("Notes")
                            .size(10.0)
                            .strong()
                            .color(pal.text),
                    );
                    for note in &info.notes {
                        ui.label(
                            RichText::new(format!("· {note}"))
                                .size(9.5)
                                .color(pal.text_dim),
                        );
                    }
                }
            });
    }
}

fn asm_pane(
    ui: &mut Ui,
    title: &str,
    text: &str,
    pal: &ThemePalette,
    salt: &str,
    height: f32,
) {
    ui.allocate_ui_with_layout(
        Vec2::new(ui.available_width(), height),
        Layout::top_down(Align::Min),
        |ui| {
            ui.label(
                RichText::new(format!("{title} · {} lines", text.lines().count()))
                    .size(9.5)
                    .strong()
                    .color(pal.text_muted),
            );
            ui.add_space(2.0);
            Frame::none()
                .fill(pal.editor_bg)
                .rounding(Rounding::same(6.0))
                .stroke(Stroke::new(1.0_f32, pal.border_soft))
                .inner_margin(Margin::symmetric(6.0, 4.0))
                .show(ui, |ui| {
                    ScrollArea::both()
                        .id_salt(salt)
                        .auto_shrink([false, false])
                        .show(ui, |ui| {
                            ui.spacing_mut().item_spacing.y = 0.0;
                            for (index, line) in text.lines().enumerate() {
                                if index >= 5000 {
                                    ui.label(
                                        RichText::new("… output truncated in the view")
                                            .size(9.0)
                                            .color(pal.text_dim),
                                    );
                                    break;
                                }
                                ui.add(
                                    Label::new(
                                        RichText::new(if line.is_empty() { " " } else { line })
                                            .monospace()
                                            .size(9.5)
                                            .color(if line.trim_start().starts_with(';') {
                                                pal.syntax_comment
                                            } else {
                                                pal.text_muted
                                            }),
                                    )
                                    .selectable(true)
                                    .wrap_mode(egui::TextWrapMode::Extend),
                                );
                            }
                        });
                });
        },
    );
}

fn palette_entries() -> Vec<(String, String, Action)> {
    let mut out = Vec::new();
    for action in Action::palette_commands() {
        if matches!(action, Action::Theme(_)) {
            continue;
        }
        out.push((
            action.label().to_string(),
            action.shortcut().to_string(),
            action,
        ));
    }
    for theme in ThemeKind::ALL {
        out.push((
            format!("Theme: {}", theme.name()),
            "change theme".to_string(),
            Action::Theme(theme),
        ));
    }
    out
}

impl StudioApp {
    fn palette_items(&self, quick: bool, query: &str) -> Vec<(String, String, Action)> {
        if quick {
            let Some((root, files)) = &self.workspace_files else {
                return Vec::new();
            };
            let mut scored: Vec<(i32, String, String, PathBuf)> = files
                .iter()
                .filter_map(|path| {
                    let rel = relative_display(root, path);
                    let score = fuzzy_score(query, &rel)?;
                    let name = path
                        .file_name()
                        .map(|s| s.to_string_lossy().to_string())
                        .unwrap_or_else(|| rel.clone());
                    Some((score, name, rel, path.clone()))
                })
                .collect();
            scored.sort_by(|a, b| b.0.cmp(&a.0).then_with(|| a.2.cmp(&b.2)));
            scored.truncate(80);
            scored
                .into_iter()
                .map(|(_, name, rel, path)| (name, rel, Action::OpenPath(path)))
                .collect()
        } else {
            let mut scored: Vec<(i32, usize, (String, String, Action))> = palette_entries()
                .into_iter()
                .enumerate()
                .filter_map(|(index, entry)| {
                    let score = fuzzy_score(query, &entry.0)?;
                    Some((score, index, entry))
                })
                .collect();
            scored.sort_by(|a, b| b.0.cmp(&a.0).then_with(|| a.1.cmp(&b.1)));
            scored.into_iter().map(|(_, _, entry)| entry).collect()
        }
    }

    fn draw_palette(&mut self, ctx: &egui::Context) {
        let Some(mut palette) = self.command_palette.take() else {
            return;
        };
        let pal = self.palette_color();
        let quick = palette.quick_open;
        let mut close = false;
        let mut execute: Option<Action> = None;
        let items = self.palette_items(quick, &palette.query);
        let count = items.len();
        let down = ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::ArrowDown));
        let up = ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::ArrowUp));
        let enter = ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Enter));
        let escape = ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Escape));
        if down && count > 0 {
            palette.selected = (palette.selected + 1) % count;
        }
        if up && count > 0 {
            palette.selected = if palette.selected == 0 {
                count - 1
            } else {
                palette.selected - 1
            };
        }
        if escape {
            close = true;
        }
        if enter && count > 0 {
            execute = Some(items[palette.selected.min(count - 1)].2.clone());
            close = true;
        }
        let mut clicked: Option<usize> = None;
        let width = 640.0_f32.min(ctx.screen_rect().width() - 40.0).max(320.0);
        egui::Window::new("runex-palette")
            .id(Id::new("runex-palette-window"))
            .title_bar(false)
            .resizable(false)
            .collapsible(false)
            .anchor(Align2::CENTER_TOP, Vec2::new(0.0, 78.0))
            .default_width(width)
            .order(Order::Foreground)
            .frame(
                Frame::none()
                    .fill(pal.card_bg)
                    .rounding(Rounding::same(11.0))
                    .stroke(Stroke::new(1.0_f32, pal.border))
                    .inner_margin(Margin::symmetric(12.0, 10.0)),
            )
            .show(ctx, |ui| {
                ui.set_width(width);
                if palette.focus {
                    ui.memory_mut(|m| {
                        m.request_focus(Id::new("runex-palette-query"))
                    });
                    palette.focus = false;
                }
                let hint = if quick {
                    "Quick open · type a file name"
                } else {
                    "Command palette · type a command"
                };
                let query = ui.add(
                    TextEdit::singleline(&mut palette.query)
                        .id(Id::new("runex-palette-query"))
                        .hint_text(hint)
                        .desired_width(f32::INFINITY),
                );
                if query.changed() {
                    palette.selected = 0;
                }
                ui.add_space(4.0);
                ui.separator();
                ui.add_space(2.0);
                ScrollArea::vertical()
                    .id_salt("palette-list")
                    .max_height(300.0)
                    .auto_shrink([false, false])
                    .show(ui, |ui| {
                        if items.is_empty() {
                            ui.label(
                                RichText::new(if quick {
                                    "No indexed files match. The workspace scan may still be running."
                                } else {
                                    "No commands match."
                                })
                                .size(10.5)
                                .color(pal.text_dim),
                            );
                        }
                        for (index, (title, subtitle, _)) in items.iter().enumerate() {
                            let selected = index == palette.selected;
                            let text = if selected {
                                format!("›  {title}")
                            } else {
                                format!("    {title}")
                            };
                            let button = egui::Button::new(
                                RichText::new(text)
                                    .size(11.5)
                                    .color(if selected { pal.text } else { pal.text_muted }),
                            )
                            .shortcut_text(
                                RichText::new(subtitle)
                                    .size(9.5)
                                    .color(pal.text_dim),
                            );
                            if ui
                                .add_sized(
                                    Vec2::new(ui.available_width(), 25.0),
                                    button,
                                )
                                .clicked()
                            {
                                clicked = Some(index);
                            }
                        }
                    });
                ui.add_space(3.0);
                ui.separator();
                ui.horizontal(|ui| {
                    ui.label(
                        RichText::new("↑↓ choose · Enter run · Esc close")
                            .size(9.0)
                            .color(pal.text_dim),
                    );
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        ui.label(
                            RichText::new(if quick {
                                "quick open"
                            } else {
                                "commands"
                            })
                            .size(9.0)
                            .color(pal.orange),
                        );
                    });
                });
            });
        if let Some(index) = clicked {
            if let Some((_, _, action)) = items.get(index) {
                execute = Some(action.clone());
                close = true;
            }
        }
        if let Some(action) = execute {
            self.pending_actions.push(action);
        }
        if !close {
            self.command_palette = Some(palette);
        }
    }

    fn palette_color(&self) -> ThemePalette {
        self.palette
    }

    fn draw_wizard(&mut self, ctx: &egui::Context) {
        let Some(mut wizard) = self.wizard.take() else {
            return;
        };
        let pal = self.palette;
        let mut close = false;
        let escape = ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Escape));
        if escape && !wizard.busy {
            close = true;
        }
        let width = 620.0_f32.min(ctx.screen_rect().width() - 40.0).max(360.0);
        egui::Window::new("runex-wizard")
            .id(Id::new("runex-wizard-window"))
            .title_bar(false)
            .resizable(false)
            .collapsible(false)
            .anchor(Align2::CENTER_CENTER, Vec2::ZERO)
            .default_width(width)
            .order(Order::Foreground)
            .frame(
                Frame::none()
                    .fill(pal.card_bg)
                    .rounding(Rounding::same(12.0))
                    .stroke(Stroke::new(1.0_f32, pal.border))
                    .inner_margin(Margin::symmetric(18.0, 14.0)),
            )
            .show(ctx, |ui| {
                ui.set_width(width);
                ui.horizontal(|ui| {
                    let (rect, _) =
                        ui.allocate_exact_size(Vec2::splat(26.0), Sense::hover());
                    logo::paint_logo(ui.painter(), rect);
                    ui.vertical(|ui| {
                        ui.label(
                            RichText::new("Create a project")
                                .size(15.0)
                                .strong()
                                .color(pal.text),
                        );
                        ui.label(
                            RichText::new("Scaffold RUNEX scripts or complete Cargo projects.")
                                .size(9.5)
                                .color(pal.text_dim),
                        );
                    });
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        if ui
                            .add(
                                egui::Button::new(
                                    RichText::new("×").size(15.0),
                                )
                                .frame(false),
                            )
                            .clicked()
                        {
                            close = true;
                        }
                    });
                });
                ui.add_space(8.0);
                ui.separator();
                ui.add_space(8.0);
                egui::Grid::new("wizard-grid")
                    .num_columns(2)
                    .spacing([10.0, 7.0])
                    .show(ui, |ui| {
                        ui.label(RichText::new("Template").size(10.5).color(pal.text_muted));
                        egui::ComboBox::from_id_salt("wizard-kind")
                            .selected_text(wizard.kind.label())
                            .width(300.0)
                            .show_ui(ui, |ui| {
                                for kind in TemplateKind::ALL {
                                    if ui
                                        .selectable_label(
                                            wizard.kind == kind,
                                            kind.label(),
                                        )
                                        .clicked()
                                    {
                                        wizard.kind = kind;
                                        wizard.name = kind.default_name().to_string();
                                    }
                                }
                            });
                        ui.end_row();
                        ui.label(RichText::new("Name").size(10.5).color(pal.text_muted));
                        ui.add(
                            TextEdit::singleline(&mut wizard.name)
                                .id(Id::new("wizard-name"))
                                .desired_width(300.0),
                        );
                        ui.end_row();
                        ui.label(
                            RichText::new("Parent folder")
                                .size(10.5)
                                .color(pal.text_muted),
                        );
                        ui.horizontal(|ui| {
                            ui.add(
                                TextEdit::singleline(&mut wizard.parent)
                                    .id(Id::new("wizard-parent"))
                                    .desired_width(240.0),
                            );
                            if ui
                                .add(
                                    egui::Button::new(
                                        RichText::new("Browse…").size(10.0),
                                    )
                                    .small(),
                                )
                                .clicked()
                            {
                                let result = dialogs::pick_folder(
                                    "Choose the parent folder",
                                    Some(Path::new(&wizard.parent)),
                                );
                                if let Some(path) = result.path {
                                    wizard.parent =
                                        path.to_string_lossy().to_string();
                                }
                            }
                        });
                        ui.end_row();
                        if wizard.kind.is_cargo() {
                            ui.label(
                                RichText::new("Options")
                                    .size(10.5)
                                    .color(pal.text_muted),
                            );
                            ui.checkbox(&mut wizard.gitignore, "Add .gitignore");
                            ui.end_row();
                        }
                    });
                ui.add_space(6.0);
                let spec = ProjectSpec {
                    kind: wizard.kind,
                    name: wizard.name.clone(),
                    parent: PathBuf::from(wizard.parent.clone()),
                    gitignore: wizard.gitignore,
                };
                let plan = templates::plan(&spec);
                if let Ok(plan) = &plan {
                    Frame::none()
                        .fill(pal.input_bg)
                        .rounding(Rounding::same(6.0))
                        .inner_margin(Margin::symmetric(8.0, 6.0))
                        .show(ui, |ui| {
                            ui.label(
                                RichText::new(format!(
                                    "{} file{} in {}",
                                    plan.files.len(),
                                    if plan.files.len() == 1 { "" } else { "s" },
                                    plan.root.display()
                                ))
                                .size(9.5)
                                .color(pal.text_dim),
                            );
                            for file in plan.files.iter().take(12) {
                                ui.label(
                                    RichText::new(format!(
                                        "  {}",
                                        file.relative.display()
                                    ))
                                    .monospace()
                                    .size(9.5)
                                    .color(pal.text_muted),
                                );
                            }
                            if plan.files.len() > 12 {
                                ui.label(
                                    RichText::new("  …")
                                        .size(9.5)
                                        .color(pal.text_dim),
                                );
                            }
                        });
                }
                let plan_error = plan.as_ref().err().cloned();
                if let Some(error) = plan_error.as_ref().or(wizard.error.as_ref()) {
                    ui.label(RichText::new(error).size(10.0).color(pal.danger));
                }
                ui.add_space(6.0);
                ui.horizontal(|ui| {
                    ui.label(
                        RichText::new(
                            "Creates files only inside the chosen parent folder. Existing files are never overwritten.",
                        )
                        .size(9.0)
                        .color(pal.text_dim),
                    );
                    ui.with_layout(Layout::right_to_left(Align::Center), |ui| {
                        let can_create = plan.is_ok() && !wizard.busy;
                        if wizard.busy {
                            ui.spinner();
                        }
                        let create = ui.add_enabled(
                            can_create,
                            egui::Button::new(
                                RichText::new("Create project")
                                    .size(11.0)
                                    .strong(),
                            )
                            .fill(pal.orange),
                        );
                        if create.clicked() {
                            wizard.error = None;
                            wizard.busy = true;
                            let _ = self.io.tx.send(IoRequest::Scaffold(spec));
                        }
                        if ui
                            .add(
                                egui::Button::new(
                                    RichText::new("Cancel").size(11.0),
                                )
                                .small(),
                            )
                            .clicked()
                            && !wizard.busy
                        {
                            close = true;
                        }
                    });
                });
            });
        if close {
            self.wizard = None;
        } else {
            self.wizard = Some(wizard);
        }
    }
}

fn dialog_frame(pal: &ThemePalette) -> Frame {
    Frame::none()
        .fill(pal.card_bg)
        .rounding(Rounding::same(11.0))
        .stroke(Stroke::new(1.0_f32, pal.border))
        .inner_margin(Margin::symmetric(16.0, 13.0))
        .shadow(egui::Shadow {
            offset: Vec2::new(0.0, 8.0),
            blur: 26.0,
            spread: 0.0,
            color: Color32::from_black_alpha(if pal.is_dark { 150 } else { 45 }),
        })
}

impl StudioApp {
    fn draw_goto(&mut self, ctx: &egui::Context) {
        let Some(mut text) = self.goto_text.take() else {
            return;
        };
        let pal = self.palette;
        let mut close = false;
        let mut go: Option<usize> = None;
        if ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Escape)) {
            close = true;
        }
        egui::Window::new("Go to line")
            .id(Id::new("runex-goto-window"))
            .resizable(false)
            .collapsible(false)
            .anchor(Align2::CENTER_CENTER, Vec2::ZERO)
            .default_width(320.0)
            .order(Order::Foreground)
            .frame(dialog_frame(&pal))
            .show(ctx, |ui| {
                ui.label(
                    RichText::new("Jump to a line in the active file")
                        .size(10.5)
                        .color(pal.text_dim),
                );
                ui.add_space(4.0);
                let resp = ui.add(
                    TextEdit::singleline(&mut text)
                        .id(Id::new("runex-goto-input"))
                        .hint_text("line number")
                        .desired_width(f32::INFINITY),
                );
                if !resp.has_focus() {
                    resp.request_focus();
                }
                ui.add_space(5.0);
                ui.horizontal(|ui| {
                    if ui
                        .add(egui::Button::new(RichText::new("Go").size(11.0)))
                        .clicked()
                    {
                        if let Ok(line) = text.trim().parse::<usize>() {
                            go = Some(line);
                            close = true;
                        }
                    }
                    if ui
                        .add(egui::Button::new(RichText::new("Cancel").size(11.0)))
                        .clicked()
                    {
                        close = true;
                    }
                });
                if ui.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Enter)) {
                    if let Ok(line) = text.trim().parse::<usize>() {
                        go = Some(line);
                        close = true;
                    }
                }
            });
        if let Some(line) = go {
            self.pending_actions.push(Action::GotoLine(line));
        }
        if !close {
            self.goto_text = Some(text);
        }
    }

    fn draw_path_prompt(&mut self, ctx: &egui::Context) {
        let Some(mut prompt) = self.path_prompt.take() else {
            return;
        };
        let pal = self.palette;
        let mut close = false;
        let mut submit = false;
        if ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Escape)) {
            close = true;
        }
        let title = prompt.title.clone();
        egui::Window::new(title)
            .id(Id::new("runex-path-window"))
            .resizable(false)
            .collapsible(false)
            .anchor(Align2::CENTER_CENTER, Vec2::ZERO)
            .default_width(540.0)
            .order(Order::Foreground)
            .frame(dialog_frame(&pal))
            .show(ctx, |ui| {
                ui.label(
                    RichText::new(if prompt.rename_from.is_some() {
                        "Rename the selected file or folder"
                    } else {
                        prompt.action.title()
                    })
                    .size(10.5)
                    .color(pal.text_dim),
                );
                ui.add_space(4.0);
                let resp = ui.add(
                    TextEdit::singleline(&mut prompt.value)
                        .id(Id::new("runex-path-input"))
                        .hint_text("absolute path, or a path inside the workspace")
                        .desired_width(f32::INFINITY),
                );
                if !resp.has_focus() {
                    resp.request_focus();
                }
                if let Some(error) = &prompt.error {
                    ui.label(RichText::new(error).size(10.0).color(pal.danger));
                }
                ui.add_space(5.0);
                ui.horizontal(|ui| {
                    let label = if prompt.rename_from.is_some() {
                        "Rename"
                    } else {
                        match prompt.action {
                            PromptAction::NewFile => "Create file",
                            PromptAction::NewFolder => "Create folder",
                            PromptAction::SaveFile => "Save",
                            PromptAction::OpenFile => "Open",
                            PromptAction::PickFolder => "Use folder",
                        }
                    };
                    if ui
                        .add(
                            egui::Button::new(
                                RichText::new(label).size(11.0).strong(),
                            )
                            .fill(pal.orange),
                        )
                        .clicked()
                    {
                        submit = true;
                    }
                    if ui
                        .add(egui::Button::new(RichText::new("Cancel").size(11.0)))
                        .clicked()
                    {
                        close = true;
                    }
                });
                if ui.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Enter)) {
                    submit = true;
                }
            });
        if submit {
            match dialogs::validate_path_input(&prompt.value, prompt.action) {
                Ok(path) => {
                    let path = if path.is_absolute() {
                        path
                    } else {
                        self.workspace.join(path)
                    };
                    if let Some(from) = prompt.rename_from.clone() {
                        let _ = self.io.tx.send(IoRequest::Rename {
                            from,
                            to: path,
                        });
                        close = true;
                    } else {
                        match prompt.action {
                            PromptAction::NewFile | PromptAction::NewFolder => {
                                let dir = prompt.action == PromptAction::NewFolder;
                                let _ = self.io.tx.send(IoRequest::Create {
                                    path: path.clone(),
                                    dir,
                                });
                                close = true;
                            }
                            PromptAction::SaveFile => {
                                self.pending_actions.push(Action::SaveToPath(path));
                                close = true;
                            }
                            PromptAction::OpenFile => {
                                self.pending_actions.push(Action::OpenPath(path));
                                close = true;
                            }
                            PromptAction::PickFolder => {
                                self.pending_actions.push(Action::SetWorkspace(path));
                                close = true;
                            }
                        }
                    }
                }
                Err(error) => prompt.error = Some(error),
            }
        }
        if !close {
            self.path_prompt = Some(prompt);
        }
    }

    fn draw_delete_confirm(&mut self, ctx: &egui::Context) {
        let Some(path) = self.delete_confirm.clone() else {
            return;
        };
        let pal = self.palette;
        let mut close = false;
        let mut delete = false;
        if ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Escape)) {
            close = true;
        }
        egui::Window::new("Delete")
            .id(Id::new("runex-delete-window"))
            .resizable(false)
            .collapsible(false)
            .anchor(Align2::CENTER_CENTER, Vec2::ZERO)
            .default_width(480.0)
            .order(Order::Foreground)
            .frame(dialog_frame(&pal))
            .show(ctx, |ui| {
                ui.label(
                    RichText::new("This permanently deletes the file or folder:")
                        .size(11.0)
                        .color(pal.text),
                );
                ui.add_space(4.0);
                ui.label(
                    RichText::new(path.display().to_string())
                        .monospace()
                        .size(10.5)
                        .color(pal.warning),
                );
                ui.add_space(4.0);
                ui.label(
                    RichText::new("Deleted files cannot be restored by RUNEX Studio.")
                        .size(9.5)
                        .color(pal.text_dim),
                );
                ui.add_space(7.0);
                ui.horizontal(|ui| {
                    if ui
                        .add(
                            egui::Button::new(
                                RichText::new("Delete").size(11.0).strong(),
                            )
                            .fill(pal.danger),
                        )
                        .clicked()
                    {
                        delete = true;
                    }
                    if ui
                        .add(egui::Button::new(RichText::new("Cancel").size(11.0)))
                        .clicked()
                    {
                        close = true;
                    }
                });
            });
        if delete {
            let _ = self.io.tx.send(IoRequest::Delete {
                path: path.clone(),
            });
            close = true;
        }
        if !close {
            self.delete_confirm = Some(path);
        }
    }

    fn draw_close_confirm(&mut self, ctx: &egui::Context) {
        let Some(id) = self.close_confirm else {
            return;
        };
        let pal = self.palette;
        let Some(index) = self.doc_index_by_id(id) else {
            self.close_confirm = None;
            return;
        };
        let title = self.docs[index].title();
        let mut close = false;
        let mut save = false;
        let mut discard = false;
        if ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Escape)) {
            close = true;
        }
        egui::Window::new("Unsaved file")
            .id(Id::new("runex-close-window"))
            .resizable(false)
            .collapsible(false)
            .anchor(Align2::CENTER_CENTER, Vec2::ZERO)
            .default_width(460.0)
            .order(Order::Foreground)
            .frame(dialog_frame(&pal))
            .show(ctx, |ui| {
                ui.label(
                    RichText::new(format!("Save changes to {title}?"))
                        .size(11.5)
                        .color(pal.text),
                );
                ui.add_space(4.0);
                ui.label(
                    RichText::new("Closing without saving discards the edits in this tab.")
                        .size(9.5)
                        .color(pal.text_dim),
                );
                ui.add_space(7.0);
                ui.horizontal(|ui| {
                    if ui
                        .add(
                            egui::Button::new(
                                RichText::new("Save").size(11.0).strong(),
                            )
                            .fill(pal.orange),
                        )
                        .clicked()
                    {
                        save = true;
                        close = true;
                    }
                    if ui
                        .add(
                            egui::Button::new(
                                RichText::new("Discard").size(11.0),
                            )
                            .fill(pal.danger),
                        )
                        .clicked()
                    {
                        discard = true;
                        close = true;
                    }
                    if ui
                        .add(egui::Button::new(RichText::new("Cancel").size(11.0)))
                        .clicked()
                    {
                        close = true;
                    }
                });
            });
        if save {
            self.close_after_save = Some(id);
            self.pending_actions.push(Action::Save);
        }
        if discard {
            self.close_doc(id, true);
        }
        if !close {
            self.close_confirm = Some(id);
        }
    }

    fn draw_exit_confirm(&mut self, ctx: &egui::Context) {
        if !self.exit_confirm {
            return;
        }
        let pal = self.palette;
        let mut close = false;
        let mut discard = false;
        let mut save_all = false;
        if ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Escape)) {
            close = true;
        }
        let dirty: Vec<String> = self
            .docs
            .iter()
            .filter(|d| d.dirty)
            .map(|d| {
                format!(
                    "{}{}",
                    d.title(),
                    if self.untitled.contains(&d.id) {
                        "  (untitled — save it first)"
                    } else {
                        ""
                    }
                )
            })
            .collect();
        let dirty_untitled = self
            .docs
            .iter()
            .any(|d| d.dirty && self.untitled.contains(&d.id));
        egui::Window::new("Quit RUNEX Studio")
            .id(Id::new("runex-exit-window"))
            .resizable(false)
            .collapsible(false)
            .anchor(Align2::CENTER_CENTER, Vec2::ZERO)
            .default_width(520.0)
            .order(Order::Foreground)
            .frame(dialog_frame(&pal))
            .show(ctx, |ui| {
                ui.label(
                    RichText::new(format!(
                        "{} file{} unsaved",
                        dirty.len(),
                        if dirty.len() == 1 { "" } else { "s" }
                    ))
                    .size(12.0)
                    .strong()
                    .color(pal.warning),
                );
                ui.add_space(4.0);
                for title in dirty.iter().take(8) {
                    ui.label(
                        RichText::new(format!("· {title}"))
                            .size(9.5)
                            .color(pal.text_dim),
                    );
                }
                if dirty.len() > 8 {
                    ui.label(
                        RichText::new("…")
                            .size(9.5)
                            .color(pal.text_dim),
                    );
                }
                ui.add_space(7.0);
                ui.horizontal(|ui| {
                    let save = ui.add_enabled(
                        !dirty_untitled,
                        egui::Button::new(
                            RichText::new("Save all & exit").size(11.0),
                        )
                        .fill(pal.orange),
                    );
                    if save.clicked() {
                        save_all = true;
                        close = true;
                    }
                    if dirty_untitled {
                        save.on_hover_text(
                            "Save or close the untitled buffer before quitting.",
                        );
                    }
                    if ui
                        .add(
                            egui::Button::new(
                                RichText::new("Discard & exit").size(11.0),
                            )
                            .fill(pal.danger),
                        )
                        .clicked()
                    {
                        discard = true;
                        close = true;
                    }
                    if ui
                        .add(egui::Button::new(RichText::new("Cancel").size(11.0)))
                        .clicked()
                    {
                        close = true;
                    }
                });
            });
        if save_all {
            let pending: Vec<(u64, PathBuf, String)> = self
                .docs
                .iter()
                .filter(|d| d.dirty && !self.untitled.contains(&d.id))
                .map(|d| (d.id, d.path.clone(), d.text.clone()))
                .collect();
            if pending.is_empty() {
                self.allow_close = true;
                ctx.send_viewport_cmd(ViewportCommand::Close);
            } else {
                let count = pending.len();
                self.exit_after_saves = Some(count);
                for (id, path, text) in pending {
                    let _ = self.io.tx.send(IoRequest::WriteText {
                        token: id,
                        path,
                        text,
                    });
                }
                self.set_status(
                    format!("Saving {count} file{}…", if count == 1 { "" } else { "s" }),
                    OutputKind::Info,
                );
            }
        }
        if discard {
            self.allow_close = true;
            ctx.send_viewport_cmd(ViewportCommand::Close);
        }
        if close {
            self.exit_confirm = false;
        }
    }

    fn draw_about(&mut self, ctx: &egui::Context) {
        if !self.about_open {
            return;
        }
        let pal = self.palette;
        let uptime = self.started.elapsed().as_secs();
        let mut close = false;
        if ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Escape)) {
            close = true;
        }
        egui::Window::new("About RUNEX Studio")
            .id(Id::new("runex-about-window"))
            .resizable(false)
            .collapsible(false)
            .anchor(Align2::CENTER_CENTER, Vec2::ZERO)
            .default_width(520.0)
            .order(Order::Foreground)
            .frame(dialog_frame(&pal))
            .show(ctx, |ui| {
                ui.horizontal(|ui| {
                    let (rect, _) =
                        ui.allocate_exact_size(Vec2::splat(72.0), Sense::hover());
                    logo::paint_logo(ui.painter(), rect);
                    ui.vertical(|ui| {
                        ui.label(
                            RichText::new("RUNEX Studio")
                                .size(22.0)
                                .strong()
                                .color(pal.text),
                        );
                        ui.label(
                            RichText::new(format!(
                                "v{} · native Rust++ IDE",
                                env!("CARGO_PKG_VERSION")
                            ))
                            .size(10.5)
                            .color(pal.orange),
                        );
                        ui.label(
                            RichText::new("Rust + NEXUS, painted on the GPU")
                                .size(10.0)
                                .color(pal.text_dim),
                        );
                    });
                });
                ui.add_space(8.0);
                ui.separator();
                ui.add_space(6.0);
                for line in [
                    "100% native Rust using eframe/egui and OpenGL. No WebView, no browser, no Electron, no HTML/CSS/JS.",
                    "RUNEX scripts transpile to Rust, compile with the local toolchain, and stream stdout/stderr into the terminal.",
                    "REA inspects PE32+, ELF64 and Mach-O 64 binaries: sections, entropy, SHA-256, strings and hex.",
                    "Cargo integration covers run, build, test, check, clippy, fmt and bench.",
                ] {
                    ui.label(
                        RichText::new(format!("· {line}"))
                            .size(10.0)
                            .color(pal.text_muted),
                    );
                    ui.add_space(2.0);
                }
                ui.add_space(6.0);
                ui.horizontal(|ui| {
                    widgets::badge(ui, "native", pal.success, pal.input_bg);
                    widgets::badge(ui, "GPU", pal.accent, pal.input_bg);
                    widgets::badge(ui, "Rust", pal.orange, pal.input_bg);
                    widgets::badge(ui, "NEXUS", pal.text_muted, pal.input_bg);
                });
                ui.add_space(5.0);
                ui.label(
                    RichText::new(format!(
                        "session uptime {}s · workspace {}",
                        uptime,
                        self.workspace.display()
                    ))
                    .size(9.0)
                    .color(pal.text_dim),
                );
                ui.add_space(7.0);
                if ui
                    .add(egui::Button::new(RichText::new("Close").size(11.0)))
                    .clicked()
                {
                    close = true;
                }
            });
        if close {
            self.about_open = false;
        }
    }

    fn draw_shortcuts(&mut self, ctx: &egui::Context) {
        if !self.shortcuts_open {
            return;
        }
        let pal = self.palette;
        let mut close = false;
        if ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Escape)) {
            close = true;
        }
        egui::Window::new("Keyboard shortcuts")
            .id(Id::new("runex-shortcuts-window"))
            .resizable(false)
            .collapsible(false)
            .anchor(Align2::CENTER_CENTER, Vec2::ZERO)
            .default_width(600.0)
            .order(Order::Foreground)
            .frame(dialog_frame(&pal))
            .show(ctx, |ui| {
                ui.label(
                    RichText::new("RUNEX Studio keyboard map")
                        .size(13.0)
                        .strong()
                        .color(pal.text),
                );
                ui.add_space(4.0);
                ScrollArea::vertical()
                    .id_salt("shortcut-scroll")
                    .max_height(430.0)
                    .auto_shrink([false, false])
                    .show(ui, |ui| {
                        egui::Grid::new("shortcut-grid")
                            .num_columns(2)
                            .spacing([24.0, 5.0])
                            .striped(true)
                            .show(ui, |ui| {
                                for (keys, what) in [
                                    ("Ctrl+N", "New file"),
                                    ("Ctrl+Shift+N", "New project wizard"),
                                    ("Ctrl+O", "Open file"),
                                    ("Ctrl+Shift+O", "Open folder / workspace"),
                                    ("Ctrl+S", "Save"),
                                    ("Ctrl+Shift+S", "Save as"),
                                    ("Ctrl+W", "Close tab"),
                                    ("Ctrl+P", "Quick open file"),
                                    ("Ctrl+Shift+P", "Command palette"),
                                    ("Ctrl+F", "Find in file"),
                                    ("Ctrl+H", "Find and replace"),
                                    ("Ctrl+G", "Go to line"),
                                    ("Ctrl+/", "Toggle comment"),
                                    ("Ctrl+Z", "Undo"),
                                    ("Ctrl+Y", "Redo"),
                                    ("Ctrl+X / C / V", "Cut / copy / paste"),
                                    ("Ctrl+A", "Select all"),
                                    ("Tab / Shift+Tab", "Indent / unindent selection"),
                                    ("Ctrl+J", "Toggle workbench"),
                                    ("Ctrl+Alt+B", "Toggle sidebar"),
                                    ("Ctrl+Shift+M", "Problems (plain English)"),
                                    ("Ctrl+Shift+A", "Rust / LLVM ASM view"),
                                    ("F5 / Ctrl+Enter", "Run active file or project"),
                                    ("Ctrl+B", "Build"),
                                    ("Ctrl+Shift+E", "Export binary"),
                                    ("Ctrl+Shift+K", "Emit Rust + ASM"),
                                    ("Ctrl++ / Ctrl+-", "Zoom editor font"),
                                    ("Ctrl+0", "Reset zoom"),
                                ] {
                                    ui.label(
                                        RichText::new(keys)
                                            .monospace()
                                            .size(10.0)
                                            .color(pal.orange),
                                    );
                                    ui.label(
                                        RichText::new(what)
                                            .size(10.0)
                                            .color(pal.text_muted),
                                    );
                                    ui.end_row();
                                }
                            });
                    });
                ui.add_space(6.0);
                if ui
                    .add(egui::Button::new(RichText::new("Close").size(11.0)))
                    .clicked()
                {
                    close = true;
                }
            });
        if close {
            self.shortcuts_open = false;
        }
    }

    fn draw_scrim(&self, ctx: &egui::Context) {
        let pal = self.palette;
        let screen = ctx.screen_rect();
        egui::Area::new(Id::new("runex-scrim"))
            .order(Order::Middle)
            .fixed_pos(screen.min)
            .show(ctx, |ui| {
                let (rect, _) =
                    ui.allocate_exact_size(screen.size(), Sense::click_and_drag());
                ui.painter().rect_filled(
                    rect,
                    0.0,
                    Color32::from_black_alpha(if pal.is_dark { 110 } else { 45 }),
                );
            });
    }

    fn draw_overlays(&mut self, ctx: &egui::Context) {
        if self.modal_open() {
            self.draw_scrim(ctx);
        }
        self.draw_palette(ctx);
        self.draw_wizard(ctx);
        self.draw_goto(ctx);
        self.draw_path_prompt(ctx);
        self.draw_delete_confirm(ctx);
        self.draw_close_confirm(ctx);
        self.draw_exit_confirm(ctx);
        self.draw_about(ctx);
        self.draw_shortcuts(ctx);
        self.draw_toolchain(ctx);
    }

    fn draw_toolchain(&mut self, ctx: &egui::Context) {
        if !self.toolchain_open { return; }
        let pal = self.palette;
        let mut close = false;
        if ctx.input_mut(|i| i.consume_key(Modifiers::NONE, Key::Escape)) { close = true; }
        let st = self.toolchain.clone();
        let note = self.toolchain_note.clone();
        egui::Window::new("RUNEX Toolchain & Setup")
            .id(Id::new("runex-toolchain-window"))
            .resizable(false)
            .collapsible(false)
            .anchor(Align2::CENTER_CENTER, Vec2::ZERO)
            .default_width(540.0)
            .order(Order::Foreground)
            .frame(dialog_frame(&pal))
            .show(ctx, |ui| {
                ui.label(RichText::new("Official Rust Engine & CLI Status").size(13.5).strong().color(pal.text));
                ui.add_space(6.0);
                if let Some(st) = &st {
                    egui::Grid::new("tc-grid").num_columns(2).spacing([18.0, 5.0]).show(ui, |ui| {
                        let row = |ui: &mut Ui, label: &str, val: Option<&str>| {
                            ui.label(RichText::new(label).size(10.5).color(pal.text_muted));
                            match val {
                                Some(v) => ui.label(RichText::new(v).monospace().size(10.5).color(pal.success)),
                                None => ui.label(RichText::new("Not found").monospace().size(10.5).color(pal.danger)),
                            };
                            ui.end_row();
                        };
                        row(ui, "Platform", Some(&st.os_arch));
                        row(ui, "rustc", st.rustc.as_deref());
                        row(ui, "cargo", st.cargo.as_deref());
                        row(ui, "rustup", st.rustup.as_deref());
                        let cli_str = st.runex_cli.as_ref().map(|p| p.display().to_string());
                        row(ui, "runex CLI", cli_str.as_deref());
                        row(ui, "CLI on PATH", Some(if st.on_path { "Yes" } else { "Not yet (click below)" }));
                    });
                    if !st.ready() {
                        ui.add_space(6.0);
                        ui.label(RichText::new("RUNEX compiles through official Rust. Install rustup once, then click Re-check.").size(10.0).color(pal.warning));
                    }
                } else {
                    ui.horizontal(|ui| { ui.spinner(); ui.label("Probing toolchain..."); });
                }
                if let Some(msg) = &note {
                    ui.add_space(4.0);
                    ui.label(RichText::new(msg).size(10.0).color(pal.accent));
                }
                ui.add_space(8.0);
                ui.horizontal_wrapped(|ui| {
                    if ui.add(egui::Button::new(RichText::new("Re-check").size(10.5))).clicked() {
                        self.pending_actions.push(Action::ProbeToolchain);
                    }
                    if ui.add(egui::Button::new(RichText::new("Add `runex` to PATH").size(10.5))).clicked() {
                        self.pending_actions.push(Action::AddCliToPath);
                    }
                    if ui.add(egui::Button::new(RichText::new("Open rustup.rs").size(10.5))).clicked() {
                        toolchain::open_rustup_website();
                    }
                    if ui.add(egui::Button::new(RichText::new("Close").size(10.5))).clicked() {
                        close = true;
                    }
                });
            });
        if close { self.toolchain_open = false; }
    }
}

impl eframe::App for StudioApp {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        self.handle_close_request(ctx);
        if self.modal_open() {
            if let Some(id) = self.active_doc_id() {
                ctx.memory_mut(|m| {
                    m.surrender_focus(Id::new(("runex-editor", id)))
                });
            }
            ctx.memory_mut(|m| {
                m.surrender_focus(Id::new("runex-terminal-input"))
            });
        }
        self.handle_shortcuts(ctx);
        self.poll_io(ctx);
        self.poll_jobs(ctx);
        self.flush_editor_keys(ctx);

        self.draw_menu_bar(ctx);
        self.draw_toolbar(ctx);
        self.draw_status(ctx);
        self.draw_activity(ctx);
        self.draw_sidebar(ctx);
        self.draw_tabs(ctx);
        self.draw_workbench(ctx);
        self.draw_central(ctx);
        self.draw_overlays(ctx);
        self.run_actions(ctx);
        self.update_title(ctx);

        if !self.jobs.is_empty()
            || !self.pending_open.is_empty()
            || !self.reload_ids.is_empty()
            || self.scan_pending
            || self.rea.pending
        {
            ctx.request_repaint_after(Duration::from_millis(60));
        }
        if self.workbench_visible && self.bench_tab == BenchTab::Terminal {
            if self
                .primary_job()
                .is_some()
            {
                ctx.request_repaint_after(Duration::from_millis(50));
            }
        }
    }
}







