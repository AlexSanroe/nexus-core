//! RUNEX (`Rust++`) → Real Rust transpiler.
//!
//! The parser is line-oriented but every scan is character-based. Strings and
//! comments are skipped correctly, all slicing happens on UTF-8 boundaries, and
//! no byte is ever reinterpreted as a `char`. The generated Rust is ordinary,
//! readable Rust with a small runtime prelude.

use std::collections::HashSet;
use std::fs;
use std::path::{Path, PathBuf};

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct CrateDep {
    pub name: String,
    pub version: String,
    pub features: Vec<String>,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TranspileError {
    pub line: usize,
    pub message: String,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct LineMap {
    rust_to_nx: Vec<(usize, usize)>,
    nx_to_rust: Vec<(usize, usize)>,
}

impl LineMap {
    pub fn nx_for_rust(&self, rust_line: usize) -> Option<usize> {
        self.rust_to_nx
            .binary_search_by_key(&rust_line, |&(r, _)| r)
            .ok()
            .map(|i| self.rust_to_nx[i].1)
    }

    pub fn rust_for_nx(&self, nx_line: usize) -> Option<usize> {
        self.nx_to_rust
            .binary_search_by_key(&nx_line, |&(n, _)| n)
            .ok()
            .map(|i| self.nx_to_rust[i].1)
    }

    /// Nearest mapping at or before `rust_line`, used for diagnostics that
    /// point at a generated statement on the same logical source line.
    pub fn nx_for_rust_nearest(&self, rust_line: usize) -> Option<usize> {
        if let Some(exact) = self.nx_for_rust(rust_line) {
            return Some(exact);
        }
        let idx = self
            .rust_to_nx
            .partition_point(|&(r, _)| r <= rust_line);
        if idx == 0 {
            None
        } else {
            let (r, nx) = self.rust_to_nx[idx - 1];
            if rust_line - r <= 4 {
                Some(nx)
            } else {
                None
            }
        }
    }

    pub fn is_empty(&self) -> bool {
        self.rust_to_nx.is_empty()
    }

    pub fn mapping_len(&self) -> usize {
        self.rust_to_nx.len()
    }

    fn add(&mut self, rust_line: usize, nx_line: usize) {
        if nx_line == 0 {
            return;
        }
        self.rust_to_nx.push((rust_line, nx_line));
        if !self.nx_to_rust.iter().any(|&(n, _)| n == nx_line) {
            self.nx_to_rust.push((nx_line, rust_line));
        }
    }

    fn finalize(&mut self) {
        self.rust_to_nx.sort_unstable();
        self.rust_to_nx.dedup_by_key(|e| e.0);
        self.nx_to_rust.sort_unstable();
    }
}

#[derive(Clone, Debug)]
pub struct TranspileResult {
    pub rust_code: String,
    pub crates: Vec<CrateDep>,
    pub line_map: LineMap,
    pub errors: Vec<TranspileError>,
}

impl TranspileResult {
    pub fn has_errors(&self) -> bool {
        !self.errors.is_empty()
    }
}

const PRELUDE: &str = r##"#![allow(unused_variables, unused_mut, dead_code, unused_imports, unused_parens, non_snake_case, unreachable_code, irrefutable_let_patterns)]
use std::collections::HashMap;
use std::fs::{self, OpenOptions};
use std::io::{self, Read, Write};
use std::path::Path;
use std::sync::OnceLock;
use std::time::{Duration, Instant};

static NX_START: OnceLock<Instant> = OnceLock::new();

pub trait NxShow {
    fn nx_show(&self) -> String;
}

impl NxShow for str {
    fn nx_show(&self) -> String { self.to_string() }
}
impl<T: NxShow + ?Sized> NxShow for &T {
    fn nx_show(&self) -> String { (*self).nx_show() }
}
impl NxShow for String {
    fn nx_show(&self) -> String { self.clone() }
}
macro_rules! nx_show_num {
    ($($t:ty),* $(,)?) => {$(
        impl NxShow for $t {
            fn nx_show(&self) -> String { self.to_string() }
        }
    )*};
}
nx_show_num!(i8, i16, i32, i64, i128, isize, u8, u16, u32, u64, u128, usize, f32, f64, bool, char);
impl<T: NxShow> NxShow for Vec<T> {
    fn nx_show(&self) -> String {
        let parts: Vec<String> = self.iter().map(|v| v.nx_show()).collect();
        format!("[{}]", parts.join(", "))
    }
}
impl<T: NxShow> NxShow for Option<T> {
    fn nx_show(&self) -> String {
        match self { Some(v) => v.nx_show(), None => "none".to_string() }
    }
}
impl<K: NxShow, V: NxShow> NxShow for HashMap<K, V> {
    fn nx_show(&self) -> String {
        let mut parts: Vec<String> = self
            .iter()
            .map(|(k, v)| format!("{}: {}", k.nx_show(), v.nx_show()))
            .collect();
        parts.sort();
        format!("{{{}}}", parts.join(", "))
    }
}
impl<T: NxShow, E: std::fmt::Display> NxShow for Result<T, E> {
    fn nx_show(&self) -> String {
        match self { Ok(v) => v.nx_show(), Err(e) => format!("err({})", e) }
    }
}

#[inline(always)]
fn nx_str<T: NxShow + ?Sized>(v: &T) -> String { v.nx_show() }

#[inline(always)]
fn nx_say<T: NxShow + ?Sized>(v: &T) {
    println!("{}", v.nx_show());
    let _ = io::stdout().flush();
}

#[inline(always)]
fn nx_as_str<T: AsRef<str> + ?Sized>(v: &T) -> &str { v.as_ref() }

fn nx_ask<S: AsRef<str>>(prompt: S) -> String {
    print!("{}", prompt.as_ref());
    let _ = io::stdout().flush();
    let mut buf = String::new();
    let _ = io::stdin().read_line(&mut buf);
    buf.trim_end_matches(&['\r', '\n'][..]).to_string()
}

fn nx_asknum<S: AsRef<str>>(prompt: S) -> f64 {
    nx_ask(prompt).trim().parse::<f64>().unwrap_or(0.0)
}

fn nx_file_save<P: AsRef<str>, C: AsRef<str>>(path: P, content: C) {
    let p = Path::new(path.as_ref());
    if let Some(parent) = p.parent() {
        if !parent.as_os_str().is_empty() { let _ = fs::create_dir_all(parent); }
    }
    fs::write(p, content.as_ref()).expect("RUNEX file.save failed");
}

fn nx_file_append<P: AsRef<str>, C: AsRef<str>>(path: P, content: C) {
    let p = Path::new(path.as_ref());
    if let Some(parent) = p.parent() {
        if !parent.as_os_str().is_empty() { let _ = fs::create_dir_all(parent); }
    }
    let mut f = OpenOptions::new().create(true).append(true).open(p).expect("RUNEX file.append failed");
    let _ = f.write_all(content.as_ref().as_bytes());
}

fn nx_file_read<P: AsRef<str>>(path: P) -> String {
    fs::read_to_string(path.as_ref()).expect("RUNEX file.read failed")
}

fn nx_file_lines<P: AsRef<str>>(path: P) -> Vec<String> {
    nx_file_read(path).lines().map(|l| l.to_string()).collect()
}

fn nx_file_exists<P: AsRef<str>>(path: P) -> bool {
    Path::new(path.as_ref()).exists()
}

fn nx_env_get<K: AsRef<str>>(key: K) -> String {
    std::env::var(key.as_ref()).unwrap_or_default()
}

fn nx_os_name() -> String { std::env::consts::OS.to_string() }
fn nx_os_arch() -> String { std::env::consts::ARCH.to_string() }
fn nx_os_cpus() -> i64 {
    std::thread::available_parallelism().map(|n| n.get() as i64).unwrap_or(1)
}

fn nx_sleep(ms: i64) {
    if ms > 0 { std::thread::sleep(Duration::from_millis(ms as u64)); }
}

fn nx_now_ms() -> f64 {
    let t0 = NX_START.get_or_init(Instant::now);
    t0.elapsed().as_secs_f64() * 1000.0
}

fn nx_sum<T: Copy + Default + std::ops::Add<Output = T>>(v: &[T]) -> T { v.iter().copied().fold(T::default(), |a, b| a + b) }

pub trait NxListExt<T> {
    fn add(&mut self, value: T);
    fn count(&self) -> i64;
}
impl<T> NxListExt<T> for Vec<T> {
    fn add(&mut self, value: T) { self.push(value); }
    fn count(&self) -> i64 { self.len() as i64 }
}

pub trait NxTextExt {
    fn upper(&self) -> String;
    fn lower(&self) -> String;
    fn count(&self) -> i64;
}
impl NxTextExt for str {
    fn upper(&self) -> String { self.to_uppercase() }
    fn lower(&self) -> String { self.to_lowercase() }
    fn count(&self) -> i64 { self.chars().count() as i64 }
}

pub trait NxTextMoreExt {
    fn trimmed(&self) -> String;
    fn split_by(&self, sep: &str) -> Vec<String>;
    fn replace_all(&self, from: &str, to: &str) -> String;
    fn has(&self, sub: &str) -> bool;
    fn starts(&self, prefix: &str) -> bool;
    fn ends(&self, suffix: &str) -> bool;
    fn words(&self) -> Vec<String>;
    fn to_int(&self) -> i64;
    fn to_float(&self) -> f64;
}
impl NxTextMoreExt for str {
    fn trimmed(&self) -> String { self.trim().to_string() }
    fn split_by(&self, sep: &str) -> Vec<String> { self.split(sep).map(|s| s.to_string()).collect() }
    fn replace_all(&self, from: &str, to: &str) -> String { self.replace(from, to) }
    fn has(&self, sub: &str) -> bool { self.contains(sub) }
    fn starts(&self, prefix: &str) -> bool { self.starts_with(prefix) }
    fn ends(&self, suffix: &str) -> bool { self.ends_with(suffix) }
    fn words(&self) -> Vec<String> { self.split_whitespace().map(|s| s.to_string()).collect() }
    fn to_int(&self) -> i64 { self.trim().parse::<i64>().unwrap_or(0) }
    fn to_float(&self) -> f64 { self.trim().parse::<f64>().unwrap_or(0.0) }
}

pub trait NxListCloneExt<T: Clone> {
    fn first_item(&self) -> Option<T>;
    fn last_item(&self) -> Option<T>;
    fn reversed(&self) -> Vec<T>;
}
impl<T: Clone> NxListCloneExt<T> for Vec<T> {
    fn first_item(&self) -> Option<T> { self.first().cloned() }
    fn last_item(&self) -> Option<T> { self.last().cloned() }
    fn reversed(&self) -> Vec<T> { let mut v = self.clone(); v.reverse(); v }
}

pub trait NxListOrdExt<T: Clone + Ord> {
    fn sorted_list(&self) -> Vec<T>;
}
impl<T: Clone + Ord> NxListOrdExt<T> for Vec<T> {
    fn sorted_list(&self) -> Vec<T> { let mut v = self.clone(); v.sort(); v }
}

pub trait NxNum { fn nx_f64(self) -> f64; }
impl NxNum for i64 { fn nx_f64(self) -> f64 { self as f64 } }
impl NxNum for i32 { fn nx_f64(self) -> f64 { self as f64 } }
impl NxNum for usize { fn nx_f64(self) -> f64 { self as f64 } }
impl NxNum for f64 { fn nx_f64(self) -> f64 { self } }
impl NxNum for f32 { fn nx_f64(self) -> f64 { self as f64 } }

fn nx_avg<T: NxAsF64>(v: &[T]) -> f64 { if v.is_empty() { 0.0 } else { v.iter().map(|x| x.nx_f64()).sum::<f64>() / v.len() as f64 } }
fn nx_min_of<T: PartialOrd + Copy + Default>(v: &[T]) -> T { let mut it = v.iter().copied(); let Some(mut b) = it.next() else { return T::default(); }; for x in it { if x < b { b = x; } } b }
fn nx_max_of<T: PartialOrd + Copy + Default>(v: &[T]) -> T { let mut it = v.iter().copied(); let Some(mut b) = it.next() else { return T::default(); }; for x in it { if x > b { b = x; } } b }
fn nx_sort<T: Clone + Ord>(items: &[T]) -> Vec<T> { let mut v = items.to_vec(); v.sort(); v }
fn nx_reverse<T: Clone>(items: &[T]) -> Vec<T> { let mut v = items.to_vec(); v.reverse(); v }

pub trait NxLen { fn nx_len(&self) -> i64; }
impl NxLen for str { fn nx_len(&self) -> i64 { self.chars().count() as i64 } }
impl NxLen for String { fn nx_len(&self) -> i64 { self.chars().count() as i64 } }
impl<T: NxLen + ?Sized> NxLen for &T { fn nx_len(&self) -> i64 { (*self).nx_len() } }
impl<T> NxLen for Vec<T> { fn nx_len(&self) -> i64 { self.len() as i64 } }
impl<T> NxLen for [T] { fn nx_len(&self) -> i64 { self.len() as i64 } }
impl<K, V> NxLen for HashMap<K, V> { fn nx_len(&self) -> i64 { self.len() as i64 } }
fn nx_len<T: NxLen + ?Sized>(v: &T) -> i64 { v.nx_len() }

fn nx_ask_yes_no<S: AsRef<str>>(prompt: S) -> bool {
    let ans = nx_ask(prompt).trim().to_ascii_lowercase();
    matches!(ans.as_str(), "y" | "yes" | "true" | "1")
}

fn nx_web_get<U: AsRef<str>>(url: U) -> String {
    let u = url.as_ref().trim();
    if let Ok(o) = std::process::Command::new("curl")
        .args(["-sL", "--max-time", "10", u])
        .output()
    {
        if o.status.success() {
            return String::from_utf8_lossy(&o.stdout).to_string();
        }
    }
    if let Some(rest) = u.strip_prefix("http://") {
        let (host_port, path) = match rest.find('/') {
            Some(i) => (&rest[..i], &rest[i..]),
            None => (rest, "/"),
        };
        let (host, port) = match host_port.split_once(':') {
            Some((h, p)) => (h, p.parse::<i64>().unwrap_or(80)),
            None => (host_port, 80),
        };
        return nx_net_http_get(host, port, path);
    }
    String::new()
}

fn nx_open_url<U: AsRef<str>>(url: U) {
    let u = url.as_ref();
    #[cfg(windows)]
    { let _ = std::process::Command::new("cmd").args(["/C", "start", "", u]).spawn(); }
    #[cfg(target_os = "macos")]
    { let _ = std::process::Command::new("open").arg(u).spawn(); }
    #[cfg(all(unix, not(target_os = "macos")))]
    { let _ = std::process::Command::new("xdg-open").arg(u).spawn(); }
}

fn nx_math_sqrt<N: NxNum>(x: N) -> f64 { x.nx_f64().sqrt() }
fn nx_math_pow<A: NxNum, B: NxNum>(a: A, b: B) -> f64 { a.nx_f64().powf(b.nx_f64()) }
fn nx_math_abs<N: NxNum>(x: N) -> f64 { x.nx_f64().abs() }
fn nx_math_round<N: NxNum>(x: N) -> f64 { x.nx_f64().round() }
fn nx_math_floor<N: NxNum>(x: N) -> f64 { x.nx_f64().floor() }
fn nx_math_ceil<N: NxNum>(x: N) -> f64 { x.nx_f64().ceil() }
fn nx_math_sin<N: NxNum>(x: N) -> f64 { x.nx_f64().sin() }
fn nx_math_cos<N: NxNum>(x: N) -> f64 { x.nx_f64().cos() }
fn nx_math_pi() -> f64 { std::f64::consts::PI }

fn nx_math_rand(lo: i64, hi: i64) -> i64 {
    use std::sync::atomic::{AtomicU64, Ordering};
    static SEED: AtomicU64 = AtomicU64::new(0);
    let mut s = SEED.load(Ordering::Relaxed);
    if s == 0 {
        let t = std::time::SystemTime::now()
            .duration_since(std::time::UNIX_EPOCH)
            .map(|d| d.as_nanos() as u64)
            .unwrap_or(0x9e37_79b9_7f4a_7c15);
        s = t ^ 0x9e37_79b9_7f4a_7c15;
    }
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    SEED.store(s, Ordering::Relaxed);
    if hi <= lo { return lo; }
    let span = (hi - lo + 1) as u64;
    lo + (s % span) as i64
}

fn nx_io_w<P: AsRef<str>, D: AsRef<str>>(path: P, data: D) -> bool {
    let p = Path::new(path.as_ref());
    if let Some(par) = p.parent() {
        if !par.as_os_str().is_empty() { let _ = fs::create_dir_all(par); }
    }
    fs::write(p, data.as_ref()).is_ok()
}
fn nx_io_a<P: AsRef<str>, D: AsRef<str>>(path: P, data: D) -> bool {
    let p = Path::new(path.as_ref());
    if let Some(par) = p.parent() {
        if !par.as_os_str().is_empty() { let _ = fs::create_dir_all(par); }
    }
    fs::OpenOptions::new()
        .create(true)
        .append(true)
        .open(p)
        .and_then(|mut f| f.write_all(data.as_ref().as_bytes()))
        .is_ok()
}
fn nx_io_r<P: AsRef<str>>(path: P) -> String {
    fs::read_to_string(path.as_ref()).unwrap_or_default()
}
fn nx_file_read_or<P: AsRef<str>, D: AsRef<str>>(path: P, fallback: D) -> String {
    fs::read_to_string(path.as_ref()).unwrap_or_else(|_| fallback.as_ref().to_string())
}
fn nx_file_delete<P: AsRef<str>>(path: P) -> bool {
    let p = Path::new(path.as_ref());
    if p.is_dir() { fs::remove_dir_all(p).is_ok() } else { fs::remove_file(p).is_ok() }
}
fn nx_file_mkdir<P: AsRef<str>>(path: P) -> bool { fs::create_dir_all(path.as_ref()).is_ok() }
fn nx_file_list<P: AsRef<str>>(dir: P) -> Vec<String> {
    let mut out = Vec::new();
    if let Ok(rd) = fs::read_dir(dir.as_ref()) {
        for ent in rd.flatten() {
            out.push(ent.file_name().to_string_lossy().to_string());
        }
    }
    out.sort();
    out
}
fn nx_file_size<P: AsRef<str>>(path: P) -> i64 {
    fs::metadata(path.as_ref()).map(|m| m.len() as i64).unwrap_or(-1)
}

fn nx_sys_run<S: AsRef<str>>(cmd: S) -> String {
    #[cfg(windows)]
    let out = std::process::Command::new("cmd").args(["/C", cmd.as_ref()]).output();
    #[cfg(not(windows))]
    let out = std::process::Command::new("sh").args(["-c", cmd.as_ref()]).output();
    match out {
        Ok(o) => String::from_utf8_lossy(&o.stdout).trim_end().to_string(),
        Err(e) => format!("error: {}", e),
    }
}
fn nx_sys_args() -> Vec<String> { std::env::args().collect() }
fn nx_sys_exit(code: i64) -> ! { std::process::exit(code as i32) }

fn nx_net_tcp_ping<S: AsRef<str>>(host: S, port: i64) -> bool {
    std::net::TcpStream::connect((host.as_ref(), port as u16)).is_ok()
}
fn nx_net_http_get<H: AsRef<str>, P: AsRef<str>>(host: H, port: i64, path: P) -> String {
    let Ok(mut stream) = std::net::TcpStream::connect((host.as_ref(), port as u16)) else {
        return String::new();
    };
    let _ = stream.set_read_timeout(Some(Duration::from_secs(5)));
    let req = format!(
        "GET {} HTTP/1.1\r\nHost: {}\r\nConnection: close\r\n\r\n",
        path.as_ref(),
        host.as_ref()
    );
    if stream.write_all(req.as_bytes()).is_err() { return String::new(); }
    let mut resp = String::new();
    let _ = stream.read_to_string(&mut resp);
    resp
}
fn nx_net_serve_once<B: AsRef<str>>(port: i64, body: B) -> String {
    let addr = format!("127.0.0.1:{}", port);
    let Ok(listener) = std::net::TcpListener::bind(&addr) else {
        return format!("failed to bind {}", addr);
    };
    if let Ok((mut stream, peer)) = listener.accept() {
        let mut buf = [0u8; 2048];
        let n = stream.read(&mut buf).unwrap_or(0);
        let req_line = String::from_utf8_lossy(&buf[..n])
            .lines()
            .next()
            .unwrap_or("")
            .to_string();
        let b = body.as_ref();
        let resp = format!(
            "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
            b.len(),
            b
        );
        let _ = stream.write_all(resp.as_bytes());
        let _ = stream.flush();
        format!("{} from {}", req_line, peer)
    } else {
        "accept failed".to_string()
    }
}

fn nx_json_escape<S: AsRef<str>>(s: S) -> String {
    let mut out = String::with_capacity(s.as_ref().len() + 4);
    for ch in s.as_ref().chars() {
        match ch {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c => out.push(c),
        }
    }
    out
}
fn nx_json_pair<K: AsRef<str>, V: NxShow>(k: K, v: V) -> String {
    format!("\"{}\": \"{}\"", nx_json_escape(k.as_ref()), nx_json_escape(v.nx_show()))
}
fn nx_json_object(pairs: &[String]) -> String {
    format!("{{{}}}", pairs.join(", "))
}

pub trait NxJson { fn nx_json(&self) -> String; }
impl NxJson for str { fn nx_json(&self) -> String { format!("\"{}\"", nx_json_escape(self)) } }
impl NxJson for String { fn nx_json(&self) -> String { format!("\"{}\"", nx_json_escape(self)) } }
impl<T: NxJson + ?Sized> NxJson for &T { fn nx_json(&self) -> String { (*self).nx_json() } }
impl NxJson for bool { fn nx_json(&self) -> String { self.to_string() } }
macro_rules! nx_json_num {
    ($($t:ty),* $(,)?) => {$( impl NxJson for $t { fn nx_json(&self) -> String { self.to_string() } } )*};
}
nx_json_num!(i8, i16, i32, i64, i128, isize, u8, u16, u32, u64, u128, usize, f32, f64);
impl<T: NxJson> NxJson for Vec<T> {
    fn nx_json(&self) -> String {
        let parts: Vec<String> = self.iter().map(|v| v.nx_json()).collect();
        format!("[{}]", parts.join(", "))
    }
}
impl<K: AsRef<str>, V: NxJson> NxJson for HashMap<K, V> {
    fn nx_json(&self) -> String {
        let mut parts: Vec<String> = self
            .iter()
            .map(|(k, v)| format!("\"{}\": {}", nx_json_escape(k.as_ref()), v.nx_json()))
            .collect();
        parts.sort();
        format!("{{{}}}", parts.join(", "))
    }
}
fn nx_json_from<T: NxJson + ?Sized>(v: &T) -> String { v.nx_json() }

fn nx_panic_msg(payload: &Box<dyn std::any::Any + Send>) -> String {
    if let Some(s) = payload.downcast_ref::<&str>() {
        (*s).to_string()
    } else if let Some(s) = payload.downcast_ref::<String>() {
        s.clone()
    } else {
        "runtime error".to_string()
    }
}

thread_local! {
    static NX_TRY_DEPTH: std::cell::Cell<u32> = const { std::cell::Cell::new(0) };
}
static NX_PANIC_HOOK_ONCE: std::sync::Once = std::sync::Once::new();

fn nx_try<F: FnOnce()>(f: F) -> Result<(), String> {
    NX_PANIC_HOOK_ONCE.call_once(|| {
        let prev = std::panic::take_hook();
        std::panic::set_hook(Box::new(move |info| {
            let quiet = NX_TRY_DEPTH.with(|d| d.get() > 0);
            if !quiet {
                prev(info);
            }
        }));
    });
    struct TryGuard;
    impl Drop for TryGuard {
        fn drop(&mut self) {
            NX_TRY_DEPTH.with(|d| d.set(d.get().saturating_sub(1)));
        }
    }
    NX_TRY_DEPTH.with(|d| d.set(d.get() + 1));
    let _guard = TryGuard;
    std::panic::catch_unwind(std::panic::AssertUnwindSafe(f)).map_err(|p| nx_panic_msg(&p))
}

#[derive(Clone, Debug, PartialEq)]
pub enum NxJsonVal {
    Null,
    Bool(bool),
    Num(f64),
    Str(String),
    Arr(Vec<NxJsonVal>),
    Obj(HashMap<String, NxJsonVal>),
}

impl NxShow for NxJsonVal {
    fn nx_show(&self) -> String {
        match self {
            NxJsonVal::Null => "null".to_string(),
            NxJsonVal::Bool(b) => b.to_string(),
            NxJsonVal::Num(n) => {
                if n.fract() == 0.0 && n.abs() < 1e15 {
                    format!("{}", *n as i64)
                } else {
                    n.to_string()
                }
            }
            NxJsonVal::Str(s) => format!("\"{}\"", nx_json_escape(s)),
            NxJsonVal::Arr(items) => {
                let parts: Vec<String> = items.iter().map(|v| v.nx_show()).collect();
                format!("[{}]", parts.join(", "))
            }
            NxJsonVal::Obj(map) => {
                let mut parts: Vec<String> = map
                    .iter()
                    .map(|(k, v)| format!("\"{}\": {}", nx_json_escape(k), v.nx_show()))
                    .collect();
                parts.sort();
                format!("{{{}}}", parts.join(", "))
            }
        }
    }
}

impl NxJson for NxJsonVal {
    fn nx_json(&self) -> String { self.nx_show() }
}

impl NxLen for NxJsonVal {
    fn nx_len(&self) -> i64 { self.len() }
}

impl NxJsonVal {
    fn get<K: AsRef<str>>(&self, key: K) -> NxJsonVal {
        match self {
            NxJsonVal::Obj(m) => m.get(key.as_ref()).cloned().unwrap_or(NxJsonVal::Null),
            _ => NxJsonVal::Null,
        }
    }
    fn at(&self, idx: i64) -> NxJsonVal {
        if idx < 0 { return NxJsonVal::Null; }
        match self {
            NxJsonVal::Arr(v) => v.get(idx as usize).cloned().unwrap_or(NxJsonVal::Null),
            _ => NxJsonVal::Null,
        }
    }
    fn as_text(&self) -> String {
        match self {
            NxJsonVal::Str(s) => s.clone(),
            NxJsonVal::Null => String::new(),
            other => other.nx_show(),
        }
    }
    fn as_int(&self) -> i64 {
        match self {
            NxJsonVal::Num(n) => *n as i64,
            NxJsonVal::Str(s) => s.trim().parse::<i64>().unwrap_or(0),
            NxJsonVal::Bool(b) => if *b { 1 } else { 0 },
            _ => 0,
        }
    }
    fn as_float(&self) -> f64 {
        match self {
            NxJsonVal::Num(n) => *n,
            NxJsonVal::Str(s) => s.trim().parse::<f64>().unwrap_or(0.0),
            _ => 0.0,
        }
    }
    fn as_bool(&self) -> bool {
        match self {
            NxJsonVal::Bool(b) => *b,
            NxJsonVal::Num(n) => *n != 0.0,
            NxJsonVal::Str(s) => s.eq_ignore_ascii_case("true"),
            _ => false,
        }
    }
    fn len(&self) -> i64 {
        match self {
            NxJsonVal::Arr(v) => v.len() as i64,
            NxJsonVal::Obj(m) => m.len() as i64,
            NxJsonVal::Str(s) => s.chars().count() as i64,
            _ => 0,
        }
    }
    fn exists<K: AsRef<str>>(&self, key: K) -> bool {
        match self {
            NxJsonVal::Obj(m) => m.contains_key(key.as_ref()),
            _ => false,
        }
    }
}

struct NxJsonParser<'a> { b: &'a [u8], i: usize }
impl<'a> NxJsonParser<'a> {
    fn ws(&mut self) {
        while self.i < self.b.len() && matches!(self.b[self.i], b' ' | b'\t' | b'\r' | b'\n') {
            self.i += 1;
        }
    }
    fn peek(&self) -> Option<u8> { self.b.get(self.i).copied() }
    fn parse_val(&mut self) -> Option<NxJsonVal> {
        self.ws();
        match self.peek()? {
            b'"' => self.parse_str().map(NxJsonVal::Str),
            b'{' => self.parse_obj(),
            b'[' => self.parse_arr(),
            b't' if self.b[self.i..].starts_with(b"true") => { self.i += 4; Some(NxJsonVal::Bool(true)) }
            b'f' if self.b[self.i..].starts_with(b"false") => { self.i += 5; Some(NxJsonVal::Bool(false)) }
            b'n' if self.b[self.i..].starts_with(b"null") => { self.i += 4; Some(NxJsonVal::Null) }
            b'-' | b'0'..=b'9' => self.parse_num(),
            _ => None,
        }
    }
    fn parse_str(&mut self) -> Option<String> {
        if self.peek()? != b'"' { return None; }
        self.i += 1;
        let mut out = String::new();
        while self.i < self.b.len() {
            let c = self.b[self.i];
            if c == b'"' { self.i += 1; return Some(out); }
            if c == b'\\' {
                self.i += 1;
                let esc = *self.b.get(self.i)?;
                self.i += 1;
                match esc {
                    b'"' => out.push('"'),
                    b'\\' => out.push('\\'),
                    b'/' => out.push('/'),
                    b'n' => out.push('\n'),
                    b'r' => out.push('\r'),
                    b't' => out.push('\t'),
                    b'u' if self.i + 4 <= self.b.len() => {
                        if let Ok(hex) = std::str::from_utf8(&self.b[self.i..self.i + 4]) {
                            if let Ok(code) = u32::from_str_radix(hex, 16) {
                                if let Some(ch) = char::from_u32(code) { out.push(ch); }
                            }
                        }
                        self.i += 4;
                    }
                    other => out.push(other as char),
                }
            } else {
                let s = std::str::from_utf8(&self.b[self.i..]).ok()?;
                let ch = s.chars().next()?;
                out.push(ch);
                self.i += ch.len_utf8();
            }
        }
        None
    }
    fn parse_num(&mut self) -> Option<NxJsonVal> {
        let start = self.i;
        if self.peek() == Some(b'-') { self.i += 1; }
        while self.i < self.b.len() && matches!(self.b[self.i], b'0'..=b'9' | b'.' | b'e' | b'E' | b'+' | b'-') {
            self.i += 1;
        }
        let s = std::str::from_utf8(&self.b[start..self.i]).ok()?;
        s.parse::<f64>().ok().map(NxJsonVal::Num)
    }
    fn parse_arr(&mut self) -> Option<NxJsonVal> {
        self.i += 1;
        let mut out = Vec::new();
        self.ws();
        if self.peek() == Some(b']') { self.i += 1; return Some(NxJsonVal::Arr(out)); }
        loop {
            out.push(self.parse_val()?);
            self.ws();
            match self.peek()? {
                b',' => self.i += 1,
                b']' => { self.i += 1; return Some(NxJsonVal::Arr(out)); }
                _ => return None,
            }
        }
    }
    fn parse_obj(&mut self) -> Option<NxJsonVal> {
        self.i += 1;
        let mut out = HashMap::new();
        self.ws();
        if self.peek() == Some(b'}') { self.i += 1; return Some(NxJsonVal::Obj(out)); }
        loop {
            self.ws();
            let k = self.parse_str()?;
            self.ws();
            if self.peek()? != b':' { return None; }
            self.i += 1;
            let v = self.parse_val()?;
            out.insert(k, v);
            self.ws();
            match self.peek()? {
                b',' => self.i += 1,
                b'}' => { self.i += 1; return Some(NxJsonVal::Obj(out)); }
                _ => return None,
            }
        }
    }
}

fn nx_json_parse<S: AsRef<str>>(raw: S) -> NxJsonVal {
    let mut p = NxJsonParser { b: raw.as_ref().as_bytes(), i: 0 };
    p.parse_val().unwrap_or(NxJsonVal::Null)
}

fn nx_web_router_limit<M: std::borrow::Borrow<HashMap<String, String>>>(port: i64, routes: M, max_requests: i64) -> i64 {
    let addr = format!("127.0.0.1:{}", port);
    let Ok(listener) = std::net::TcpListener::bind(&addr) else { return 0; };
    let map = std::sync::Arc::new(routes.borrow().clone());
    let mut served = 0i64;
    for stream in listener.incoming().flatten() {
        let map = std::sync::Arc::clone(&map);
        std::thread::spawn(move || {
            let mut stream = stream;
            let _ = stream.set_read_timeout(Some(Duration::from_secs(5)));
            let mut buf = [0u8; 4096];
            let n = stream.read(&mut buf).unwrap_or(0);
            let req = String::from_utf8_lossy(&buf[..n]);
            let path = req
                .lines()
                .next()
                .and_then(|l| l.split_whitespace().nth(1))
                .unwrap_or("/");
            let (status, body) = if let Some(b) = map.get(path).or_else(|| map.get("*")) {
                ("200 OK", b.as_str())
            } else {
                ("404 Not Found", "404 Not Found")
            };
            let trimmed = body.trim_start();
            let ctype = if trimmed.starts_with('{') || trimmed.starts_with('[') {
                "application/json; charset=utf-8"
            } else if trimmed.starts_with('<') {
                "text/html; charset=utf-8"
            } else {
                "text/plain; charset=utf-8"
            };
            let resp = format!(
                "HTTP/1.1 {}\r\nContent-Type: {}\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{}",
                status,
                ctype,
                body.len(),
                body
            );
            let _ = stream.write_all(resp.as_bytes());
            let _ = stream.flush();
        });
        served += 1;
        if max_requests > 0 && served >= max_requests {
            break;
        }
    }
    served
}

fn nx_web_router<M: std::borrow::Borrow<HashMap<String, String>>>(port: i64, routes: M) -> i64 {
    nx_web_router_limit(port, routes, 0)
}

fn nx_bytes_read<P: AsRef<str>>(path: P) -> Vec<u8> {
    fs::read(path.as_ref()).unwrap_or_default()
}
fn nx_bytes_write<P: AsRef<str>, B: AsRef<[u8]>>(path: P, data: B) -> bool {
    let p = Path::new(path.as_ref());
    if let Some(par) = p.parent() {
        if !par.as_os_str().is_empty() { let _ = fs::create_dir_all(par); }
    }
    fs::write(p, data.as_ref()).is_ok()
}
fn nx_bytes_hex<B: AsRef<[u8]>>(data: B) -> String {
    let mut out = String::with_capacity(data.as_ref().len() * 2);
    for &b in data.as_ref() { out.push_str(&format!("{:02x}", b)); }
    out
}
fn nx_bytes_hash<B: AsRef<[u8]>>(data: B) -> String {
    let mut h: u64 = 0xcbf2_9ce4_8422_2325;
    for &b in data.as_ref() {
        h ^= b as u64;
        h = h.wrapping_mul(0x1000_0000_01b3);
    }
    format!("{:016x}", h)
}

#[derive(Clone, Debug)]
struct NxDb { path: String, tables: HashMap<String, HashMap<String, String>> }
impl NxShow for NxDb { fn nx_show(&self) -> String { format!("NxDb({}, {} tables)", self.path, self.tables.len()) } }
impl NxDb {
    fn open<P: AsRef<str>>(path: P) -> Self {
        let p = path.as_ref().to_string();
        let mut tables: HashMap<String, HashMap<String, String>> = HashMap::new();
        if let Ok(raw) = fs::read_to_string(&p) {
            if let NxJsonVal::Obj(root) = nx_json_parse(&raw) {
                for (tn, tv) in root {
                    if let NxJsonVal::Obj(rows) = tv {
                        let mut m = HashMap::new();
                        for (k, v) in rows { m.insert(k, v.as_text()); }
                        tables.insert(tn, m);
                    }
                }
            }
        }
        Self { path: p, tables }
    }
    fn save(&self) -> bool {
        let mut tnames: Vec<&String> = self.tables.keys().collect(); tnames.sort();
        let mut tparts = Vec::with_capacity(tnames.len());
        for tn in tnames {
            let rows = &self.tables[tn];
            let mut rkeys: Vec<&String> = rows.keys().collect(); rkeys.sort();
            let rparts: Vec<String> = rkeys.into_iter().map(|rk| format!("\"{}\": \"{}\"", nx_json_escape(rk), nx_json_escape(&rows[rk]))).collect();
            tparts.push(format!("\"{}\": {{{}}}", nx_json_escape(tn), rparts.join(", ")));
        }
        let payload = format!("{{{}}}", tparts.join(", "));
        let p = Path::new(&self.path);
        if let Some(par) = p.parent() { if !par.as_os_str().is_empty() { let _ = fs::create_dir_all(par); } }
        let tmp = format!("{}.tmp", self.path);
        if fs::write(&tmp, &payload).is_ok() { let _ = fs::remove_file(p); if fs::rename(&tmp, p).is_ok() { return true; } }
        fs::write(p, &payload).is_ok()
    }
    fn set<T: AsRef<str>, K: AsRef<str>, V: NxShow>(&mut self, table: T, key: K, val: V) -> bool {
        self.tables.entry(table.as_ref().to_string()).or_default().insert(key.as_ref().to_string(), val.nx_show());
        self.save()
    }
    fn get<T: AsRef<str>, K: AsRef<str>>(&self, table: T, key: K) -> String {
        self.tables.get(table.as_ref()).and_then(|t| t.get(key.as_ref())).cloned().unwrap_or_default()
    }
    fn has<T: AsRef<str>, K: AsRef<str>>(&self, table: T, key: K) -> bool {
        self.tables.get(table.as_ref()).map(|t| t.contains_key(key.as_ref())).unwrap_or(false)
    }
    fn delete<T: AsRef<str>, K: AsRef<str>>(&mut self, table: T, key: K) -> bool {
        let rm = self.tables.get_mut(table.as_ref()).and_then(|t| t.remove(key.as_ref())).is_some();
        if rm { let _ = self.save(); }
        rm
    }
    fn keys<T: AsRef<str>>(&self, table: T) -> Vec<String> {
        let mut out: Vec<String> = self.tables.get(table.as_ref()).map(|t| t.keys().cloned().collect()).unwrap_or_default();
        out.sort(); out
    }
    fn values<T: AsRef<str>>(&self, table: T) -> Vec<String> {
        let ks = self.keys(table.as_ref());
        let Some(t) = self.tables.get(table.as_ref()) else { return Vec::new(); };
        ks.into_iter().filter_map(|k| t.get(&k).cloned()).collect()
    }
    fn find<T: AsRef<str>, Q: AsRef<str>>(&self, table: T, query: Q) -> Vec<String> {
        let q = query.as_ref().to_lowercase(); let mut out = Vec::new();
        if let Some(t) = self.tables.get(table.as_ref()) {
            for (k, v) in t { if k.to_lowercase().contains(&q) || v.to_lowercase().contains(&q) { out.push(k.clone()); } }
        }
        out.sort(); out
    }
    fn count<T: AsRef<str>>(&self, table: T) -> i64 { self.tables.get(table.as_ref()).map(|t| t.len() as i64).unwrap_or(0) }
    fn tables(&self) -> Vec<String> { let mut out: Vec<String> = self.tables.keys().cloned().collect(); out.sort(); out }
}
fn nx_db_open<P: AsRef<str>>(path: P) -> NxDb { NxDb::open(path) }

#[cfg(windows)]
mod nx_win_ui {
    use std::ffi::c_void; use std::ptr; use std::sync::atomic::{AtomicU64, Ordering};
    #[repr(C)]
    struct WndClassW { style: u32, lpfn: unsafe extern "system" fn(*mut c_void, u32, usize, isize) -> isize, ce: i32, we: i32, inst: *mut c_void, ico: *mut c_void, cur: *mut c_void, bg: *mut c_void, menu: *const u16, cls: *const u16 }
    #[repr(C)]
    struct Msg { hwnd: *mut c_void, message: u32, wparam: usize, lparam: isize, time: u32, px: i32, py: i32, lp: u32 }
    #[link(name = "kernel32")] extern "system" { fn GetModuleHandleW(n: *const u16) -> *mut c_void; }
    #[link(name = "user32")] extern "system" {
        fn MessageBoxW(h: *mut c_void, t: *const u16, c: *const u16, u: u32) -> i32;
        fn RegisterClassW(wc: *const WndClassW) -> u16;
        fn CreateWindowExW(ex: u32, cls: *const u16, name: *const u16, st: u32, x: i32, y: i32, w: i32, h: i32, par: *mut c_void, menu: *mut c_void, inst: *mut c_void, param: *mut c_void) -> *mut c_void;
        fn DefWindowProcW(h: *mut c_void, m: u32, w: usize, l: isize) -> isize;
        fn ShowWindow(h: *mut c_void, cmd: i32) -> i32;
        fn UpdateWindow(h: *mut c_void) -> i32;
        fn GetMessageW(m: *mut Msg, h: *mut c_void, mn: u32, mx: u32) -> i32;
        fn TranslateMessage(m: *const Msg) -> i32;
        fn DispatchMessageW(m: *const Msg) -> isize;
        fn PostQuitMessage(c: i32);
        fn DestroyWindow(h: *mut c_void) -> i32;
        fn LoadCursorW(inst: *mut c_void, name: *const u16) -> *mut c_void;
        fn GetSysColorBrush(i: i32) -> *mut c_void;
    }
    fn wide(s: &str) -> Vec<u16> { s.encode_utf16().chain(std::iter::once(0)).collect() }
    unsafe extern "system" fn wnd_proc(h: *mut c_void, m: u32, w: usize, l: isize) -> isize {
        match m { 0x0111 if (w & 0xFFFF) == 1001 => { DestroyWindow(h); 0 } 0x0002 => { PostQuitMessage(0); 0 } _ => DefWindowProcW(h, m, w, l) }
    }
    pub fn alert(t: &str, b: &str) { let (tw, bw) = (wide(t), wide(b)); unsafe { MessageBoxW(ptr::null_mut(), bw.as_ptr(), tw.as_ptr(), 0x40); } }
    pub fn confirm(t: &str, b: &str) -> bool { let (tw, bw) = (wide(t), wide(b)); unsafe { MessageBoxW(ptr::null_mut(), bw.as_ptr(), tw.as_ptr(), 0x24) == 6 } }
    pub fn window(t: &str, width: i64, height: i64, b: &str) {
        static SEQ: AtomicU64 = AtomicU64::new(1);
        let cls = wide(&format!("RunexWin_{}", SEQ.fetch_add(1, Ordering::Relaxed)));
        let (tw, bw, stc, btc, okw) = (wide(t), wide(b), wide("STATIC"), wide("BUTTON"), wide("Close"));
        let (w, h) = ((width as i32).max(260), (height as i32).max(160));
        unsafe {
            let inst = GetModuleHandleW(ptr::null());
            let wc = WndClassW { style: 0, lpfn: wnd_proc, ce: 0, we: 0, inst, ico: ptr::null_mut(), cur: LoadCursorW(ptr::null_mut(), 32512usize as *const u16), bg: GetSysColorBrush(5), menu: ptr::null(), cls: cls.as_ptr() };
            RegisterClassW(&wc);
            let hw = CreateWindowExW(0, cls.as_ptr(), tw.as_ptr(), 0x10CF_0000, i32::MIN, i32::MIN, w, h, ptr::null_mut(), ptr::null_mut(), inst, ptr::null_mut());
            if hw.is_null() { return; }
            CreateWindowExW(0, stc.as_ptr(), bw.as_ptr(), 0x5000_0000, 20, 20, (w - 56).max(120), (h - 110).max(40), hw, ptr::null_mut(), inst, ptr::null_mut());
            CreateWindowExW(0, btc.as_ptr(), okw.as_ptr(), 0x5000_0000, (w - 130).max(20), (h - 82).max(60), 92, 30, hw, 1001usize as *mut c_void, inst, ptr::null_mut());
            ShowWindow(hw, 5); UpdateWindow(hw);
            let mut msg: Msg = std::mem::zeroed();
            while GetMessageW(&mut msg, ptr::null_mut(), 0, 0) > 0 { TranslateMessage(&msg); DispatchMessageW(&msg); }
        }
    }
}
fn nx_ui_alert<T: AsRef<str>, B: AsRef<str>>(t: T, b: B) { #[cfg(windows)] { nx_win_ui::alert(t.as_ref(), b.as_ref()); } #[cfg(not(windows))] { println!("[ALERT] {}: {}", t.as_ref(), b.as_ref()); } }
fn nx_ui_confirm<T: AsRef<str>, B: AsRef<str>>(t: T, b: B) -> bool { #[cfg(windows)] { nx_win_ui::confirm(t.as_ref(), b.as_ref()) } #[cfg(not(windows))] { nx_ask_yes_no(format!("{} - {} (y/n): ", t.as_ref(), b.as_ref())) } }
fn nx_ui_window<T: AsRef<str>, B: AsRef<str>>(t: T, w: i64, h: i64, b: B) { #[cfg(windows)] { nx_win_ui::window(t.as_ref(), w, h, b.as_ref()); } #[cfg(not(windows))] { println!("[WINDOW {} ({}x{})]\n{}", t.as_ref(), w, h, b.as_ref()); } }

impl NxShow for () {
    fn nx_show(&self) -> String { "()".to_string() }
}
impl<T: NxShow> NxShow for [T] {
    fn nx_show(&self) -> String {
        let parts: Vec<String> = self.iter().map(|v| v.nx_show()).collect();
        format!("[{}]", parts.join(", "))
    }
}
impl<A: NxShow, B: NxShow> NxShow for (A, B) {
    fn nx_show(&self) -> String {
        format!("({}, {})", self.0.nx_show(), self.1.nx_show())
    }
}

static NX_DBG_STEP: std::sync::atomic::AtomicBool = std::sync::atomic::AtomicBool::new(false);

fn __nx_dbg_var(line: usize, name: &str, val: String) {
    let clean = val.replace('\r', "").replace('\n', "\\n");
    println!("@@DBG_VAR@@{}|{}|{}", line, name, clean);
    let _ = io::stdout().flush();
}

fn __nx_dbg_hit(line: usize, is_bp: bool) {
    if !is_bp && !NX_DBG_STEP.load(std::sync::atomic::Ordering::SeqCst) {
        return;
    }
    NX_DBG_STEP.store(false, std::sync::atomic::Ordering::SeqCst);
    println!("@@DBG_PAUSE@@{}", line);
    let _ = io::stdout().flush();
    let mut cmd = String::new();
    if io::stdin().read_line(&mut cmd).is_ok() {
        let c = cmd.trim();
        if c == "step" || c == "s" {
            NX_DBG_STEP.store(true, std::sync::atomic::Ordering::SeqCst);
        } else if c == "quit" || c == "q" {
            std::process::exit(0);
        }
    }
}

trait NxAsF64 { fn nx_f64(&self) -> f64; }
impl NxAsF64 for f64 { fn nx_f64(&self) -> f64 { *self } }
impl NxAsF64 for f32 { fn nx_f64(&self) -> f64 { *self as f64 } }
impl NxAsF64 for i64 { fn nx_f64(&self) -> f64 { *self as f64 } }
impl NxAsF64 for i32 { fn nx_f64(&self) -> f64 { *self as f64 } }
impl NxAsF64 for usize { fn nx_f64(&self) -> f64 { *self as f64 } }
impl<T: NxAsF64 + ?Sized> NxAsF64 for &T { fn nx_f64(&self) -> f64 { (*self).nx_f64() } }

fn nx_vec_sum<T: NxAsF64>(v: &[T]) -> f64 { v.iter().map(|x| x.nx_f64()).sum() }
fn nx_vec_mean<T: NxAsF64>(v: &[T]) -> f64 { if v.is_empty() { 0.0 } else { nx_vec_sum(v) / v.len() as f64 } }
fn nx_vec_norm<T: NxAsF64>(v: &[T]) -> f64 { v.iter().map(|x| { let f = x.nx_f64(); f * f }).sum::<f64>().sqrt() }
fn nx_vec_dot<T: NxAsF64, U: NxAsF64>(a: &[T], b: &[U]) -> f64 {
    a.iter().zip(b.iter()).map(|(x, y)| x.nx_f64() * y.nx_f64()).sum()
}
fn nx_vec_add<T: NxAsF64, U: NxAsF64>(a: &[T], b: &[U]) -> Vec<f64> {
    a.iter().zip(b.iter()).map(|(x, y)| x.nx_f64() + y.nx_f64()).collect()
}
fn nx_vec_sub<T: NxAsF64, U: NxAsF64>(a: &[T], b: &[U]) -> Vec<f64> {
    a.iter().zip(b.iter()).map(|(x, y)| x.nx_f64() - y.nx_f64()).collect()
}
fn nx_vec_scale<T: NxAsF64, S: NxAsF64>(v: &[T], s: &S) -> Vec<f64> {
    let f = s.nx_f64();
    v.iter().map(|x| x.nx_f64() * f).collect()
}
fn nx_vec_zeros(n: i64) -> Vec<f64> { vec![0.0; n.max(0) as usize] }
fn nx_vec_ones(n: i64) -> Vec<f64> { vec![1.0; n.max(0) as usize] }
fn nx_vec_range(start: i64, end: i64) -> Vec<f64> { (start..end).map(|i| i as f64).collect() }

fn nx_csv_parse<S: AsRef<str>>(raw: S) -> Vec<Vec<String>> {
    let mut rows = Vec::new();
    for line in raw.as_ref().replace("\r\n", "\n").lines() {
        if line.trim().is_empty() { continue; }
        let mut row = Vec::new();
        let mut cell = String::new();
        let mut in_q = false;
        let mut chars = line.chars().peekable();
        while let Some(ch) = chars.next() {
            if in_q {
                if ch == '"' {
                    if chars.peek() == Some(&'"') { chars.next(); cell.push('"'); }
                    else { in_q = false; }
                } else { cell.push(ch); }
            } else if ch == '"' { in_q = true; }
            else if ch == ',' { row.push(std::mem::take(&mut cell)); }
            else { cell.push(ch); }
        }
        row.push(cell);
        rows.push(row);
    }
    rows
}
fn nx_csv_read<P: AsRef<str>>(path: P) -> Vec<Vec<String>> {
    nx_csv_parse(fs::read_to_string(path.as_ref()).unwrap_or_default())
}
fn nx_csv_write<P: AsRef<str>>(path: P, rows: &[Vec<String>]) -> bool {
    let mut out = String::new();
    for r in rows {
        let cells: Vec<String> = r.iter().map(|c| {
            if c.contains(',') || c.contains('"') || c.contains('\n') {
                format!("\"{}\"", c.replace('"', "\"\""))
            } else { c.clone() }
        }).collect();
        out.push_str(&cells.join(","));
        out.push('\n');
    }
    nx_io_w(path, out)
}

fn nx_pat_match<S: AsRef<str>, P: AsRef<str>>(text: S, pat: P) -> bool {
    let t: Vec<char> = text.as_ref().chars().collect();
    let p: Vec<char> = pat.as_ref().chars().collect();
    let (mut ti, mut pi, mut star, mut match_t) = (0usize, 0usize, None::<usize>, 0usize);
    while ti < t.len() {
        if pi < p.len() && (p[pi] == '?' || p[pi] == t[ti] || (p[pi] == '#' && t[ti].is_ascii_digit())) {
            ti += 1; pi += 1;
        } else if pi < p.len() && p[pi] == '*' {
            star = Some(pi); match_t = ti; pi += 1;
        } else if let Some(sp) = star {
            pi = sp + 1; match_t += 1; ti = match_t;
        } else { return false; }
    }
    while pi < p.len() && p[pi] == '*' { pi += 1; }
    pi == p.len()
}
fn nx_pat_nums<S: AsRef<str>>(text: S) -> Vec<f64> {
    let chars: Vec<char> = text.as_ref().chars().collect();
    let mut out = Vec::new();
    let mut buf = String::new();
    for (idx, &ch) in chars.iter().enumerate() {
        let prev_ident = idx > 0 && (chars[idx - 1].is_alphanumeric() || chars[idx - 1] == '_');
        let next_digit = chars.get(idx + 1).map(|c| c.is_ascii_digit()).unwrap_or(false);
        if ch.is_ascii_digit()
            || (ch == '.' && !buf.is_empty() && !buf.contains('.') && next_digit)
            || (ch == '-' && buf.is_empty() && !prev_ident && next_digit)
        {
            buf.push(ch);
        } else if !buf.is_empty() {
            if let Ok(v) = buf.parse::<f64>() { out.push(v); }
            buf.clear();
        }
    }
    if !buf.is_empty() { if let Ok(v) = buf.parse::<f64>() { out.push(v); } }
    out
}
fn nx_pat_sub<S: AsRef<str>, A: AsRef<str>, B: AsRef<str>>(text: S, from: A, to: B) -> String {
    text.as_ref().replace(from.as_ref(), to.as_ref())
}
fn nx_http_post<U: AsRef<str>, B: AsRef<str>>(url: U, body: B) -> String {
    std::process::Command::new("curl")
        .args(["-sS", "-L", "-X", "POST", "-H", "Content-Type: application/json", "-d", body.as_ref(), url.as_ref()])
        .output()
        .map(|o| String::from_utf8_lossy(&o.stdout).to_string())
        .unwrap_or_default()
}

fn nx_mat_zeros(r: i64, c: i64) -> Vec<Vec<f64>> {
    vec![vec![0.0; c.max(0) as usize]; r.max(0) as usize]
}
fn nx_mat_ones(r: i64, c: i64) -> Vec<Vec<f64>> {
    vec![vec![1.0; c.max(0) as usize]; r.max(0) as usize]
}
fn nx_mat_eye(n: i64) -> Vec<Vec<f64>> {
    let sz = n.max(0) as usize;
    let mut m = vec![vec![0.0; sz]; sz];
    for i in 0..sz { m[i][i] = 1.0; }
    m
}
fn nx_mat_shape<T>(a: &[Vec<T>]) -> Vec<i64> {
    vec![a.len() as i64, a.first().map(|r| r.len() as i64).unwrap_or(0)]
}
fn nx_mat_t<T: NxAsF64>(a: &[Vec<T>]) -> Vec<Vec<f64>> {
    let rows = a.len();
    let cols = a.first().map(|r| r.len()).unwrap_or(0);
    let mut out = vec![vec![0.0; rows]; cols];
    for r in 0..rows {
        for c in 0..cols.min(a[r].len()) {
            out[c][r] = a[r][c].nx_f64();
        }
    }
    out
}
fn nx_mat_add<T: NxAsF64, U: NxAsF64>(a: &[Vec<T>], b: &[Vec<U>]) -> Vec<Vec<f64>> {
    a.iter().zip(b.iter()).map(|(ra, rb)| {
        ra.iter().zip(rb.iter()).map(|(x, y)| x.nx_f64() + y.nx_f64()).collect()
    }).collect()
}
fn nx_mat_scale<T: NxAsF64, S: NxAsF64>(a: &[Vec<T>], s: &S) -> Vec<Vec<f64>> {
    let f = s.nx_f64();
    a.iter().map(|row| row.iter().map(|x| x.nx_f64() * f).collect()).collect()
}
fn nx_mat_mul<T: NxAsF64, U: NxAsF64>(a: &[Vec<T>], b: &[Vec<U>]) -> Vec<Vec<f64>> {
    let rows = a.len();
    let k_dim = a.first().map(|r| r.len()).unwrap_or(0);
    let cols = b.first().map(|r| r.len()).unwrap_or(0);
    if rows == 0 || k_dim == 0 || cols == 0 || b.len() < k_dim {
        return Vec::new();
    }
    let mut a_flat = vec![0.0f64; rows * k_dim];
    for r in 0..rows {
        for k in 0..k_dim.min(a[r].len()) {
            a_flat[r * k_dim + k] = a[r][k].nx_f64();
        }
    }
    let mut bt_flat = vec![0.0f64; cols * k_dim];
    for k in 0..k_dim {
        for c in 0..cols.min(b[k].len()) {
            bt_flat[c * k_dim + k] = b[k][c].nx_f64();
        }
    }
    let mut out = vec![vec![0.0f64; cols]; rows];
    for r in 0..rows {
        let a_row = &a_flat[r * k_dim..(r + 1) * k_dim];
        let out_row = &mut out[r];
        for c in 0..cols {
            let b_col = &bt_flat[c * k_dim..(c + 1) * k_dim];
            let mut acc = 0.0f64;
            for k in 0..k_dim { acc += a_row[k] * b_col[k]; }
            out_row[c] = acc;
        }
    }
    out
}
fn nx_ai_relu<T: NxAsF64>(v: &[T]) -> Vec<f64> {
    v.iter().map(|x| { let f = x.nx_f64(); if f > 0.0 { f } else { 0.0 } }).collect()
}
fn nx_ai_sigmoid<T: NxAsF64>(v: &[T]) -> Vec<f64> {
    v.iter().map(|x| 1.0 / (1.0 + (-x.nx_f64()).exp())).collect()
}
fn nx_ai_softmax<T: NxAsF64>(v: &[T]) -> Vec<f64> {
    if v.is_empty() { return Vec::new(); }
    let vals: Vec<f64> = v.iter().map(|x| x.nx_f64()).collect();
    let max_v = vals.iter().copied().fold(f64::NEG_INFINITY, f64::max);
    let exps: Vec<f64> = vals.iter().map(|&x| (x - max_v).exp()).collect();
    let denom: f64 = exps.iter().sum();
    if denom == 0.0 { vec![0.0; exps.len()] } else { exps.into_iter().map(|e| e / denom).collect() }
}
fn nx_ai_cosine<T: NxAsF64, U: NxAsF64>(a: &[T], b: &[U]) -> f64 {
    let dot = nx_vec_dot(a, b);
    let denom = nx_vec_norm(a) * nx_vec_norm(b);
    if denom == 0.0 { 0.0 } else { dot / denom }
}
fn nx_ai_argmax<T: NxAsF64>(v: &[T]) -> i64 {
    let (mut best_i, mut best_v) = (0usize, f64::NEG_INFINITY);
    for (i, x) in v.iter().enumerate() {
        let f = x.nx_f64();
        if f > best_v { best_v = f; best_i = i; }
    }
    best_i as i64
}
fn nx_ai_mse<T: NxAsF64, U: NxAsF64>(a: &[T], b: &[U]) -> f64 {
    let n = a.len().min(b.len());
    if n == 0 { return 0.0; }
    let s: f64 = a.iter().zip(b.iter()).map(|(x, y)| { let d = x.nx_f64() - y.nx_f64(); d * d }).sum();
    s / n as f64
}
fn nx_ai_linear<X: NxAsF64, W: NxAsF64, B: NxAsF64>(x: &[X], weights: &[Vec<W>], bias: &[B]) -> Vec<f64> {
    weights.iter().enumerate().map(|(i, row)| {
        let b = bias.get(i).map(|v| v.nx_f64()).unwrap_or(0.0);
        nx_vec_dot(row, x) + b
    }).collect()
}

fn nx_mat_pmul<T: NxAsF64, U: NxAsF64>(a: &[Vec<T>], b: &[Vec<U>]) -> Vec<Vec<f64>> {
    let rows = a.len();
    let k_dim = a.first().map(|r| r.len()).unwrap_or(0);
    let cols = b.first().map(|r| r.len()).unwrap_or(0);
    if rows == 0 || k_dim == 0 || cols == 0 || b.len() < k_dim {
        return Vec::new();
    }
    let mut a_flat = vec![0.0f64; rows * k_dim];
    for r in 0..rows {
        for k in 0..k_dim.min(a[r].len()) {
            a_flat[r * k_dim + k] = a[r][k].nx_f64();
        }
    }
    let mut bt_flat = vec![0.0f64; cols * k_dim];
    for k in 0..k_dim {
        for c in 0..cols.min(b[k].len()) {
            bt_flat[c * k_dim + k] = b[k][c].nx_f64();
        }
    }
    let threads = std::thread::available_parallelism()
        .map(|n| n.get())
        .unwrap_or(4)
        .min(rows)
        .max(1);
    let chunk = (rows + threads - 1) / threads;
    let mut out = vec![vec![0.0f64; cols]; rows];
    std::thread::scope(|s| {
        let a_ref = &a_flat;
        let bt_ref = &bt_flat;
        for (t_idx, out_chunk) in out.chunks_mut(chunk).enumerate() {
            let r_start = t_idx * chunk;
            s.spawn(move || {
                for (off, out_row) in out_chunk.iter_mut().enumerate() {
                    let r = r_start + off;
                    let a_row = &a_ref[r * k_dim..(r + 1) * k_dim];
                    for c in 0..cols {
                        let b_col = &bt_ref[c * k_dim..(c + 1) * k_dim];
                        let mut acc = 0.0f64;
                        for k in 0..k_dim { acc += a_row[k] * b_col[k]; }
                        out_row[c] = acc;
                    }
                }
            });
        }
    });
    out
}

fn nx_ai_zscore<T: NxAsF64>(v: &[T]) -> Vec<f64> {
    if v.is_empty() { return Vec::new(); }
    let vals: Vec<f64> = v.iter().map(|x| x.nx_f64()).collect();
    let mean = vals.iter().sum::<f64>() / vals.len() as f64;
    let var = vals.iter().map(|&x| (x - mean) * (x - mean)).sum::<f64>() / vals.len() as f64;
    let std = var.sqrt();
    if std == 0.0 { vec![0.0; vals.len()] } else { vals.into_iter().map(|x| (x - mean) / std).collect() }
}

fn nx_ai_fit_linear<X: NxAsF64, Y: NxAsF64, L: NxAsF64, E: NxAsF64>(
    xs: &[Vec<X>],
    ys: &[Y],
    lr: &L,
    epochs: &E,
) -> Vec<f64> {
    let n = xs.len().min(ys.len());
    let d = xs.first().map(|r| r.len()).unwrap_or(0);
    if n == 0 || d == 0 { return Vec::new(); }
    let mut w = vec![0.0f64; d + 1];
    let step = lr.nx_f64();
    let iters = epochs.nx_f64().max(1.0) as usize;
    let inv_n = 2.0 / n as f64;
    for _ in 0..iters {
        let mut grad = vec![0.0f64; d + 1];
        for i in 0..n {
            let mut pred = w[d];
            for j in 0..d.min(xs[i].len()) {
                pred += w[j] * xs[i][j].nx_f64();
            }
            let err = pred - ys[i].nx_f64();
            for j in 0..d.min(xs[i].len()) {
                grad[j] += inv_n * err * xs[i][j].nx_f64();
            }
            grad[d] += inv_n * err;
        }
        for j in 0..=d {
            w[j] -= step * grad[j];
        }
    }
    w
}

fn nx_ai_predict_linear<X: NxAsF64, W: NxAsF64>(x: &[X], weights: &[W]) -> f64 {
    let d = x.len();
    let mut sum = weights.get(d).map(|b| b.nx_f64()).unwrap_or(0.0);
    for j in 0..d.min(weights.len()) {
        sum += x[j].nx_f64() * weights[j].nx_f64();
    }
    sum
}

fn nx_ai_knn<Q: NxAsF64, C: NxAsF64, K: NxAsF64>(query: &[Q], corpus: &[Vec<C>], k: &K) -> Vec<i64> {
    let mut scored: Vec<(usize, f64)> = corpus
        .iter()
        .enumerate()
        .map(|(idx, item)| (idx, nx_ai_cosine(query, item)))
        .collect();
    scored.sort_by(|a, b| b.1.partial_cmp(&a.1).unwrap_or(std::cmp::Ordering::Equal));
    let limit = (k.nx_f64().max(0.0) as usize).min(scored.len());
    scored.into_iter().take(limit).map(|(idx, _)| idx as i64).collect()
}

fn nx_tbl_col_idx(rows: &[Vec<String>], col: &str) -> Option<usize> {
    rows.first()?.iter().position(|h| h.trim() == col.trim())
}
fn nx_tbl_col<S: AsRef<str>>(rows: &[Vec<String>], col: S) -> Vec<String> {
    let Some(ci) = nx_tbl_col_idx(rows, col.as_ref()) else { return Vec::new(); };
    rows.iter().skip(1).map(|r| r.get(ci).cloned().unwrap_or_default()).collect()
}
fn nx_tbl_nums<S: AsRef<str>>(rows: &[Vec<String>], col: S) -> Vec<f64> {
    let Some(ci) = nx_tbl_col_idx(rows, col.as_ref()) else { return Vec::new(); };
    rows.iter().skip(1).filter_map(|r| r.get(ci)?.trim().parse::<f64>().ok()).collect()
}
fn nx_tbl_filter<S: AsRef<str>, V: AsRef<str>>(rows: &[Vec<String>], col: S, val: V) -> Vec<Vec<String>> {
    let Some(ci) = nx_tbl_col_idx(rows, col.as_ref()) else { return Vec::new(); };
    let target = val.as_ref().trim();
    let mut out = Vec::new();
    if let Some(h) = rows.first() { out.push(h.clone()); }
    for r in rows.iter().skip(1) {
        if r.get(ci).map(|s| s.trim() == target).unwrap_or(false) {
            out.push(r.clone());
        }
    }
    out
}
fn nx_tbl_sum<S: AsRef<str>>(rows: &[Vec<String>], col: S) -> f64 {
    nx_tbl_nums(rows, col).into_iter().sum()
}
fn nx_tbl_avg<S: AsRef<str>>(rows: &[Vec<String>], col: S) -> f64 {
    let v = nx_tbl_nums(rows, col);
    if v.is_empty() { 0.0 } else { v.iter().sum::<f64>() / v.len() as f64 }
}
fn nx_tbl_count_by<S: AsRef<str>>(rows: &[Vec<String>], col: S) -> Vec<Vec<String>> {
    let Some(ci) = nx_tbl_col_idx(rows, col.as_ref()) else { return Vec::new(); };
    let mut counts: std::collections::BTreeMap<String, i64> = std::collections::BTreeMap::new();
    for r in rows.iter().skip(1) {
        if let Some(v) = r.get(ci) { *counts.entry(v.trim().to_string()).or_insert(0) += 1; }
    }
    let mut out = vec![vec![col.as_ref().to_string(), "count".to_string()]];
    for (k, c) in counts { out.push(vec![k, c.to_string()]); }
    out
}

fn nx_sec_sha256<S: AsRef<str>>(input: S) -> String {
    const K: [u32; 64] = [
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2,
    ];
    let mut h: [u32; 8] = [
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    ];
    let mut msg = input.as_ref().as_bytes().to_vec();
    let bit_len = (msg.len() as u64).wrapping_mul(8);
    msg.push(0x80);
    while (msg.len() % 64) != 56 { msg.push(0); }
    msg.extend_from_slice(&bit_len.to_be_bytes());
    for chunk in msg.chunks_exact(64) {
        let mut w = [0u32; 64];
        for i in 0..16 {
            w[i] = u32::from_be_bytes([chunk[4*i], chunk[4*i+1], chunk[4*i+2], chunk[4*i+3]]);
        }
        for i in 16..64 {
            let s0 = w[i-15].rotate_right(7) ^ w[i-15].rotate_right(18) ^ (w[i-15] >> 3);
            let s1 = w[i-2].rotate_right(17) ^ w[i-2].rotate_right(19) ^ (w[i-2] >> 10);
            w[i] = w[i-16].wrapping_add(s0).wrapping_add(w[i-7]).wrapping_add(s1);
        }
        let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut hh] = h;
        for i in 0..64 {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let ch = (e & f) ^ ((!e) & g);
            let t1 = hh.wrapping_add(s1).wrapping_add(ch).wrapping_add(K[i]).wrapping_add(w[i]);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let maj = (a & b) ^ (a & c) ^ (b & c);
            let t2 = s0.wrapping_add(maj);
            hh = g; g = f; f = e; e = d.wrapping_add(t1);
            d = c; c = b; b = a; a = t1.wrapping_add(t2);
        }
        for (i, v) in [a, b, c, d, e, f, g, hh].iter().enumerate() { h[i] = h[i].wrapping_add(*v); }
    }
    let mut out = String::with_capacity(64);
    for v in h { out.push_str(&format!("{v:08x}")); }
    out
}

fn nx_sec_b64e<S: AsRef<str>>(input: S) -> String {
    const T: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let b = input.as_ref().as_bytes();
    let mut out = String::with_capacity((b.len() + 2) / 3 * 4);
    for c in b.chunks(3) {
        let n = ((c[0] as u32) << 16)
            | ((*c.get(1).unwrap_or(&0) as u32) << 8)
            | (*c.get(2).unwrap_or(&0) as u32);
        out.push(T[((n >> 18) & 63) as usize] as char);
        out.push(T[((n >> 12) & 63) as usize] as char);
        out.push(if c.len() > 1 { T[((n >> 6) & 63) as usize] as char } else { '=' });
        out.push(if c.len() > 2 { T[(n & 63) as usize] as char } else { '=' });
    }
    out
}

fn nx_sec_b64d<S: AsRef<str>>(input: S) -> String {
    let mut bytes = Vec::new();
    let mut buf: u32 = 0;
    let mut bits: u8 = 0;
    for ch in input.as_ref().bytes() {
        let val = match ch {
            b'A'..=b'Z' => ch - b'A',
            b'a'..=b'z' => ch - b'a' + 26,
            b'0'..=b'9' => ch - b'0' + 52,
            b'+' => 62,
            b'/' => 63,
            b'=' => break,
            _ => continue,
        };
        buf = (buf << 6) | (val as u32);
        bits += 6;
        if bits >= 8 {
            bits -= 8;
            bytes.push(((buf >> bits) & 0xff) as u8);
        }
    }
    String::from_utf8_lossy(&bytes).into_owned()
}

fn nx_sec_uuid() -> String {
    let nanos = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_nanos())
        .unwrap_or(0);
    let pid = std::process::id() as u128;
    let mut s1 = (nanos ^ (pid << 64) ^ 0x9e3779b97f4a7c15u128) as u64;
    let mut s2 = ((nanos >> 32) ^ (pid << 17) ^ 0xbf58476d1ce4e5b9u128) as u64;
    let mix = |mut z: u64| -> u64 {
        z = (z ^ (z >> 30)).wrapping_mul(0xbf58476d1ce4e5b9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94d049bb133111eb);
        z ^ (z >> 31)
    };
    s1 = mix(s1);
    s2 = mix(s2);
    let mut b = [0u8; 16];
    b[..8].copy_from_slice(&s1.to_be_bytes());
    b[8..].copy_from_slice(&s2.to_be_bytes());
    b[6] = (b[6] & 0x0f) | 0x40;
    b[8] = (b[8] & 0x3f) | 0x80;
    format!(
        "{:02x}{:02x}{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}",
        b[0],b[1],b[2],b[3], b[4],b[5], b[6],b[7], b[8],b[9], b[10],b[11],b[12],b[13],b[14],b[15]
    )
}

fn nx_time_now() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as i64)
        .unwrap_or(0)
}
fn nx_time_sleep<T: NxAsF64>(ms: &T) {
    let m = ms.nx_f64().max(0.0) as u64;
    std::thread::sleep(std::time::Duration::from_millis(m));
}

