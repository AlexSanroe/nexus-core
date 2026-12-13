//! Standalone `runex` CLI: compiler, runner, project manager, formatter, REPL, bench & VS Code installer.

use runex_studio::compiler;
use runex_studio::doctor;
use runex_studio::fmt as rx_fmt;
use runex_studio::project;
use runex_studio::rea;
use runex_studio::runner::{self, BuildProfile, JobEvent, JobSpec, Stream};
use runex_studio::templates::{self, ProjectSpec, TemplateKind};
use runex_studio::toolchain;
use runex_studio::transpiler;
use runex_studio::updater;
use runex_studio::widgets;
use std::env;
use std::fs;
use std::io::{self, Write};
use std::path::{Path, PathBuf};
use std::process::{self, Command};
use std::time::{Duration, Instant};

fn print_help() {
    println!(
        "RUNEX (Rust++) v{} - Shorter than Python, Native Rust + LLVM Speed\n\n\
         USAGE:\n\
         \x20 runex init [name] [--ai|--data|--web]  Create runex.toml + starter src/main.rx\n\
         \x20 runex add <crate> [version]            Add crates.io dependency to runex.toml\n\
         \x20 runex run [file.rx] [--fast|--tiny|--lowpower|--max] [-- args...]\n\
         \x20 runex build [file.rx] [--tiny|--fast|--lowpower|--max]\n\
         \x20 runex bench [file.rx]                  Compile --max & --tiny, measure speed & binary size\n\
         \x20 runex test [file.rx]                   Run built-in test/assert blocks\n\
         \x20 runex types <file.rx>                  Instant native type-check (no rustc)\n\
         \x20 runex ast <file.rx>                    Print parsed AST, inferred types & borrows\n\
         \x20 runex doc <file.rx>                    Generate Markdown API docs from AST\n\
         \x20 runex fmt <file.rx|dir> [--check]        Format .rx source (or check formatting)
          runex release-check                    Verify release zip, SHA256SUMS & git tag readiness\n\
         \x20 runex repl                             Interactive native RUNEX shell\n\
         \x20 runex install-vscode                   Install zero-npm RUNEX VS Code extension\n\
         \x20 runex check <file.rx>                  Compile-check without running\n\
         \x20 runex emit-rust <file.rx>              Print generated official Rust\n\
         \x20 runex emit-asm <file.rx>               Print LLVM assembly\n\
         \x20 runex new <name> [--hello|--full|--web|--cli|--lib|--app]\n\
         \x20 runex rea <binary_path>                Inspect PE/ELF/Mach-O binary\n\
         \x20 runex watch [file.rx] [--once]         Live auto-rebuild & run on file save\n\
         \x20 runex bundle [file.rx]                 Export --max & --tiny binaries + API docs + SHA-256\n\
         \x20 runex upgrade [--check|--local <zip>]  Fast built-in self-upgrade (keeps toolchain)\n\
         \x20 runex doctor                           Verify compiler, LSP, Studio & cache health\n\
         \x20 runex info                             Show project & toolchain status\n\
         \x20 runex cache [status|prune|clean]\n\
         \x20 runex --version",
        env!("CARGO_PKG_VERSION")
    );
}

fn profile_from_str(s: &str) -> BuildProfile {
    match s.to_lowercase().as_str() {
        "tiny" => BuildProfile::Tiny,
        "lowpower" | "low-power" => BuildProfile::LowPower,
        "max" | "release" => BuildProfile::Release,
        _ => BuildProfile::Fast,
    }
}

fn parse_profile_and_args(args: &[String], default_profile: BuildProfile) -> (BuildProfile, Vec<String>) {
    let mut profile = default_profile;
    let mut prog_args = Vec::new();
    let mut passthrough = false;
    for a in args {
        if passthrough { prog_args.push(a.clone()); continue; }
        match a.as_str() {
            "--" => passthrough = true,
            "--tiny" => profile = BuildProfile::Tiny,
            "--fast" => profile = BuildProfile::Fast,
            "--lowpower" => profile = BuildProfile::LowPower,
            "--max" | "--release" => profile = BuildProfile::Release,
            _ => prog_args.push(a.clone()),
        }
    }
    (profile, prog_args)
}

