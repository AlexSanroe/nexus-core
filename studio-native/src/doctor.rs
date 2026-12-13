//! Plain-English Rust error doctor.
//!
//! RUNEX Studio compiles RUNEX to Rust, so every diagnostic needs translating
//! twice: Rust jargon into human language, and generated-Rust line numbers back
//! to the `.rx` source line the person actually wrote. This module does both.

use crate::transpiler::LineMap;
use serde_json::Value;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Severity {
    Error,
    Warning,
    Note,
    Help,
}

impl Severity {
    pub fn label(self) -> &'static str {
        match self {
            Severity::Error => "Error",
            Severity::Warning => "Warning",
            Severity::Note => "Note",
            Severity::Help => "Help",
        }
    }

    pub fn from_rustc(level: &str) -> Severity {
        match level {
            "error" | "error: internal compiler error" => Severity::Error,
            "warning" => Severity::Warning,
            "help" => Severity::Help,
            _ => Severity::Note,
        }
    }
}

/// One compiler diagnostic, normalised across `rustc --error-format=json` and
/// `cargo --message-format=json`.
#[derive(Clone, Debug, Default)]
pub struct Diagnostic {
    pub severity: Option<Severity>,
    pub code: Option<String>,
    pub message: String,
    pub file: Option<String>,
    pub line: Option<usize>,
    pub column: Option<usize>,
    pub end_line: Option<usize>,
    pub rendered: String,
    pub children: Vec<String>,
    pub suggestion: Option<String>,
}

impl Diagnostic {
    pub fn severity(&self) -> Severity {
        self.severity.unwrap_or(Severity::Note)
    }

    pub fn code_label(&self) -> String {
        self.code.clone().unwrap_or_default()
    }
}

/// A diagnostic after line mapping and explanation, ready for the UI.
#[derive(Clone, Debug, Default)]
pub struct DoctorEntry {
    pub severity: Option<Severity>,
    pub code: Option<String>,
    pub source_line: Option<String>,
    pub nx_line: Option<usize>,
    pub column: Option<usize>,
    pub title: String,
    pub body: String,
    pub fix: String,
    pub raw: String,
    pub file: Option<String>,
}

impl DoctorEntry {
    pub fn severity(&self) -> Severity {
        self.severity.unwrap_or(Severity::Note)
    }

    pub fn location(&self) -> String {
        match (&self.file, self.nx_line) {
            (Some(f), Some(l)) => {
                let name = f
                    .rsplit(['/', '\\'])
                    .next()
                    .unwrap_or(f.as_str());
                format!("{name}:{l}")
            }
            (Some(f), None) => f.clone(),
            (None, Some(l)) => format!("line {l}"),
            (None, None) => "unknown location".into(),
        }
    }
}

/// Full doctor result: entries plus the untouched compiler output for the
/// Output panel.
#[derive(Clone, Debug, Default)]
pub struct DoctorReport {
    pub entries: Vec<DoctorEntry>,
    pub raw: String,
}

impl DoctorReport {
    pub fn errors(&self) -> usize {
        self.entries
            .iter()
            .filter(|e| e.severity() == Severity::Error)
            .count()
    }

    pub fn warnings(&self) -> usize {
        self.entries
            .iter()
            .filter(|e| e.severity() == Severity::Warning)
            .count()
    }

    pub fn is_empty(&self) -> bool {
        self.entries.is_empty()
    }

    pub fn error_count(&self) -> usize {
        self.errors()
    }
}

/// Everything a person needs to understand and fix one compiler complaint.
#[derive(Clone, Debug, Default)]
pub struct Explanation {
    pub title: String,
    pub plain: String,
    pub fix: String,
}

/// Remove ANSI colour escapes from cargo/rustc output.
pub fn strip_ansi(input: &str) -> String {
    let mut out = String::with_capacity(input.len());
    let mut chars = input.chars().peekable();
    while let Some(c) = chars.next() {
        if c == '\u{1b}' {
            if chars.peek() == Some(&'[') {
                chars.next();
                while let Some(&n) = chars.peek() {
                    chars.next();
                    if n.is_ascii_alphabetic() {
                        break;
                    }
                }
            }
            continue;
        }
        out.push(c);
    }
    out
}

