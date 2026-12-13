//! Zero-dependency Language Server Protocol (JSON-RPC 2.0) engine for Compact RUNEX.
//! Powers VS Code, Zed, Neovim, and external editors alongside RUNEX Studio.

use crate::fmt::format_rx;
use crate::transpiler::{transpile_file, transpile_nx};
use std::collections::HashMap;
use std::io::{BufRead, Write};
use std::path::PathBuf;

#[derive(Clone, Debug, PartialEq)]
pub enum JVal {
    Null,
    Bool(bool),
    Num(f64),
    Str(String),
    Arr(Vec<JVal>),
    Obj(Vec<(String, JVal)>),
}

fn jstr(s: impl Into<String>) -> JVal { JVal::Str(s.into()) }
fn ji(n: i64) -> JVal { JVal::Num(n as f64) }
fn jobj(pairs: Vec<(&str, JVal)>) -> JVal {
    JVal::Obj(pairs.into_iter().map(|(k, v)| (k.to_string(), v)).collect())
}

fn json_escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len() + 8);
    for ch in s.chars() {
        match ch {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if (c as u32) < 0x20 => out.push_str(&format!("\\u{:04x}", c as u32)),
            c => out.push(c),
        }
    }
    out
}

impl JVal {
    pub fn get(&self, key: &str) -> Option<&JVal> {
        match self {
            JVal::Obj(entries) => entries.iter().find(|(k, _)| k == key).map(|(_, v)| v),
            _ => None,
        }
    }
    pub fn as_str(&self) -> Option<&str> {
        match self { JVal::Str(s) => Some(s.as_str()), _ => None }
    }
    pub fn as_i64(&self) -> Option<i64> {
        match self { JVal::Num(n) => Some(*n as i64), _ => None }
    }
    pub fn to_json(&self) -> String {
        match self {
            JVal::Null => "null".to_string(),
            JVal::Bool(b) => if *b { "true" } else { "false" }.to_string(),
            JVal::Num(n) => {
                if n.fract() == 0.0 && n.abs() < 1e15 { format!("{}", *n as i64) } else { n.to_string() }
            }
            JVal::Str(s) => format!("\"{}\"", json_escape(s)),
            JVal::Arr(items) => {
                let ps: Vec<String> = items.iter().map(JVal::to_json).collect();
                format!("[{}]", ps.join(","))
            }
            JVal::Obj(entries) => {
                let ps: Vec<String> = entries
                    .iter()
                    .map(|(k, v)| format!("\"{}\":{}", json_escape(k), v.to_json()))
                    .collect();
                format!("{{{}}}", ps.join(","))
            }
        }
    }
}