fn nx_sys_env<S: AsRef<str>>(key: S) -> String {
    std::env::var(key.as_ref()).unwrap_or_default()
}
fn nx_sys_cwd() -> String {
    std::env::current_dir().map(|p| p.display().to_string()).unwrap_or_default()
}
fn nx_sys_exec<S: AsRef<str>>(cmd: S) -> String {
    #[cfg(windows)]
    let res = std::process::Command::new("cmd").args(["/C", cmd.as_ref()]).output();
    #[cfg(not(windows))]
    let res = std::process::Command::new("sh").args(["-c", cmd.as_ref()]).output();
    match res {
        Ok(o) => String::from_utf8_lossy(&o.stdout).trim_end().to_string(),
        Err(_) => String::new(),
    }
}

fn nx_viz_bar<P: AsRef<str>, T: AsRef<str>, L: AsRef<str>, V: NxAsF64>(
    path: P, title: T, labels: &[L], values: &[V],
) -> bool {
    let n = labels.len().min(values.len());
    if n == 0 { return false; }
    let vals: Vec<f64> = values.iter().take(n).map(|v| v.nx_f64().max(0.0)).collect();
    let max_v = vals.iter().copied().fold(1e-9f64, f64::max);
    let (w, h, pad_l, pad_b, pad_t) = (640.0, 360.0, 56.0, 54.0, 52.0);
    let plot_w = w - pad_l - 24.0;
    let plot_h = h - pad_t - pad_b;
    let slot = plot_w / n as f64;
    let bar_w = (slot * 0.62).max(12.0);
    let mut svg = format!(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"{w}\" height=\"{h}\" viewBox=\"0 0 {w} {h}\">\n\
         <rect width=\"100%\" height=\"100%\" rx=\"12\" fill=\"#0f172a\"/>\n\
         <text x=\"24\" y=\"32\" fill=\"#f8fafc\" font-family=\"Segoe UI,sans-serif\" font-size=\"18\" font-weight=\"700\">{}</text>\n",
        title.as_ref()
    );
    for i in 0..n {
        let bh = (vals[i] / max_v) * plot_h;
        let x = pad_l + i as f64 * slot + (slot - bar_w) * 0.5;
        let y = pad_t + plot_h - bh;
        let cx = x + bar_w * 0.5;
        svg.push_str(&format!(
            "<rect x=\"{x:.1}\" y=\"{y:.1}\" width=\"{bar_w:.1}\" height=\"{bh:.1}\" rx=\"6\" fill=\"#f97316\"/>\n\
             <text x=\"{cx:.1}\" y=\"{:.1}\" text-anchor=\"middle\" fill=\"#e2e8f0\" font-family=\"Segoe UI,sans-serif\" font-size=\"12\">{:.1}</text>\n\
             <text x=\"{cx:.1}\" y=\"{:.1}\" text-anchor=\"middle\" fill=\"#94a3b8\" font-family=\"Segoe UI,sans-serif\" font-size=\"12\">{}</text>\n",
            y - 6.0, vals[i], pad_t + plot_h + 22.0, labels[i].as_ref()
        ));
    }
    svg.push_str("</svg>\n");
    nx_io_w(path, svg)
}