fn span_of(value: &Value) -> Option<(String, usize, usize, usize)> {
    let spans = value.get("spans")?.as_array()?;
    let mut best: Option<&Value> = None;
    for span in spans {
        let primary = span.get("is_primary").and_then(Value::as_bool).unwrap_or(false);
        if primary {
            best = Some(span);
            break;
        }
    }
    let span = best.or_else(|| spans.first())?;
    let file = span.get("file_name").and_then(Value::as_str)?;
    let line = span
        .get("line_start")
        .and_then(Value::as_u64)
        .unwrap_or(0) as usize;
    let column = span
        .get("column_start")
        .and_then(Value::as_u64)
        .unwrap_or(0) as usize;
    let end_line = span
        .get("line_end")
        .and_then(Value::as_u64)
        .unwrap_or(line as u64) as usize;
    Some((file.to_string(), line, column, end_line))
}

fn suggestion_of(value: &Value) -> Option<String> {
    for child in value.get("children")?.as_array()? {
        let msg = child.get("message").and_then(Value::as_str).unwrap_or("");
        if !msg.is_empty() {
            let level = child.get("level").and_then(Value::as_str).unwrap_or("");
            if level == "help" || level == "note" || level == "warning" {
                return Some(strip_ansi(msg));
            }
        }
        if let Some(grand) = child.get("children").and_then(Value::as_array) {
            for g in grand {
                if let Some(msg) = g.get("message").and_then(Value::as_str) {
                    if !msg.is_empty() {
                        return Some(strip_ansi(msg));
                    }
                }
            }
        }
    }
    None
}

/// Parse a single rustc/cargo JSON diagnostic object.
pub fn parse_diagnostic(value: &Value) -> Option<Diagnostic> {
    // Cargo wraps diagnostics as {"reason":"compiler-message","message":{...}},
    // while raw `rustc --error-format=json` puts the fields at the top level.
    let msg = if value.get("message").map(Value::is_object).unwrap_or(false) {
        value.get("message")?
    } else {
        value
    };
    let message = msg.get("message").and_then(Value::as_str)?.to_string();
    let level = msg.get("level").and_then(Value::as_str).unwrap_or("note");
    // Skip cargo's summary lines that carry a `message` key but no spans.
    if level == "failure-note" {
        return None;
    }
    let code = msg
        .get("code")
        .and_then(|c| c.get("code"))
        .and_then(Value::as_str)
        .map(str::to_string);
    let (file, line, column, end_line) = span_of(msg)
        .map(|(f, l, c, e)| (Some(f), Some(l), Some(c), Some(e)))
        .unwrap_or((None, None, None, None));
    let rendered = msg
        .get("rendered")
        .and_then(Value::as_str)
        .map(strip_ansi)
        .unwrap_or_default();
    let mut children = Vec::new();
    if let Some(list) = msg.get("children").and_then(Value::as_array) {
        for child in list {
            if let Some(m) = child.get("message").and_then(Value::as_str) {
                if !m.is_empty() {
                    children.push(strip_ansi(m));
                }
            }
        }
    }
    Some(Diagnostic {
        severity: Some(Severity::from_rustc(level)),
        code,
        message: strip_ansi(&message),
        file,
        line,
        column,
        end_line,
        rendered,
        children,
        suggestion: suggestion_of(msg),
    })
}

/// Parse a whole cargo/rustc JSON-lines stream. Unknown and summary lines are
/// ignored, so this can consume `cargo build --message-format=json` verbatim.
pub fn parse_stream(stream: &str) -> Vec<Diagnostic> {
    let mut out = Vec::new();
    for raw in stream.lines() {
        let line = raw.trim();
        if line.is_empty() {
            continue;
        }
        let json_start = line.find('{');
        let Some(start) = json_start else { continue };
        let Ok(value) = serde_json::from_str::<Value>(&line[start..]) else {
            continue;
        };
        let reason = value.get("reason").and_then(Value::as_str).unwrap_or("");
        let target = if reason == "compiler-message" {
            value.get("message").cloned().unwrap_or(Value::Null)
        } else if value.get("$message_type").is_some() || reason.is_empty() {
            value
        } else {
            continue;
        };
        if let Some(diag) = parse_diagnostic(&target) {
            out.push(diag);
        }
    }
    out
}