struct JParser<'a> { b: &'a [u8], i: usize }
impl<'a> JParser<'a> {
    fn ws(&mut self) {
        while self.i < self.b.len() && matches!(self.b[self.i], b' ' | b'\t' | b'\r' | b'\n') { self.i += 1; }
    }
    fn peek(&self) -> Option<u8> { self.b.get(self.i).copied() }
    fn parse_val(&mut self) -> Option<JVal> {
        self.ws();
        match self.peek()? {
            b'"' => self.parse_str().map(JVal::Str),
            b'{' => self.parse_obj(),
            b'[' => self.parse_arr(),
            b't' if self.b[self.i..].starts_with(b"true") => { self.i += 4; Some(JVal::Bool(true)) }
            b'f' if self.b[self.i..].starts_with(b"false") => { self.i += 5; Some(JVal::Bool(false)) }
            b'n' if self.b[self.i..].starts_with(b"null") => { self.i += 4; Some(JVal::Null) }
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
    fn parse_num(&mut self) -> Option<JVal> {
        let start = self.i;
        if self.peek() == Some(b'-') { self.i += 1; }
        while self.i < self.b.len() && matches!(self.b[self.i], b'0'..=b'9' | b'.' | b'e' | b'E' | b'+' | b'-') { self.i += 1; }
        std::str::from_utf8(&self.b[start..self.i]).ok()?.parse::<f64>().ok().map(JVal::Num)
    }
    fn parse_arr(&mut self) -> Option<JVal> {
        self.i += 1;
        let mut out = Vec::new();
        self.ws();
        if self.peek() == Some(b']') { self.i += 1; return Some(JVal::Arr(out)); }
        loop {
            out.push(self.parse_val()?);
            self.ws();
            match self.peek()? { b',' => self.i += 1, b']' => { self.i += 1; return Some(JVal::Arr(out)); } _ => return None }
        }
    }
    fn parse_obj(&mut self) -> Option<JVal> {
        self.i += 1;
        let mut out = Vec::new();
        self.ws();
        if self.peek() == Some(b'}') { self.i += 1; return Some(JVal::Obj(out)); }
        loop {
            self.ws();
            let k = self.parse_str()?;
            self.ws();
            if self.peek()? != b':' { return None; }
            self.i += 1;
            let v = self.parse_val()?;
            out.push((k, v));
            self.ws();
            match self.peek()? { b',' => self.i += 1, b'}' => { self.i += 1; return Some(JVal::Obj(out)); } _ => return None }
        }
    }
}

pub fn parse_json(raw: &str) -> Option<JVal> {
    JParser { b: raw.as_bytes(), i: 0 }.parse_val()
}

pub fn read_message<R: BufRead>(reader: &mut R) -> Option<String> {
    let mut content_len: Option<usize> = None;
    loop {
        let mut line = String::new();
        if reader.read_line(&mut line).ok()? == 0 { return None; }
        let trimmed = line.trim();
        if trimmed.is_empty() { break; }
        if let Some((k, v)) = trimmed.split_once(':') {
            if k.trim().eq_ignore_ascii_case("Content-Length") {
                content_len = v.trim().parse::<usize>().ok();
            }
        }
    }
    let len = content_len?;
    let mut buf = vec![0u8; len];
    reader.read_exact(&mut buf).ok()?;
    String::from_utf8(buf).ok()
}

pub fn write_message<W: Write>(writer: &mut W, payload: &str) -> std::io::Result<()> {
    write!(writer, "Content-Length: {}\r\n\r\n{}", payload.len(), payload)?;
    writer.flush()
}

fn pct_decode(s: &str) -> String {
    let bytes = s.as_bytes();
    let mut out = Vec::with_capacity(bytes.len());
    let mut i = 0;
    while i < bytes.len() {
        if bytes[i] == b'%' && i + 2 < bytes.len() {
            if let Ok(hex) = std::str::from_utf8(&bytes[i + 1..i + 3]) {
                if let Ok(v) = u8::from_str_radix(hex, 16) { out.push(v); i += 3; continue; }
            }
        }
        out.push(bytes[i]);
        i += 1;
    }
    String::from_utf8_lossy(&out).into_owned()
}

fn uri_to_path(uri: &str) -> Option<PathBuf> {
    let rest = uri.strip_prefix("file://")?;
    let dec = pct_decode(rest);
    #[cfg(windows)]
    let clean = dec.strip_prefix('/').filter(|s| s.as_bytes().get(1) == Some(&b':')).unwrap_or(&dec);
    #[cfg(not(windows))]
    let clean = dec.as_str();
    Some(PathBuf::from(clean))
}

#[derive(Clone, Debug)]
struct DocSym { name: String, kind: i64, line: usize, detail: String }

fn scan_symbols(text: &str) -> Vec<DocSym> {
    let mut out = Vec::new();
    for (idx, raw) in text.replace("\r\n", "\n").split('\n').enumerate() {
        let t = raw.trim();
        let after = |kw: &str| -> Option<String> {
            let rest = t.strip_prefix("pub ").unwrap_or(t).strip_prefix(kw)?;
            let name: String = rest.trim_start().chars().take_while(|c| c.is_alphanumeric() || *c == '_').collect();
            if name.is_empty() { None } else { Some(name) }
        };
        if let Some(n) = after("fn ") {
            out.push(DocSym { name: n, kind: 12, line: idx, detail: t.to_string() });
        } else if let Some(n) = after("model ").or_else(|| after("struct ")) {
            out.push(DocSym { name: n, kind: 23, line: idx, detail: t.to_string() });
        } else if let Some(n) = after("choice ").or_else(|| after("enum ")) {
            out.push(DocSym { name: n, kind: 10, line: idx, detail: t.to_string() });
        } else if let Some(rest) = t.strip_prefix("test ") {
            let nm = rest.trim_end_matches('{').trim().trim_matches('"');
            if !nm.is_empty() {
                out.push(DocSym { name: format!("test: {nm}"), kind: 12, line: idx, detail: t.to_string() });
            }
        } else if !raw.starts_with(' ') && !raw.starts_with('\t') {
            if let Some((lhs, _)) = t.split_once('=') {
                let name = lhs.trim().trim_start_matches("let ").trim();
                if !name.is_empty()
                    && !name.contains(' ')
                    && name.chars().all(|c| c.is_alphanumeric() || c == '_')
                    && !t.contains("==")
                {
                    out.push(DocSym { name: name.to_string(), kind: 13, line: idx, detail: t.to_string() });
                }
            }
        }
    }
    out
}

fn word_context(text: &str, line: usize, col: usize) -> (String, String) {
    let norm = text.replace("\r\n", "\n");
    let Some(ln) = norm.split('\n').nth(line) else { return (String::new(), String::new()); };
    let mut byte_pos = ln.len();
    for (ci, (bi, _)) in ln.char_indices().enumerate() {
        if ci == col { byte_pos = bi; break; }
    }
    let is_id = |c: char| c.is_alphanumeric() || c == '_';
    let mut start = byte_pos;
    while start > 0 {
        let prev = ln[..start].chars().next_back().unwrap();
        if is_id(prev) { start -= prev.len_utf8(); } else { break; }
    }
    let mut end = byte_pos;
    while end < ln.len() {
        let next = ln[end..].chars().next().unwrap();
        if is_id(next) { end += next.len_utf8(); } else { break; }
    }
    (ln[..start].to_string(), ln[start..end].to_string())
}

fn hover_doc(word: &str, syms: &[DocSym]) -> Option<String> {
    let builtin = match word {
        "tbl" => Some("`tbl.col`, `tbl.nums`, `tbl.filter`, `tbl.sum`, `tbl.avg`, `tbl.count_by` - Native DataFrame/Table analytics on CSV rows."),
        "sec" => Some("`sec.sha256(s)`, `sec.b64e(s)`, `sec.b64d(s)`, `sec.uuid()` - Native cryptography, Base64 & UUID v4."),
        "time" => Some("`time.now()`, `time.sleep(ms)` - Unix epoch milliseconds & thread sleep."),
        "sys" => Some("`sys.env(k)`, `sys.cwd()`, `sys.exec(cmd)` - Environment & shell automation."),
        "viz" => Some("`viz.bar(path, title, labels, vals)`, `viz.line(path, title, vals)` - Zero-dependency dark-mode SVG charts."),
        "fs" => Some("`fs.exists(p)`, `fs.mkdir(p)`, `fs.rm(p)`, `fs.ls(dir)` - Filesystem & directory operations."),
        "net" => Some("`net.get(url)`, `net.post(url, body)`, `net.ping(host, port)` - Native HTTP/1.1 & TCP networking."),
        "kv" => Some("`kv.set(db, k, v)`, `kv.get(db, k)`, `kv.del(db, k)`, `kv.keys(db)` - Persistent zero-dep key-value store."),
        "zip" => Some("`zip.pack(text)`, `zip.unpack(packed)` - Native lossless LZ77 compression."),
        "stat" => Some("`stat.median(v)`, `stat.std(v)`, `stat.corr(a, b)`, `stat.pct(v, p)`, `stat.fft_mag(v)` - Statistics & spectral FFT."),
        "task" => Some("`task.cores()`, `task.psum(v)`, `task.pdot(a, b)` - Multi-core parallel compute."),
        "say" => Some("`say <expr>` — Print any RUNEX value with `{expr}` interpolation."),
        "fn" => Some("`fn name(a, b) = expr` or `fn name(a: int) -> int { ... }` — Define a native compiled function."),
        "for" => Some("`for i 1..=10M { ... }` or `for x in list { ... }` — Zero-cost native loop."),
        "rep" => Some("`rep N { ... }` — Repeat a block N times."),
        "par" => Some("`par item in items { ... }` — Run iterations in parallel across OS threads (no GIL)."),
        "go" => Some("`go { ... }` — Spawn a background OS thread."),
        "model" => Some("`model Name { field: type }` — Auto-derives `Debug`, `Clone`, `PartialEq`, `NxShow`, and `Name::new(...)`."),
        "on" => Some("`on Model { fn method(self) { ... } }` — Attach methods to a `model` or `choice`."),
        "choice" => Some("`choice Name { A, B(text) }` — Algebraic enum type for `match` pattern matching."),
        "match" => Some("`match val { case ... => ..., default => ... }` — Exhaustive pattern matching."),
        "import" => Some("`import \"file.rx\"` — Include another RUNEX module with exact error line mapping."),
        "bench" => Some("`bench \"label\" { ... }` — Measure exact millisecond execution speed."),
        "test" => Some("`test \"name\" { assert ... }` — Built-in unit test block (`runex test`)."),
        "watch" => Some("`watch expr` — Trace live values in RUNEX Studio Debugger or stdout."),
        "io" => Some("`io.r(path)`, `io.w(path, data)`, `io.a(path, data)` — Compact file I/O."),
        "json" => Some("`json.p(str)`, `json.from(val)` — Zero-dependency JSON parser and serializer."),
        "csv" => Some("`csv.p(str)`, `csv.r(path)`, `csv.w(path, rows)` — Zero-dependency CSV engine."),
        "vec" => Some("`vec.dot`, `vec.add`, `vec.sub`, `vec.scale`, `vec.sum`, `vec.mean`, `vec.norm`, `vec.range`, `vec.ones`, `vec.zeros` — Native numeric vector math."),
        "pat" => Some("`pat.match(s, glob)`, `pat.nums(s)`, `pat.sub(s, from, to)` — Fast pattern matching and number extraction."),
        "db" => Some("`db.open(path)` — Embedded persistent key-value/table database (`.set`, `.get`, `.has`, `.find`, `.count`, `.tables`)."),
        "ui" => Some("`ui.window(title, w, h, body)`, `ui.alert(title, msg)`, `ui.confirm(title, msg)` — Native OS GUI windows."),
        "http" => Some("`http.get(url)`, `http.post(url, json)`, `http.serve(port, routes)` — Native HTTP client & concurrent server."),
        "bytes" => Some("`bytes.read`, `bytes.write`, `bytes.hex`, `bytes.hash` — Binary file & FNV-1a hashing helpers."),
        "mat" => Some("`mat.zeros`, `mat.ones`, `mat.eye`, `mat.mul`, `mat.t`, `mat.add`, `mat.scale`, `mat.shape` — Native matrix algebra."),
        "ai" => Some("`ai.linear`, `ai.relu`, `ai.sigmoid`, `ai.softmax`, `ai.cosine`, `ai.argmax`, `ai.mse` — Native neural & embedding primitives."),
        _ => None,
    };
    if let Some(d) = builtin { return Some(d.to_string()); }
    syms.iter().find(|s| s.name == word).map(|s| format!("```runex\n{}\n```\nDefined on line {}", s.detail, s.line + 1))
}

fn completion_items(before: &str, syms: &[DocSym]) -> Vec<JVal> {
    let mk = |label: &str, kind: i64, detail: &str| {
        jobj(vec![("label", jstr(label)), ("kind", ji(kind)), ("detail", jstr(detail))])
    };
    let bt = before.trim_end();
    if let Some(mod_name) = bt.strip_suffix('.') {
        let m: String = mod_name.chars().rev().take_while(|c| c.is_alphanumeric() || *c == '_').collect::<String>().chars().rev().collect();
        let list: &[(&str, &str)] = match m.as_str() {
            "io" => &[("r", "io.r(path) -> text"), ("w", "io.w(path, data) -> bool"), ("a", "io.a(path, data) -> bool")],
            "json" => &[("p", "json.p(raw) -> NxJsonVal"), ("parse", "json.parse(raw)"), ("from", "json.from(val) -> text")],
            "csv" => &[("p", "csv.p(raw) -> Vec<Vec<String>>"), ("r", "csv.r(path)"), ("w", "csv.w(path, rows)")],
            "vec" => &[
                ("dot", "vec.dot(a, b) -> f64"), ("add", "vec.add(a, b)"), ("sub", "vec.sub(a, b)"),
                ("scale", "vec.scale(v, factor)"), ("sum", "vec.sum(v)"), ("mean", "vec.mean(v)"),
                ("norm", "vec.norm(v)"), ("range", "vec.range(start, end)"), ("ones", "vec.ones(n)"), ("zeros", "vec.zeros(n)"),
            ],
            "pat" => &[("match", "pat.match(text, glob)"), ("nums", "pat.nums(text) -> Vec<f64>"), ("sub", "pat.sub(text, from, to)")],
            "db" => &[("open", "db.open(path) -> NxDb")],
            "ui" => &[("window", "ui.window(title, w, h, body)"), ("alert", "ui.alert(title, msg)"), ("confirm", "ui.confirm(title, msg)")],
            "http" => &[("get", "http.get(url)"), ("post", "http.post(url, body)"), ("serve", "http.serve(port, routes)")],
            "bytes" => &[("read", "bytes.read(path)"), ("write", "bytes.write(path, data)"), ("hex", "bytes.hex(data)"), ("hash", "bytes.hash(data)")],
            "mat" => &[("zeros", "mat.zeros(r, c)"), ("ones", "mat.ones(r, c)"), ("eye", "mat.eye(n)"), ("mul", "mat.mul(a, b)"), ("pmul", "mat.pmul(a, b) - multi-core"), ("t", "mat.t(a)"), ("add", "mat.add(a, b)"), ("scale", "mat.scale(a, s)"), ("shape", "mat.shape(a)")],
            "ai" => &[("linear", "ai.linear(x, weights, bias)"), ("fit_linear", "ai.fit_linear(xs, ys, lr, epochs)"), ("predict_linear", "ai.predict_linear(x, weights)"), ("knn", "ai.knn(query, corpus, k)"), ("mlp_train", "ai.mlp_train(xs, ys, hidden, lr, epochs)"), ("mlp_predict", "ai.mlp_predict(x, model)"), ("kmeans", "ai.kmeans(points, k, iters)"), ("fit", "ai.fit(xs, ys) - smart defaults"), ("pred", "ai.pred(x, model)"), ("cluster", "ai.cluster(points, k)"), ("zscore", "ai.zscore(v)"), ("relu", "ai.relu(v)"), ("sigmoid", "ai.sigmoid(v)"), ("softmax", "ai.softmax(v)"), ("cosine", "ai.cosine(a, b)"), ("argmax", "ai.argmax(v)"), ("mse", "ai.mse(pred, target)")],
            "tbl" => &[("col", "tbl.col(rows, col_name)"), ("nums", "tbl.nums(rows, col_name)"), ("filter", "tbl.filter(rows, col_name, val)"), ("sum", "tbl.sum(rows, col_name)"), ("avg", "tbl.avg(rows, col_name)"), ("count_by", "tbl.count_by(rows, col_name)"), ("sort", "tbl.sort(rows, col_name, desc)"), ("join", "tbl.join(left, right, key_col)"), ("csv", "tbl.csv(rows) -> csv_text"), ("top", "tbl.top(rows, col_name, n)")],
            "sec" => &[("sha256", "sec.sha256(text) -> hex"), ("b64e", "sec.b64e(text) -> base64"), ("b64d", "sec.b64d(b64) -> text"), ("uuid", "sec.uuid() -> uuid-v4"), ("hmac", "sec.hmac(key, msg) -> hex"), ("rand_hex", "sec.rand_hex(bytes) -> hex")],
            "time" => &[("now", "time.now() -> epoch_ms"), ("sleep", "time.sleep(ms)")],
            "sys" => &[("env", "sys.env(key) -> text"), ("cwd", "sys.cwd() -> path"), ("exec", "sys.exec(cmd) -> stdout")],
            "viz" => &[("bar", "viz.bar(path, title, labels, values)"), ("line", "viz.line(path, title, values)"), ("report", "viz.report(path, title, labels, values) -> html")],
            "fs" => &[("exists", "fs.exists(path) -> bool"), ("mkdir", "fs.mkdir(path) -> bool"), ("rm", "fs.rm(path) -> bool"), ("ls", "fs.ls(dir) -> list<text>")],
            "net" => &[("get", "net.get(url) -> body"), ("post", "net.post(url, body) -> body"), ("ping", "net.ping(host, port) -> ms")],
            "kv" => &[("set", "kv.set(db, key, val) -> bool"), ("get", "kv.get(db, key) -> text"), ("del", "kv.del(db, key) -> bool"), ("keys", "kv.keys(db) -> list<text>")],
            "zip" => &[("pack", "zip.pack(text) -> packed_b64"), ("unpack", "zip.unpack(packed_b64) -> text")],
            "stat" => &[("median", "stat.median(v) -> float"), ("std", "stat.std(v) -> float"), ("corr", "stat.corr(a, b) -> float"), ("pct", "stat.pct(v, p) -> float"), ("fft_mag", "stat.fft_mag(v) -> list<float>")],
            "task" => &[("cores", "task.cores() -> int"), ("psum", "task.psum(v) -> float"), ("pdot", "task.pdot(a, b) -> float")],
            _ => &[],
        };
        if !list.is_empty() {
            return list.iter().map(|(l, d)| mk(l, 2, d)).collect();
        }
    }
    if bt.ends_with("|>") {
        return [
            ("where", "Filter elements: |> where x > 10"),
            ("map", "Transform elements: |> map x * 2"),
            ("sort", "Sort ascending"),
            ("rev", "Reverse order"),
            ("avg", "Numeric average"),
            ("sum", "Total sum"),
            ("min", "Minimum element"),
            ("max", "Maximum element"),
            ("len", "Element count"),
            ("json", "Serialize to JSON"),
            ("vsum", "Float vector sum"),
            ("vmean", "Float vector mean"),
            ("vnorm", "L2 Euclidean norm"), ("relu", "ReLU activation"), ("sigmoid", "Sigmoid activation"), ("softmax", "Softmax probabilities"), ("argmax", "Index of maximum value"), ("zscore", "Standardize vector"),
        ].iter().map(|(l, d)| mk(l, 3, d)).collect();
    }
    let mut items: Vec<JVal> = [
        ("say", 14, "Print with interpolation"), ("fn", 14, "Define function"), ("for", 14, "Loop range or list"),
        ("rep", 14, "Repeat N times"), ("par", 14, "Multi-core parallel loop"), ("go", 14, "Background thread"),
        ("model", 14, "Data model struct"), ("on", 14, "Attach methods"), ("choice", 14, "Algebraic enum"),
        ("match", 14, "Pattern match"), ("case", 14, "Match arm"), ("default", 14, "Match fallback"),
        ("if", 14, "Conditional"), ("else", 14, "Else branch"), ("try", 14, "Safe error capture"),
        ("catch", 14, "Handle error"), ("import", 14, "Import .rx file"), ("bench", 14, "Benchmark block"),
        ("test", 14, "Unit test block"), ("assert", 14, "Test assertion"), ("watch", 14, "Debug trace"),
        ("io", 9, "Compact file I/O"), ("json", 9, "JSON parser/encoder"), ("csv", 9, "CSV reader/writer"),
        ("vec", 9, "Vector math"), ("pat", 9, "Pattern & number extraction"), ("db", 9, "Persistent database"),
        ("ui", 9, "Native OS windows"), ("http", 9, "HTTP client/server"), ("bytes", 9, "Binary/hash helpers"), ("mat", 9, "Native matrix engine"), ("ai", 9, "Native AI/neural primitives"), ("tbl", 9, "Native DataFrame/Table engine"), ("sec", 9, "SHA-256, Base64 & UUID"), ("time", 9, "Clock & sleep"), ("sys", 9, "Env & shell exec"), ("viz", 9, "Native SVG chart engine"), ("fs", 9, "Filesystem & directory ops"), ("net", 9, "Native HTTP/TCP client"), ("kv", 9, "Persistent key-value DB"), ("zip", 9, "Lossless LZ77 compression"), ("stat", 9, "Statistics & FFT"), ("task", 9, "Multi-core parallel compute"),
    ].iter().map(|(l, k, d)| mk(l, *k, d)).collect();
    for s in syms {
        items.push(mk(&s.name, if s.kind == 12 { 3 } else { 6 }, &s.detail));
    }
    items
}

fn parse_col_prefix(msg: &str) -> i64 {
    if let Some(rest) = msg.strip_prefix("col ") {
        if let Some((num, _)) = rest.split_once(':') {
            if let Ok(c) = num.trim().parse::<i64>() { return (c - 1).max(0); }
        }
    }
    0
}

#[derive(Default)]
pub struct LspServer {
    docs: HashMap<String, String>,
    shutdown_requested: bool,
}

impl LspServer {
    pub fn new() -> Self { Self::default() }

    fn diagnostics_notification(&self, uri: &str, text: &str) -> JVal {
        let res = match uri_to_path(uri).filter(|p| p.exists()) {
            Some(p) => transpile_file(&p, text),
            None => transpile_nx(text),
        };
        let diags: Vec<JVal> = res.errors.into_iter().map(|e| {
            let ln = e.line.saturating_sub(1) as i64;
            let col = parse_col_prefix(&e.message);
            jobj(vec![
                ("range", jobj(vec![
                    ("start", jobj(vec![("line", ji(ln)), ("character", ji(col))])),
                    ("end", jobj(vec![("line", ji(ln)), ("character", ji(col + 12))])),
                ])),
                ("severity", ji(1)),
                ("source", jstr("runex-lsp")),
                ("message", jstr(e.message)),
            ])
        }).collect();
        jobj(vec![
            ("jsonrpc", jstr("2.0")),
            ("method", jstr("textDocument/publishDiagnostics")),
            ("params", jobj(vec![("uri", jstr(uri)), ("diagnostics", JVal::Arr(diags))])),
        ])
    }

    pub fn handle_message(&mut self, msg: &JVal) -> (Vec<JVal>, bool) {
        let method = msg.get("method").and_then(JVal::as_str).unwrap_or("");
        let id = msg.get("id").cloned();
        let params = msg.get("params");
        let reply = |id_val: JVal, result: JVal| {
            jobj(vec![("jsonrpc", jstr("2.0")), ("id", id_val), ("result", result)])
        };

        match method {
            "initialize" => {
                let caps = jobj(vec![
                    ("textDocumentSync", ji(1)),
                    ("hoverProvider", JVal::Bool(true)),
                    ("definitionProvider", JVal::Bool(true)),
                    ("documentSymbolProvider", JVal::Bool(true)),
                    ("documentFormattingProvider", JVal::Bool(true)),
                    ("completionProvider", jobj(vec![
                        ("triggerCharacters", JVal::Arr(vec![jstr("."), jstr(">")])),
                    ])),
                ]);
                let res = jobj(vec![
                    ("capabilities", caps),
                    ("serverInfo", jobj(vec![("name", jstr("runex-lsp")), ("version", jstr(env!("CARGO_PKG_VERSION")))])),
                ]);
                (id.map(|i| vec![reply(i, res)]).unwrap_or_default(), false)
            }
            "shutdown" => {
                self.shutdown_requested = true;
                (id.map(|i| vec![reply(i, JVal::Null)]).unwrap_or_default(), false)
            }
            "exit" => (Vec::new(), true),
            "textDocument/didOpen" => {
                if let Some(td) = params.and_then(|p| p.get("textDocument")) {
                    if let (Some(uri), Some(text)) = (td.get("uri").and_then(JVal::as_str), td.get("text").and_then(JVal::as_str)) {
                        self.docs.insert(uri.to_string(), text.to_string());
                        return (vec![self.diagnostics_notification(uri, text)], false);
                    }
                }
                (Vec::new(), false)
            }
            "textDocument/didChange" => {
                let uri = params.and_then(|p| p.get("textDocument")).and_then(|t| t.get("uri")).and_then(JVal::as_str);
                let text = params.and_then(|p| p.get("contentChanges")).and_then(|c| match c {
                    JVal::Arr(v) => v.last().and_then(|x| x.get("text")).and_then(JVal::as_str),
                    _ => None,
                });
                if let (Some(u), Some(t)) = (uri, text) {
                    self.docs.insert(u.to_string(), t.to_string());
                    return (vec![self.diagnostics_notification(u, t)], false);
                }
                (Vec::new(), false)
            }
            "textDocument/didClose" => {
                if let Some(u) = params.and_then(|p| p.get("textDocument")).and_then(|t| t.get("uri")).and_then(JVal::as_str) {
                    self.docs.remove(u);
                }
                (Vec::new(), false)
            }
            "textDocument/hover" => {
                let Some(id_val) = id else { return (Vec::new(), false); };
                let uri = params.and_then(|p| p.get("textDocument")).and_then(|t| t.get("uri")).and_then(JVal::as_str);
                let line = params.and_then(|p| p.get("position")).and_then(|pos| pos.get("line")).and_then(JVal::as_i64).unwrap_or(0) as usize;
                let col = params.and_then(|p| p.get("position")).and_then(|pos| pos.get("character")).and_then(JVal::as_i64).unwrap_or(0) as usize;
                let res = uri.and_then(|u| self.docs.get(u)).and_then(|txt| {
                    let (_, word) = word_context(txt, line, col);
                    let syms = scan_symbols(txt);
                    let report = crate::compiler::analyze(txt);
                    let mut md = hover_doc(&word, &syms);
                    if let Some(inf) = report.symbol(&word) {
                        let extra = format!("\n\nInferred type: `{}` | borrow: `{}`", inf.ty, inf.borrow);
                        md = Some(match md {
                            Some(base) => format!("{base}{extra}"),
                            None => format!("`{}`: `{}` ({})", inf.name, inf.ty, inf.borrow),
                        });
                    }
                    md.map(|m| jobj(vec![
                        ("contents", jobj(vec![("kind", jstr("markdown")), ("value", jstr(m))])),
                    ]))
                }).unwrap_or(JVal::Null);
                (vec![reply(id_val, res)], false)
            }
            "textDocument/completion" => {
                let Some(id_val) = id else { return (Vec::new(), false); };
                let uri = params.and_then(|p| p.get("textDocument")).and_then(|t| t.get("uri")).and_then(JVal::as_str);
                let line = params.and_then(|p| p.get("position")).and_then(|pos| pos.get("line")).and_then(JVal::as_i64).unwrap_or(0) as usize;
                let col = params.and_then(|p| p.get("position")).and_then(|pos| pos.get("character")).and_then(JVal::as_i64).unwrap_or(0) as usize;
                let items = uri.and_then(|u| self.docs.get(u)).map(|txt| {
                    let (before, _) = word_context(txt, line, col);
                    let syms = scan_symbols(txt);
                    completion_items(&before, &syms)
                }).unwrap_or_default();
                (vec![reply(id_val, JVal::Arr(items))], false)
            }
            "textDocument/definition" => {
                let Some(id_val) = id else { return (Vec::new(), false); };
                let uri = params.and_then(|p| p.get("textDocument")).and_then(|t| t.get("uri")).and_then(JVal::as_str);
                let line = params.and_then(|p| p.get("position")).and_then(|pos| pos.get("line")).and_then(JVal::as_i64).unwrap_or(0) as usize;
                let col = params.and_then(|p| p.get("position")).and_then(|pos| pos.get("character")).and_then(JVal::as_i64).unwrap_or(0) as usize;
                let res = uri.and_then(|u| self.docs.get(u).map(|txt| (u, txt))).and_then(|(u, txt)| {
                    let (_, word) = word_context(txt, line, col);
                    let syms = scan_symbols(txt);
                    syms.into_iter().find(|s| s.name == word).map(|s| {
                        let ln = s.line as i64;
                        jobj(vec![
                            ("uri", jstr(u)),
                            ("range", jobj(vec![
                                ("start", jobj(vec![("line", ji(ln)), ("character", ji(0))])),
                                ("end", jobj(vec![("line", ji(ln)), ("character", ji(s.name.len() as i64))])),
                            ])),
                        ])
                    })
                }).unwrap_or(JVal::Null);
                (vec![reply(id_val, res)], false)
            }
            "textDocument/documentSymbol" => {
                let Some(id_val) = id else { return (Vec::new(), false); };
                let uri = params.and_then(|p| p.get("textDocument")).and_then(|t| t.get("uri")).and_then(JVal::as_str);
                let syms: Vec<JVal> = uri.and_then(|u| self.docs.get(u)).map(|txt| {
                    scan_symbols(txt).into_iter().map(|s| {
                        let ln = s.line as i64;
                        let r = jobj(vec![
                            ("start", jobj(vec![("line", ji(ln)), ("character", ji(0))])),
                            ("end", jobj(vec![("line", ji(ln)), ("character", ji(s.detail.len() as i64))])),
                        ]);
                        jobj(vec![("name", jstr(s.name)), ("kind", ji(s.kind)), ("range", r.clone()), ("selectionRange", r)])
                    }).collect()
                }).unwrap_or_default();
                (vec![reply(id_val, JVal::Arr(syms))], false)
            }
            "textDocument/formatting" => {
                let Some(id_val) = id else { return (Vec::new(), false); };
                let uri = params.and_then(|p| p.get("textDocument")).and_then(|t| t.get("uri")).and_then(JVal::as_str);
                let edits = uri.and_then(|u| self.docs.get(u)).map(|txt| {
                    let formatted = format_rx(txt);
                    let line_count = txt.split('\n').count() as i64;
                    vec![jobj(vec![
                        ("range", jobj(vec![
                            ("start", jobj(vec![("line", ji(0)), ("character", ji(0))])),
                            ("end", jobj(vec![("line", ji(line_count + 1)), ("character", ji(0))])),
                        ])),
                        ("newText", jstr(formatted)),
                    ])]
                }).unwrap_or_default();
                (vec![reply(id_val, JVal::Arr(edits))], false)
            }
            _ => (id.map(|i| vec![reply(i, JVal::Null)]).unwrap_or_default(), false),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn lsp_initialize_diagnostics_completion_hover_def_and_fmt() {
        let mut srv = LspServer::new();
        let (out, exit) = srv.handle_message(&parse_json(r#"{"jsonrpc":"2.0","id":1,"method":"initialize","params":{}}"#).unwrap());
        assert!(!exit && out[0].to_json().contains("\"hoverProvider\":true"));

        let (diag_out, _) = srv.handle_message(&parse_json(r#"{"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":"file:///bad.rx","text":"x = [1, 2)\n"}}}"#).unwrap());
        assert!(diag_out[0].to_json().contains("Mismatched delimiter"));

        let src = "fn sq(x) = x * x\na = vec.\nb = a |>\nsay sq(9)\n";
        let open = jobj(vec![
            ("jsonrpc", jstr("2.0")),
            ("method", jstr("textDocument/didOpen")),
            ("params", jobj(vec![("textDocument", jobj(vec![("uri", jstr("file:///ok.rx")), ("text", jstr(src))]))])),
        ]);
        let _ = srv.handle_message(&open);

        let comp_dot = parse_json(r#"{"jsonrpc":"2.0","id":2,"method":"textDocument/completion","params":{"textDocument":{"uri":"file:///ok.rx"},"position":{"line":1,"character":8}}}"#).unwrap();
        assert!(srv.handle_message(&comp_dot).0[0].to_json().contains("\"dot\""));

        let comp_pipe = parse_json(r#"{"jsonrpc":"2.0","id":3,"method":"textDocument/completion","params":{"textDocument":{"uri":"file:///ok.rx"},"position":{"line":2,"character":8}}}"#).unwrap();
        assert!(srv.handle_message(&comp_pipe).0[0].to_json().contains("\"vmean\""));

        let hover = parse_json(r#"{"jsonrpc":"2.0","id":4,"method":"textDocument/hover","params":{"textDocument":{"uri":"file:///ok.rx"},"position":{"line":3,"character":5}}}"#).unwrap();
        assert!(srv.handle_message(&hover).0[0].to_json().contains("fn sq(x) = x * x"));

        let def = parse_json(r#"{"jsonrpc":"2.0","id":5,"method":"textDocument/definition","params":{"textDocument":{"uri":"file:///ok.rx"},"position":{"line":3,"character":5}}}"#).unwrap();
        assert!(srv.handle_message(&def).0[0].to_json().contains("\"line\":0"));
    }

    #[test]
    fn lsp_stdio_framing_roundtrip() {
        let mut buf = Vec::new();
        write_message(&mut buf, "{\"ok\":true}").unwrap();
        let mut cur = std::io::Cursor::new(buf);
        assert_eq!(read_message(&mut cur).as_deref(), Some("{\"ok\":true}"));
    }
}