fn nx_viz_line<P: AsRef<str>, T: AsRef<str>, V: NxAsF64>(
    path: P, title: T, values: &[V],
) -> bool {
    if values.is_empty() { return false; }
    let vals: Vec<f64> = values.iter().map(|v| v.nx_f64()).collect();
    let min_v = vals.iter().copied().fold(f64::INFINITY, f64::min);
    let max_v = vals.iter().copied().fold(f64::NEG_INFINITY, f64::max);
    let span = (max_v - min_v).max(1e-9);
    let (w, h, pad) = (640.0, 320.0, 48.0);
    let step = if vals.len() > 1 { (w - 2.0 * pad) / (vals.len() - 1) as f64 } else { 0.0 };
    let pts: Vec<String> = vals.iter().enumerate().map(|(i, &v)| {
        let x = pad + i as f64 * step;
        let y = h - pad - ((v - min_v) / span) * (h - 2.0 * pad - 16.0);
        format!("{x:.1},{y:.1}")
    }).collect();
    let svg = format!(
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"{w}\" height=\"{h}\" viewBox=\"0 0 {w} {h}\">\n\
         <rect width=\"100%\" height=\"100%\" rx=\"12\" fill=\"#0f172a\"/>\n\
         <text x=\"24\" y=\"30\" fill=\"#f8fafc\" font-family=\"Segoe UI,sans-serif\" font-size=\"18\" font-weight=\"700\">{}</text>\n\
         <polyline fill=\"none\" stroke=\"#38bdf8\" stroke-width=\"3\" points=\"{}\"/>\n\
         </svg>\n",
        title.as_ref(), pts.join(" ")
    );
    nx_io_w(path, svg)
}

fn nx_fs_exists<P: AsRef<str>>(path: P) -> bool {
    Path::new(path.as_ref()).exists()
}
fn nx_fs_mkdir<P: AsRef<str>>(path: P) -> bool {
    fs::create_dir_all(path.as_ref()).is_ok()
}
fn nx_fs_rm<P: AsRef<str>>(path: P) -> bool {
    let p = Path::new(path.as_ref());
    if p.is_dir() { fs::remove_dir_all(p).is_ok() } else { fs::remove_file(p).is_ok() }
}
fn nx_fs_ls<P: AsRef<str>>(dir: P) -> Vec<String> {
    let Ok(rd) = fs::read_dir(dir.as_ref()) else { return Vec::new(); };
    let mut out: Vec<String> = rd.flatten()
        .filter_map(|e| e.file_name().into_string().ok())
        .collect();
    out.sort();
    out
}
fn nx_env_set<K: AsRef<str>, V: AsRef<str>>(key: K, val: V) {
    std::env::set_var(key.as_ref(), val.as_ref());
}
fn nx_env_home() -> String {
    std::env::var("USERPROFILE").or_else(|_| std::env::var("HOME")).unwrap_or_default()
}

trait NxRowF64 {
    fn nx_row_len(&self) -> usize;
    fn nx_row_get(&self, idx: usize) -> f64;
}
impl<T: NxAsF64> NxRowF64 for Vec<T> {
    fn nx_row_len(&self) -> usize { self.len() }
    fn nx_row_get(&self, idx: usize) -> f64 { self.get(idx).map(|v| v.nx_f64()).unwrap_or(0.0) }
}
impl<T: NxAsF64, const N: usize> NxRowF64 for [T; N] {
    fn nx_row_len(&self) -> usize { N }
    fn nx_row_get(&self, idx: usize) -> f64 { self.get(idx).map(|v| v.nx_f64()).unwrap_or(0.0) }
}
impl<T: NxAsF64> NxRowF64 for &[T] {
    fn nx_row_len(&self) -> usize { self.len() }
    fn nx_row_get(&self, idx: usize) -> f64 { self.get(idx).map(|v| v.nx_f64()).unwrap_or(0.0) }
}

fn nx_ai_mlp_train<R: NxRowF64, Y: NxAsF64, H: NxAsF64, L: NxAsF64, E: NxAsF64>(
    xs: &[R],
    ys: &[Y],
    hidden: &H,
    lr: &L,
    epochs: &E,
) -> Vec<f64> {
    let n = xs.len().min(ys.len());
    let d = xs.first().map(|r| r.nx_row_len()).unwrap_or(0);
    let h = (hidden.nx_f64().round() as usize).max(1);
    if n == 0 || d == 0 { return Vec::new(); }
    let mut seed: u64 = 0x517cc1b727220a95;
    let mut next_w = |scale: f64| -> f64 {
        seed = seed.wrapping_add(0x9e3779b97f4a7c15);
        let mut z = seed;
        z = (z ^ (z >> 30)).wrapping_mul(0xbf58476d1ce4e5b9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94d049bb133111eb);
        z ^= z >> 31;
        let u = (z as f64) / (u64::MAX as f64);
        (u * 2.0 - 1.0) * scale
    };
    let mut w1: Vec<f64> = (0..h * d).map(|_| next_w(0.9)).collect();
    let mut b1: Vec<f64> = (0..h).map(|_| next_w(0.2)).collect();
    let mut w2: Vec<f64> = (0..h).map(|_| next_w(0.7)).collect();
    let mut b2: f64 = 0.0;
    let mut vw1 = vec![0.0f64; h * d];
    let mut vb1 = vec![0.0f64; h];
    let mut vw2 = vec![0.0f64; h];
    let mut vb2 = 0.0f64;
    let x_data: Vec<Vec<f64>> = xs.iter().take(n).map(|r| {
        (0..d).map(|k| r.nx_row_get(k)).collect()
    }).collect();
    let y_data: Vec<f64> = ys.iter().take(n).map(|v| v.nx_f64()).collect();
    let step = lr.nx_f64();
    let iters = (epochs.nx_f64().max(1.0)) as usize;
    let inv_n = 2.0 / n as f64;
    let beta = 0.85f64;
    let mut act = vec![0.0f64; h];
    for _ in 0..iters {
        let mut gw1 = vec![0.0f64; h * d];
        let mut gb1 = vec![0.0f64; h];
        let mut gw2 = vec![0.0f64; h];
        let mut gb2 = 0.0f64;
        for i in 0..n {
            let xi = &x_data[i];
            let mut pred = b2;
            for j in 0..h {
                let mut z = b1[j];
                let row = j * d;
                for k in 0..d { z += xi[k] * w1[row + k]; }
                let a = z.tanh();
                act[j] = a;
                pred += a * w2[j];
            }
            let d_pred = (inv_n * (pred - y_data[i])).clamp(-5.0, 5.0);
            gb2 += d_pred;
            for j in 0..h {
                gw2[j] += d_pred * act[j];
                let dz = (d_pred * w2[j] * (1.0 - act[j] * act[j])).clamp(-5.0, 5.0);
                gb1[j] += dz;
                let row = j * d;
                for k in 0..d { gw1[row + k] += dz * xi[k]; }
            }
        }
        for idx in 0..w1.len() {
            vw1[idx] = beta * vw1[idx] - step * gw1[idx];
            w1[idx] += vw1[idx];
        }
        for j in 0..h {
            vb1[j] = beta * vb1[j] - step * gb1[j];
            b1[j] += vb1[j];
            vw2[j] = beta * vw2[j] - step * gw2[j];
            w2[j] += vw2[j];
        }
        vb2 = beta * vb2 - step * gb2;
        b2 += vb2;
    }
    let mut model = Vec::with_capacity(2 + h * d + 2 * h + 1);
    model.push(d as f64);
    model.push(h as f64);
    model.extend_from_slice(&w1);
    model.extend_from_slice(&b1);
    model.extend_from_slice(&w2);
    model.push(b2);
    model
}

fn nx_ai_mlp_predict<X: NxAsF64, M: NxAsF64>(x: &[X], model: &[M]) -> f64 {
    if model.len() < 3 { return 0.0; }
    let d = model[0].nx_f64().round().max(0.0) as usize;
    let h = model[1].nx_f64().round().max(0.0) as usize;
    let w1_off = 2;
    let b1_off = w1_off + h * d;
    let w2_off = b1_off + h;
    let b2_off = w2_off + h;
    if d == 0 || h == 0 || x.len() < d || model.len() <= b2_off { return 0.0; }
    let mut out = model[b2_off].nx_f64();
    for j in 0..h {
        let mut z = model[b1_off + j].nx_f64();
        let row = w1_off + j * d;
        for k in 0..d { z += x[k].nx_f64() * model[row + k].nx_f64(); }
        out += z.tanh() * model[w2_off + j].nx_f64();
    }
    out
}