/// Parse compiler output that is a single JSON object (rustc with
/// `--error-format=json` emits pretty-printed multi-line objects).
pub fn parse_json_blob(text: &str) -> Vec<Diagnostic> {
    if let Ok(value) = serde_json::from_str::<Value>(text) {
        return parse_diagnostic(&value).into_iter().collect();
    }
    parse_stream(text)
}

/// Translate a Rust error code (and message keywords as fallback) into plain
/// language plus a concrete next step.
pub fn explain(code: Option<&str>, message: &str) -> Explanation {
    let lower = message.to_lowercase();
    let by_code = |title: &str, plain: &str, fix: &str| Explanation {
        title: title.to_string(),
        plain: plain.to_string(),
        fix: fix.to_string(),
    };
    match code.unwrap_or("") {
        "E0308" => return by_code(
            "A value has the wrong type",
            "You gave something of one type (for example text) where Rust needs another type (for example a whole number). RUNEX declarations are flexible, but operations still need compatible kinds.",
            "Check the highlighted value and the variable or parameter it is assigned to. Convert with `as int`, `as float`, `as text`, or change the declared type.",
        ),
        "E0425" => return by_code(
            "A name is not in scope",
            "The code uses a name that has not been declared here, or it was declared inside a different block.",
            "Fix the spelling, declare it with `let`, or move the declaration before this line. Top-level RUNEX statements run before `fn main`.",
        ),
        "E0412" | "E0433" => return by_code(
            "A type or module cannot be found",
            "Rust cannot resolve the type or module name you wrote.",
            "Check capitalisation and spelling, add the matching `use` line, or create the missing struct/enum. Crate names belong in `use crate name = \"version\"`.",
        ),
        "E0599" => return by_code(
            "That method does not exist on this value",
            "The method name is not available for the type on the left of the dot, or the trait that provides it is not imported.",
            "Check the method name, confirm the value's real type, and import the trait if the method comes from a crate.",
        ),
        "E0601" | "E0602" => return by_code(
            "Program entry point problem",
            "Rust needs exactly one `fn main()` entry point. RUNEX Studio generates one automatically unless you declared your own.",
            "Remove duplicate `fn main` definitions, or keep top-level RUNEX statements instead of a manual main.",
        ),
        "E0382" => return by_code(
            "A value was used after being moved",
            "This value was handed to a function or another variable, which transfers ownership. The original name can no longer be used.",
            "Pass a reference with `&value`, clone it with `value.clone()`, or restructure the code so it is only moved once.",
        ),
        "E0502" | "E0503" | "E0505" | "E0499" => return by_code(
            "Conflicting borrows",
            "One part of the code is changing a value while another part is still reading it. Rust blocks this to prevent data races and stale reads.",
            "Finish the read before mutating, take a copy of the needed value, or narrow the borrow to a smaller block.",
        ),
        "E0061" => return by_code(
            "Wrong number of arguments",
            "The function or constructor expects a different number of values than you passed.",
            "Match the function signature exactly. Use the Outline panel (Ctrl+Shift+O) to inspect declared parameters.",
        ),
        "E0277" => return by_code(
            "A required capability (trait) is missing",
            "A value does not implement something the operation requires — for example, printing a custom type or comparing floats as map keys.",
            "Implement the named trait, use a supported type, or remove the unsupported operation.",
        ),
        "E0063" => return by_code(
            "A struct literal is missing a field",
            "The struct has fields that your literal does not set.",
            "Add every field, or use `..Default::default()` to fill the remainder.",
        ),
        "E0560" => return by_code(
            "A struct literal has an unknown field",
            "The field name is not part of that struct. This is nearly always a typo or an outdated struct definition.",
            "Compare with the struct declaration in the Outline panel and correct the field name.",
        ),
        "E0432" => return by_code(
            "An import could not be resolved",
            "The `use` path points at something that does not exist in the imported module or crate.",
            "Correct the path, or add the crate with the Crates manager. `use crate ...` declarations must appear at the top level.",
        ),
        "E0463" => return by_code(
            "A crate dependency is missing",
            "The code refers to an external crate that is not part of this build.",
            "Add the dependency with the Crates manager (or `use crate name = \"version\"` inside a .rx file) and build again.",
        ),
        "E0583" => return by_code(
            "A module file is missing",
            "`mod name;` expects a matching `name.rs` or `name/mod.rs` file next to the current source file.",
            "Create the module file, or declare the module inline with braces.",
        ),
        "E0106" => return by_code(
            "A lifetime is required",
            "A returned reference needs to declare how long it lives. This appears in raw Rust blocks and in functions returning borrowed text.",
            "Return an owned `String`/`Vec` instead, or add an explicit lifetime to the signature.",
        ),
        "E0658" => return by_code(
            "This feature is not stable in the installed Rust",
            "The compiler rejected nightly-only syntax. RUNEX Studio builds with the stable toolchain.",
            "Replace the feature with stable Rust, or remove the unstable attribute.",
        ),
        "E0507" => return by_code(
            "Cannot move out of a borrowed value",
            "The code tries to take ownership of data that is only borrowed, so the original owner would be left invalid.",
            "Clone the value or borrow it with `&` instead of moving it.",
        ),
        "E0596" => return by_code(
            "Value is not mutable",
            "The code tries to change a binding that was declared immutable (`let` without `mut`).",
            "Declare it with `let mut`, or inside RUNEX simply assign it — RUNEX auto-promotes assigned locals to `mut`.",
        ),
        "E0423" => return by_code(
            "A value is used as a function or type",
            "The name exists, but not in the form the code is using.",
            "Check whether you meant a function call `name(...)`, a struct literal, or a plain variable.",
        ),
        "E0434" => return by_code(
            "Invalid reference to an outer value",
            "A closure or nested function is trying to capture a variable in a way Rust does not allow here.",
            "Copy the value into a local before the closure, or pass it as a parameter.",
        ),
        "E0282" | "E0283" => return by_code(
            "Rust cannot infer the type",
            "There is not enough information to work out the exact type of an expression.",
            "Annotate the variable or collection explicitly, for example `let values: list<int> = []`.",
        ),
        "E0614" => return by_code(
            "Cannot dereference this value",
            "The `*` operator was applied to something that is not a reference or smart pointer.",
            "Remove the `*`, or change the value to the type you intended.",
        ),
        "E0303" | "E0301" | "E0302" => return by_code(
            "Unsupported pattern",
            "This pattern syntax is not valid in this position.",
            "Use a simple `match` arm, or rewrite the pattern following the compiler's note.",
        ),
        "E0431" => return by_code(
            "Invalid `self` import",
            "`use self::...` points at a module path that does not exist.",
            "Remove the import or correct the module path.",
        ),
        _ => {}
    }

    if lower.contains("mismatched types") || lower.contains("expected") && lower.contains("found") {
        return by_code(
            "Types do not match",
            "Two values that meet here are of different kinds. Rust will not convert between them silently.",
            "Convert explicitly with `as` or the matching constructor, then rebuild.",
        );
    }
    if lower.contains("cannot find value") || lower.contains("cannot find function") {
        return by_code(
            "A name is not defined here",
            "The compiler could not find a variable or function with this exact name.",
            "Correct the spelling, or define it before use.",
        );
    }
    if lower.contains("cannot find type") || lower.contains("cannot find module") {
        return by_code(
            "A type or module is not defined",
            "The compiler could not find this type or module name.",
            "Check the spelling and imports, then rebuild.",
        );
    }
    if lower.contains("unresolved import") {
        return by_code(
            "An import does not resolve",
            "One of the `use` lines points at something that is not available.",
            "Fix the import path or add the crate dependency.",
        );
    }
    if lower.contains("borrow") || lower.contains("borrowed") {
        return by_code(
            "Borrowing rule violation",
            "A value is being read and changed at the same time, or a reference outlives the data it points to.",
            "Shorten the borrow, copy the value, or restructure the change into its own block.",
        );
    }
    if lower.contains("unused") {
        return by_code(
            "Unused code",
            "Something is declared but never read. This is a warning, not a failure.",
            "Remove it, use it, or prefix the name with an underscore to record that it is intentionally unused.",
        );
    }
    if lower.contains("expected one of") || lower.contains("expected `;`") {
        return by_code(
            "Syntax is incomplete",
            "The parser reached the end of a statement or block before it was finished.",
            "Look for a missing closing bracket, brace, parenthesis, or semicolon in the generated Rust view.",
        );
    }
    if lower.contains("no method named") {
        return by_code(
            "Method not found",
            "The method name is not available on this value's type.",
            "Check the spelling and the value's type, then rebuild.",
        );
    }
    by_code(
        "Rust reported a problem",
        "The compiler rejected this line. Read the original message below; the generated Rust view shows exactly what the compiler saw.",
        "Fix the highlighted line, or switch the editor to `Real Rust` to inspect the generated code.",
    )
}