fn resolve_entry(cwd: &PathBuf, args: &[String], default_prof: BuildProfile) -> Result<(PathBuf, BuildProfile, Vec<String>), String> {
    if let Some(first) = args.get(1) {
        if !first.starts_with("--") {
            let (p, rest) = parse_profile_and_args(&args[2..], default_prof);
            return Ok((PathBuf::from(first), p, rest));
        }
    }
    let mp = cwd.join("runex.toml");
    if mp.is_file() {
        let m = project::load_manifest(&mp)?;
        let (p, rest) = parse_profile_and_args(&args[1..], profile_from_str(&m.profile));
        return Ok((cwd.join(&m.entry), p, rest));
    }
    Err("No file specified and no runex.toml found in current folder.".into())
}

fn copy_dir_all(src: &Path, dst: &Path) -> io::Result<()> {
    fs::create_dir_all(dst)?;
    for entry in fs::read_dir(src)? {
        let entry = entry?;
        let ty = entry.file_type()?;
        if ty.is_dir() { copy_dir_all(&entry.path(), &dst.join(entry.file_name()))?; }
        else { fs::copy(entry.path(), dst.join(entry.file_name()))?; }
    }
    Ok(())
}

fn install_vscode_extension(cwd: &Path) -> i32 {
    let exe_dir = env::current_exe().ok().and_then(|p| p.parent().map(Path::to_path_buf));
    let mut candidates = vec![cwd.join("editors").join("vscode-runex"), cwd.join("vscode-runex")];
    if let Some(ed) = exe_dir {
        candidates.push(ed.join("vscode-runex"));
        if let Some(par) = ed.parent() { candidates.push(par.join("editors").join("vscode-runex")); }
    }
    let Some(src) = candidates.into_iter().find(|p| p.join("package.json").is_file()) else {
        eprintln!("[runex] Could not locate editors/vscode-runex folder.");
        return 1;
    };
    let home = env::var("USERPROFILE").or_else(|_| env::var("HOME")).unwrap_or_else(|_| ".".into());
    let dest = PathBuf::from(home).join(".vscode").join("extensions").join(format!("runex-language-{}", env!("CARGO_PKG_VERSION")));
    match copy_dir_all(&src, &dest) {
        Ok(()) => {
            println!("[runex] Installed VS Code extension to {}", dest.display());
            println!("        Restart VS Code and open any .rx file to activate runex-lsp.");
            0
        }
        Err(e) => { eprintln!("[runex] Failed to install VS Code extension: {e}"); 1 }
    }
}

fn run_bench_cmd(path: &PathBuf, cwd: &PathBuf) -> i32 {
    let bench_out = std::env::temp_dir().join(format!("runex-bench-{}", process::id()));
    let _ = fs::create_dir_all(&bench_out);
    let mut max_bin: Option<PathBuf> = None;
    let mut tiny_bin: Option<PathBuf> = None;

    let j_max = runner::spawn(JobSpec::export_rx(path.clone(), cwd.clone()).with_profile(BuildProfile::Release).with_export_root(bench_out.clone()));
    let (ev_max, ok_max) = runner::wait_for_job(j_max, Duration::from_secs(300));
    if !ok_max { eprintln!("[runex bench] --max build timed out"); return 1; }
    for ev in &ev_max {
        if let JobEvent::Exported { path } = ev { max_bin = Some(path.clone()); }
        if let JobEvent::Failed { message } = ev { eprintln!("[runex bench] {message}"); return 1; }
    }
    let Some(mb) = max_bin else { eprintln!("[runex bench] --max build failed"); return 1; };
    let max_size = fs::metadata(&mb).map(|m| m.len()).unwrap_or(0);

    let t0 = Instant::now();
    let out = match Command::new(&mb).current_dir(cwd).output() {
        Ok(o) => o,
        Err(e) => { eprintln!("[runex bench] failed to execute {}: {e}", mb.display()); return 1; }
    };
    let wall_ms = t0.elapsed().as_secs_f64() * 1000.0;
    print!("{}", String::from_utf8_lossy(&out.stdout));
    if !out.stderr.is_empty() { eprint!("{}", String::from_utf8_lossy(&out.stderr)); }

    let j_tiny = runner::spawn(JobSpec::export_rx(path.clone(), cwd.clone()).with_profile(BuildProfile::Tiny).with_export_root(bench_out.clone()));
    let (ev_tiny, _) = runner::wait_for_job(j_tiny, Duration::from_secs(300));
    for ev in &ev_tiny { if let JobEvent::Exported { path } = ev { tiny_bin = Some(path.clone()); } }
    let tiny_size = tiny_bin.as_ref().and_then(|p| fs::metadata(p).ok()).map(|m| m.len()).unwrap_or(0);

    println!(
        "[runex bench] {} | wall: {:.2} ms | --max: {} | --tiny: {}",
        path.file_name().and_then(|s| s.to_str()).unwrap_or("app"),
        wall_ms,
        widgets::pretty_bytes(max_size),
        widgets::pretty_bytes(tiny_size),
    );
    let _ = fs::remove_dir_all(&bench_out);
    if out.status.success() { 0 } else { out.status.code().unwrap_or(1) }
}