fn nx_ai_kmeans<R: NxRowF64, K: NxAsF64, I: NxAsF64>(points: &[R], k: &K, iters: &I) -> Vec<i64> {
    let n = points.len();
    let d = points.first().map(|r| r.nx_row_len()).unwrap_or(0);
    let kval = (k.nx_f64().round() as usize).clamp(1, n.max(1));
    if n == 0 || d == 0 { return Vec::new(); }
    let pts: Vec<Vec<f64>> = points.iter().map(|r| {
        (0..d).map(|j| r.nx_row_get(j)).collect()
    }).collect();
    let mut centroids: Vec<Vec<f64>> = (0..kval).map(|c| pts[(c * n) / kval].clone()).collect();
    let mut assign = vec![0usize; n];
    let loops = (iters.nx_f64().max(1.0)) as usize;
    for _ in 0..loops {
        for i in 0..n {
            let mut best_c = 0usize;
            let mut best_d = f64::INFINITY;
            for c in 0..kval {
                let mut dist = 0.0f64;
                for j in 0..d {
                    let diff = pts[i][j] - centroids[c][j];
                    dist += diff * diff;
                }
                if dist < best_d { best_d = dist; best_c = c; }
            }
            assign[i] = best_c;
        }
        let mut sums = vec![vec![0.0f64; d]; kval];
        let mut counts = vec![0usize; kval];
        for i in 0..n {
            let c = assign[i];
            counts[c] += 1;
            for j in 0..d { sums[c][j] += pts[i][j]; }
        }
        for c in 0..kval {
            if counts[c] > 0 {
                for j in 0..d { centroids[c][j] = sums[c][j] / counts[c] as f64; }
            }
        }
    }
    assign.into_iter().map(|c| c as i64).collect()
}

fn nx_tbl_sort<S: AsRef<str>>(rows: &[Vec<String>], col: S, desc: &bool) -> Vec<Vec<String>> {
    if rows.len() <= 1 { return rows.to_vec(); }
    let Some(ci) = nx_tbl_col_idx(rows, col.as_ref()) else { return rows.to_vec(); };
    let mut out = vec![rows[0].clone()];
    let mut body: Vec<Vec<String>> = rows.iter().skip(1).cloned().collect();
    body.sort_by(|a, b| {
        let sa = a.get(ci).map(|s| s.trim()).unwrap_or("");
        let sb = b.get(ci).map(|s| s.trim()).unwrap_or("");
        let ord = match (sa.parse::<f64>(), sb.parse::<f64>()) {
            (Ok(fa), Ok(fb)) => fa.partial_cmp(&fb).unwrap_or(std::cmp::Ordering::Equal),
            _ => sa.cmp(sb),
        };
        if *desc { ord.reverse() } else { ord }
    });
    out.extend(body);
    out
}

fn nx_tbl_join<S: AsRef<str>>(left: &[Vec<String>], right: &[Vec<String>], key: S) -> Vec<Vec<String>> {
    let Some(li) = nx_tbl_col_idx(left, key.as_ref()) else { return Vec::new(); };
    let Some(ri) = nx_tbl_col_idx(right, key.as_ref()) else { return Vec::new(); };
    let mut header = left[0].clone();
    for (idx, h) in right[0].iter().enumerate() {
        if idx != ri { header.push(h.clone()); }
    }
    let mut out = vec![header];
    for lr in left.iter().skip(1) {
        let lk = lr.get(li).map(|s| s.trim()).unwrap_or("");
        for rr in right.iter().skip(1) {
            let rk = rr.get(ri).map(|s| s.trim()).unwrap_or("");
            if lk == rk {
                let mut merged = lr.clone();
                for (idx, val) in rr.iter().enumerate() {
                    if idx != ri { merged.push(val.clone()); }
                }
                out.push(merged);
            }
        }
    }
    out
}

fn nx_tbl_csv(rows: &[Vec<String>]) -> String {
    rows.iter().map(|r| {
        r.iter().map(|cell| {
            if cell.contains(',') || cell.contains('"') || cell.contains('\n') {
                format!("\"{}\"", cell.replace('"', "\"\""))
            } else {
                cell.clone()
            }
        }).collect::<Vec<String>>().join(",")
    }).collect::<Vec<String>>().join("\n")
}

fn nx_sec_sha256_raw(data: &[u8]) -> [u8; 32] {
    const K: [u32; 64] = [
        0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
        0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
        0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
        0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
        0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
        0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
        0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
        0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2,
    ];
    let mut h: [u32; 8] = [
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    ];
    let mut msg = data.to_vec();
    let bit_len = (msg.len() as u64).wrapping_mul(8);
    msg.push(0x80);
    while (msg.len() % 64) != 56 { msg.push(0); }
    msg.extend_from_slice(&bit_len.to_be_bytes());
    for chunk in msg.chunks_exact(64) {
        let mut w = [0u32; 64];
        for i in 0..16 { w[i] = u32::from_be_bytes([chunk[4*i], chunk[4*i+1], chunk[4*i+2], chunk[4*i+3]]); }
        for i in 16..64 {
            let s0 = w[i-15].rotate_right(7) ^ w[i-15].rotate_right(18) ^ (w[i-15] >> 3);
            let s1 = w[i-2].rotate_right(17) ^ w[i-2].rotate_right(19) ^ (w[i-2] >> 10);
            w[i] = w[i-16].wrapping_add(s0).wrapping_add(w[i-7]).wrapping_add(s1);
        }
        let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut hh] = h;
        for i in 0..64 {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let ch = (e & f) ^ ((!e) & g);
            let t1 = hh.wrapping_add(s1).wrapping_add(ch).wrapping_add(K[i]).wrapping_add(w[i]);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let maj = (a & b) ^ (a & c) ^ (b & c);
            let t2 = s0.wrapping_add(maj);
            hh = g; g = f; f = e; e = d.wrapping_add(t1);
            d = c; c = b; b = a; a = t1.wrapping_add(t2);
        }
        for (i, v) in [a, b, c, d, e, f, g, hh].iter().enumerate() { h[i] = h[i].wrapping_add(*v); }
    }
    let mut out = [0u8; 32];
    for (i, v) in h.iter().enumerate() { out[4*i..4*i+4].copy_from_slice(&v.to_be_bytes()); }
    out
}

fn nx_sec_hmac<K: AsRef<str>, M: AsRef<str>>(key: K, msg: M) -> String {
    let kb = key.as_ref().as_bytes();
    let mut block = [0u8; 64];
    if kb.len() > 64 {
        let digest = nx_sec_sha256_raw(kb);
        block[..32].copy_from_slice(&digest);
    } else {
        block[..kb.len()].copy_from_slice(kb);
    }
    let mut inner = Vec::with_capacity(64 + msg.as_ref().len());
    for b in block { inner.push(b ^ 0x36); }
    inner.extend_from_slice(msg.as_ref().as_bytes());
    let inner_hash = nx_sec_sha256_raw(&inner);
    let mut outer = Vec::with_capacity(96);
    for b in block { outer.push(b ^ 0x5c); }
    outer.extend_from_slice(&inner_hash);
    let mac = nx_sec_sha256_raw(&outer);
    let mut hex = String::with_capacity(64);
    for b in mac { hex.push_str(&format!("{b:02x}")); }
    hex
}

fn nx_sec_rand_hex<N: NxAsF64>(n_bytes: &N) -> String {
    static NX_RAND_SEQ: std::sync::atomic::AtomicU64 = std::sync::atomic::AtomicU64::new(1);
    let count = (n_bytes.nx_f64().round() as usize).clamp(1, 4096);
    let nanos = std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_nanos() as u64)
        .unwrap_or(0x123456789abcdef0);
    let seq = NX_RAND_SEQ.fetch_add(1, std::sync::atomic::Ordering::Relaxed);
    let mut s = nanos ^ ((std::process::id() as u64) << 32) ^ seq.wrapping_mul(0x9e3779b97f4a7c15);
    let mut out = String::with_capacity(count * 2);
    for _ in 0..count {
        s = s.wrapping_add(0x9e3779b97f4a7c15);
        let mut z = s;
        z = (z ^ (z >> 30)).wrapping_mul(0xbf58476d1ce4e5b9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94d049bb133111eb);
        z ^= z >> 31;
        out.push_str(&format!("{:02x}", (z & 0xff) as u8));
    }
    out
}

fn nx_viz_report<P: AsRef<str>, T: AsRef<str>, L: AsRef<str>, V: NxAsF64>(
    path: P, title: T, labels: &[L], values: &[V],
) -> bool {
    let n = labels.len().min(values.len());
    if n == 0 { return false; }
    let vals: Vec<f64> = values.iter().take(n).map(|v| v.nx_f64()).collect();
    let total: f64 = vals.iter().sum();
    let avg = total / n as f64;
    let peak = vals.iter().copied().fold(f64::NEG_INFINITY, f64::max);
    let max_bar = peak.abs().max(1e-9);
    let mut bars = String::new();
    let mut trs = String::new();
    for i in 0..n {
        let lbl = labels[i].as_ref();
        let pct = ((vals[i].max(0.0) / max_bar) * 100.0).clamp(2.0, 100.0);
        bars.push_str(&format!(
            "<div class=\"brow\"><span class=\"blbl\">{lbl}</span><div class=\"btrack\"><div class=\"bfill\" style=\"width:{pct:.1}%\"></div></div><span class=\"bval\">{:.2}</span></div>\n",
            vals[i]
        ));
        trs.push_str(&format!("<tr><td>{lbl}</td><td>{:.2}</td></tr>\n", vals[i]));
    }
    let html = String::from(
        "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\"><title>__TITLE__</title><style>\
        body{margin:0;background:#0b1120;color:#e2e8f0;font-family:Segoe UI,system-ui,sans-serif;padding:32px}\
        .wrap{max-width:920px;margin:0 auto}.hdr{display:flex;justify-content:space-between;align-items:center;margin-bottom:24px}\
        .badge{background:#f97316;color:#0b1120;font-weight:700;padding:4px 10px;border-radius:999px;font-size:12px}\
        .kpis{display:grid;grid-template-columns:repeat(4,1fr);gap:14px;margin-bottom:24px}\
        .kpi{background:#111c34;border:1px solid #1e293b;border-radius:12px;padding:16px}\
        .kpi small{color:#94a3b8;display:block;margin-bottom:6px}.kpi strong{font-size:22px;color:#38bdf8}\
        .card{background:#111c34;border:1px solid #1e293b;border-radius:12px;padding:20px;margin-bottom:20px}\
        .brow{display:grid;grid-template-columns:160px 1fr 80px;gap:12px;align-items:center;margin:10px 0}\
        .btrack{background:#1e293b;height:14px;border-radius:999px;overflow:hidden}\
        .bfill{background:linear-gradient(90deg,#f97316,#38bdf8);height:100%;border-radius:999px}\
        .bval{text-align:right;font-variant-numeric:tabular-nums}\
        input{width:100%;box-sizing:border-box;padding:10px 12px;border-radius:8px;border:1px solid #334155;background:#0f172a;color:#f8fafc;margin-bottom:12px}\
        table{width:100%;border-collapse:collapse}th,td{text-align:left;padding:10px;border-bottom:1px solid #1e293b}th{color:#94a3b8}\
        </style></head><body><div class=\"wrap\"><div class=\"hdr\"><h1>__TITLE__</h1><span class=\"badge\">RUNEX v4.0 APEX</span></div>\
        <div class=\"kpis\">\
        <div class=\"kpi\"><small>Total</small><strong>__TOTAL__</strong></div>\
        <div class=\"kpi\"><small>Average</small><strong>__AVG__</strong></div>\
        <div class=\"kpi\"><small>Peak</small><strong>__PEAK__</strong></div>\
        <div class=\"kpi\"><small>Items</small><strong>__COUNT__</strong></div></div>\
        <div class=\"card\"><h3>Distribution</h3>__BARS__</div>\
        <div class=\"card\"><h3>Data Table</h3><input id=\"q\" placeholder=\"Filter rows...\" oninput=\"filt()\">\
        <table id=\"t\"><thead><tr><th>Label</th><th>Value</th></tr></thead><tbody>__ROWS__</tbody></table></div></div>\
        <script>function filt(){var v=document.getElementById('q').value.toLowerCase();var trs=document.querySelectorAll('#t tbody tr');for(var i=0;i<trs.length;i++){trs[i].style.display=trs[i].innerText.toLowerCase().indexOf(v)>=0?'':'none';}}</script>\
        </body></html>\n"
    )
    .replace("__TITLE__", title.as_ref())
    .replace("__TOTAL__", &format!("{total:.2}"))
    .replace("__AVG__", &format!("{avg:.2}"))
    .replace("__PEAK__", &format!("{peak:.2}"))
    .replace("__COUNT__", &n.to_string())
    .replace("__BARS__", &bars)
    .replace("__ROWS__", &trs);
    nx_io_w(path, html)
}

fn nx_net_http(method: &str, url: &str, body: Option<&str>) -> String {
    use std::io::{Read, Write};
    use std::net::{TcpStream, ToSocketAddrs};
    let stripped = url.trim().strip_prefix("http://").unwrap_or(url.trim());
    let (host_port, path) = match stripped.find('/') {
        Some(idx) => (&stripped[..idx], &stripped[idx..]),
        None => (stripped, "/"),
    };
    if host_port.is_empty() { return String::new(); }
    let addr_str = if host_port.contains(':') { host_port.to_string() } else { format!("{host_port}:80") };
    let Ok(mut addrs) = addr_str.to_socket_addrs() else { return String::new(); };
    let Some(sock) = addrs.next() else { return String::new(); };
    let Ok(mut stream) = TcpStream::connect_timeout(&sock, std::time::Duration::from_secs(3)) else {
        return String::new();
    };
    let _ = stream.set_read_timeout(Some(std::time::Duration::from_secs(3)));
    let _ = stream.set_write_timeout(Some(std::time::Duration::from_secs(3)));
    let payload = body.unwrap_or("");
    let req = if body.is_some() {
        format!(
            "{method} {path} HTTP/1.1\r\nHost: {host_port}\r\nUser-Agent: RUNEX/5.0\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: {}\r\nConnection: close\r\n\r\n{payload}",
            payload.len()
        )
    } else {
        format!("{method} {path} HTTP/1.1\r\nHost: {host_port}\r\nUser-Agent: RUNEX/5.0\r\nConnection: close\r\n\r\n")
    };
    if stream.write_all(req.as_bytes()).is_err() { return String::new(); }
    let _ = stream.flush();
    let mut resp = Vec::new();
    let _ = stream.read_to_end(&mut resp);
    if let Some(pos) = resp.windows(4).position(|w| w == b"\r\n\r\n") {
        String::from_utf8_lossy(&resp[pos + 4..]).into_owned()
    } else if let Some(pos) = resp.windows(2).position(|w| w == b"\n\n") {
        String::from_utf8_lossy(&resp[pos + 2..]).into_owned()
    } else {
        String::from_utf8_lossy(&resp).into_owned()
    }
}

fn nx_net_get<U: AsRef<str>>(url: U) -> String {
    nx_net_http("GET", url.as_ref(), None)
}

fn nx_net_post<U: AsRef<str>, B: AsRef<str>>(url: U, body: B) -> String {
    nx_net_http("POST", url.as_ref(), Some(body.as_ref()))
}

fn nx_net_ping<H: AsRef<str>, P: NxAsF64>(host: H, port: &P) -> f64 {
    use std::net::{TcpStream, ToSocketAddrs};
    let p = port.nx_f64().round().clamp(1.0, 65535.0) as u16;
    let addr_str = format!("{}:{p}", host.as_ref().trim());
    let Ok(mut addrs) = addr_str.to_socket_addrs() else { return -1.0; };
    let Some(sock) = addrs.next() else { return -1.0; };
    let t0 = std::time::Instant::now();
    if TcpStream::connect_timeout(&sock, std::time::Duration::from_millis(500)).is_ok() {
        t0.elapsed().as_secs_f64() * 1000.0
    } else {
        -1.0
    }
}

fn nx_kv_esc(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    for ch in s.chars() {
        match ch {
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            other => out.push(other),
        }
    }
    out
}

fn nx_kv_unesc(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    let mut chars = s.chars();
    while let Some(ch) = chars.next() {
        if ch == '\\' {
            match chars.next() {
                Some('n') => out.push('\n'),
                Some('r') => out.push('\r'),
                Some('t') => out.push('\t'),
                Some('\\') => out.push('\\'),
                Some(o) => { out.push('\\'); out.push(o); }
                None => out.push('\\'),
            }
        } else {
            out.push(ch);
        }
    }
    out
}

fn nx_kv_load(path: &str) -> std::collections::BTreeMap<String, String> {
    let mut map = std::collections::BTreeMap::new();
    let Ok(raw) = std::fs::read_to_string(path) else { return map; };
    for line in raw.lines() {
        if let Some((k, v)) = line.split_once('\t') {
            map.insert(nx_kv_unesc(k), nx_kv_unesc(v));
        }
    }
    map
}

fn nx_kv_save(path: &str, map: &std::collections::BTreeMap<String, String>) -> bool {
    if let Some(par) = std::path::Path::new(path).parent() {
        if !par.as_os_str().is_empty() { let _ = std::fs::create_dir_all(par); }
    }
    let mut buf = String::new();
    for (k, v) in map {
        buf.push_str(&nx_kv_esc(k));
        buf.push('\t');
        buf.push_str(&nx_kv_esc(v));
        buf.push('\n');
    }
    std::fs::write(path, buf).is_ok()
}

fn nx_kv_set<P: AsRef<str>, K: AsRef<str>, V: AsRef<str>>(path: P, key: K, val: V) -> bool {
    let mut m = nx_kv_load(path.as_ref());
    m.insert(key.as_ref().to_string(), val.as_ref().to_string());
    nx_kv_save(path.as_ref(), &m)
}

fn nx_kv_get<P: AsRef<str>, K: AsRef<str>>(path: P, key: K) -> String {
    nx_kv_load(path.as_ref()).get(key.as_ref()).cloned().unwrap_or_default()
}

fn nx_kv_del<P: AsRef<str>, K: AsRef<str>>(path: P, key: K) -> bool {
    let mut m = nx_kv_load(path.as_ref());
    let existed = m.remove(key.as_ref()).is_some();
    nx_kv_save(path.as_ref(), &m) && existed
}

fn nx_kv_keys<P: AsRef<str>>(path: P) -> Vec<String> {
    nx_kv_load(path.as_ref()).into_keys().collect()
}

fn nx_b64_bytes_enc(b: &[u8]) -> String {
    const T: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    let mut out = String::with_capacity((b.len() + 2) / 3 * 4);
    for c in b.chunks(3) {
        let n = ((c[0] as u32) << 16)
            | ((*c.get(1).unwrap_or(&0) as u32) << 8)
            | (*c.get(2).unwrap_or(&0) as u32);
        out.push(T[((n >> 18) & 63) as usize] as char);
        out.push(T[((n >> 12) & 63) as usize] as char);
        out.push(if c.len() > 1 { T[((n >> 6) & 63) as usize] as char } else { '=' });
        out.push(if c.len() > 2 { T[(n & 63) as usize] as char } else { '=' });
    }
    out
}

fn nx_b64_bytes_dec(input: &str) -> Vec<u8> {
    let mut bytes = Vec::new();
    let mut buf: u32 = 0;
    let mut bits: u8 = 0;
    for ch in input.bytes() {
        let val = match ch {
            b'A'..=b'Z' => ch - b'A',
            b'a'..=b'z' => ch - b'a' + 26,
            b'0'..=b'9' => ch - b'0' + 52,
            b'+' => 62,
            b'/' => 63,
            b'=' => break,
            _ => continue,
        };
        buf = (buf << 6) | (val as u32);
        bits += 6;
        if bits >= 8 {
            bits -= 8;
            bytes.push(((buf >> bits) & 0xff) as u8);
        }
    }
    bytes
}

fn nx_zip_pack<S: AsRef<str>>(input: S) -> String {
    let data = input.as_ref().as_bytes();
    if data.is_empty() { return String::new(); }
    let mut out: Vec<u8> = Vec::with_capacity(data.len());
    let mut lits: Vec<u8> = Vec::new();
    let flush_lits = |lits: &mut Vec<u8>, out: &mut Vec<u8>| {
        for chunk in lits.chunks(128) {
            out.push((chunk.len() - 1) as u8);
            out.extend_from_slice(chunk);
        }
        lits.clear();
    };
    let mut i = 0usize;
    while i < data.len() {
        let win_start = i.saturating_sub(4096);
        let max_len = (data.len() - i).min(130);
        let mut best_len = 0usize;
        let mut best_dist = 0usize;
        if max_len >= 4 {
            let mut j = i;
            while j > win_start {
                j -= 1;
                if data[j] == data[i] && data[j + 1] == data[i + 1] {
                    let mut m = 2usize;
                    while m < max_len && data[j + m] == data[i + m] { m += 1; }
                    if m > best_len {
                        best_len = m;
                        best_dist = i - j;
                        if best_len == max_len { break; }
                    }
                }
            }
        }
        if best_len >= 4 {
            flush_lits(&mut lits, &mut out);
            out.push(0x80 | ((best_len - 3) as u8));
            out.push(((best_dist >> 8) & 0xff) as u8);
            out.push((best_dist & 0xff) as u8);
            i += best_len;
        } else {
            lits.push(data[i]);
            i += 1;
        }
    }
    flush_lits(&mut lits, &mut out);
    nx_b64_bytes_enc(&out)
}

fn nx_zip_unpack<S: AsRef<str>>(packed: S) -> String {
    if packed.as_ref().is_empty() { return String::new(); }
    let raw = nx_b64_bytes_dec(packed.as_ref());
    let mut out: Vec<u8> = Vec::with_capacity(raw.len() * 2);
    let mut i = 0usize;
    while i < raw.len() {
        let tag = raw[i];
        i += 1;
        if (tag & 0x80) == 0 {
            let cnt = (tag as usize) + 1;
            let end = (i + cnt).min(raw.len());
            out.extend_from_slice(&raw[i..end]);
            i = end;
        } else {
            if i + 1 >= raw.len() { break; }
            let mlen = ((tag & 0x7f) as usize) + 3;
            let dist = ((raw[i] as usize) << 8) | (raw[i + 1] as usize);
            i += 2;
            if dist == 0 || dist > out.len() { break; }
            for _ in 0..mlen {
                let b = out[out.len() - dist];
                out.push(b);
            }
        }
    }
    String::from_utf8_lossy(&out).into_owned()
}

fn nx_stat_median<T: NxAsF64>(v: &[T]) -> f64 {
    if v.is_empty() { return 0.0; }
    let mut vals: Vec<f64> = v.iter().map(|x| x.nx_f64()).collect();
    vals.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
    let n = vals.len();
    if n % 2 == 1 { vals[n / 2] } else { 0.5 * (vals[n / 2 - 1] + vals[n / 2]) }
}

fn nx_stat_std<T: NxAsF64>(v: &[T]) -> f64 {
    if v.is_empty() { return 0.0; }
    let vals: Vec<f64> = v.iter().map(|x| x.nx_f64()).collect();
    let mean = vals.iter().sum::<f64>() / vals.len() as f64;
    let var = vals.iter().map(|&x| (x - mean) * (x - mean)).sum::<f64>() / vals.len() as f64;
    var.sqrt()
}

fn nx_stat_corr<A: NxAsF64, B: NxAsF64>(a: &[A], b: &[B]) -> f64 {
    let n = a.len().min(b.len());
    if n < 2 { return 0.0; }
    let xa: Vec<f64> = a.iter().take(n).map(|x| x.nx_f64()).collect();
    let xb: Vec<f64> = b.iter().take(n).map(|x| x.nx_f64()).collect();
    let ma = xa.iter().sum::<f64>() / n as f64;
    let mb = xb.iter().sum::<f64>() / n as f64;
    let mut num = 0.0;
    let mut da = 0.0;
    let mut db = 0.0;
    for i in 0..n {
        let va = xa[i] - ma;
        let vb = xb[i] - mb;
        num += va * vb;
        da += va * va;
        db += vb * vb;
    }
    let den = (da * db).sqrt();
    if den == 0.0 { 0.0 } else { num / den }
}

fn nx_stat_pct<T: NxAsF64, P: NxAsF64>(v: &[T], p: &P) -> f64 {
    if v.is_empty() { return 0.0; }
    let mut vals: Vec<f64> = v.iter().map(|x| x.nx_f64()).collect();
    vals.sort_by(|a, b| a.partial_cmp(b).unwrap_or(std::cmp::Ordering::Equal));
    let frac = p.nx_f64().clamp(0.0, 100.0) / 100.0;
    let pos = frac * (vals.len() - 1) as f64;
    let lo = pos.floor() as usize;
    let hi = pos.ceil() as usize;
    if lo == hi { vals[lo] } else { vals[lo] + (pos - lo as f64) * (vals[hi] - vals[lo]) }
}

fn nx_stat_fft_mag<T: NxAsF64>(v: &[T]) -> Vec<f64> {
    let n = v.len();
    if n == 0 { return Vec::new(); }
    let vals: Vec<f64> = v.iter().map(|x| x.nx_f64()).collect();
    let bins = n / 2 + 1;
    let mut mags = Vec::with_capacity(bins);
    for k in 0..bins {
        let mut re = 0.0f64;
        let mut im = 0.0f64;
        let step = std::f64::consts::TAU * (k as f64) / (n as f64);
        for (i, &x) in vals.iter().enumerate() {
            let ang = step * (i as f64);
            re += x * ang.cos();
            im -= x * ang.sin();
        }
        mags.push((re * re + im * im).sqrt());
    }
    mags
}

fn nx_task_cores() -> i64 {
    std::thread::available_parallelism().map(|n| n.get() as i64).unwrap_or(1)
}

fn nx_task_psum<T: NxAsF64>(v: &[T]) -> f64 {
    if v.is_empty() { return 0.0; }
    let vals: Vec<f64> = v.iter().map(|x| x.nx_f64()).collect();
    let threads = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4).min(vals.len()).max(1);
    let chunk = (vals.len() + threads - 1) / threads;
    let mut partials = vec![0.0f64; (vals.len() + chunk - 1) / chunk];
    std::thread::scope(|s| {
        for (slot, slice) in partials.iter_mut().zip(vals.chunks(chunk)) {
            s.spawn(move || { *slot = slice.iter().sum(); });
        }
    });
    partials.into_iter().sum()
}

fn nx_task_pdot<A: NxAsF64, B: NxAsF64>(a: &[A], b: &[B]) -> f64 {
    let n = a.len().min(b.len());
    if n == 0 { return 0.0; }
    let va: Vec<f64> = a.iter().take(n).map(|x| x.nx_f64()).collect();
    let vb: Vec<f64> = b.iter().take(n).map(|x| x.nx_f64()).collect();
    let threads = std::thread::available_parallelism().map(|c| c.get()).unwrap_or(4).min(n).max(1);
    let chunk = (n + threads - 1) / threads;
    let mut partials = vec![0.0f64; (n + chunk - 1) / chunk];
    std::thread::scope(|s| {
        for ((slot, sa), sb) in partials.iter_mut().zip(va.chunks(chunk)).zip(vb.chunks(chunk)) {
            s.spawn(move || {
                let mut acc = 0.0f64;
                for i in 0..sa.len() { acc += sa[i] * sb[i]; }
                *slot = acc;
            });
        }
    });
    partials.into_iter().sum()
}

fn nx_ai_fit<R: NxRowF64, Y: NxAsF64>(xs: &[R], ys: &[Y]) -> Vec<f64> {
    let h = 6.0f64;
    let lr = 0.12f64;
    let epochs = 2000.0f64;
    nx_ai_mlp_train(xs, ys, &h, &lr, &epochs)
}

fn nx_ai_pred<X: NxAsF64, M: NxAsF64>(x: &[X], model: &[M]) -> f64 {
    nx_ai_mlp_predict(x, model)
}

fn nx_ai_cluster<R: NxRowF64, K: NxAsF64>(points: &[R], k: &K) -> Vec<i64> {
    let iters = 25.0f64;
    nx_ai_kmeans(points, k, &iters)
}

fn nx_tbl_top<S: AsRef<str>, N: NxAsF64>(rows: &[Vec<String>], col: S, n: &N) -> Vec<Vec<String>> {
    let sorted = nx_tbl_sort(rows, col, &true);
    let limit = (n.nx_f64().round().max(0.0) as usize) + 1;
    sorted.into_iter().take(limit).collect()
}