fn source_line_at(source: &str, line: usize) -> Option<String> {
    source
        .lines()
        .nth(line.saturating_sub(1))
        .map(|s| s.trim_end().to_string())
}

/// Convert diagnostics into UI-ready entries, mapping generated Rust lines back
/// to RUNEX source lines when a line map is available.
pub fn build_report(
    diagnostics: &[Diagnostic],
    raw: &str,
    line_map: Option<&LineMap>,
    source: &str,
) -> DoctorReport {
    let mut entries = Vec::new();
    for diag in diagnostics {
        let mapped = diag
            .line
            .and_then(|l| line_map.and_then(|m| m.nx_for_rust_nearest(l)));
        let nx_line = mapped.or_else(|| {
            if line_map.is_none() {
                diag.line
            } else {
                None
            }
        });
        let explanation = explain(diag.code.as_deref(), &diag.message);
        let source_line = nx_line.and_then(|l| source_line_at(source, l));
        let body = if diag.children.is_empty() {
            diag.message.clone()
        } else {
            format!("{}\n{}", diag.message, diag.children.join("\n"))
        };
        let fix = diag
            .suggestion
            .clone()
            .filter(|s| !s.is_empty())
            .unwrap_or_else(|| explanation.fix.clone());
        entries.push(DoctorEntry {
            severity: diag.severity,
            code: diag.code.clone(),
            source_line,
            nx_line,
            column: diag.column,
            title: explanation.title,
            body: format!("{}\n\n{}", explanation.plain, body),
            fix,
            raw: diag.rendered.clone(),
            file: diag.file.clone(),
        });
    }
    entries.sort_by_key(|e| {
        (
            e.severity() != Severity::Error,
            e.nx_line.unwrap_or(usize::MAX),
        )
    });
    DoctorReport {
        entries,
        raw: strip_ansi(raw),
    }
}