fn run_job_and_report(spec: JobSpec, src_path: Option<&PathBuf>, quiet_meta: bool) -> i32 {
    let job = runner::spawn(spec);
    let (events, finished) = runner::wait_for_job(job, Duration::from_secs(600));
    let mut compiler_json = String::new();
    let mut last_line_map = None;
    let mut last_source = String::new();
    let mut exit_code = 0;

    for ev in &events {
        match ev {
            JobEvent::Transpiled { line_map, source, .. } => {
                last_line_map = Some(line_map.clone());
                last_source = source.clone();
            }
            JobEvent::Line { stream, text } => {
                if text.trim_start().starts_with('{') && text.contains("\"$message_type\"") {
                    compiler_json.push_str(text);
                    compiler_json.push('\n');
                } else {
                    if quiet_meta && (text.starts_with("(cached ") || text.starts_with("RUNEX transpiled")) { continue; }
                    match stream { Stream::Stdout => println!("{text}"), Stream::Stderr => eprintln!("{text}") }
                }
            }
            JobEvent::Compiled { path, size, compile_ms, cached } if !quiet_meta => {
                let speed = if *cached { "0 ms cached".to_string() } else { widgets::pretty_ms(*compile_ms) };
                eprintln!("[runex] compiled {} ({}, {})", path.display(), widgets::pretty_bytes(*size), speed);
            }
            JobEvent::Exported { path } => println!("[runex] exported binary: {}", path.display()),
            JobEvent::Asm { asm, error, .. } => {
                if let Some(e) = error { eprintln!("[runex] asm error: {e}"); exit_code = 1; } else { println!("{asm}"); }
            }
            JobEvent::Finished { success, code, .. } => if !success { exit_code = code.unwrap_or(1); },
            JobEvent::Failed { message } => { eprintln!("[runex] error: {message}"); exit_code = 1; }
            _ => {}
        }
    }

    if !compiler_json.trim().is_empty() {
        let report = doctor::diagnose_rust_output(&compiler_json, last_line_map.as_ref(), &last_source);
        for entry in &report.entries {
            let loc = match (src_path.and_then(|p| p.file_name()).and_then(|s| s.to_str()), entry.nx_line) {
                (Some(f), Some(l)) => format!("{f}:{l}"),
                _ => entry.location(),
            };
            eprintln!("\n[{}] {} ({})", entry.severity().label(), entry.title, loc);
            if let Some(line) = &entry.source_line { eprintln!("  > {line}"); }
            eprintln!("  {}", entry.body.lines().next().unwrap_or(""));
            eprintln!("  Fix: {}", entry.fix);
        }
    }
    if !finished { eprintln!("[runex] job timed out"); return 1; }
    exit_code
}

fn is_stateful_stmt(s: &str) -> bool {
    let t = s.trim();
    if t.starts_with("fn ") || t.starts_with("model ") || t.starts_with("choice ") || t.starts_with("on ") || t.starts_with("import ") || t.starts_with("let ") {
        return true;
    }
    if t.starts_with("say ") || t.starts_with("for ") || t.starts_with("rep ") || t.starts_with("par ") || t.starts_with("if ") || t.starts_with("when ") || t.starts_with("match ") || t.starts_with("bench ") {
        return false;
    }
    let bytes = t.as_bytes();
    for i in 0..bytes.len() {
        if bytes[i] == b'=' {
            let prev = if i > 0 { bytes[i - 1] } else { 0 };
            let next = if i + 1 < bytes.len() { bytes[i + 1] } else { 0 };
            if !matches!(prev, b'=' | b'!' | b'<' | b'>') && next != b'=' && next != b'>' {
                return true;
            }
        }
    }
    false
}