struct NxArena { buf: Vec<u8> }
impl NxArena {
    fn new(cap: usize) -> Self { Self { buf: Vec::with_capacity(cap) } }
    fn alloc_str(&mut self, s: &str) -> &str {
        let start = self.buf.len();
        self.buf.extend_from_slice(s.as_bytes());
        unsafe { std::str::from_utf8_unchecked(&self.buf[start..]) }
    }
    fn reset(&mut self) { self.buf.clear(); }
}
"##;

/// Scans a `{...}` interpolation block that may contain nested `"..."` strings
/// (e.g. `{file.read("note.txt")}` or `{map { "a": "1" }}`). Returns the byte
/// index immediately after the matching `}`.
fn scan_interp_brace(src: &str, brace_pos: usize) -> Option<usize> {
    let mut i = brace_pos + 1;
    let rest = src[i..].trim_start();
    if rest.is_empty()
        || rest.starts_with('"')
        || rest.starts_with("\\\"")
        || rest.starts_with('}')
    {
        return None;
    }
    let mut depth = 1i32;
    let mut inner_str = false;
    while i < src.len() {
        let ch = src[i..].chars().next().unwrap();
        let step = ch.len_utf8();
        if ch == '\n' {
            return None;
        }
        if ch == '\\' {
            i += step;
            if i < src.len() {
                i += src[i..].chars().next().unwrap().len_utf8();
            }
            continue;
        }
        if inner_str {
            if ch == '"' {
                inner_str = false;
            }
        } else {
            match ch {
                '"' => inner_str = true,
                '{' => depth += 1,
                '}' => {
                    depth -= 1;
                    if depth == 0 {
                        return Some(i + step);
                    }
                }
                _ => {}
            }
        }
        i += step;
    }
    None
}

/// Returns the byte index immediately after the closing `"` of a RUNEX string
/// starting at `start_quote`, keeping nested `"..."` inside `{...}` intact.
pub(crate) fn scan_string_end(src: &str, start_quote: usize) -> Option<usize> {
    let mut i = start_quote + 1;
    while i < src.len() {
        let ch = src[i..].chars().next().unwrap();
        let step = ch.len_utf8();
        if ch == '\\' {
            i += step;
            if i < src.len() {
                i += src[i..].chars().next().unwrap().len_utf8();
            }
            continue;
        }
        if ch == '{' {
            if let Some(after) = scan_interp_brace(src, i) {
                i = after;
                continue;
            }
        }
        if ch == '"' {
            return Some(i + step);
        }
        i += step;
    }
    None
}

/// Strip `#` / `//` line comments and `/* ... */` block comments while keeping
/// string literals (including nested quotes inside `{...}`) intact.
pub(crate) fn strip_comments(line: &str, in_block: &mut bool) -> String {
    let mut out = String::with_capacity(line.len());
    let mut i = 0usize;
    while i < line.len() {
        let rest = &line[i..];
        if *in_block {
            if rest.starts_with("*/") {
                *in_block = false;
                i += 2;
            } else {
                i += rest.chars().next().unwrap().len_utf8();
            }
            continue;
        }
        let c = rest.chars().next().unwrap();
        if c == '"' {
            let end = scan_string_end(line, i).unwrap_or(line.len());
            out.push_str(&line[i..end]);
            i = end;
            continue;
        }
        if rest.starts_with("//") {
            break;
        }
        if rest.starts_with("/*") {
            *in_block = true;
            i += 2;
            continue;
        }
        if c == '#' && !rest.starts_with("#[") && !rest.starts_with("#!") {
            break;
        }
        out.push(c);
        i += c.len_utf8();
    }
    out
}

fn is_ident_char(c: char) -> bool {
    c.is_alphanumeric() || c == '_'
}

fn is_ident_start(c: char) -> bool {
    c.is_alphabetic() || c == '_'
}

fn split_args_depth(arg_str: &str, angle: bool) -> Vec<String> {
    let mut out = Vec::new();
    let mut cur = String::new();
    let mut depth = 0i32;
    let mut in_str = false;
    let mut esc = false;
    for ch in arg_str.chars() {
        if esc {
            cur.push(ch);
            esc = false;
            continue;
        }
        if in_str {
            cur.push(ch);
            if ch == '\\' {
                esc = true;
            } else if ch == '"' {
                in_str = false;
            }
            continue;
        }
        match ch {
            '"' => {
                in_str = true;
                cur.push(ch);
            }
            '(' | '[' | '{' => {
                depth += 1;
                cur.push(ch);
            }
            ')' | ']' | '}' => {
                depth -= 1;
                cur.push(ch);
            }
            '<' | '>' if angle => {
                depth += 1;
                cur.push(ch);
            }
            ',' if depth == 0 => {
                out.push(cur.trim().to_string());
                cur.clear();
            }
            _ => cur.push(ch),
        }
    }
    if !cur.trim().is_empty() {
        out.push(cur.trim().to_string());
    }
    out
}

fn split_args(arg_str: &str) -> Vec<String> {
    split_args_depth(arg_str, false)
}

fn map_type(t: &str, is_param: bool) -> String {
    let t = t.trim();
    if t.is_empty() {
        return String::new();
    }
    match t {
        "int" => return "i64".into(),
        "float" | "num" => return "f64".into(),
        "bool" => return "bool".into(),
        "text" | "str" | "string" => {
            return if is_param { "&str".into() } else { "String".into() };
        }
        _ => {}
    }
    if let Some(inner) = t.strip_prefix("list<").and_then(|s| s.strip_suffix('>')) {
        return format!("Vec<{}>", map_type(inner, false));
    }
    if let Some(inner) = t.strip_prefix("map<").and_then(|s| s.strip_suffix('>')) {
        let parts = split_args_depth(inner, true);
        if parts.len() == 2 {
            return format!(
                "HashMap<{}, {}>",
                map_type(&parts[0], false),
                map_type(&parts[1], false)
            );
        }
    }
    if let Some(inner) = t.strip_prefix("option<").and_then(|s| s.strip_suffix('>')) {
        return format!("Option<{}>", map_type(inner, false));
    }
    t.to_string()
}

/// Find a whole-word keyword outside strings and outside bracket nesting.
fn find_top_keyword(code: &str, keyword: &str) -> Option<usize> {
    let chars: Vec<(usize, char)> = code.char_indices().collect();
    let mut depth = 0i32;
    let mut in_str = false;
    let mut esc = false;
    let mut i = 0usize;
    while i < chars.len() {
        let (bi, c) = chars[i];
        if esc {
            esc = false;
            i += 1;
            continue;
        }
        if in_str {
            if c == '\\' {
                esc = true;
            } else if c == '"' {
                in_str = false;
            }
            i += 1;
            continue;
        }
        match c {
            '"' => in_str = true,
            '(' | '[' | '{' => depth += 1,
            ')' | ']' | '}' => depth -= 1,
            _ => {}
        }
        if depth == 0 && code[bi..].starts_with(keyword) {
            let before = code[..bi].chars().next_back();
            let after = code[bi + keyword.len()..].chars().next();
            let ok_before = before.map(|b| !is_ident_char(b)).unwrap_or(true);
            let ok_after = after.map(|a| !is_ident_char(a)).unwrap_or(true);
            if ok_before && ok_after {
                return Some(bi);
            }
        }
        i += 1;
    }
    None
}

fn find_top_operator(code: &str, op: &str) -> Option<usize> {
    let chars: Vec<(usize, char)> = code.char_indices().collect();
    let mut depth = 0i32;
    let mut in_str = false;
    let mut esc = false;
    for &(bi, c) in &chars {
        if esc {
            esc = false;
            continue;
        }
        if in_str {
            if c == '\\' {
                esc = true;
            } else if c == '"' {
                in_str = false;
            }
            continue;
        }
        match c {
            '"' => {
                in_str = true;
                continue;
            }
            '(' | '[' | '{' => {
                depth += 1;
                continue;
            }
            ')' | ']' | '}' => {
                depth -= 1;
                continue;
            }
            _ => {}
        }
        if depth == 0 && code[bi..].starts_with(op) {
            return Some(bi);
        }
    }
    None
}

/// Find an assignment `=` that is not part of `==`, `=>`, `<=`, `>=`, `!=`.
fn find_top_assignment(code: &str) -> Option<usize> {
    let bytes = code.as_bytes();
    let mut i = 0usize;
    let mut depth = 0i32;
    let mut in_str = false;
    let mut esc = false;
    while i < bytes.len() {
        let c = code[i..].chars().next().unwrap();
        let step = c.len_utf8();
        if esc {
            esc = false;
            i += step;
            continue;
        }
        if in_str {
            if c == '\\' {
                esc = true;
            } else if c == '"' {
                in_str = false;
            }
            i += step;
            continue;
        }
        match c {
            '"' => {
                in_str = true;
                i += step;
                continue;
            }
            '(' | '[' | '{' => {
                depth += 1;
                i += step;
                continue;
            }
            ')' | ']' | '}' => {
                depth -= 1;
                i += step;
                continue;
            }
            '=' if depth == 0 => {
                let prev = if i > 0 { bytes.get(i - 1).copied() } else { None };
                let next = bytes.get(i + 1).copied();
                let prev_bad = matches!(prev, Some(b'=' | b'!' | b'<' | b'>' | b'+' | b'-' | b'*' | b'/'));
                let next_bad = matches!(next, Some(b'=' | b'>'));
                if !prev_bad && !next_bad {
                    return Some(i);
                }
            }
            _ => {}
        }
        i += step;
    }
    None
}

fn count_braces(code: &str) -> i32 {
    let mut depth = 0i32;
    let mut in_str = false;
    let mut esc = false;
    let mut chars = code.chars().peekable();
    while let Some(c) = chars.next() {
        if esc {
            esc = false;
            continue;
        }
        if in_str {
            if c == '\\' {
                esc = true;
            } else if c == '"' {
                in_str = false;
            }
            continue;
        }
        if c == '"' {
            in_str = true;
            continue;
        }
        if c == '\'' {
            // Skip char literals such as '{' but not lifetimes like 'a.
            let mut clone = chars.clone();
            if clone.next() == Some('\\') {
                let _ = clone.next();
                if clone.next() == Some('\'') {
                    chars = clone;
                    continue;
                }
            } else if let Some(mid) = clone.next() {
                if clone.next() == Some('\'') {
                    let _ = mid;
                    chars = clone;
                    continue;
                }
            }
            continue;
        }
        match c {
            '{' => depth += 1,
            '}' => depth -= 1,
            _ => {}
        }
    }
    depth
}

fn replace_word_outside_strings(src: &str, word: &str, replacement: &str) -> String {
    let bytes = src.as_bytes();
    let mut out = String::with_capacity(src.len() + 8);
    let mut i = 0usize;
    while i < bytes.len() {
        let ch = src[i..].chars().next().unwrap();
        let step = ch.len_utf8();
        if ch == '"' {
            let end = scan_string_end(src, i).unwrap_or(src.len());
            out.push_str(&src[i..end]);
            i = end;
            continue;
        }
        if i + word.len() <= bytes.len() && &bytes[i..i + word.len()] == word.as_bytes() {
            let prev = src[..i].chars().next_back();
            let next = src[i + word.len()..].chars().next();
            let prev_ok = prev.map(|c| !is_ident_char(c) && c != '.' && c != ':').unwrap_or(true);
            let next_ok = next.map(|c| !is_ident_char(c)).unwrap_or(true);
            if prev_ok && next_ok {
                out.push_str(replacement);
                i += word.len();
                continue;
            }
        }
        out.push(ch);
        i += step;
    }
    out
}

/// Rewrites `from(arg)` into `to(&(arg))` (without double-borrowing `&arg`),
/// so 0-coding users never hit Rust move/borrow errors on lists or maps.
fn replace_borrow_call(src: &str, from: &str, to: &str, funcs: &[(String, Vec<usize>)]) -> String {
    let bytes = src.as_bytes();
    let mut out = String::with_capacity(src.len() + 12);
    let mut i = 0usize;
    while i < bytes.len() {
        let ch = src[i..].chars().next().unwrap();
        let step = ch.len_utf8();
        if ch == '"' {
            let end = scan_string_end(src, i).unwrap_or(src.len());
            out.push_str(&src[i..end]);
            i = end;
            continue;
        }
        if i + from.len() <= bytes.len() && &bytes[i..i + from.len()] == from.as_bytes() {
            let prev = src[..i].chars().next_back();
            let prev_ok = prev.map(|c| !is_ident_char(c) && c != '.' && c != ':').unwrap_or(true);
            let mut k = i + from.len();
            while k < bytes.len() && bytes[k].is_ascii_whitespace() {
                k += 1;
            }
            if prev_ok && k < bytes.len() && bytes[k] == b'(' {
                let inner_start = k + 1;
                let mut depth = 1i32;
                let mut p = inner_start;
                while p < bytes.len() && depth > 0 {
                    let c = src[p..].chars().next().unwrap();
                    if c == '"' {
                        p = scan_string_end(src, p).unwrap_or(src.len());
                        continue;
                    }
                    if c == '(' { depth += 1; }
                    else if c == ')' { depth -= 1; }
                    p += c.len_utf8();
                }
                if depth == 0 {
                    let inner = src[inner_start..p - 1].trim();
                    let transformed = transform_expr(inner, funcs);
                    if transformed.trim_start().starts_with('&') {
                        out.push_str(&format!("{to}({transformed})"));
                    } else {
                        out.push_str(&format!("{to}(&({transformed}))"));
                    }
                    i = p;
                    continue;
                }
            }
        }
        out.push(ch);
        i += step;
    }
    out
}

fn replace_call_token(src: &str, from: &str, to: &str) -> String {
    let bytes = src.as_bytes();
    let mut out = String::with_capacity(src.len() + 8);
    let mut i = 0usize;
    while i < bytes.len() {
        let ch = src[i..].chars().next().unwrap();
        let step = ch.len_utf8();
        if ch == '"' {
            let end = scan_string_end(src, i).unwrap_or(src.len());
            out.push_str(&src[i..end]);
            i = end;
            continue;
        }
        if i + from.len() <= bytes.len() && &bytes[i..i + from.len()] == from.as_bytes() {
            let prev_ok = i == 0 || !src[..i].chars().next_back().map(is_ident_char).unwrap_or(false);
            let mut k = i + from.len();
            while k < bytes.len() && bytes[k].is_ascii_whitespace() {
                k += 1;
            }
            if prev_ok && k < bytes.len() && bytes[k] == b'(' {
                out.push_str(to);
                out.push('(');
                i = k + 1;
                continue;
            }
        }
        out.push(ch);
        i += step;
    }
    out
}

/// Expand RUNEX string interpolation into `format!` calls. Supports both
/// unescaped `{file.read("a.txt")}` and escaped `{file.read(\"a.txt\")}`.
fn borrow_all_args(src: &str, targets: &[&str]) -> String {
    let mut res = src.to_string();
    for &fname in targets {
        if !res.contains(fname) { continue; }
        let (bytes, fb) = (res.as_bytes(), fname.as_bytes());
        let (mut out, mut i) = (String::with_capacity(res.len() + 16), 0usize);
        while i < bytes.len() {
            let ch = res[i..].chars().next().unwrap();
            if ch == '"' {
                let end = scan_string_end(&res, i).unwrap_or(res.len());
                out.push_str(&res[i..end]); i = end; continue;
            }
            let prev_ok = i == 0 || !res[..i].chars().next_back().map(is_ident_char).unwrap_or(false);
            if prev_ok && i + fb.len() <= bytes.len() && &bytes[i..i + fb.len()] == fb {
                let mut k = i + fb.len();
                while k < bytes.len() && bytes[k].is_ascii_whitespace() { k += 1; }
                if k < bytes.len() && bytes[k] == b'(' {
                    let (mut depth, mut p) = (1i32, k + 1);
                    while p < bytes.len() && depth > 0 {
                        let c = res[p..].chars().next().unwrap();
                        if c == '"' { p = scan_string_end(&res, p).unwrap_or(res.len()); continue; }
                        if c == '(' { depth += 1; } else if c == ')' { depth -= 1; }
                        p += c.len_utf8();
                    }
                    if depth == 0 {
                        let inner = &res[k + 1..p - 1];
                        let mapped: Vec<String> = split_args(inner)
                            .into_iter()
                            .map(|a| {
                                let rec = borrow_all_args(&a, targets);
                                if rec.trim().starts_with('&') { rec } else { format!("&({rec})") }
                            })
                            .collect();
                        out.push_str(&res[i..k + 1]);
                        out.push_str(&mapped.join(", "));
                        out.push(')');
                        i = p; continue;
                    }
                }
            }
            out.push(ch); i += ch.len_utf8();
        }
        res = out;
    }
    res
}

fn has_unescaped_quote(s: &str) -> bool {
    let mut esc = false;
    for ch in s.chars() {
        if esc {
            esc = false;
            continue;
        }
        if ch == '\\' {
            esc = true;
            continue;
        }
        if ch == '"' {
            return true;
        }
    }
    false
}

fn expand_interp(expr: &str, funcs: &[(String, Vec<usize>)]) -> String {
    let mut out = String::with_capacity(expr.len() + 16);
    let mut i = 0usize;
    while i < expr.len() {
        let ch = expr[i..].chars().next().unwrap();
        if ch != '"' {
            out.push(ch);
            i += ch.len_utf8();
            continue;
        }
        let Some(str_end) = scan_string_end(expr, i) else {
            out.push_str(&expr[i..]);
            break;
        };
        let raw = &expr[i + 1..str_end - 1];
        let mut fmt = String::new();
        let mut args: Vec<String> = Vec::new();
        let mut needs_format = false;
        let mut k = 0usize;
        while k < raw.len() {
            let rc = raw[k..].chars().next().unwrap();
            let step = rc.len_utf8();
            if rc == '\\' && k + step < raw.len() {
                let nc = raw[k + step..].chars().next().unwrap();
                let nstep = nc.len_utf8();
                if nc == '{' {
                    fmt.push_str("{{");
                    needs_format = true;
                    k += step + nstep;
                    continue;
                }
                if nc == '}' {
                    fmt.push_str("}}");
                    needs_format = true;
                    k += step + nstep;
                    continue;
                }
                fmt.push('\\');
                fmt.push(nc);
                k += step + nstep;
                continue;
            }
            if rc == '{' {
                if let Some(after_brace) = scan_interp_brace(raw, k) {
                    let inner_raw = &raw[k + 1..after_brace - 1];
                    let trimmed = inner_raw.trim();
                    let inner = if has_unescaped_quote(trimmed) {
                        trimmed.to_string()
                    } else {
                        trimmed
                            .replace("\\\"", "\"")
                            .replace("\\\\", "\\")
                    };
                    if inner.is_empty() {
                        fmt.push_str("{{}}");
                        needs_format = true;
                    } else {
                        fmt.push_str("{}");
                        needs_format = true;
                        let transformed = transform_expr(&inner, funcs);
                        args.push(format!("nx_str(&({}))", transformed));
                    }
                    k = after_brace;
                    continue;
                }
                if raw[k..].starts_with("{}") {
                    fmt.push_str("{{}}");
                    k += 2;
                    continue;
                }
                fmt.push_str("{{");
                k += step;
                continue;
            }
            if rc == '}' {
                fmt.push_str("}}");
                k += step;
                continue;
            }
            fmt.push(rc);
            k += step;
        }
        if !needs_format {
            out.push('"');
            out.push_str(raw);
            out.push('"');
        } else if args.is_empty() {
            out.push_str(&format!("format!(\"{}\")", fmt));
        } else {
            out.push_str(&format!("format!(\"{}\", {})", fmt, args.join(", ")));
        }
        i = str_end;
    }
    out
}
fn rewrite_text_calls(expr: &str, funcs: &[(String, Vec<usize>)]) -> String {
    if funcs.is_empty() {
        return expr.to_string();
    }
    let bytes = expr.as_bytes();
    let mut out = String::with_capacity(expr.len() + 16);
    let mut i = 0usize;
    let mut in_str = false;
    let mut esc = false;
    while i < bytes.len() {
        let ch = expr[i..].chars().next().unwrap();
        let step = ch.len_utf8();
        if esc {
            out.push(ch);
            esc = false;
            i += step;
            continue;
        }
        if in_str {
            out.push(ch);
            if ch == '\\' {
                esc = true;
            } else if ch == '"' {
                in_str = false;
            }
            i += step;
            continue;
        }
        if ch == '"' {
            in_str = true;
            out.push(ch);
            i += step;
            continue;
        }
        if is_ident_start(ch) {
            let mut end = i + step;
            while end < bytes.len() {
                let c = expr[end..].chars().next().unwrap();
                if is_ident_char(c) {
                    end += c.len_utf8();
                } else {
                    break;
                }
            }
            let name = &expr[i..end];
            let prev_ok = i == 0 || !expr[..i].chars().next_back().map(is_ident_char).unwrap_or(false);
            let mut k = end;
            while k < bytes.len() && bytes[k].is_ascii_whitespace() {
                k += 1;
            }
            if prev_ok && k < bytes.len() && bytes[k] == b'(' {
                if let Some((_, flags)) = funcs.iter().find(|(n, _)| n == name) {
                    // Find matching close paren.
                    let inner_start = k + 1;
                    let mut depth = 1i32;
                    let mut p = inner_start;
                    let mut s = false;
                    let mut e = false;
                    while p < bytes.len() && depth > 0 {
                        let c = expr[p..].chars().next().unwrap();
                        if e {
                            e = false;
                        } else if s {
                            if c == '\\' {
                                e = true;
                            } else if c == '"' {
                                s = false;
                            }
                        } else if c == '"' {
                            s = true;
                        } else if c == '(' {
                            depth += 1;
                        } else if c == ')' {
                            depth -= 1;
                        }
                        p += c.len_utf8();
                    }
                    if depth == 0 {
                        let inner = &expr[inner_start..p - 1];
                        let parts = split_args(inner);
                        let mapped: Vec<String> = parts
                            .into_iter()
                            .enumerate()
                            .map(|(idx, arg)| {
                                let arg = rewrite_text_calls(&arg, funcs);
                                if flags.contains(&idx) {
                                    if arg.trim_start().starts_with('&') {
                                        arg
                                    } else {
                                        format!("nx_as_str(&({}))", arg)
                                    }
                                } else {
                                    arg
                                }
                            })
                            .collect();
                        out.push_str(name);
                        out.push('(');
                        out.push_str(&mapped.join(", "));
                        out.push(')');
                        i = p;
                        continue;
                    }
                }
            }
            out.push_str(name);
            i = end;
            continue;
        }
        out.push(ch);
        i += step;
    }
    out
}

/// Expands compact integer suffixes outside strings: 10K -> 10_000i64, 10M -> 10_000_000i64, 1B -> 1_000_000_000i64.
fn expand_num_suffixes(src: &str) -> String {
    let bytes = src.as_bytes();
    let mut out = String::with_capacity(src.len() + 16);
    let mut i = 0usize;
    while i < bytes.len() {
        let ch = src[i..].chars().next().unwrap();
        if ch == '"' {
            let end = scan_string_end(src, i).unwrap_or(src.len());
            out.push_str(&src[i..end]);
            i = end;
            continue;
        }
        if ch.is_ascii_digit() {
            let prev_ok = i == 0 || !src[..i].chars().next_back().map(is_ident_char).unwrap_or(false);
            let mut end = i;
            while end < bytes.len() && (bytes[end].is_ascii_digit() || bytes[end] == b'_') {
                end += 1;
            }
            if prev_ok && end < bytes.len() && matches!(bytes[end], b'K' | b'M' | b'B') {
                let after = end + 1;
                let next_ok = after >= bytes.len() || !src[after..].chars().next().map(is_ident_char).unwrap_or(false);
                if next_ok {
                    let zeros = match bytes[end] {
                        b'K' => "_000i64",
                        b'M' => "_000_000i64",
                        _ => "_000_000_000i64",
                    };
                    out.push_str(&src[i..end]);
                    out.push_str(zeros);
                    i = after;
                    continue;
                }
            }
            out.push_str(&src[i..end]);
            i = end;
            continue;
        }
        out.push(ch);
        i += ch.len_utf8();
    }
    out
}

fn split_top_pipes(src: &str) -> Vec<String> {
    let bytes = src.as_bytes();
    let mut parts = Vec::new();
    let (mut start, mut i, mut depth) = (0usize, 0usize, 0i32);
    while i < bytes.len() {
        let ch = src[i..].chars().next().unwrap();
        if ch == '"' {
            i = scan_string_end(src, i).unwrap_or(src.len());
            continue;
        }
        match ch {
            '(' | '[' | '{' => depth += 1,
            ')' | ']' | '}' => depth -= 1,
            '|' if depth == 0 && i + 1 < bytes.len() && bytes[i + 1] == b'>' => {
                parts.push(src[start..i].trim().to_string());
                i += 2;
                start = i;
                continue;
            }
            _ => {}
        }
        i += ch.len_utf8();
    }
    parts.push(src[start..].trim().to_string());
    parts
}

fn expand_pipes(e: &str, funcs: &[(String, Vec<usize>)]) -> Option<String> {
    if find_top_operator(e, "|>").is_none() {
        return None;
    }
    let stages = split_top_pipes(e);
    if stages.len() < 2 {
        return None;
    }
    let mut acc = transform_expr(&stages[0], funcs);
    for stage in &stages[1..] {
        let st = stage.trim();
        if let Some(rest) = st.strip_prefix("where ") {
            let (var, cond) = if let Some(ai) = find_top_operator(rest, "=>") {
                (rest[..ai].trim(), rest[ai + 2..].trim())
            } else {
                ("x", rest.trim())
            };
            acc = format!(
                "({acc}).iter().cloned().filter(|__nx_p| {{ let {var} = (*__nx_p).clone(); {} }}).collect::<Vec<_>>()",
                transform_expr(cond, funcs)
            );
        } else if let Some(rest) = st.strip_prefix("map ") {
            let (var, body) = if let Some(ai) = find_top_operator(rest, "=>") {
                (rest[..ai].trim(), rest[ai + 2..].trim())
            } else {
                ("x", rest.trim())
            };
            acc = format!(
                "({acc}).iter().cloned().map(|{var}| {}).collect::<Vec<_>>()",
                transform_expr(body, funcs)
            );
        } else {
            acc = match st {
                "sort" => format!("nx_sort(&({acc}))"),
                "rev" | "reverse" => format!("nx_reverse(&({acc}))"),
                "avg" | "average" => format!("nx_avg(&({acc}))"),
                "sum" | "total" => format!("nx_sum(&({acc}))"),
                "min" => format!("nx_min_of(&({acc}))"),
                "max" => format!("nx_max_of(&({acc}))"),
                "len" => format!("nx_len(&({acc}))"),
                "json" => format!("nx_json_from(&({acc}))"),
                "vsum" => format!("nx_vec_sum(&({acc}))"),
                "vmean" => format!("nx_vec_mean(&({acc}))"),
                "vnorm" => format!("nx_vec_norm(&({acc}))"),
                "relu" => format!("nx_ai_relu(&({acc}))"),
                "sigmoid" => format!("nx_ai_sigmoid(&({acc}))"),
                "softmax" => format!("nx_ai_softmax(&({acc}))"),
                "argmax" => format!("nx_ai_argmax(&({acc}))"),
                "zscore" => format!("nx_ai_zscore(&({acc}))"),
                __rx_s if rx_pipe_module_call(&acc, __rx_s).is_some() => rx_pipe_module_call(&acc, __rx_s).unwrap(),
                _ => {
                    if let Some(op) = st.find('(') {
                        let fname = st[..op].trim();
                        let args = st[op + 1..].trim_end_matches(')').trim();
                        let call = if args.is_empty() {
                            format!("{fname}({acc})")
                        } else {
                            format!("{fname}({acc}, {args})")
                        };
                        transform_expr(&call, funcs)
                    } else {
                        transform_expr(&format!("{st}({acc})"), funcs)
                    }
                }
            };
        }
    }
    Some(acc)
}