/// Convenience: full pipeline from raw compiler output to UI report.
pub fn diagnose_rust_output(
    raw: &str,
    line_map: Option<&LineMap>,
    nx_source: &str,
) -> DoctorReport {
    let diagnostics = parse_stream(raw);
    build_report(&diagnostics, raw, line_map, nx_source)
}

#[cfg(test)]
mod tests {
    use super::*;

    const SAMPLE: &str = r#"{"$message_type":"diagnostic","message":"mismatched types","code":{"code":"E0308","explanation":null},"level":"error","spans":[{"file_name":"src/main.rs","byte_start":210,"byte_end":215,"line_start":12,"line_end":12,"column_start":9,"column_end":14,"is_primary":true,"text":[{"text":"    let total = \"three\";","highlight_start":17,"highlight_end":24}]}],"children":[{"message":"expected `i64`, found `&str`","code":null,"level":"note","spans":[],"children":[],"rendered":null}],"rendered":"error[E0308]: mismatched types\n --> src/main.rs:12:9\n"}"#;

    #[test]
    fn parses_rustc_json_with_span_and_code() {
        let diags = parse_stream(SAMPLE);
        assert_eq!(diags.len(), 1);
        let d = &diags[0];
        assert_eq!(d.severity(), Severity::Error);
        assert_eq!(d.code.as_deref(), Some("E0308"));
        assert_eq!(d.line, Some(12));
        assert_eq!(d.column, Some(9));
        assert_eq!(d.file.as_deref(), Some("src/main.rs"));
        assert!(d.rendered.contains("mismatched types"));
    }