fn run_repl(cwd: PathBuf) -> i32 {
    println!("RUNEX v{} Native REPL (:code, :clear, :exit)", env!("CARGO_PKG_VERSION"));
    let mut state: Vec<String> = Vec::new();
    let mut buf = String::new();
    let mut depth = 0i32;
    let tmp = std::env::temp_dir().join(format!("runex_repl_{}.rx", process::id()));

    loop {
        print!("{}", if depth == 0 { "rx> " } else { "... " });
        let _ = io::stdout().flush();
        let mut line = String::new();
        if io::stdin().read_line(&mut line).unwrap_or(0) == 0 { break; }
        let trimmed = line.trim();
        if depth == 0 {
            match trimmed {
                "" => continue,
                ":exit" | ":quit" | "exit" => break,
                ":clear" => { state.clear(); println!("[repl] state cleared"); continue; }
                ":code" => { println!("{}", state.join("\n")); continue; }
                _ => {}
            }
        }
        buf.push_str(&line);
        for c in trimmed.chars() { if c == '{' { depth += 1; } else if c == '}' { depth -= 1; } }
        if depth > 0 { continue; }
        depth = 0;
        let snippet = std::mem::take(&mut buf);
        let st = snippet.trim();
        let stateful = is_stateful_stmt(st);
        let mut prog = state.join("\n");
        if !prog.is_empty() { prog.push('\n'); }
        if stateful || st.starts_with("say ") || st.ends_with('}') {
            prog.push_str(st);
        } else {
            prog.push_str(&format!("say ({st})"));
        }
        prog.push('\n');
        let _ = fs::write(&tmp, &prog);
        let code = run_job_and_report(
            JobSpec::run_rx(tmp.clone(), cwd.clone()).with_source(prog).with_profile(BuildProfile::Fast),
            Some(&tmp),
            true,
        );
        if code == 0 && stateful { state.push(st.to_string()); }
    }
    let _ = fs::remove_file(&tmp);
    0
}

fn run_watch_cmd(path: &PathBuf, cwd: &PathBuf, profile: BuildProfile, prog_args: Vec<String>, once: bool) -> i32 {
    if !path.is_file() {
        eprintln!("[runex watch] file not found: {}", path.display());
        return 1;
    }
    println!("[runex watch] watching {} (Ctrl+C to stop)", path.display());
    let mut last_mod = fs::metadata(path).and_then(|m| m.modified()).ok();
    let code = run_job_and_report(
        JobSpec::run_rx(path.clone(), cwd.clone()).with_profile(profile).with_args(prog_args.clone()),
        Some(path),
        false,
    );
    if once { return code; }
    loop {
        std::thread::sleep(Duration::from_millis(250));
        let cur_mod = fs::metadata(path).and_then(|m| m.modified()).ok();
        if cur_mod != last_mod {
            last_mod = cur_mod;
            println!("\n[runex watch] change detected -> rebuilding {}", path.display());
            let _ = run_job_and_report(
                JobSpec::run_rx(path.clone(), cwd.clone()).with_profile(profile).with_args(prog_args.clone()),
                Some(path),
                false,
            );
        }
    }
}

fn run_bundle_cmd(path: &PathBuf, cwd: &PathBuf) -> i32 {
    if !path.is_file() {
        eprintln!("[runex bundle] file not found: {}", path.display());
        return 1;
    }
    let stem = path.file_stem().and_then(|s| s.to_str()).unwrap_or("app");
    let out_dir = cwd.join("out").join(format!("{stem}-bundle"));
    let _ = fs::create_dir_all(&out_dir);

    let mut bins: Vec<(&str, PathBuf)> = Vec::new();
    for (tag, prof) in [("max", BuildProfile::Release), ("tiny", BuildProfile::Tiny)] {
        let sub = out_dir.join(tag);
        let _ = fs::create_dir_all(&sub);
        let j = runner::spawn(JobSpec::export_rx(path.clone(), cwd.clone()).with_profile(prof).with_export_root(sub));
        let (evs, ok) = runner::wait_for_job(j, Duration::from_secs(300));
        if !ok { eprintln!("[runex bundle] --{tag} build timed out"); return 1; }
        let mut found = None;
        for ev in &evs {
            if let JobEvent::Exported { path: bp } = ev { found = Some(bp.clone()); }
            if let JobEvent::Failed { message } = ev { eprintln!("[runex bundle] {message}"); return 1; }
        }
        let Some(bp) = found else { eprintln!("[runex bundle] --{tag} export failed"); return 1; };
        bins.push((tag, bp));
    }

    if let Ok(src) = fs::read_to_string(path) {
        let title = path.file_name().and_then(|s| s.to_str()).unwrap_or("app.rx");
        let _ = fs::write(out_dir.join(format!("{stem}-API.md")), compiler::generate_docs(&src, title));
    }

    let mut sums = String::new();
    for (tag, bp) in &bins {
        let rep = rea::analyze_file(bp);
        if let Some(info) = rep.info {
            sums.push_str(&format!("{}  {}/{} ({})\n", info.sha256, tag, info.file_name, widgets::pretty_bytes(info.size)));
        }
    }
    let _ = fs::write(out_dir.join("CHECKSUMS.txt"), &sums);
    println!("[runex bundle] Created standalone distribution in {}:\n{}", out_dir.display(), sums.trim_end());
    0
}