fn contains_pipe_outside_strings(src: &str) -> bool {
    let bytes = src.as_bytes();
    let mut i = 0usize;
    while i < bytes.len() {
        let ch = src[i..].chars().next().unwrap();
        if ch == '"' {
            i = scan_string_end(src, i).unwrap_or(src.len());
            continue;
        }
        if ch == '|' && i + 1 < bytes.len() && bytes[i + 1] == b'>' {
            return true;
        }
        i += ch.len_utf8();
    }
    false
}

fn expand_nested_pipes(src: &str, funcs: &[(String, Vec<usize>)]) -> String {
    if !contains_pipe_outside_strings(src) {
        return src.to_string();
    }
    let bytes = src.as_bytes();
    let mut out = String::with_capacity(src.len() + 16);
    let mut i = 0usize;
    while i < bytes.len() {
        let ch = src[i..].chars().next().unwrap();
        if ch == '"' {
            let end = scan_string_end(src, i).unwrap_or(src.len());
            out.push_str(&src[i..end]);
            i = end;
            continue;
        }
        if ch == '(' || ch == '[' {
            let close = if ch == '(' { ')' } else { ']' };
            let mut depth = 1i32;
            let mut p = i + 1;
            while p < bytes.len() && depth > 0 {
                let c = src[p..].chars().next().unwrap();
                if c == '"' {
                    p = scan_string_end(src, p).unwrap_or(src.len());
                    continue;
                }
                if c == ch { depth += 1; }
                else if c == close { depth -= 1; }
                p += c.len_utf8();
            }
            if depth == 0 {
                let inner = &src[i + 1..p - 1];
                if contains_pipe_outside_strings(inner) {
                    let parts = split_args(inner);
                    let mapped: Vec<String> = parts
                        .into_iter()
                        .map(|arg| {
                            if let Some(piped) = expand_pipes(&arg, funcs) {
                                piped
                            } else {
                                expand_nested_pipes(&arg, funcs)
                            }
                        })
                        .collect();
                    out.push(ch);
                    out.push_str(&mapped.join(", "));
                    out.push(close);
                    i = p;
                    continue;
                }
            }
        }
        out.push(ch);
        i += ch.len_utf8();
    }
    out
}

pub fn transform_expr(raw: &str, funcs: &[(String, Vec<usize>)]) -> String {
    let e = raw.trim();
    if e.is_empty() {
        return String::new();
    }
    if let Some(piped) = expand_pipes(e, funcs) {
        return piped;
    }
    let nested_buf = expand_nested_pipes(e, funcs);
    let e = nested_buf.as_str();

    if let Some(wi) = find_top_keyword(e, "where") {
        let src = e[..wi].trim();
        let rest = e[wi + 5..].trim();
        if let Some(ai) = find_top_operator(rest, "=>") {
            let var = rest[..ai].trim();
            let after = rest[ai + 2..].trim();
            let valid_var = !var.is_empty()
                && var.chars().next().map(is_ident_start).unwrap_or(false)
                && var.chars().all(is_ident_char);
            if valid_var {
                if let Some(si) = find_top_keyword(after, "select") {
                    let cond = after[..si].trim();
                    let proj = after[si + 6..].trim();
                    return format!(
                        "({}).iter().cloned().filter(|__nx_it| {{ let {} = (*__nx_it).clone(); {} }}).map(|{}| {}).collect::<Vec<_>>()",
                        transform_expr(src, funcs),
                        var,
                        transform_expr(cond, funcs),
                        var,
                        transform_expr(proj, funcs)
                    );
                }
                return format!(
                    "({}).iter().cloned().filter(|__nx_it| {{ let {} = (*__nx_it).clone(); {} }}).collect::<Vec<_>>()",
                    transform_expr(src, funcs),
                    var,
                    transform_expr(after, funcs)
                );
            }
        }
    }

    if let Some(inner) = e
        .strip_prefix("map")
        .map(str::trim)
        .and_then(|s| s.strip_prefix('{'))
        .and_then(|s| s.strip_suffix('}'))
    {
        let pairs = split_args(inner);
        if pairs.is_empty() {
            return "HashMap::new()".into();
        }
        let mut stmts = vec!["let mut __nx_m = HashMap::new();".to_string()];
        for pair in pairs {
            if let Some(col) = find_top_operator(&pair, ":") {
                let mut k = transform_expr(pair[..col].trim(), funcs);
                let mut v = transform_expr(pair[col + 1..].trim(), funcs);
                if k.starts_with('"') && k.ends_with('"') && k.len() >= 2 {
                    k = format!("String::from({k})");
                }
                if v.starts_with('"') && v.ends_with('"') && v.len() >= 2 {
                    v = format!("String::from({v})");
                }
                stmts.push(format!("__nx_m.insert({k}, {v});"));
            }
        }
        stmts.push("__nx_m".to_string());
        return format!("{{ {} }}", stmts.join(" "));
    }

    if e.starts_with('[') && e.ends_with(']') {
        let inner = &e[1..e.len() - 1];
        let items = split_args(inner);
        if items.is_empty() {
            return "Vec::new()".into();
        }
        let mapped: Vec<String> = items
            .into_iter()
            .map(|it| {
                let t = transform_expr(&it, funcs);
                if t.starts_with('"') && t.ends_with('"') && t.len() >= 2 {
                    format!("String::from({})", t)
                } else {
                    t
                }
            })
            .collect();
        return format!("vec![{}]", mapped.join(", "));
    }

    let mut s = e.to_string();
    for (from, to) in [
        ("file.read_or", "nx_file_read_or"),
        ("file.save", "nx_file_save"),
        ("file.append", "nx_file_append"),
        ("file.read", "nx_file_read"),
        ("file.lines", "nx_file_lines"),
        ("file.exists", "nx_file_exists"),
        ("file.delete", "nx_file_delete"),
        ("file.mkdir", "nx_file_mkdir"),
        ("file.list", "nx_file_list"),
        ("file.size", "nx_file_size"),
        ("env.get", "nx_env_get"),
        ("os.name", "nx_os_name"),
        ("os.arch", "nx_os_arch"),
        ("os.cpus", "nx_os_cpus"),
        ("timer.sleep", "nx_sleep"),
        ("timer.now_ms", "nx_now_ms"),
        ("math.sqrt", "nx_math_sqrt"),
        ("math.pow", "nx_math_pow"),
        ("math.abs", "nx_math_abs"),
        ("math.round", "nx_math_round"),
        ("math.floor", "nx_math_floor"),
        ("math.ceil", "nx_math_ceil"),
        ("math.sin", "nx_math_sin"),
        ("math.cos", "nx_math_cos"),
        ("math.pi", "nx_math_pi"),
        ("math.rand", "nx_math_rand"),
        ("sys.run", "nx_sys_run"),
        ("sys.args", "nx_sys_args"),
        ("sys.cwd", "nx_sys_cwd"),
        ("sys.exit", "nx_sys_exit"),
        ("net.tcp_ping", "nx_net_tcp_ping"),
        ("net.http_get", "nx_net_http_get"),
        ("net.serve_once", "nx_net_serve_once"),
        ("io.r", "nx_io_r"),
        ("io.w", "nx_io_w"),
        ("io.a", "nx_io_a"),
        ("csv.p", "nx_csv_parse"),
        ("csv.r", "nx_csv_read"),
        ("csv.w", "nx_csv_write"),
        ("vec.sum", "nx_vec_sum"),
        ("vec.mean", "nx_vec_mean"),
        ("vec.norm", "nx_vec_norm"),
        ("vec.dot", "nx_vec_dot"),
        ("vec.add", "nx_vec_add"),
        ("vec.sub", "nx_vec_sub"),
        ("vec.scale", "nx_vec_scale"),
        ("vec.zeros", "nx_vec_zeros"),
        ("vec.ones", "nx_vec_ones"),
        ("vec.range", "nx_vec_range"),
        ("pat.match", "nx_pat_match"),
        ("pat.nums", "nx_pat_nums"),
        ("pat.sub", "nx_pat_sub"),
        ("http.get", "nx_web_get"),
        ("http.post", "nx_http_post"),
        ("http.serve", "nx_web_router"),
        ("mat.zeros", "nx_mat_zeros"),
        ("mat.ones", "nx_mat_ones"),
        ("mat.eye", "nx_mat_eye"),
        ("mat.shape", "nx_mat_shape"),
        ("mat.t", "nx_mat_t"),
        ("mat.add", "nx_mat_add"),
        ("mat.scale", "nx_mat_scale"),
        ("mat.mul", "nx_mat_mul"),
        ("ai.relu", "nx_ai_relu"),
        ("ai.sigmoid", "nx_ai_sigmoid"),
        ("ai.softmax", "nx_ai_softmax"),
        ("ai.cosine", "nx_ai_cosine"),
        ("ai.argmax", "nx_ai_argmax"),
        ("ai.mse", "nx_ai_mse"),
        ("ai.linear", "nx_ai_linear"),
        ("mat.pmul", "nx_mat_pmul"),
        ("ai.zscore", "nx_ai_zscore"),
        ("ai.fit_linear", "nx_ai_fit_linear"),
        ("ai.predict_linear", "nx_ai_predict_linear"),
        ("ai.knn", "nx_ai_knn"),
        ("tbl.col", "nx_tbl_col"),
        ("tbl.nums", "nx_tbl_nums"),
        ("tbl.filter", "nx_tbl_filter"),
        ("tbl.sum", "nx_tbl_sum"),
        ("tbl.avg", "nx_tbl_avg"),
        ("tbl.count_by", "nx_tbl_count_by"),
        ("sec.sha256", "nx_sec_sha256"),
        ("sec.b64e", "nx_sec_b64e"),
        ("sec.b64d", "nx_sec_b64d"),
        ("sec.uuid", "nx_sec_uuid"),
        ("time.now", "nx_time_now"),
        ("time.sleep", "nx_time_sleep"),
        ("sys.env", "nx_sys_env"),
        ("sys.cwd", "nx_sys_cwd"),
        ("sys.exec", "nx_sys_exec"),
        ("viz.bar", "nx_viz_bar"),
        ("viz.line", "nx_viz_line"),
        ("fs.exists", "nx_fs_exists"),
        ("fs.mkdir", "nx_fs_mkdir"),
        ("fs.rm", "nx_fs_rm"),
        ("fs.ls", "nx_fs_ls"),
        ("env.set", "nx_env_set"),
        ("env.home", "nx_env_home"),
        ("ai.mlp_train", "nx_ai_mlp_train"),
        ("ai.mlp_predict", "nx_ai_mlp_predict"),
        ("ai.kmeans", "nx_ai_kmeans"),
        ("tbl.sort", "nx_tbl_sort"),
        ("tbl.join", "nx_tbl_join"),
        ("tbl.csv", "nx_tbl_csv"),
        ("sec.hmac", "nx_sec_hmac"),
        ("sec.rand_hex", "nx_sec_rand_hex"),
        ("viz.report", "nx_viz_report"),
        ("net.get", "nx_net_get"),
        ("net.post", "nx_net_post"),
        ("net.ping", "nx_net_ping"),
        ("kv.set", "nx_kv_set"),
        ("kv.get", "nx_kv_get"),
        ("kv.del", "nx_kv_del"),
        ("kv.keys", "nx_kv_keys"),
        ("zip.pack", "nx_zip_pack"),
        ("zip.unpack", "nx_zip_unpack"),
        ("stat.median", "nx_stat_median"),
        ("stat.std", "nx_stat_std"),
        ("stat.corr", "nx_stat_corr"),
        ("stat.pct", "nx_stat_pct"),
        ("stat.fft_mag", "nx_stat_fft_mag"),
        ("task.cores", "nx_task_cores"),
        ("task.psum", "nx_task_psum"),
        ("task.pdot", "nx_task_pdot"),
        ("ai.fit", "nx_ai_fit"),
        ("ai.pred", "nx_ai_pred"),
        ("ai.cluster", "nx_ai_cluster"),
        ("tbl.top", "nx_tbl_top"),
        ("json.p", "nx_json_parse"),
        ("json.parse", "nx_json_parse"),
        ("json.escape", "nx_json_escape"),
        ("json.pair", "nx_json_pair"),
        ("web.get", "nx_web_get"),
        ("web.serve", "nx_net_serve_once"),
        ("web.router_limit", "nx_web_router_limit"),
        ("web.router", "nx_web_router"),
        ("bytes.read", "nx_bytes_read"),
        ("bytes.write", "nx_bytes_write"),
        ("bytes.hex", "nx_bytes_hex"),
        ("bytes.hash", "nx_bytes_hash"),
        ("db.open", "nx_db_open"),
        ("ui.alert", "nx_ui_alert"),
        ("ui.confirm", "nx_ui_confirm"),
        ("ui.window", "nx_ui_window"),
        ("open_url", "nx_open_url"),
        ("ask_yes_no", "nx_ask_yes_no"),
        ("asknum", "nx_asknum"),
        ("ask", "nx_ask"),
    ] {
        s = replace_call_token(&s, from, to);
    }
    for (from, to) in [
        ("json.from", "nx_json_from"),
        ("json.object", "nx_json_object"),
        ("average", "nx_avg"),
        ("avg", "nx_avg"),
        ("smallest", "nx_min_of"),
        ("min_of", "nx_min_of"),
        ("biggest", "nx_max_of"),
        ("max_of", "nx_max_of"),
        ("total_of", "nx_sum"),
        ("sum", "nx_sum"),
        ("sort", "nx_sort"),
        ("reverse", "nx_reverse"),
        ("length", "nx_len"),
    ] {
        s = replace_borrow_call(&s, from, to, funcs);
    }
    s = replace_word_outside_strings(&s, "and", "&&");
    s = replace_word_outside_strings(&s, "or", "||");
    s = replace_word_outside_strings(&s, "not", "!");
    s = expand_num_suffixes(&s);
    s = expand_interp(&s, funcs);
    s = borrow_all_args(&s, &[
        "nx_vec_sum", "nx_vec_mean", "nx_vec_norm", "nx_vec_dot",
        "nx_vec_add", "nx_vec_sub", "nx_vec_scale",
        "nx_csv_parse", "nx_csv_read", "nx_csv_write",
        "nx_pat_match", "nx_pat_nums", "nx_pat_sub", "nx_http_post",
        "nx_mat_shape", "nx_mat_t", "nx_mat_add", "nx_mat_scale", "nx_mat_mul",
        "nx_ai_relu", "nx_ai_sigmoid", "nx_ai_softmax", "nx_ai_cosine",
        "nx_ai_argmax", "nx_ai_mse", "nx_ai_linear",
        "nx_mat_pmul", "nx_ai_zscore", "nx_ai_fit_linear", "nx_ai_predict_linear", "nx_ai_knn",
        "nx_tbl_col", "nx_tbl_nums", "nx_tbl_filter", "nx_tbl_sum", "nx_tbl_avg", "nx_tbl_count_by",
        "nx_sec_sha256", "nx_sec_b64e", "nx_sec_b64d",
        "nx_time_sleep", "nx_sys_env", "nx_sys_exec",
        "nx_viz_bar", "nx_viz_line", "nx_ai_fit", "nx_ai_pred", "nx_ai_cluster", "nx_tbl_top", "nx_net_get", "nx_net_post", "nx_net_ping", "nx_kv_set", "nx_kv_get", "nx_kv_del", "nx_kv_keys", "nx_zip_pack", "nx_zip_unpack", "nx_stat_median", "nx_stat_std", "nx_stat_corr", "nx_stat_pct", "nx_stat_fft_mag", "nx_task_psum", "nx_task_pdot", "nx_fs_exists", "nx_fs_mkdir", "nx_fs_rm", "nx_fs_ls", "nx_env_set", "nx_ai_mlp_train", "nx_ai_mlp_predict", "nx_ai_kmeans", "nx_tbl_sort", "nx_tbl_join", "nx_tbl_csv", "nx_sec_hmac", "nx_sec_rand_hex", "nx_viz_report",
    ]);
    s = rewrite_text_calls(&s, funcs);
    s
}

fn parse_crate_dep(clean: &str) -> Option<CrateDep> {
    let rest = clean.strip_prefix("use crate ")?;
    let eq = rest.find('=')?;
    let name = rest[..eq].trim();
    if name.is_empty() || !name.chars().all(|c| is_ident_char(c) || c == '-') {
        return None;
    }
    let rhs = rest[eq + 1..].trim();
    if !rhs.starts_with('"') {
        return None;
    }
    let end = rhs[1..].find('"').map(|i| i + 1)?;
    let version = rhs[1..end].to_string();
    if version.is_empty() {
        return None;
    }
    let tail = rhs[end + 1..].trim();
    let features = if let Some(fi) = tail.find("features") {
        let f = tail[fi + 8..].trim();
        if let Some(s) = f.strip_prefix('[').and_then(|x| x.strip_suffix(']')) {
            s.split(',')
                .map(|v| v.trim().trim_matches('"').to_string())
                .filter(|v| !v.is_empty())
                .collect()
        } else {
            Vec::new()
        }
    } else {
        Vec::new()
    };
    Some(CrateDep {
        name: name.to_string(),
        version,
        features,
    })
}

fn parse_fn_signature(clean: &str) -> Option<(String, Vec<(String, String)>, String, bool)> {
    let s = clean.strip_prefix("pub ").unwrap_or(clean);
    let rest = s.strip_prefix("fn ").or_else(|| s.strip_prefix("func "))?;
    let open = rest.find('(')?;
    let name = rest[..open].trim().to_string();
    if name.is_empty() || !name.chars().all(is_ident_char) {
        return None;
    }
    let mut depth = 0i32;
    let mut close = None;
    for (i, c) in rest[open..].char_indices() {
        match c {
            '(' => depth += 1,
            ')' => {
                depth -= 1;
                if depth == 0 {
                    close = Some(open + i);
                    break;
                }
            }
            _ => {}
        }
    }
    let close = close?;
    let raw_params = &rest[open + 1..close];
    let after = rest[close + 1..].trim();
    let mut ret = String::new();
    let is_block = if let Some(r) = after.strip_prefix("->") {
        let r = r.trim();
        let ty = r.trim_end_matches('{').trim();
        if !ty.is_empty() {
            ret = map_type(ty, false);
        }
        r.contains('{')
    } else {
        after.starts_with('{')
    };
    let params = split_args_depth(raw_params, true)
        .into_iter()
        .filter(|p| !p.is_empty())
        .map(|p| {
            let trimmed = p.trim();
            if trimmed == "self" || trimmed == "&self" {
                ("&self".to_string(), String::new())
            } else if trimmed == "mut self" || trimmed == "&mut self" {
                ("&mut self".to_string(), String::new())
            } else if let Some(colon) = find_top_operator(&p, ":") {
                let pn = p[..colon].trim().trim_start_matches("mut ").to_string();
                let ty = map_type(&p[colon + 1..], true);
                (pn, ty)
            } else {
                (trimmed.to_string(), "i64".to_string())
            }
        })
        .collect();
    Some((name, params, ret, is_block))
}

fn scan_functions(lines: &[String]) -> (Vec<(String, Vec<usize>)>, bool) {
    let mut funcs = Vec::new();
    let mut has_main = false;
    let mut depth = 0i32;
    let mut in_block_comment = false;
    for raw in lines {
        let clean_owned = strip_comments(raw, &mut in_block_comment);
        let clean = clean_owned.trim();
        if depth == 0 {
            if let Some((name, params, _, _)) = parse_fn_signature(clean) {
                if name == "main" {
                    has_main = true;
                }
                let text_idx = params
                    .iter()
                    .enumerate()
                    .filter(|(_, (_, ty))| ty == "&str")
                    .map(|(i, _)| i)
                    .collect::<Vec<usize>>();
                if !text_idx.is_empty() {
                    funcs.push((name, text_idx));
                }
            }
        }
        depth += count_braces(clean);
        if depth < 0 {
            depth = 0;
        }
    }
    (funcs, has_main)
}

fn is_item_start(clean: &str) -> bool {
    let s = clean.strip_prefix("pub ").unwrap_or(clean);
    let s = s.strip_prefix("pub(crate) ").unwrap_or(s);
    s.starts_with("fn ")
        || s.starts_with("func ")
        || s.starts_with("struct ")
        || s.starts_with("enum ")
        || s.starts_with("trait ")
        || s.starts_with("impl ")
        || s.starts_with("union ")
        || s.starts_with("mod ")
        || s.starts_with("type ")
        || s.starts_with("static ")
        || s.starts_with("use ")
        || s.starts_with("extern ")
        || s.starts_with("#[")
        || s.starts_with("#![")
}

fn map_choice_variant_line(line: &str) -> String {
    let trimmed = line.trim();
    if trimmed.starts_with("#[") || trimmed.starts_with("//") || trimmed == "}" { return line.to_string(); }
    if let (Some(op), Some(cp)) = (line.find('('), line.rfind(')')) {
        if cp > op {
            let mapped: Vec<String> = split_args_depth(&line[op + 1..cp], true).into_iter().map(|t| map_type(&t, false)).collect();
            return format!("{}{}{}", &line[..op + 1], mapped.join(", "), &line[cp..]);
        }
    }
    line.to_string()
}

fn scan_choice_text_ctors(lines: &[String]) -> Vec<(String, Vec<usize>)> {
    let (mut out, mut in_block, mut active, mut depth) = (Vec::new(), false, None::<String>, 0i32);
    for raw in lines {
        let stripped = strip_comments(raw, &mut in_block);
        let clean = stripped.trim();
        if clean.is_empty() { continue; }
        if active.is_none() && depth == 0 && (clean.starts_with("choice ") || clean.starts_with("pub choice ")) {
            let after = clean.strip_prefix("pub ").unwrap_or(clean).strip_prefix("choice ").unwrap_or("").trim();
            let name: String = after.chars().take_while(|c| is_ident_char(*c)).collect();
            if !name.is_empty() && count_braces(&stripped) > 0 { active = Some(name); }
        } else if let Some(cname) = active.clone() {
            if clean == "}" { active = None; }
            else if let (Some(op), Some(cp)) = (clean.find('('), clean.rfind(')')) {
                if cp > op {
                    let vname = clean[..op].trim();
                    let idxs: Vec<usize> = split_args_depth(&clean[op + 1..cp], true).iter().enumerate()
                        .filter(|(_, a)| matches!(a.trim(), "text" | "str" | "string")).map(|(i, _)| i).collect();
                    if !vname.is_empty() && !idxs.is_empty() { out.push((format!("{cname}::{vname}"), idxs)); }
                }
            }
        }
        depth = (depth + count_braces(&stripped)).max(0);
    }
    out
}

fn rewrite_choice_ctors(expr: &str, ctors: &[(String, Vec<usize>)]) -> String {
    let mut res = expr.to_string();
    for (cname, idxs) in ctors {
        if idxs.is_empty() || !res.contains(cname.as_str()) { continue; }
        let (bytes, cb) = (res.as_bytes(), cname.as_bytes());
        let (mut out, mut i) = (String::with_capacity(res.len() + 16), 0usize);
        while i < bytes.len() {
            let ch = res[i..].chars().next().unwrap();
            if ch == '"' { let end = scan_string_end(&res, i).unwrap_or(res.len()); out.push_str(&res[i..end]); i = end; continue; }
            if i + cb.len() <= bytes.len() && &bytes[i..i + cb.len()] == cb {
                let mut k = i + cb.len();
                while k < bytes.len() && bytes[k].is_ascii_whitespace() { k += 1; }
                if k < bytes.len() && bytes[k] == b'(' {
                    let (mut depth, mut p) = (1i32, k + 1);
                    while p < bytes.len() && depth > 0 {
                        let c = res[p..].chars().next().unwrap();
                        if c == '"' { p = scan_string_end(&res, p).unwrap_or(res.len()); continue; }
                        if c == '(' { depth += 1; } else if c == ')' { depth -= 1; }
                        p += c.len_utf8();
                    }
                    if depth == 0 {
                        let mapped: Vec<String> = split_args(&res[k + 1..p - 1]).into_iter().enumerate()
                            .map(|(pi, a)| if idxs.contains(&pi) { format!("nx_str(&({a}))") } else { a }).collect();
                        out.push_str(&res[i..k + 1]); out.push_str(&mapped.join(", ")); out.push(')');
                        i = p; continue;
                    }
                }
            }
            out.push(ch); i += ch.len_utf8();
        }
        res = out;
    }
    res
}

fn transpile_inline_stmt(stmt: &str, funcs: &[(String, Vec<usize>)], ctors: &[(String, Vec<usize>)]) -> String {
    let s = stmt.trim();
    let xf = |e: &str| rewrite_choice_ctors(&transform_expr(e, funcs), ctors);
    if let Some(v) = s.strip_prefix("say ").or_else(|| s.strip_prefix("show ")).or_else(|| s.strip_prefix("print ")) { return format!("nx_say(&({}))", xf(v)); }
    if let Some(v) = s.strip_prefix("fail ") { return format!("panic!(\"{{}}\", nx_str(&({})))", xf(v)); }
    if s == "return" || s == "give" { return "return".into(); }
    if let Some(v) = s.strip_prefix("return ").or_else(|| s.strip_prefix("give ")) { return format!("return {}", xf(v)); }
    xf(s)
}

fn map_struct_field_line(line: &str) -> String {
    let trimmed = line.trim();
    if trimmed.starts_with("#[") || trimmed.starts_with("//") {
        return line.to_string();
    }
    if let Some(colon) = find_top_operator(line, ":") {
        let lhs = &line[..colon];
        let rhs = line[colon + 1..].trim();
        // Stop the type at the first comma or closing brace outside generics.
        let mut depth = 0i32;
        let mut end = rhs.len();
        for (i, c) in rhs.char_indices() {
            match c {
                '<' | '(' | '[' => depth += 1,
                '>' | ')' | ']' => depth -= 1,
                ',' | '}' if depth == 0 => {
                    end = i;
                    break;
                }
                _ => {}
            }
        }
        let ty = rhs[..end].trim();
        let tail = rhs[end..].to_string();
        let mapped = map_type(ty, false);
        format!("{}: {}{}", lhs, mapped, tail)
    } else {
        line.to_string()
    }
}

struct OutLine {
    code: String,
    nx: usize,
}

fn extract_import_path(clean: &str) -> Option<String> {
    let rest = clean
        .strip_prefix("import ")
        .or_else(|| clean.strip_prefix("use file "))?;
    let t = rest.trim().trim_end_matches(';').trim();
    if t.len() >= 2 && t.starts_with('"') && t.ends_with('"') {
        Some(t[1..t.len() - 1].to_string())
    } else {
        None
    }
}

fn collect_imports_recursive(
    base_dir: &Path,
    src: &str,
    visited: &mut HashSet<PathBuf>,
    out_sources: &mut Vec<String>,
    errors: &mut Vec<TranspileError>,
    report_line: bool,
) {
    let mut in_block = false;
    for (idx, raw) in src.replace("\r\n", "\n").split('\n').enumerate() {
        let stripped = strip_comments(raw, &mut in_block);
        let clean = stripped.trim();
        let Some(rel) = extract_import_path(clean) else { continue };
        let mut candidates = vec![base_dir.join(&rel)];
        if !rel.ends_with(".rx") && !rel.ends_with(".nx") {
            candidates.push(base_dir.join(format!("{rel}.rx")));
            candidates.push(base_dir.join(format!("{rel}.nx")));
        }
        let Some(found) = candidates.into_iter().find(|p| p.is_file()) else {
            errors.push(TranspileError {
                line: if report_line { idx + 1 } else { 1 },
                message: format!("Imported RUNEX file not found: \"{rel}\""),
            });
            continue;
        };
        let key = fs::canonicalize(&found).unwrap_or_else(|_| found.clone());
        if !visited.insert(key) {
            continue;
        }
        match fs::read_to_string(&found) {
            Ok(imported_text) => {
                let next_dir = found.parent().unwrap_or(base_dir);
                collect_imports_recursive(next_dir, &imported_text, visited, out_sources, errors, false);
                out_sources.push(imported_text);
            }
            Err(e) => {
                errors.push(TranspileError {
                    line: if report_line { idx + 1 } else { 1 },
                    message: format!("Cannot read imported file \"{rel}\": {e}"),
                });
            }
        }
    }
}