    #[test]
    fn parses_cargo_wrapped_stream_and_ignores_noise() {
        let stream = format!(
            "    Finished dev profile\n{{\"reason\":\"compiler-message\",\"package_id\":\"x\",\"message\":{}}}\n{{\"reason\":\"build-finished\",\"success\":false}}\n",
            SAMPLE
        );
        let diags = parse_stream(&stream);
        assert_eq!(diags.len(), 1);
        assert_eq!(diags[0].code.as_deref(), Some("E0308"));
    }

    #[test]
    fn strips_ansi_codes() {
        let painted = "\u{1b}[31;1merror\u{1b}[0m: \u{1b}[1mboom\u{1b}[0m";
        assert_eq!(strip_ansi(painted), "error: boom");
        assert_eq!(strip_ansi("plain"), "plain");
    }

    #[test]
    fn explains_common_errors_in_plain_english() {
        let e = explain(Some("E0308"), "mismatched types");
        assert!(e.title.to_lowercase().contains("type"));
        assert!(e.fix.contains("as int") || e.fix.contains("convert"));
        let e = explain(Some("E0425"), "cannot find value `x` in this scope");
        assert!(e.plain.to_lowercase().contains("name"));
        let e = explain(None, "cannot find value `counter` in this scope");
        assert!(e.title.to_lowercase().contains("name"));
        let e = explain(None, "unused variable: `tmp`");
        assert!(e.title.to_lowercase().contains("unused"));
    }

    #[test]
    fn maps_generated_line_back_to_runex() {
        let rx = "let name = \"Ada\"\nsay \"hello {name}\"\n";
        let t = crate::transpiler::transpile_nx(rx);
        let rust_line = t
            .rust_code
            .lines()
            .position(|l| l.contains("nx_say(&("))
            .unwrap()
            + 1;
        let stream = format!(
            "{{\"$message_type\":\"diagnostic\",\"message\":\"boom\",\"code\":{{\"code\":\"E0308\"}},\"level\":\"error\",\"spans\":[{{\"file_name\":\"main.rs\",\"line_start\":{},\"line_end\":{},\"column_start\":5,\"is_primary\":true}}],\"rendered\":\"boom\"}}",
            rust_line, rust_line
        );
        let report = diagnose_rust_output(&stream, Some(&t.line_map), rx);
        assert_eq!(report.entries.len(), 1);
        let entry = &report.entries[0];
        assert_eq!(entry.nx_line, Some(2));
        assert_eq!(
            entry.source_line.as_deref(),
            Some("say \"hello {name}\"")
        );
        assert!(entry.body.to_lowercase().contains("type"));
        assert_eq!(entry.location(), "main.rs:2");
    }

    #[test]
    fn warnings_sort_after_errors_and_report_counts() {
        let raw = r#"{"$message_type":"diagnostic","message":"unused variable: `x`","code":null,"level":"warning","spans":[],"rendered":"warning: unused"}
{"$message_type":"diagnostic","message":"mismatched types","code":{"code":"E0308"},"level":"error","spans":[],"rendered":"error"}
"#;
        let diagnostics = parse_stream(raw);
        assert_eq!(diagnostics.len(), 2);
        let report = build_report(&diagnostics, raw, None, "");
        assert_eq!(report.errors(), 1);
        assert_eq!(report.warnings(), 1);
        assert_eq!(report.entries[0].severity(), Severity::Error);
        assert_eq!(report.entries[1].severity(), Severity::Warning);
    }

    #[test]
    fn garbage_input_never_panics() {
        for text in ["", "not json", "{broken", "{\"reason\":\"compiler-message\"}", "{\"message\":5}"] {
            let _ = parse_stream(text);
            let _ = parse_json_blob(text);
            let _ = diagnose_rust_output(text, None, "");
        }
    }
}