fn run_doctor_cmd(cwd: &PathBuf) -> i32 {
    let tc = toolchain::probe();
    let exe_dir = env::current_exe().ok().and_then(|p| p.parent().map(Path::to_path_buf));
    let mut ok = true;
    println!("=== RUNEX v{} DOCTOR ===", env!("CARGO_PKG_VERSION"));
    println!("Platform : {}", tc.os_arch);
    if let Some(bt) = updater::bundled_toolchain_dir() {
        println!("[OK] bundled engine : {} (all-in-one offline ready)", bt.display());
    } else {
        println!("[INFO] bundled engine : system Rust toolchain");
    }
    match &tc.rustc {
        Some(v) => println!("[OK] rustc : {v}"),
        None => { println!("[FAIL] rustc : not found"); ok = false; }
    }
    match &tc.cargo {
        Some(v) => println!("[OK] cargo : {v}"),
        None => { println!("[FAIL] cargo : not found"); ok = false; }
    }
    println!("[OK] cache : {} ({})", widgets::pretty_bytes(runner::cache_size_bytes()), runner::cache_root().display());
    if let Some(dir) = &exe_dir {
        let lsp = dir.join(if cfg!(windows) { "runex-lsp.exe" } else { "runex-lsp" });
        let studio = dir.join(if cfg!(windows) { "RUNEX-Studio.exe" } else { "RUNEX-Studio" });
        println!("[{}] runex-lsp    : {}", if lsp.is_file() { "OK" } else { "WARN" }, lsp.display());
        println!("[{}] RUNEX-Studio : {}", if studio.is_file() { "OK" } else { "WARN" }, studio.display());
    }
    if let Ok(m) = project::load_manifest(&cwd.join("runex.toml")) {
        println!("[OK] project : {} v{} ({})", m.name, m.version, m.entry);
    } else {
        println!("[INFO] workspace : {}", cwd.display());
    }
    if ok { 0 } else { 1 }
}