/// Transpile a RUNEX file with full recursive `import "other.rx"` resolution
/// while keeping exact 1-based line numbers for the entry file.
pub fn transpile_file(path: &Path, src: &str) -> TranspileResult {
    transpile_file_inner(path, src, None)
}

pub fn transpile_file_debug(
    path: &Path,
    src: &str,
    breakpoints: &std::collections::BTreeSet<usize>,
) -> TranspileResult {
    transpile_file_inner(path, src, Some(breakpoints))
}

fn transpile_file_inner(
    path: &Path,
    src: &str,
    debug_bps: Option<&std::collections::BTreeSet<usize>>,
) -> TranspileResult {
    let base_dir = path.parent().unwrap_or_else(|| Path::new("."));
    let mut visited = HashSet::new();
    let entry_key = fs::canonicalize(path).unwrap_or_else(|_| path.to_path_buf());
    visited.insert(entry_key);
    let mut imported_sources = Vec::new();
    let mut import_errors = Vec::new();
    collect_imports_recursive(base_dir, src, &mut visited, &mut imported_sources, &mut import_errors, true);
    transpile_with_imports(src, &imported_sources, import_errors, debug_bps)
}

pub fn transpile_nx(src: &str) -> TranspileResult {
    transpile_with_imports(src, &[], Vec::new(), None)
}

fn transpile_with_imports(
    src: &str,
    imported_sources: &[String],
    mut errors: Vec<TranspileError>,
    debug_bps: Option<&std::collections::BTreeSet<usize>>,
) -> TranspileResult {
    let mut all_lines_tagged: Vec<(String, usize)> = Vec::new();
    let mut all_lines_plain: Vec<String> = Vec::new();
    for imp in imported_sources {
        let prep = crate::ast::prepare_logical_lines(imp, false);
        for e in prep.errors { errors.push(TranspileError { line: 1, message: format!("Imported file syntax error: {}", e.message) }); }
        for ll in prep.lines { all_lines_tagged.push((ll.text.clone(), 0)); all_lines_plain.push(ll.text); }
    }
    let entry_prep = crate::ast::prepare_logical_lines(src, true);
    for e in entry_prep.errors { errors.push(TranspileError { line: e.line, message: format!("col {}: {}", e.col, e.message) }); }
    if errors.is_empty() {
        for te in crate::compiler::check_source(src, imported_sources) {
            errors.push(TranspileError {
                line: te.line,
                message: format!("col {}: {}", te.col, te.message),
            });
        }
    }
    let entry_lines: Vec<String> = entry_prep.lines.iter().map(|l| l.text.clone()).collect();
    for ll in entry_prep.lines { all_lines_tagged.push((ll.text.clone(), ll.line)); all_lines_plain.push(ll.text); }

    let (funcs, _) = scan_functions(&all_lines_plain);
    let (_, has_main) = scan_functions(&entry_lines);
    let choice_ctors = scan_choice_text_ctors(&all_lines_plain);

    let mut crates: Vec<CrateDep> = Vec::new();
    let mut seen_crates: HashSet<String> = HashSet::new();
    let mut top_items: Vec<OutLine> = Vec::new();
    let mut main_body: Vec<OutLine> = Vec::new();
    let mut scopes: Vec<HashSet<String>> = vec![HashSet::new()];
    let mut brace_depth: i32 = 0;
    let mut in_user_fn = false;
    let mut in_impl = false;
    let mut in_block_comment = false;
    let mut raw_target = false;
    let mut raw_start_depth = 0i32;
    let mut raw_buf: Vec<(String, usize)> = Vec::new();
    let mut type_mirror_depth = 0i32;
    let mut type_mirror_is_struct = false;
    let mut active_model_name: Option<String> = None;
    let mut active_model_fields: Vec<(String, String)> = Vec::new();
    let mut benches: Vec<(i32, String, usize)> = Vec::new();
    let mut bench_seq = 0usize;
    let mut custom_closers: Vec<(i32, String)> = Vec::new();
    let mut try_stack: Vec<(i32, usize)> = Vec::new();
    let mut try_seq = 0usize;
    let mut type_mirror_is_choice = false;
    let mut active_choice_name: Option<String> = None;
    let mut match_depths: Vec<i32> = Vec::new();
    let mut last_dbg_nx: usize = 0;

    let emit = |target_top: bool, code: String, nx: usize, top: &mut Vec<OutLine>, main: &mut Vec<OutLine>| {
        if target_top {
            top.push(OutLine { code, nx });
        } else {
            main.push(OutLine { code, nx });
        }
    };

    for (line_pos, (raw_line, nx)) in all_lines_tagged.iter().enumerate() {
        let nx = *nx;
        let stripped = strip_comments(raw_line, &mut in_block_comment);
        let clean = stripped.trim();
        if clean.is_empty() {
            continue;
        }
        if !raw_target && type_mirror_depth == 0 && extract_import_path(clean).is_some() {
            continue;
        }

        // Raw Rust block: buffer and route item definitions to top-level, statements to main().
        if raw_target {
            let opens = stripped.matches('{').count() as i32;
            let closes = stripped.matches('}').count() as i32;
            if clean == "}" && brace_depth == raw_start_depth + 1 {
                brace_depth = raw_start_depth;
                raw_target = false;
                let mut has_item_def = false;
                let mut d = 0i32;
                for (l, _) in &raw_buf {
                    let t = l.trim();
                    if d == 0 && !t.is_empty() {
                        let s = t.strip_prefix("pub ").unwrap_or(t);
                        if s.starts_with("fn ")
                            || s.starts_with("struct ")
                            || s.starts_with("enum ")
                            || s.starts_with("trait ")
                            || s.starts_with("impl ")
                            || s.starts_with("mod ")
                            || s.starts_with("type ")
                            || s.starts_with("static ")
                            || s.starts_with("const ")
                            || s.starts_with("extern ")
                            || s.starts_with("macro_rules!")
                        {
                            has_item_def = true;
                            break;
                        }
                    }
                    d += count_braces(t);
                }
                let target_top = in_user_fn
                    || type_mirror_depth > 0
                    || (raw_start_depth == 0 && has_item_def);
                for (line_code, line_nx) in raw_buf.drain(..) {
                    emit(target_top, line_code, line_nx, &mut top_items, &mut main_body);
                }
                continue;
            }
            brace_depth += opens - closes;
            raw_buf.push((stripped.clone(), nx));
            continue;
        }

        // Type mirror blocks (model / struct / enum / impl / trait / union).
        if type_mirror_depth > 0 {
            let opens = count_braces(&stripped);
            let code = if type_mirror_is_struct {
                let mapped_line = map_struct_field_line(raw_line.trim_end());
                if active_model_name.is_some()
                    && !clean.starts_with('}')
                    && !clean.starts_with("#[")
                {
                    if let Some(col) = find_top_operator(&mapped_line, ":") {
                        let fname = mapped_line[..col]
                            .trim()
                            .trim_start_matches("pub ")
                            .trim()
                            .to_string();
                        let fty = mapped_line[col + 1..]
                            .trim()
                            .trim_end_matches(',')
                            .trim()
                            .to_string();
                        if !fname.is_empty()
                            && fname.chars().all(is_ident_char)
                            && !fty.is_empty()
                        {
                            active_model_fields.push((fname, fty));
                        }
                    }
                }
                mapped_line
            } else if type_mirror_is_choice {
                map_choice_variant_line(raw_line.trim_end())
            } else {
                stripped.clone()
            };
            emit(true, code, nx, &mut top_items, &mut main_body);
            type_mirror_depth += opens;
            if type_mirror_depth <= 0 {
                type_mirror_depth = 0;
                type_mirror_is_struct = false;
                type_mirror_is_choice = false;
                if let Some(cname) = active_choice_name.take() {
                    emit(true, format!("impl NxShow for {cname} {{ fn nx_show(&self) -> String {{ format!(\"{{:?}}\", self) }} }}"), 0, &mut top_items, &mut main_body);
                }
                if let Some(mname) = active_model_name.take() {
                    emit(
                        true,
                        format!("impl NxShow for {mname} {{ fn nx_show(&self) -> String {{ format!(\"{{:?}}\", self) }} }}"),
                        0,
                        &mut top_items,
                        &mut main_body,
                    );
                    if !active_model_fields.is_empty() {
                        let params: Vec<String> = active_model_fields
                            .iter()
                            .map(|(fnm, fty)| {
                                if fty == "String" {
                                    format!("{fnm}: impl Into<String>")
                                } else {
                                    format!("{fnm}: {fty}")
                                }
                            })
                            .collect();
                        let inits: Vec<String> = active_model_fields
                            .iter()
                            .map(|(fnm, fty)| {
                                if fty == "String" {
                                    format!("{fnm}: {fnm}.into()")
                                } else {
                                    fnm.clone()
                                }
                            })
                            .collect();
                        emit(
                            true,
                            format!(
                                "impl {mname} {{ fn new({}) -> Self {{ Self {{ {} }} }} }}",
                                params.join(", "),
                                inits.join(", ")
                            ),
                            0,
                            &mut top_items,
                            &mut main_body,
                        );
                    }
                    active_model_fields.clear();
                }
            }
            continue;
        }

        if let Some(dep) = parse_crate_dep(clean) {
            if seen_crates.insert(dep.name.clone()) {
                crates.push(dep);
            }
            continue;
        }

        if clean.starts_with("use ") {
            let code = if clean.ends_with(';') {
                clean.to_string()
            } else {
                format!("{};", clean)
            };
            emit(true, code, nx, &mut top_items, &mut main_body);
            continue;
        }

        if clean.starts_with("rust {") || clean.starts_with("rust{") {
            if clean != "rust {" && clean != "rust{" {
                errors.push(TranspileError {
                    line: nx,
                    message: "Inline `rust { ... }` must start on its own line.".into(),
                });
            }
            raw_target = true;
            raw_start_depth = brace_depth;
            brace_depth += 1;
            continue;
        }

        if match_depths.last() == Some(&brace_depth) && (clean.starts_with("case ") || clean.starts_with("default")) {
            if let Some(arrow) = find_top_operator(clean, "=>") {
                let pat = if clean.starts_with("default") { "_".to_string() } else { clean[5..arrow].trim().to_string() };
                let rhs = clean[arrow + 2..].trim();
                if rhs == "{" {
                    emit(in_user_fn, format!("{pat} => {{"), nx, &mut top_items, &mut main_body);
                    brace_depth += 1; scopes.push(HashSet::new());
                } else {
                    let body = transpile_inline_stmt(rhs, &funcs, &choice_ctors);
                    emit(in_user_fn, format!("{pat} => {{ {body}; }},"), nx, &mut top_items, &mut main_body);
                }
                continue;
            }
        }
        if clean.starts_with("} catch") && clean.ends_with('{') {
            if let Some((td, tid)) = try_stack.last().copied() {
                if td == brace_depth {
                    try_stack.pop();
                    if scopes.len() > 1 {
                        scopes.pop();
                    }
                    let var = clean[7..clean.len() - 1].trim();
                    let err_name = if var.is_empty() { "_err" } else { var };
                    emit(in_user_fn, "});".into(), nx, &mut top_items, &mut main_body);
                    emit(
                        in_user_fn,
                        format!("if let Err(mut {err_name}) = __nx_try_{tid} {{"),
                        nx,
                        &mut top_items,
                        &mut main_body,
                    );
                    let mut sc = HashSet::new();
                    sc.insert(err_name.to_string());
                    scopes.push(sc);
                    continue;
                }
            }
        }

        if clean == "}" {
            if let Some((d, label, id)) = benches.last() {
                if *d == brace_depth {
                    let target_top = in_user_fn;
                    emit(
                        target_top,
                        format!(
                            "println!(\"[bench] {{}}: {{:.3}} ms\", {:?}, __nx_bench_{}.elapsed().as_secs_f64() * 1000.0);",
                            label, id
                        ),
                        nx,
                        &mut top_items,
                        &mut main_body,
                    );
                    benches.pop();
                }
            }
            let closer = if let Some((d, _)) = custom_closers.last() {
                if *d == brace_depth {
                    Some(custom_closers.pop().unwrap().1)
                } else {
                    None
                }
            } else if let Some((td, _)) = try_stack.last() {
                if *td == brace_depth {
                    try_stack.pop();
                    Some("});".to_string())
                } else {
                    None
                }
            } else {
                None
            };
            if match_depths.last() == Some(&brace_depth) {
                match_depths.pop();
            }
            if brace_depth == 0 {
                errors.push(TranspileError {
                    line: nx,
                    message: "Unmatched closing brace in RUNEX source.".into(),
                });
            } else {
                brace_depth -= 1;
            }
            emit(
                in_user_fn || in_impl,
                closer.unwrap_or_else(|| "}".into()),
                nx,
                &mut top_items,
                &mut main_body,
            );
            if scopes.len() > 1 {
                scopes.pop();
            }
            if in_impl && brace_depth == 1 {
                in_user_fn = false;
            } else if brace_depth == 0 {
                in_user_fn = false;
                in_impl = false;
            }
            continue;
        }

        if (clean.starts_with("} else if ") || clean.starts_with("} otherwise when ")) && clean.ends_with('{') {
            if scopes.len() > 1 {
                scopes.pop();
            }
            let prefix_len = if clean.starts_with("} otherwise when ") { 17 } else { 10 };
            let cond = clean[prefix_len..clean.len() - 1].trim();
            let code = format!("}} else if {} {{", transform_expr(cond, &funcs));
            emit(in_user_fn, code, nx, &mut top_items, &mut main_body);
            scopes.push(HashSet::new());
            continue;
        }
        if clean == "} else {" || clean == "else {" || clean == "} otherwise {" || clean == "otherwise {" {
            if clean.starts_with("} else") && scopes.len() > 1 {
                scopes.pop();
            }
            emit(
                in_user_fn,
                if clean.starts_with('}') { "} else {".into() } else { "else {".into() },
                nx,
                &mut top_items,
                &mut main_body,
            );
            if brace_depth == 0 {
                brace_depth += 1;
            }
            scopes.push(HashSet::new());
            continue;
        }

        if brace_depth == 0 || (in_impl && brace_depth == 1) {
            if !clean.ends_with('{') && (clean.starts_with("fn ") || clean.starts_with("pub fn ") || clean.starts_with("func ")) {
                if let Some(eq) = find_top_assignment(clean) {
                    let sig_part = format!("{} {{", clean[..eq].trim());
                    let rhs_raw = clean[eq + 1..].trim();
                    if let Some((name, params, ret, _)) = parse_fn_signature(&sig_part) {
                        let params_src = params
                            .iter()
                            .map(|(n, t)| if t.is_empty() { n.clone() } else { format!("{n}: {t}") })
                            .collect::<Vec<_>>()
                            .join(", ");
                        let mut body = rewrite_choice_ctors(&transform_expr(rhs_raw, &funcs), &choice_ctors);
                        if body.starts_with('"') && body.ends_with('"') && body.len() >= 2 {
                            body = format!("String::from({body})");
                        }
                        let inferred_ret = if !ret.is_empty() {
                            ret
                        } else if rhs_raw.starts_with('"') {
                            "String".to_string()
                        } else if rhs_raw.contains("==") || rhs_raw.contains("!=") || rhs_raw.contains(">=") || rhs_raw.contains("<=") || rhs_raw.contains(" and ") || rhs_raw.contains(" or ") {
                            "bool".to_string()
                        } else {
                            "i64".to_string()
                        };
                        emit(true, format!("fn {name}({params_src}) -> {inferred_ret} {{ {body} }}"), nx, &mut top_items, &mut main_body);
                        continue;
                    }
                }
            }
            if let Some((name, params, ret, is_block)) = parse_fn_signature(clean) {
                if !is_block {
                    errors.push(TranspileError {
                        line: nx,
                        message: "Function opening brace must be on the signature line.".into(),
                    });
                }
                let params_src = params
                    .iter()
                    .map(|(n, t)| {
                        if t.is_empty() {
                            n.clone()
                        } else {
                            format!("{}: {}", n, t)
                        }
                    })
                    .collect::<Vec<_>>()
                    .join(", ");
                let ret_src = if ret.is_empty() {
                    String::new()
                } else {
                    format!(" -> {}", ret)
                };
                let code = format!("fn {}({}){} {{", name, params_src, ret_src);
                emit(true, code, nx, &mut top_items, &mut main_body);
                in_user_fn = true;
                brace_depth = if in_impl { 2 } else { 1 };
                let mut scope = HashSet::new();
                for (p, _) in &params {
                    if !p.contains("self") {
                        scope.insert(p.clone());
                    }
                }
                scopes.push(scope);
                if !in_impl && name == "main" {
                    emit(true, "__nx_top_level();".into(), 0, &mut top_items, &mut main_body);
                }
                continue;
            }
        }

        if brace_depth == 0 {
            if clean.starts_with("choice ") || clean.starts_with("pub choice ") {
                let rewritten = stripped.replacen("choice ", "enum ", 1);
                let after = clean.strip_prefix("pub ").unwrap_or(clean).strip_prefix("choice ").unwrap_or("").trim();
                let cname: String = after.chars().take_while(|c| is_ident_char(*c)).collect();
                let opens = count_braces(&rewritten);
                emit(true, "#[derive(Debug, Clone, PartialEq)]".into(), nx, &mut top_items, &mut main_body);
                emit(true, rewritten, nx, &mut top_items, &mut main_body);
                if opens > 0 { type_mirror_depth = opens; type_mirror_is_choice = true; active_choice_name = if cname.is_empty() { None } else { Some(cname) }; }
                continue;
            }
            if clean.starts_with("model ") || clean.starts_with("pub model ") {
                let rewritten = stripped.replacen("model ", "struct ", 1);
                let after = clean
                    .strip_prefix("pub ")
                    .unwrap_or(clean)
                    .strip_prefix("model ")
                    .unwrap_or("")
                    .trim();
                let mname: String = after.chars().take_while(|c| is_ident_char(*c)).collect();
                let opens = count_braces(&rewritten);
                emit(true, "#[derive(Debug, Clone, PartialEq)]".into(), nx, &mut top_items, &mut main_body);
                emit(true, map_struct_field_line(&rewritten), nx, &mut top_items, &mut main_body);
                if opens > 0 {
                    type_mirror_depth = opens;
                    type_mirror_is_struct = true;
                    active_model_name = if mname.is_empty() { None } else { Some(mname) };
                    active_model_fields.clear();
                }
                continue;
            }
            if let Some(rest) = clean.strip_prefix("on ") {
                if rest.ends_with('{') {
                    let target = rest.trim_end_matches('{').trim();
                    if !target.is_empty() {
                        emit(true, format!("impl {target} {{"), nx, &mut top_items, &mut main_body);
                        in_impl = true;
                        brace_depth = 1;
                        scopes.push(HashSet::new());
                        continue;
                    }
                }
            }

            let item_like = is_item_start(clean);
            if item_like {
                if clean.starts_with("struct ") || clean.starts_with("pub struct ") {
                    let opens = count_braces(&stripped);
                    emit(true, map_struct_field_line(&stripped), nx, &mut top_items, &mut main_body);
                    if opens > 0 {
                        type_mirror_depth = opens;
                        type_mirror_is_struct = true;
                    }
                    continue;
                }
                if clean.starts_with("enum ")
                    || clean.starts_with("pub enum ")
                    || clean.starts_with("impl ")
                    || clean.starts_with("trait ")
                    || clean.starts_with("pub trait ")
                    || clean.starts_with("union ")
                {
                    let opens = count_braces(&stripped);
                    emit(true, stripped.clone(), nx, &mut top_items, &mut main_body);
                    if opens > 0 {
                        type_mirror_depth = opens;
                        type_mirror_is_struct = false;
                    }
                    continue;
                }
                let code = if clean.ends_with(';') || clean.ends_with('{') {
                    stripped.clone()
                } else {
                    format!("{};", stripped)
                };
                emit(true, code, nx, &mut top_items, &mut main_body);
                if count_braces(&stripped) > 0 {
                    in_user_fn = true;
                    brace_depth = count_braces(&stripped);
                    scopes.push(HashSet::new());
                }
                continue;
            }
        }

        let mod_line = clean.starts_with("mod ") || clean.starts_with("pub mod ");
        if mod_line {
            emit(true, stripped.clone(), nx, &mut top_items, &mut main_body);
            continue;
        }

        // Control-flow & Rust++ concurrency / error blocks.
        if clean.starts_with("match ") && clean.ends_with('{') {
            let expr_rs = rewrite_choice_ctors(&transform_expr(clean[6..clean.len() - 1].trim(), &funcs), &choice_ctors);
            let (mut has_str_case, mut md, mut mb) = (false, 1i32, false);
            for (pl, _) in &all_lines_tagged[line_pos + 1..] {
                let ps = strip_comments(pl, &mut mb);
                if md == 1 && ps.trim().starts_with("case \"") { has_str_case = true; break; }
                md += count_braces(&ps); if md <= 0 { break; }
            }
            let head = if has_str_case { format!("match nx_as_str(&({expr_rs})) {{") } else { format!("match {expr_rs} {{") };
            emit(in_user_fn, head, nx, &mut top_items, &mut main_body);
            brace_depth += 1; match_depths.push(brace_depth); scopes.push(HashSet::new());
            continue;
        }
        if clean.starts_with("test ") && clean.ends_with('{') {
            let tname = clean[5..clean.len() - 1].trim().trim_matches('"').to_string();
            emit(in_user_fn, format!("{{ let __nx_tname = {:?}; let __nx_tres = nx_try(|| {{", tname), nx, &mut top_items, &mut main_body);
            brace_depth += 1;
            custom_closers.push((brace_depth, "}); match __nx_tres { Ok(()) => println!(\"[PASS] {}\", __nx_tname), Err(e) => { eprintln!(\"[FAIL] {}: {}\", __nx_tname, e); std::process::exit(1); } } }".into()));
            scopes.push(HashSet::new());
            continue;
        }
        if clean == "try {" || clean == "try{" {
            try_seq += 1;
            let id = try_seq;
            emit(
                in_user_fn,
                format!("let __nx_try_{id} = nx_try(|| {{"),
                nx,
                &mut top_items,
                &mut main_body,
            );
            brace_depth += 1;
            try_stack.push((brace_depth, id));
            scopes.push(HashSet::new());
            continue;
        }
        if clean == "spawn {" || clean == "spawn{" || clean == "go {" || clean == "go{" {
            emit(
                in_user_fn,
                "let _ = std::thread::spawn(move || {".into(),
                nx,
                &mut top_items,
                &mut main_body,
            );
            brace_depth += 1;
            custom_closers.push((brace_depth, "});".into()));
            scopes.push(HashSet::new());
            continue;
        }
        if (clean.starts_with("parallel for ") || clean.starts_with("par ")) && clean.ends_with('{') {
            let plen = if clean.starts_with("parallel for ") { 13 } else { 4 };
            let inner = clean[plen..clean.len() - 1].trim();
            if let Some(ini) = find_top_keyword(inner, "in") {
                let var = inner[..ini].trim();
                let rhs = transform_expr(inner[ini + 2..].trim(), &funcs);
                let iter_code = if rhs.contains("..") {
                    rhs
                } else {
                    format!("({}).iter().cloned()", rhs)
                };
                emit(
                    in_user_fn,
                    format!(
                        "std::thread::scope(|__nx_scope| {{ for __nx_pitem in {} {{ __nx_scope.spawn(move || {{ let mut {} = __nx_pitem;",
                        iter_code, var
                    ),
                    nx,
                    &mut top_items,
                    &mut main_body,
                );
                brace_depth += 1;
                custom_closers.push((brace_depth, "}); } });".into()));
                let mut sc = HashSet::new();
                sc.insert(var.to_string());
                scopes.push(sc);
                continue;
            }
        }

        if clean.ends_with('{') {
            if let Some(cr) = clean.strip_prefix("count ") {
                let inner = cr.trim_end_matches('{').trim();
                if let Some(fi) = find_top_keyword(inner, "from") {
                    let var = inner[..fi].trim();
                    let after_from = inner[fi + 4..].trim();
                    if let Some(ti) = find_top_keyword(after_from, "to") {
                        let a = transform_expr(after_from[..ti].trim(), &funcs);
                        let b = transform_expr(after_from[ti + 2..].trim(), &funcs);
                        emit(
                            in_user_fn,
                            format!("for {} in (({}) as i64)..=(({}) as i64) {{", var, a, b),
                            nx,
                            &mut top_items,
                            &mut main_body,
                        );
                        let mut sc = HashSet::new();
                        sc.insert(var.to_string());
                        scopes.push(sc);
                        brace_depth += 1;
                        continue;
                    }
                }
            }

            let (kind, head): (&str, String) = if let Some(br) = clean.strip_prefix("bench ") {
                (
                    "bench",
                    br.trim_end_matches('{').trim().trim_matches('"').to_string(),
                )
            } else if let Some(rr) = clean.strip_prefix("repeat ").or_else(|| clean.strip_prefix("rep ")) {
                let raw_n = rr.trim_end_matches('{').trim();
                let count_expr = raw_n.strip_suffix(" times").unwrap_or(raw_n).trim();
                (
                    "repeat",
                    format!(
                        "for _ in 0..({} as i64) {{",
                        transform_expr(count_expr, &funcs)
                    ),
                )
            } else if let Some(fr) = clean.strip_prefix("for ").or_else(|| clean.strip_prefix("each ")) {
                let inner = fr.trim_end_matches('{').trim();
                if let Some(ini) = find_top_keyword(inner, "in") {
                    let var = inner[..ini].trim();
                    let rhs_raw = inner[ini + 2..].trim();
                    let iter_code = if let Some(ti) = find_top_keyword(rhs_raw, "to") {
                        let a = transform_expr(rhs_raw[..ti].trim(), &funcs);
                        let b = transform_expr(rhs_raw[ti + 2..].trim(), &funcs);
                        format!("(({}) as i64)..=(({}) as i64)", a, b)
                    } else {
                        let rhs = transform_expr(rhs_raw, &funcs);
                        if rhs.contains("..") {
                            rhs
                        } else {
                            format!("({}).iter().cloned()", rhs)
                        }
                    };
                    ("for", format!("for {} in {} {{", var, iter_code))
                } else if let Some((var, rng)) = inner.split_once(char::is_whitespace) {
                    let rhs = transform_expr(rng.trim(), &funcs);
                    let iter_code = if rhs.contains("..") { rhs } else { format!("({rhs}).iter().cloned()") };
                    ("for", format!("for {} in {} {{", var.trim(), iter_code))
                } else {
                    ("raw", format!("{} {{", transform_expr(clean.trim_end_matches('{').trim(), &funcs)))
                }
            } else if let Some(cond) = clean
                .strip_prefix("if ")
                .or_else(|| clean.strip_prefix("when "))
                .and_then(|s| s.strip_suffix('{'))
            {
                ("if", format!("if {} {{", transform_expr(cond, &funcs)))
            } else if let Some(cond) = clean.strip_prefix("while ").and_then(|s| s.strip_suffix('{')) {
                ("while", format!("while {} {{", transform_expr(cond, &funcs)))
            } else if clean == "loop {" {
                ("loop", "loop {".to_string())
            } else {
                ("raw", format!("{} {{", transform_expr(clean.trim_end_matches('{').trim(), &funcs)))
            };

            if kind == "bench" {
                bench_seq += 1;
                let id = bench_seq;
                emit(in_user_fn, "{".into(), nx, &mut top_items, &mut main_body);
                emit(
                    in_user_fn,
                    format!("let __nx_bench_{} = Instant::now();", id),
                    nx,
                    &mut top_items,
                    &mut main_body,
                );
                benches.push((brace_depth + 1, head, id));
            } else if kind == "for" {
                let inner = clean
                    .strip_prefix("for ")
                    .or_else(|| clean.strip_prefix("each "))
                    .unwrap_or("");
                let var = inner
                    .split_whitespace()
                    .next()
                    .unwrap_or("__nx_var")
                    .to_string();
                emit(in_user_fn, head, nx, &mut top_items, &mut main_body);
                let mut sc = HashSet::new();
                sc.insert(var);
                scopes.push(sc);
                brace_depth += 1;
                continue;
            } else {
                emit(in_user_fn, head, nx, &mut top_items, &mut main_body);
            }
            brace_depth += 1;
            scopes.push(HashSet::new());
            continue;
        }

        if let Some(rest) = clean.strip_prefix("save ") {
            if let Some(wi) = find_top_keyword(rest, "with") {
                let p_expr = transform_expr(rest[..wi].trim(), &funcs);
                let c_expr = transform_expr(rest[wi + 4..].trim(), &funcs);
                emit(
                    in_user_fn,
                    format!("nx_file_save({}, {});", p_expr, c_expr),
                    nx,
                    &mut top_items,
                    &mut main_body,
                );
                continue;
            }
        }
        if let Some(rest) = clean.strip_prefix("append ") {
            if let Some(wi) = find_top_keyword(rest, "with") {
                let p_expr = transform_expr(rest[..wi].trim(), &funcs);
                let c_expr = transform_expr(rest[wi + 4..].trim(), &funcs);
                emit(
                    in_user_fn,
                    format!("nx_file_append({}, {});", p_expr, c_expr),
                    nx,
                    &mut top_items,
                    &mut main_body,
                );
                continue;
            }
        }
        if let Some(rest) = clean.strip_prefix("wait ") {
            let trimmed = rest.trim();
            let val = trimmed
                .strip_suffix(" ms")
                .or_else(|| trimmed.strip_suffix("ms"))
                .unwrap_or(trimmed)
                .trim();
            emit(
                in_user_fn,
                format!("nx_sleep(({}) as i64);", transform_expr(val, &funcs)),
                nx,
                &mut top_items,
                &mut main_body,
            );
            continue;
        }
        if let Some(rest) = clean.strip_prefix("assert ") {
            let parts = split_args(rest);
            if parts.len() >= 2 {
                let cond = rewrite_choice_ctors(&transform_expr(&parts[0], &funcs), &choice_ctors);
                let msg = rewrite_choice_ctors(&transform_expr(&parts[1], &funcs), &choice_ctors);
                emit(in_user_fn, format!("if !({cond}) {{ panic!(\"{{}}\", nx_str(&({msg}))); }}"), nx, &mut top_items, &mut main_body);
            } else {
                let cond = rewrite_choice_ctors(&transform_expr(rest, &funcs), &choice_ctors);
                emit(in_user_fn, format!("if !({cond}) {{ panic!(\"assertion failed at line {nx}: {{}}\", {:?}); }}", rest.trim()), nx, &mut top_items, &mut main_body);
            }
            continue;
        }
        if let Some(bps) = debug_bps {
            if nx > 0 && (!in_impl || in_user_fn) && match_depths.last() != Some(&brace_depth) {
                let is_bp = if nx > last_dbg_nx {
                    bps.range((last_dbg_nx + 1)..=nx).next().is_some()
                } else {
                    bps.contains(&nx)
                };
                last_dbg_nx = last_dbg_nx.max(nx);
                emit(in_user_fn, format!("__nx_dbg_hit({nx}, {is_bp});"), 0, &mut top_items, &mut main_body);
            }
        }
        if let Some(w_expr) = clean.strip_prefix("watch ") {
            let expr_rs = rewrite_choice_ctors(&transform_expr(w_expr, &funcs), &choice_ctors);
            let label = w_expr.trim();
            if debug_bps.is_some() {
                emit(in_user_fn, format!("__nx_dbg_var({nx}, {:?}, nx_str(&({expr_rs})));", label), nx, &mut top_items, &mut main_body);
            } else {
                emit(in_user_fn, format!("println!(\"[watch L{nx}] {} = {{}}\", nx_str(&({expr_rs})));", label), nx, &mut top_items, &mut main_body);
            }
            continue;
        }
        if let Some(val) = clean.strip_prefix("fail ") {
            emit(
                in_user_fn,
                format!("panic!(\"{{}}\", nx_str(&({})));", transform_expr(val, &funcs)),
                nx,
                &mut top_items,
                &mut main_body,
            );
            continue;
        }
        if let Some(val) = clean
            .strip_prefix("say ")
            .or_else(|| clean.strip_prefix("show "))
            .or_else(|| clean.strip_prefix("print "))
        {
            emit(
                in_user_fn,
                format!("nx_say(&({}));", rewrite_choice_ctors(&transform_expr(val, &funcs), &choice_ctors)),
                nx,
                &mut top_items,
                &mut main_body,
            );
            continue;
        }
        if clean == "return" || clean == "give" {
            emit(in_user_fn, "return;".into(), nx, &mut top_items, &mut main_body);
            continue;
        }
        if let Some(val) = clean.strip_prefix("return ").or_else(|| clean.strip_prefix("give ")) {
            emit(
                in_user_fn,
                format!("return {};", rewrite_choice_ctors(&transform_expr(val, &funcs), &choice_ctors)),
                nx,
                &mut top_items,
                &mut main_body,
            );
            continue;
        }

        if let Some(rest) = clean.strip_prefix("let ").or_else(|| clean.strip_prefix("const ")) {
            let rest = rest.trim_start_matches("mut ").trim();
            if let Some(eq) = find_top_assignment(rest) {
                let lhs = rest[..eq].trim();
                let mut rhs = rewrite_choice_ctors(&transform_expr(rest[eq + 1..].trim(), &funcs), &choice_ctors);
                if rhs.starts_with('"') && rhs.ends_with('"') && rhs.len() >= 2 {
                    rhs = format!("String::from({})", rhs);
                }
                let (vname, ty_part) = if let Some(colon) = find_top_operator(lhs, ":") {
                    let n = lhs[..colon].trim().to_string();
                    let ty = map_type(lhs[colon + 1..].trim(), false);
                    (n, format!(": {}", ty))
                } else {
                    (lhs.to_string(), String::new())
                };
                if vname.is_empty() || !vname.chars().all(is_ident_char) {
                    errors.push(TranspileError {
                        line: nx,
                        message: "Unsupported variable declaration target.".into(),
                    });
                    continue;
                }
                emit(
                    in_user_fn,
                    format!("let mut {}{} = {};", vname, ty_part, rhs),
                    nx,
                    &mut top_items,
                    &mut main_body,
                );
                if debug_bps.is_some() && nx > 0 {
                    emit(in_user_fn, format!("__nx_dbg_var({nx}, {:?}, nx_str(&{vname}));", vname), 0, &mut top_items, &mut main_body);
                }
                if let Some(sc) = scopes.last_mut() {
                    sc.insert(vname);
                }
                continue;
            }
        }

        let mut did_compound = false;
        for op in ["+=", "-=", "*=", "/="] {
            if let Some(oi) = find_top_operator(clean, op) {
                let lhs = clean[..oi].trim();
                if !lhs.is_empty() && lhs.chars().all(is_ident_char) {
                    emit(
                        in_user_fn,
                        format!("{} {} {};", lhs, op, transform_expr(clean[oi + 2..].trim(), &funcs)),
                        nx,
                        &mut top_items,
                        &mut main_body,
                    );
                    if debug_bps.is_some() && nx > 0 {
                        emit(in_user_fn, format!("__nx_dbg_var({nx}, {:?}, nx_str(&{lhs}));", lhs), 0, &mut top_items, &mut main_body);
                    }
                    did_compound = true;
                    break;
                }
            }
        }
        if did_compound {
            continue;
        }

        if let Some(eq) = find_top_assignment(clean) {
            let lhs = clean[..eq].trim();
            if !lhs.is_empty() && lhs.chars().all(is_ident_char) {
                let mut rhs = rewrite_choice_ctors(&transform_expr(clean[eq + 1..].trim(), &funcs), &choice_ctors);
                if rhs.starts_with('"') && rhs.ends_with('"') && rhs.len() >= 2 {
                    rhs = format!("String::from({})", rhs);
                }
                let declared = scopes.iter().any(|s| s.contains(lhs));
                if declared {
                    emit(in_user_fn, format!("{} = {};", lhs, rhs), nx, &mut top_items, &mut main_body);
                } else {
                    emit(
                        in_user_fn,
                        format!("let mut {} = {};", lhs, rhs),
                        nx,
                        &mut top_items,
                        &mut main_body,
                    );
                    if let Some(sc) = scopes.last_mut() {
                        sc.insert(lhs.to_string());
                    }
                }
                if debug_bps.is_some() && nx > 0 {
                    emit(in_user_fn, format!("__nx_dbg_var({nx}, {:?}, nx_str(&{lhs}));", lhs), 0, &mut top_items, &mut main_body);
                }
                continue;
            }
        }

        let expr = rewrite_choice_ctors(&transform_expr(clean, &funcs), &choice_ctors);
        let stmt = if expr.ends_with(';') || expr.ends_with('{') || expr.ends_with('}') {
            expr
        } else {
            format!("{};", expr)
        };
        emit(in_user_fn, stmt, nx, &mut top_items, &mut main_body);
    }

    if brace_depth != 0 || in_user_fn || in_impl || type_mirror_depth != 0 || raw_target {
        errors.push(TranspileError {
            line: entry_lines.len(),
            message: "Unclosed block at end of file.".into(),
        });
    }

    let mut out: Vec<String> = PRELUDE.split('\n').map(|s| s.to_string()).collect();
    let mut line_map = LineMap::default();

    for line in &top_items {
        let rust_line = out.len() + 1;
        line_map.add(rust_line, line.nx);
        out.push(line.code.clone());
    }

    if has_main {
        out.push(String::new());
        out.push("fn __nx_top_level() {".into());
        for line in &main_body {
            let rust_line = out.len() + 1;
            line_map.add(rust_line, line.nx);
            out.push(format!("    {}", line.code));
        }
        out.push("}".into());
    } else {
        out.push(String::new());
        let rust_line = out.len() + 1;
        let _ = rust_line;
        out.push("fn main() {".into());
        out.push("    let _ = NX_START.get_or_init(Instant::now);".into());
        for line in &main_body {
            let rust_line = out.len() + 1;
            line_map.add(rust_line, line.nx);
            out.push(format!("    {}", line.code));
        }
        out.push("}".into());
    }
    line_map.finalize();

    TranspileResult {
        rust_code: out.join("\n") + "\n",
        crates,
        line_map,
        errors,
    }
}

pub fn format_deps_toml(crates: &[CrateDep]) -> String {
    let mut out = String::new();
    for c in crates {
        if c.features.is_empty() {
            out.push_str(&format!("{} = \"{}\"\n", c.name, c.version));
        } else {
            let fl: Vec<String> = c.features.iter().map(|f| format!("\"{}\"", f)).collect();
            out.push_str(&format!(
                "{} = {{ version = \"{}\", features = [{}] }}\n",
                c.name,
                c.version,
                fl.join(", ")
            ));
        }
    }
    out
}

fn sanitize_crate_name(name: &str) -> String {
    let mut s: String = name
        .chars()
        .map(|c| {
            if c.is_ascii_alphanumeric() {
                c.to_ascii_lowercase()
            } else {
                '_'
            }
        })
        .collect();
    if s.is_empty() {
        s.push_str("runex_app");
    }
    if s.chars().next().map(|c| c.is_ascii_digit()).unwrap_or(false) {
        s.insert(0, '_');
    }
    s
}

pub fn convert_to_cargo_project(
    rx_path: &Path,
    rx_src: &str,
    workspace_root: &Path,
) -> Result<PathBuf, String> {
    let stem = rx_path
        .file_stem()
        .and_then(|s| s.to_str())
        .unwrap_or("runex_app");
    let name = sanitize_crate_name(stem);
    let proj_dir = workspace_root.join(&name);
    let src_dir = proj_dir.join("src");
    fs::create_dir_all(&src_dir).map_err(|e| e.to_string())?;
    let result = transpile_file(rx_path, rx_src);
    if result.has_errors() {
        return Err(result
            .errors
            .iter()
            .map(|e| format!("line {}: {}", e.line, e.message))
            .collect::<Vec<_>>()
            .join("; "));
    }
    let toml = format!(
        "[package]\nname = \"{}\"\nversion = \"0.1.0\"\nedition = \"2021\"\n\n[dependencies]\n{}\n[profile.release]\nopt-level = \"z\"\nlto = \"thin\"\npanic = \"abort\"\nstrip = true\n",
        name,
        format_deps_toml(&result.crates)
    );
    fs::write(proj_dir.join("Cargo.toml"), toml).map_err(|e| e.to_string())?;
    let main_rs = src_dir.join("main.rs");
    fs::write(&main_rs, &result.rust_code).map_err(|e| e.to_string())?;
    let _ = fs::write(
        proj_dir.join("README.md"),
        format!(
            "# {}\n\nGenerated from `{}` by RUNEX Studio.\n\n```\ncargo run --release\n```\n",
            name,
            rx_path.file_name().and_then(|s| s.to_str()).unwrap_or("source.rx")
        ),
    );
    Ok(proj_dir)
}

fn rx_split_pipe_args(s: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut cur = String::new();
    let mut depth = 0i32;
    let mut in_str = false;
    let mut esc = false;
    for ch in s.chars() {
        if in_str {
            cur.push(ch);
            if esc { esc = false; }
            else if ch == '\\' { esc = true; }
            else if ch == '"' { in_str = false; }
            continue;
        }
        match ch {
            '"' => { in_str = true; cur.push(ch); }
            '(' | '[' | '{' => { depth += 1; cur.push(ch); }
            ')' | ']' | '}' => { depth -= 1; cur.push(ch); }
            ',' if depth == 0 => {
                let t = cur.trim();
                if !t.is_empty() { out.push(t.to_string()); }
                cur.clear();
            }
            _ => cur.push(ch),
        }
    }
    let t = cur.trim();
    if !t.is_empty() { out.push(t.to_string()); }
    out
}

fn rx_pipe_target(callee: &str) -> Option<&'static str> {
    match callee {
        "tbl.col" => Some("nx_tbl_col"),
        "tbl.nums" => Some("nx_tbl_nums"),
        "tbl.filter" => Some("nx_tbl_filter"),
        "tbl.sum" => Some("nx_tbl_sum"),
        "tbl.avg" => Some("nx_tbl_avg"),
        "tbl.count_by" => Some("nx_tbl_count_by"),
        "tbl.sort" => Some("nx_tbl_sort"),
        "tbl.join" => Some("nx_tbl_join"),
        "tbl.csv" => Some("nx_tbl_csv"),
        "tbl.top" => Some("nx_tbl_top"),
        "ai.relu" => Some("nx_ai_relu"),
        "ai.sigmoid" => Some("nx_ai_sigmoid"),
        "ai.softmax" => Some("nx_ai_softmax"),
        "ai.zscore" => Some("nx_ai_zscore"),
        "ai.argmax" => Some("nx_ai_argmax"),
        "ai.cosine" => Some("nx_ai_cosine"),
        "ai.mse" => Some("nx_ai_mse"),
        "ai.linear" => Some("nx_ai_linear"),
        "ai.fit_linear" => Some("nx_ai_fit_linear"),
        "ai.predict_linear" => Some("nx_ai_predict_linear"),
        "ai.knn" => Some("nx_ai_knn"),
        "ai.mlp_train" => Some("nx_ai_mlp_train"),
        "ai.mlp_predict" => Some("nx_ai_mlp_predict"),
        "ai.kmeans" => Some("nx_ai_kmeans"),
        "ai.fit" => Some("nx_ai_fit"),
        "ai.pred" => Some("nx_ai_pred"),
        "ai.cluster" => Some("nx_ai_cluster"),
        "mat.t" => Some("nx_mat_t"),
        "mat.mul" => Some("nx_mat_mul"),
        "mat.pmul" => Some("nx_mat_pmul"),
        "mat.scale" => Some("nx_mat_scale"),
        "mat.add" => Some("nx_mat_add"),
        "mat.shape" => Some("nx_mat_shape"),
        "sec.sha256" => Some("nx_sec_sha256"),
        "sec.b64e" => Some("nx_sec_b64e"),
        "sec.b64d" => Some("nx_sec_b64d"),
        "sec.hmac" => Some("nx_sec_hmac"),
        "zip.pack" => Some("nx_zip_pack"),
        "zip.unpack" => Some("nx_zip_unpack"),
        "stat.median" => Some("nx_stat_median"),
        "stat.std" => Some("nx_stat_std"),
        "stat.corr" => Some("nx_stat_corr"),
        "stat.pct" => Some("nx_stat_pct"),
        "stat.fft_mag" => Some("nx_stat_fft_mag"),
        "task.psum" => Some("nx_task_psum"),
        "task.pdot" => Some("nx_task_pdot"),
        "net.get" => Some("nx_net_get"),
        "net.post" => Some("nx_net_post"),
        "fs.exists" => Some("nx_fs_exists"),
        "fs.ls" => Some("nx_fs_ls"),
        _ => None,
    }
}

fn rx_pipe_module_call(acc: &str, stage: &str) -> Option<String> {
    let st = stage.trim();
    let (raw_callee, raw_args) = if let Some(open) = st.find('(') {
        if !st.ends_with(')') { return None; }
        (st[..open].trim(), Some(&st[open + 1..st.len() - 1]))
    } else {
        (st, None)
    };
    let rust_fn = if let Some(mapped) = rx_pipe_target(raw_callee) {
        mapped.to_string()
    } else if raw_callee.starts_with("nx_") && raw_callee.chars().all(|c| c.is_ascii_alphanumeric() || c == '_') {
        raw_callee.to_string()
    } else {
        return None;
    };
    let mut call_args = vec![format!("&({acc})")];
    if let Some(arg_str) = raw_args {
        for a in rx_split_pipe_args(arg_str) {
            if a.starts_with('&') { call_args.push(a); }
            else { call_args.push(format!("&({a})")); }
        }
    }
    Some(format!("{rust_fn}({})", call_args.join(", ")))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn interpolation_and_auto_mut_are_utf8_clean() {
        let src = r#"
# A comment with an em-dash — and accented text: café
let name = "Wörld — ✓"
let total = 1
total = total + 1
say "Hello {name} — total {total}"
"#;
        let r = transpile_nx(src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert!(r.rust_code.contains("fn main()"));
        assert!(r.rust_code.contains("let mut name = String::from(\"Wörld — ✓\");"));
        assert!(r.rust_code.contains("format!(\"Hello {} — total {}\""));
        assert!(r.rust_code.contains("nx_say"));
        assert!(r.rust_code.contains("total = total + 1;"));
        assert!(!r.line_map.is_empty());
    }

    #[test]
    fn functions_auto_mut_and_text_params() {
        let src = r#"
fn greet(who: text) -> text {
    return "Hi {who}"
}
fn add(a: int, b: int) -> int {
    return a + b
}
say greet("An—drew")
say add(2, 3)
"#;
        let r = transpile_nx(src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert!(r.rust_code.contains("fn greet(who: &str) -> String {"));
        assert!(r.rust_code.contains("fn add(a: i64, b: i64) -> i64 {"));
        assert!(r.rust_code.contains("nx_as_str(&(\"An—drew\"))"));
        assert!(r.rust_code.contains("nx_say(&(add(2, 3)))"));
    }

    #[test]
    fn where_select_and_lists() {
        let src = r#"
let nums = [1, 2, 3, 4]
let squares = nums where n => n > 1 select n * n
say squares
let big = nums where n => n >= 3
say big
"#;
        let r = transpile_nx(src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert!(r.rust_code.contains(".iter().cloned().filter(|__nx_it|"));
        assert!(r.rust_code.contains(".map(|n| n * n)"));
        assert!(r.rust_code.contains("vec![1, 2, 3, 4]"));
    }

    #[test]
    fn bench_repeat_and_builtins() {
        let src = r#"
bench "loop — speed" {
    let total = 0
    repeat 3 {
        total += 1
    }
}
let p = "tmp/runex_test_output.txt"
file.save(p, "café — ✓")
say file.exists(p)
say os.name()
let t = timer.now_ms()
timer.sleep(1)
say t
"#;
        let r = transpile_nx(src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert!(r.rust_code.contains("[bench]"));
        assert!(r.rust_code.contains("for _ in 0..(3 as i64)"));
        assert!(r.rust_code.contains("nx_file_save"));
        assert!(r.rust_code.contains("nx_file_exists"));
        assert!(r.rust_code.contains("nx_os_name"));
        assert!(r.rust_code.contains("nx_sleep"));
    }

    #[test]
    fn crates_and_inline_rust() {
        let src = r#"
use crate regex = "1.10" features ["std", "unicode"]
rust {
use std::path::Path;
fn raw_helper() -> String {
    let p = Path::new("a—b");
    format!("{}", p.display())
}
}
say raw_helper()
"#;
        let r = transpile_nx(src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert_eq!(r.crates.len(), 1);
        assert_eq!(r.crates[0].name, "regex");
        assert_eq!(r.crates[0].version, "1.10");
        assert_eq!(r.crates[0].features, vec!["std", "unicode"]);
        assert!(r.rust_code.contains("fn raw_helper() -> String"));
        assert!(r.rust_code.contains("a—b"));
        assert!(!r.rust_code.contains("use crate regex"));
    }

    #[test]
    fn top_level_statements_with_user_main_use_helper() {
        let src = r#"
let boot = "ready"
say "boot {boot}"
fn main() {
    say "from main"
}
"#;
        let r = transpile_nx(src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert!(r.rust_code.contains("fn __nx_top_level()"));
        assert!(r.rust_code.contains("__nx_top_level();"));
    }

    #[test]
    fn escaped_quotes_inside_interp_and_inline_rust_stmt() {
        let src = r#"
say "Lines: {file.lines(\"demo.txt\")}"
rust {
    println!("inside main");
}
"#;
        let r = transpile_nx(src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert!(r.rust_code.contains("nx_file_lines(\"demo.txt\")"), "{}", r.rust_code);
        let main_pos = r.rust_code.find("fn main()").unwrap();
        let stmt_pos = r.rust_code.find("println!(\"inside main\")").unwrap();
        assert!(stmt_pos > main_pos, "inline rust stmt must be inside main()");
    }

    #[test]
    fn rustpp_try_catch_map_parallel_and_math() {
        let src = r#"
user = map { "name": "Alex", "role": "admin" }
say "Map: {user}"
say "Sqrt: {math.sqrt(16)} Pow: {math.pow(2, 8)}"
try {
    fail "custom error"
} catch err {
    say "Caught: {err}"
}
parallel for n in [1, 2, 3] {
    say "Worker {n}"
}
"#;
        let r = transpile_nx(src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert!(r.rust_code.contains("HashMap::new()"));
        assert!(r.rust_code.contains("nx_try(||"));
        assert!(r.rust_code.contains("std::thread::scope"));
        assert!(r.rust_code.contains("nx_math_sqrt(16)"));
    }

    #[test]
    fn model_methods_and_json_parse_transpile() {
        let src = r#"
model User {
    name: text,
    age: int,
}
on User {
    fn greet(self) -> text {
        return "Hello {self.name} ({self.age})"
    }
    fn grow(mut self) {
        self.age += 1
    }
}
u = User::new("Alex", 20)
u.grow()
say u.greet()
j = json.parse("{\"ok\": true, \"n\": 42}")
say j.get("n").as_int()
"#;
        let r = transpile_nx(src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert!(r.rust_code.contains("struct User {"));
        assert!(r.rust_code.contains("fn new(name: impl Into<String>, age: i64) -> Self"));
        assert!(r.rust_code.contains("impl User {"));
        assert!(r.rust_code.contains("fn greet(&self) -> String"));
        assert!(r.rust_code.contains("fn grow(&mut self)"));
        assert!(r.rust_code.contains("nx_json_parse("));
    }

    #[test]
    fn multi_file_import_resolves_and_preserves_line_map() {
        let dir = std::env::temp_dir().join(format!("runex-imp-{}", std::process::id()));
        let _ = fs::create_dir_all(&dir);
        fs::write(
            dir.join("helper.rx"),
            "fn triple(n: int) -> int {\n    return n * 3\n}\n",
        ).unwrap();
        let entry = dir.join("main.rx");
        let entry_src = "import \"helper.rx\"\nsay triple(7)\n";
        fs::write(&entry, entry_src).unwrap();
        let r = transpile_file(&entry, entry_src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert!(r.rust_code.contains("fn triple(n: i64) -> i64"));
        let say_line = r.rust_code.lines().position(|l| l.contains("nx_say(&(triple(7)))")).unwrap() + 1;
        assert_eq!(r.line_map.nx_for_rust(say_line), Some(2));
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn escaped_braces_and_unicode_strings() {
        let src = r#"say "literal \{brace\} — and {1 + 2}""#;
        let r = transpile_nx(src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert!(r.rust_code.contains("{{brace}}"));
        assert!(r.rust_code.contains("nx_str(&(1 + 2))"));
    }

    #[test]
    fn line_map_points_back_to_source() {
        let src = "let x = 1\nsay \"x = {x}\"\n";
        let r = transpile_nx(src);
        let rust_line = r
            .rust_code
            .lines()
            .position(|l| l.contains("nx_say(&("))
            .map(|i| i + 1)
            .unwrap();
        assert_eq!(r.line_map.nx_for_rust(rust_line), Some(2));
        assert!(r.line_map.rust_for_nx(1).is_some());
    }

    #[test]
    fn utf8_comment_stripping_keeps_boundaries() {
        let mut block = false;
        let line = "let x = \"a—b\"; # trailing — comment";
        let stripped = strip_comments(line, &mut block);
        assert_eq!(stripped.trim(), "let x = \"a—b\";");
        assert!(stripped.is_char_boundary(stripped.len()));
        let raw = "/* café — ✓ */ let y = 2 // — end";
        let s = strip_comments(raw, &mut block);
        assert!(s.contains("let y = 2"));
        assert!(!block);
    }

    #[test]
    fn type_mapping_and_struct_fields() {
        let src = "struct Person {\n    name: text,\n    age: int,\n}\nlet p = Person { name: String::from(\"Ada\"), age: 36 }\nsay p.name\n";
        let r = transpile_nx(src);
        assert!(r.errors.is_empty(), "{:?}", r.errors);
        assert!(r.rust_code.contains("name: String,"));
        assert!(r.rust_code.contains("age: i64,"));
    }

    #[test]
    fn convert_project_writes_real_cargo_files() {
        let root = std::env::temp_dir().join(format!(
            "runex-convert-test-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos()
        ));
        fs::create_dir_all(&root).unwrap();
        let path = root.join("demo-app.rx");
        let dir = convert_to_cargo_project(&path, "say \"hi\"\n", &root).unwrap();
        assert!(dir.join("Cargo.toml").exists());
        assert!(dir.join("src/main.rs").exists());
        let toml = fs::read_to_string(dir.join("Cargo.toml")).unwrap();
        assert!(toml.contains("name = \"demo_app\""));
        let _ = fs::remove_dir_all(&root);
    }
}