fn main() {
    updater::cleanup_old_binaries();
    let _ = updater::activate_bundled_toolchain();
    let args: Vec<String> = env::args().skip(1).collect();
    if args.is_empty() || matches!(args[0].as_str(), "help" | "-h" | "--help") { print_help(); return; }
    if matches!(args[0].as_str(), "--version" | "-V" | "version") {
        println!("runex {} (Rust++ Native Toolchain)", env!("CARGO_PKG_VERSION"));
        return;
    }

    let cwd = env::current_dir().unwrap_or_else(|_| PathBuf::from("."));
    let code = match args[0].as_str() {
        "init" => {
            let mut tpl = "default";
            let mut name_arg: Option<&str> = None;
            for a in &args[1..] {
                match a.as_str() {
                    "--ai" => tpl = "ai",
                    "--data" => tpl = "data",
                    "--web" => tpl = "web",
                    other if !other.starts_with("--") => name_arg = Some(other),
                    _ => {}
                }
            }
            let (target_dir, name) = match name_arg {
                None | Some(".") => (cwd.clone(), cwd.file_name().and_then(|s| s.to_str()).unwrap_or("runex-app").to_string()),
                Some(n) => (cwd.join(n), n.to_string()),
            };
            match project::init_project_template(&target_dir, &name, tpl) {
                Ok(mp) => { println!("[runex] initialized {tpl} project at {}", mp.display()); 0 }
                Err(e) => { eprintln!("[runex] error: {e}"); 1 }
            }
        }
        "add" => {
            let Some(crate_name) = args.get(1) else { eprintln!("Usage: runex add <crate> [version]"); process::exit(2); };
            let ver = args.get(2).map(String::as_str).unwrap_or("*");
            match project::add_dep(&cwd.join("runex.toml"), crate_name, ver) {
                Ok(m) => { println!("[runex] added {crate_name} = \"{ver}\" to {} ({} deps)", m.name, m.deps.len()); 0 }
                Err(e) => { eprintln!("[runex] error: {e}"); 1 }
            }
        }
        "bench" => match resolve_entry(&cwd, &args, BuildProfile::Release) {
            Ok((path, _, _)) => run_bench_cmd(&path, &cwd),
            Err(e) => { eprintln!("[runex bench] {e}"); 2 }
        },
        "install-vscode" => install_vscode_extension(&cwd),
        "fmt" => {
            let check_only = args.iter().any(|a| a == "--check");
            let target = args.get(1).filter(|a| !a.starts_with("--")).map(PathBuf::from).unwrap_or_else(|| cwd.clone());
            if check_only && target.is_file() {
                match fs::read_to_string(&target) {
                    Ok(raw) => {
                        let norm = raw.replace("\r\n", "\n");
                        if rx_fmt::format_rx(&norm) == norm { println!("[runex fmt --check] OK"); 0 }
                        else { eprintln!("[runex fmt --check] unformatted: {}", target.display()); 1 }
                    }
                    Err(e) => { eprintln!("[runex fmt] error: {e}"); 1 }
                }
            } else {
                match rx_fmt::format_path(&target) {
                    Ok(n) => { println!("[runex fmt] formatted {n} file(s)"); 0 }
                    Err(e) => { eprintln!("[runex fmt] error: {e}"); 1 }
                }
            }
        }
        "watch" => {
            let once = args.iter().any(|a| a == "--once");
            let clean_args: Vec<String> = args.iter().filter(|a| a.as_str() != "--once").cloned().collect();
            match resolve_entry(&cwd, &clean_args, BuildProfile::Fast) {
                Ok((path, profile, prog_args)) => run_watch_cmd(&path, &cwd, profile, prog_args, once),
                Err(e) => { eprintln!("[runex watch] {e}"); 2 }
            }
        }
        "bundle" => match resolve_entry(&cwd, &args, BuildProfile::Release) {
            Ok((path, _, _)) => run_bundle_cmd(&path, &cwd),
            Err(e) => { eprintln!("[runex bundle] {e}"); 2 }
        },
        "upgrade" => {
            let check_only = args.iter().any(|a| a == "--check");
            let mut repo = updater::DEFAULT_REPO.to_string();
            let mut local_zip: Option<PathBuf> = None;
            let mut target_dir: Option<PathBuf> = None;
            let mut i = 1usize;
            while i < args.len() {
                match args[i].as_str() {
                    "--repo" if i + 1 < args.len() => { repo = args[i + 1].clone(); i += 2; }
                    "--local" if i + 1 < args.len() => { local_zip = Some(PathBuf::from(&args[i + 1])); i += 2; }
                    "--dir" if i + 1 < args.len() => { target_dir = Some(PathBuf::from(&args[i + 1])); i += 2; }
                    _ => i += 1,
                }
            }
            let install_dir = target_dir.unwrap_or_else(|| {
                env::current_exe().ok().and_then(|p| p.parent().map(Path::to_path_buf)).unwrap_or_else(|| cwd.clone())
            });
            if let Some(zp) = local_zip {
                match updater::upgrade_from_zip(&zp, &install_dir) {
                    Ok(rep) => {
                        println!("[runex upgrade] Updated {} file(s) in {} (bundled toolchain preserved: {})", rep.files_updated, rep.install_dir.display(), rep.preserved_toolchain);
                        0
                    }
                    Err(e) => { eprintln!("[runex upgrade] {e}"); 1 }
                }
            } else if check_only {
                let cur = env!("CARGO_PKG_VERSION");
                match updater::check_latest(&repo) {
                    Ok(rel) => {
                        if updater::is_newer(&rel.version, cur) {
                            println!("[runex upgrade] Update available: v{cur} -> {} ({})", rel.tag, rel.asset_name);
                        } else {
                            println!("[runex upgrade] Up to date (v{cur}; latest on GitHub: {})", rel.tag);
                        }
                        0
                    }
                    Err(e) => { eprintln!("[runex upgrade] {e}"); 1 }
                }
            } else {
                match updater::upgrade_online(&repo, &install_dir) {
                    Ok((rel, Some(rep))) => {
                        println!("[runex upgrade] Upgraded to {} ({} files updated in {}, toolchain preserved: {})", rel.tag, rep.files_updated, rep.install_dir.display(), rep.preserved_toolchain);
                        0
                    }
                    Ok((rel, None)) => {
                        println!("[runex upgrade] Already on latest version v{} (GitHub: {})", env!("CARGO_PKG_VERSION"), rel.tag);
                        0
                    }
                    Err(e) => { eprintln!("[runex upgrade] {e}"); 1 }
                }
            }
        }
        "doctor" => run_doctor_cmd(&cwd),
        "release-check" => {
            let zip_p = cwd.join("dist").join(format!("RUNEX-Studio-v{}-windows-x64.zip", env!("CARGO_PKG_VERSION")));
            let sums_p = cwd.join("dist").join("SHA256SUMS.txt");
            let mut ok = true;
            for p in [&zip_p, &sums_p] {
                if p.is_file() { println!("[OK] {}", p.display()); }
                else { eprintln!("[MISSING] {}", p.display()); ok = false; }
            }
            if let Ok(rem) = Command::new("git").args(["remote", "-v"]).current_dir(&cwd).output() {
                let rtxt = String::from_utf8_lossy(&rem.stdout);
                if rtxt.trim().is_empty() { println!("[INFO] No git remote configured yet (add 'origin' to publish to GitHub Releases)."); }
                else { println!("[OK] Git remotes:\n{}", rtxt.trim()); }
            }
            if ok { 0 } else { 1 }
        }
        "repl" => run_repl(cwd),
        "info" => {
            let tc = toolchain::probe();
            println!("RUNEX v{} ({})", env!("CARGO_PKG_VERSION"), tc.os_arch);
            println!("  rustc : {}", tc.rustc.as_deref().unwrap_or("not found"));
            println!("  cargo : {}", tc.cargo.as_deref().unwrap_or("not found"));
            if let Ok(m) = project::load_manifest(&cwd.join("runex.toml")) {
                println!("Project : {} v{} (entry: {}, profile: {}, deps: {})", m.name, m.version, m.entry, m.profile, m.deps.len());
            }
            0
        }
        "run" => match resolve_entry(&cwd, &args, BuildProfile::Fast) {
            Ok((path, profile, prog_args)) => run_job_and_report(
                JobSpec::run_rx(path.clone(), cwd).with_profile(profile).with_args(prog_args),
                Some(&path),
                false,
            ),
            Err(e) => { eprintln!("[runex] {e}"); 2 }
        },
        "build" => match resolve_entry(&cwd, &args, BuildProfile::Tiny) {
            Ok((path, profile, _)) => run_job_and_report(
                JobSpec::export_rx(path.clone(), cwd.clone()).with_profile(profile).with_export_root(cwd),
                Some(&path),
                false,
            ),
            Err(e) => { eprintln!("[runex] {e}"); 2 }
        },
        "test" => match resolve_entry(&cwd, &args, BuildProfile::Fast) {
            Ok((path, profile, _)) => run_job_and_report(
                JobSpec::run_rx(path.clone(), cwd).with_profile(profile),
                Some(&path),
                false,
            ),
            Err(e) => { eprintln!("[runex] {e}"); 2 }
        },
        "types" => {
            let Some(file) = args.get(1) else { eprintln!("Usage: runex types <file.rx>"); process::exit(2); };
            let path = PathBuf::from(file);
            match fs::read_to_string(&path) {
                Ok(src) => {
                    let rep = compiler::analyze_file(&path, &src);
                    if rep.errors.is_empty() {
                        println!("[runex types] OK - {} statements, {} inferred symbols (0 errors)", rep.stmts.len(), rep.symbols.len());
                        0
                    } else {
                        for e in &rep.errors { eprintln!("{}:{}:{} error: {}", path.display(), e.line, e.col, e.message); }
                        1
                    }
                }
                Err(e) => { eprintln!("Cannot read {}: {e}", path.display()); 1 }
            }
        }
        "ast" => {
            let Some(file) = args.get(1) else { eprintln!("Usage: runex ast <file.rx>"); process::exit(2); };
            let path = PathBuf::from(file);
            match fs::read_to_string(&path) {
                Ok(src) => {
                    let rep = compiler::analyze_file(&path, &src);
                    print!("{}", rep.format_summary());
                    if rep.errors.is_empty() { 0 } else { 1 }
                }
                Err(e) => { eprintln!("Cannot read {}: {e}", path.display()); 1 }
            }
        }
        "doc" => {
            let Some(file) = args.get(1) else { eprintln!("Usage: runex doc <file.rx>"); process::exit(2); };
            let path = PathBuf::from(file);
            match fs::read_to_string(&path) {
                Ok(src) => {
                    let title = path.file_name().and_then(|s| s.to_str()).unwrap_or("module.rx");
                    print!("{}", compiler::generate_docs(&src, title));
                    0
                }
                Err(e) => { eprintln!("Cannot read {}: {e}", path.display()); 1 }
            }
        }
        "check" => {
            let Some(file) = args.get(1) else { eprintln!("Usage: runex check <file.rx>"); process::exit(2); };
            let path = PathBuf::from(file);
            run_job_and_report(JobSpec::build_rx(path.clone(), cwd).with_profile(BuildProfile::Fast), Some(&path), false)
        }
        "emit-rust" => {
            let Some(file) = args.get(1) else { eprintln!("Usage: runex emit-rust <file.rx>"); process::exit(2); };
            let path = PathBuf::from(file);
            match fs::read_to_string(&path) {
                Ok(src) => {
                    let res = transpiler::transpile_file(&path, &src);
                    if res.has_errors() { for e in res.errors { eprintln!("RX line {}: {}", e.line, e.message); } 1 }
                    else { print!("{}", res.rust_code); 0 }
                }
                Err(e) => { eprintln!("Cannot read {}: {e}", path.display()); 1 }
            }
        }
        "emit-asm" => {
            let Some(file) = args.get(1) else { eprintln!("Usage: runex emit-asm <file.rx>"); process::exit(2); };
            let path = PathBuf::from(file);
            run_job_and_report(JobSpec::asm(path.clone(), cwd), Some(&path), false)
        }
        "new" => {
            let Some(name) = args.get(1) else { eprintln!("Usage: runex new <name> [--hello|--full|--web|--cli|--lib|--app]"); process::exit(2); };
            let kind = match args.get(2).map(String::as_str).unwrap_or("--full") {
                "--hello" => TemplateKind::RxHello,
                "--web" => TemplateKind::RxWebServer,
                "--cli" => TemplateKind::CargoRustCli,
                "--lib" => TemplateKind::CargoRustLib,
                "--app" => TemplateKind::CargoRxApp,
                _ => TemplateKind::RxFullPower,
            };
            match templates::create(&ProjectSpec::new(kind, name, &cwd)) {
                Ok(sc) => { println!("[runex] created {} in {}", kind.label(), sc.root.display()); 0 }
                Err(e) => { eprintln!("[runex] error: {e}"); 1 }
            }
        }
        "rea" => {
            let Some(bin) = args.get(1) else { eprintln!("Usage: runex rea <binary_path>"); process::exit(2); };
            let report = rea::analyze_file(&PathBuf::from(bin));
            match (report.info, report.error) {
                (Some(info), _) => {
                    println!("File: {} | {} ({}) | {} | SHA-256: {}", info.file_name, info.format.label(), info.arch, widgets::pretty_bytes(info.size), info.sha256);
                    0
                }
                (_, Some(e)) => { eprintln!("[runex rea] {e}"); 1 }
                _ => 1,
            }
        }
        "cache" => match args.get(1).map(String::as_str).unwrap_or("status") {
            "clean" => { println!("[runex] freed {}", widgets::pretty_bytes(runner::clean_user_cache())); 0 }
            "prune" => {
                let keep = args.get(2).and_then(|s| s.parse::<usize>().ok()).unwrap_or(24);
                let (n, freed) = updater::prune_rx_cache(keep);
                println!("[runex] pruned {n} old file(s), freed {} (kept newest {keep})", widgets::pretty_bytes(freed));
                0
            }
            _ => { println!("[runex] cache: {} at {}", widgets::pretty_bytes(runner::cache_size_bytes()), runner::cache_root().display()); 0 }
        },
        other => { eprintln!("Unknown command `{other}`. Run `runex help` for usage."); 2 }
    };
    process::exit(code);
}