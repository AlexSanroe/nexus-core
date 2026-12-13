//! Symbol inspection for the Outline and Variables explorers.
//!
//! The scanner is deliberately dependency-free and character-based. It ignores
//! comments and string literals, tolerates incomplete source while typing, and
//! never slices on a non-UTF-8 boundary.

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum SymbolKind {
    Function,
    Struct,
    Enum,
    Trait,
    Impl,
    Module,
    Constant,
    Static,
    TypeAlias,
    Macro,
    Field,
    Variable,
}

impl SymbolKind {
    pub fn label(self) -> &'static str {
        match self {
            SymbolKind::Function => "fn",
            SymbolKind::Struct => "struct",
            SymbolKind::Enum => "enum",
            SymbolKind::Trait => "trait",
            SymbolKind::Impl => "impl",
            SymbolKind::Module => "mod",
            SymbolKind::Constant => "const",
            SymbolKind::Static => "static",
            SymbolKind::TypeAlias => "type",
            SymbolKind::Macro => "macro",
            SymbolKind::Field => "field",
            SymbolKind::Variable => "var",
        }
    }

    pub fn color_key(self) -> &'static str {
        match self {
            SymbolKind::Function => "function",
            SymbolKind::Struct | SymbolKind::Enum | SymbolKind::Trait | SymbolKind::TypeAlias => {
                "type"
            }
            SymbolKind::Impl => "impl",
            SymbolKind::Module => "module",
            SymbolKind::Constant | SymbolKind::Static => "constant",
            SymbolKind::Macro => "macro",
            SymbolKind::Field => "field",
            SymbolKind::Variable => "var",
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Symbol {
    pub kind: SymbolKind,
    pub name: String,
    pub detail: String,
    /// 1-based source line.
    pub line: usize,
    /// Brace nesting depth at which the symbol was declared.
    pub depth: usize,
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum VarKind {
    Local,
    Parameter,
    Constant,
    Static,
}

impl VarKind {
    pub fn label(self) -> &'static str {
        match self {
            VarKind::Local => "let",
            VarKind::Parameter => "param",
            VarKind::Constant => "const",
            VarKind::Static => "static",
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Variable {
    pub kind: VarKind,
    pub name: String,
    pub ty: String,
    pub value_preview: String,
    pub line: usize,
    pub depth: usize,
    pub container: String,
}

impl Variable {
    pub fn signature(&self) -> String {
        if self.ty.is_empty() {
            self.name.clone()
        } else {
            format!("{}: {}", self.name, self.ty)
        }
    }
}

fn is_ident_char(c: char) -> bool {
    c.is_alphanumeric() || c == '_'
}

fn is_ident_start(c: char) -> bool {
    c.is_alphabetic() || c == '_'
}

/// Remove `//` and `#` line comments plus block-comment spans. String literals
/// are preserved so their contents cannot be mistaken for code.
fn sanitize_line(line: &str, in_block: &mut bool) -> String {
    let chars: Vec<char> = line.chars().collect();
    let mut out = String::with_capacity(line.len());
    let mut in_str = false;
    let mut esc = false;
    let mut i = 0usize;
    while i < chars.len() {
        let c = chars[i];
        let next = chars.get(i + 1).copied();
        if *in_block {
            if c == '*' && next == Some('/') {
                *in_block = false;
                i += 2;
            } else {
                i += 1;
            }
            continue;
        }
        if in_str {
            out.push(c);
            if esc {
                esc = false;
            } else if c == '\\' {
                esc = true;
            } else if c == '"' {
                in_str = false;
            }
            i += 1;
            continue;
        }
        if c == '"' {
            in_str = true;
            out.push(c);
            i += 1;
            continue;
        }
        if c == '/' && next == Some('/') {
            break;
        }
        if c == '/' && next == Some('*') {
            *in_block = true;
            i += 2;
            continue;
        }
        if c == '#' && !matches!(next, Some('[') | Some('!')) {
            break;
        }
        out.push(c);
        i += 1;
    }
    out
}

fn brace_delta(line: &str) -> i32 {
    let mut delta = 0i32;
    let mut in_str = false;
    let mut esc = false;
    for c in line.chars() {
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
        match c {
            '{' => delta += 1,
            '}' => delta -= 1,
            _ => {}
        }
    }
    delta
}

fn word_after<'a>(line: &'a str, keyword: &str) -> Option<&'a str> {
    let mut in_str = false;
    let mut esc = false;
    let mut search = 0usize;
    while search < line.len() {
        let c = line[search..].chars().next().unwrap();
        if esc {
            esc = false;
            search += c.len_utf8();
            continue;
        }
        if in_str {
            if c == '\\' {
                esc = true;
            } else if c == '"' {
                in_str = false;
            }
            search += c.len_utf8();
            continue;
        }
        if c == '"' {
            in_str = true;
            search += c.len_utf8();
            continue;
        }
        if line[search..].starts_with(keyword) {
            let before_ok = search == 0
                || !line[..search]
                    .chars()
                    .next_back()
                    .map(is_ident_char)
                    .unwrap_or(false);
            let after = search + keyword.len();
            let after_ok = after >= line.len()
                || line[after..]
                    .chars()
                    .next()
                    .map(|n| n.is_whitespace())
                    .unwrap_or(true);
            if before_ok && after_ok {
                return Some(line[after..].trim_start());
            }
        }
        search += c.len_utf8();
    }
    None
}

fn read_ident(s: &str) -> (&str, &str) {
    let mut end = 0usize;
    for (i, c) in s.char_indices() {
        if i == 0 {
            if !is_ident_start(c) {
                return ("", s);
            }
            end = i + c.len_utf8();
        } else if is_ident_char(c) {
            end = i + c.len_utf8();
        } else {
            break;
        }
    }
    (&s[..end], &s[end..])
}

fn balanced_groups(s: &str) -> (Option<String>, String) {
    let trimmed = s.trim_start();
    let Some(open) = trimmed.chars().next() else {
        return (None, String::new());
    };
    let close = match open {
        '(' => ')',
        '<' => '>',
        '[' => ']',
        '{' => '}',
        _ => return (None, String::new()),
    };
    let mut depth = 0i32;
    for (i, c) in trimmed.char_indices() {
        if c == open {
            depth += 1;
        } else if c == close {
            depth -= 1;
            if depth == 0 {
                return (
                    Some(trimmed[open.len_utf8()..i].to_string()),
                    trimmed[i + close.len_utf8()..].to_string(),
                );
            }
        }
    }
    (None, String::new())
}

fn detail_of(rest: &str) -> String {
    let mut d = rest.trim().to_string();
    while d.ends_with('{') || d.ends_with(';') || d.ends_with(',') {
        d.pop();
        d = d.trim_end().to_string();
    }
    if d.len() > 72 {
        let cut = d
            .char_indices()
            .take_while(|&(i, _)| i <= 69)
            .last()
            .map(|(i, c)| i + c.len_utf8())
            .unwrap_or(0);
        d.truncate(cut);
        d.push('…');
    }
    d
}

/// Extract navigable symbols in source order.
pub fn outline(source: &str) -> Vec<Symbol> {
    let mut symbols = Vec::new();
    let mut in_block = false;
    let mut depth = 0i32;
    let mut struct_scope: Option<(i32, String)> = None;

    for (idx, raw) in source.lines().enumerate() {
        let line = sanitize_line(raw, &mut in_block);
        let trimmed = line.trim();
        let line_no = idx + 1;
        if trimmed.is_empty() {
            continue;
        }
        let open_depth = depth;

        if let Some((scope_depth, sname)) = &struct_scope {
            if depth >= *scope_depth && !trimmed.starts_with('}') {
                // Field line: `name: Type,`
                let (name, rest) = read_ident(trimmed);
                if !name.is_empty() && !rest.trim_start().starts_with(':') {
                    // method or nested item, handled below
                } else if !name.is_empty() {
                    let after_colon = rest.trim_start().trim_start_matches(':').trim();
                    let ty = after_colon
                        .split([',', '}'])
                        .next()
                        .unwrap_or("")
                        .trim();
                    if !ty.is_empty() && !ty.starts_with("fn ") {
                        symbols.push(Symbol {
                            kind: SymbolKind::Field,
                            name: name.to_string(),
                            detail: format!("{sname}: {ty}"),
                            line: line_no,
                            depth: depth.max(0) as usize,
                        });
                    }
                }
            }
        }

        if trimmed.starts_with("macro_rules!") {
            let rest = trimmed.trim_start_matches("macro_rules!").trim_start();
            let (name, _) = read_ident(rest);
            if !name.is_empty() {
                symbols.push(Symbol {
                    kind: SymbolKind::Macro,
                    name: name.to_string(),
                    detail: String::new(),
                    line: line_no,
                    depth: depth.max(0) as usize,
                });
            }
        } else if let Some(rest) = word_after(trimmed, "fn").or_else(|| {
            // `pub fn`, `async fn`, `func` (RUNEX)
            word_after(trimmed, "func")
        }) {
            let (name, after) = read_ident(rest.trim_start_matches("mut ").trim_start());
            if !name.is_empty() {
                let (params, tail) = balanced_groups(after);
                let ret = tail
                    .trim()
                    .strip_prefix("->")
                    .map(|r| r.trim().trim_end_matches('{').trim().to_string())
                    .unwrap_or_default();
                let detail = format!(
                    "({}){}",
                    params.unwrap_or_default(),
                    if ret.is_empty() {
                        String::new()
                    } else {
                        format!(" -> {ret}")
                    }
                );
                symbols.push(Symbol {
                    kind: SymbolKind::Function,
                    name: name.to_string(),
                    detail,
                    line: line_no,
                    depth: depth.max(0) as usize,
                });
            }
        } else if let Some(rest) = word_after(trimmed, "struct").or_else(|| word_after(trimmed, "model")) {
            let (name, _) = read_ident(rest);
            if !name.is_empty() {
                symbols.push(Symbol {
                    kind: SymbolKind::Struct,
                    name: name.to_string(),
                    detail: String::new(),
                    line: line_no,
                    depth: depth.max(0) as usize,
                });
                let delta = brace_delta(&line);
                if delta > 0 && !trimmed.contains(';') {
                    struct_scope = Some((open_depth + delta, name.to_string()));
                }
            }
        } else if let Some(rest) = word_after(trimmed, "enum").or_else(|| word_after(trimmed, "choice")) {
            let (name, _) = read_ident(rest);
            if !name.is_empty() {
                symbols.push(Symbol {
                    kind: SymbolKind::Enum,
                    name: name.to_string(),
                    detail: String::new(),
                    line: line_no,
                    depth: depth.max(0) as usize,
                });
            }
        } else if let Some(rest) = word_after(trimmed, "trait") {
            let (name, after) = read_ident(rest);
            if !name.is_empty() {
                let (_, tail) = balanced_groups(after);
                let detail = if after.trim_start().starts_with(':') {
                    detail_of(after.trim_start().trim_start_matches(':'))
                } else {
                    detail_of(&tail)
                };
                symbols.push(Symbol {
                    kind: SymbolKind::Trait,
                    name: name.to_string(),
                    detail,
                    line: line_no,
                    depth: depth.max(0) as usize,
                });
            }
        } else if let Some(rest) = word_after(trimmed, "impl") {
            let detail = detail_of(rest);
            if !detail.is_empty() {
                symbols.push(Symbol {
                    kind: SymbolKind::Impl,
                    name: detail.clone(),
                    detail: String::new(),
                    line: line_no,
                    depth: depth.max(0) as usize,
                });
            }
        } else if let Some(rest) = word_after(trimmed, "mod") {
            let (name, _) = read_ident(rest);
            if !name.is_empty() {
                symbols.push(Symbol {
                    kind: SymbolKind::Module,
                    name: name.to_string(),
                    detail: if rest.contains('{') {
                        "inline".into()
                    } else {
                        String::new()
                    },
                    line: line_no,
                    depth: depth.max(0) as usize,
                });
            }
        } else if let Some(rest) = word_after(trimmed, "const") {
            let (name, _) = read_ident(rest.trim_start_matches("mut "));
            if !name.is_empty() && !trimmed.starts_with("const fn") {
                symbols.push(Symbol {
                    kind: SymbolKind::Constant,
                    name: name.to_string(),
                    detail: detail_of(
                        &rest.trim_start_matches("mut ")[name.len()..],
                    ),
                    line: line_no,
                    depth: depth.max(0) as usize,
                });
            }
        } else if let Some(rest) = word_after(trimmed, "static") {
            let (name, _) = read_ident(rest.trim_start_matches("mut "));
            if !name.is_empty() {
                symbols.push(Symbol {
                    kind: SymbolKind::Static,
                    name: name.to_string(),
                    detail: detail_of(
                        &rest.trim_start_matches("mut ")[name.len()..],
                    ),
                    line: line_no,
                    depth: depth.max(0) as usize,
                });
            }
        } else if let Some(rest) = word_after(trimmed, "type") {
            let (name, _) = read_ident(rest);
            if !name.is_empty() {
                symbols.push(Symbol {
                    kind: SymbolKind::TypeAlias,
                    name: name.to_string(),
                    detail: detail_of(&rest[name.len()..]),
                    line: line_no,
                    depth: depth.max(0) as usize,
                });
            }
        } else if let Some(rest) = trimmed.strip_prefix("bench ") {
            let label = rest.trim_end_matches('{').trim().trim_matches('"');
            if !label.is_empty() {
                symbols.push(Symbol {
                    kind: SymbolKind::Macro,
                    name: label.to_string(),
                    detail: "bench".into(),
                    line: line_no,
                    depth: depth.max(0) as usize,
                });
            }
        }

        depth += brace_delta(&line);
        if depth < 0 {
            depth = 0;
        }
        if let Some((scope_depth, _)) = &struct_scope {
            if depth < *scope_depth {
                struct_scope = None;
            }
        }
    }
    symbols
}

fn find_container(symbols: &[Symbol], line: usize) -> String {
    symbols
        .iter()
        .rev()
        .find(|s| s.line <= line && s.kind == SymbolKind::Function)
        .map(|s| s.name.clone())
        .unwrap_or_else(|| "top level".into())
}

fn value_preview(rest: &str) -> String {
    let trimmed = rest.trim();
    let Some(eq) = trimmed.find('=') else {
        return String::new();
    };
    let value = trimmed[eq + 1..].trim().trim_end_matches(';').trim();
    let mut out = value.to_string();
    if out.len() > 48 {
        let cut = out
            .char_indices()
            .take_while(|&(i, _)| i <= 45)
            .last()
            .map(|(i, c)| i + c.len_utf8())
            .unwrap_or(0);
        out.truncate(cut);
        out.push('…');
    }
    out
}

/// Extract locals, constants, statics, and function parameters.
pub fn variables(source: &str) -> Vec<Variable> {
    let mut out = Vec::new();
    let mut seen_locals = std::collections::HashSet::<(String, String)>::new();
    let mut in_block = false;
    let mut depth = 0i32;
    let symbols = outline(source);

    for (idx, raw) in source.lines().enumerate() {
        let line = sanitize_line(raw, &mut in_block);
        let trimmed = line.trim();
        let line_no = idx + 1;
        if trimmed.is_empty() {
            continue;
        }

        if let Some(rest) = word_after(trimmed, "fn").or_else(|| word_after(trimmed, "func")) {
            let (name, after) = read_ident(rest);
            if !name.is_empty() {
                let (params, _) = balanced_groups(after.trim_start());
                if let Some(params) = params {
                    for param in params.split(',') {
                        let param = param.trim();
                        if param.is_empty() || param == "self" || param == "&self" || param == "&mut self" {
                            continue;
                        }
                        let (pname, rest) = read_ident(param.trim_start_matches("mut ").trim());
                        if pname.is_empty() || pname == "self" {
                            continue;
                        }
                        let ty = rest
                            .trim_start()
                            .strip_prefix(':')
                            .map(|t| t.split('=').next().unwrap_or("").trim().to_string())
                            .unwrap_or_default();
                        out.push(Variable {
                            kind: VarKind::Parameter,
                            name: pname.to_string(),
                            ty,
                            value_preview: String::new(),
                            line: line_no,
                            depth: depth.max(0) as usize,
                            container: name.to_string(),
                        });
                    }
                }
            }
        }

        if let Some(rest) = word_after(trimmed, "let") {
            let rest = rest.trim_start_matches("mut ").trim_start();
            let (name, after) = read_ident(rest);
            if !name.is_empty() {
                let colon = after.trim_start().strip_prefix(':');
                let (ty, tail) = if let Some(c) = colon {
                    let end = c
                        .find(['=', ';', '{'])
                        .unwrap_or(c.len());
                    (c[..end].trim().to_string(), &c[end..])
                } else {
                    (String::new(), after)
                };
                let container = find_container(&symbols, line_no);
                seen_locals.insert((container.clone(), name.to_string()));
                out.push(Variable {
                    kind: VarKind::Local,
                    name: name.to_string(),
                    ty,
                    value_preview: value_preview(tail),
                    line: line_no,
                    depth: depth.max(0) as usize,
                    container,
                });
            }
        } else if let Some(rest) =
            word_after(trimmed, "const").or_else(|| word_after(trimmed, "static"))
        {
            let is_const = trimmed.contains("const ");
            let rest = rest.trim_start_matches("mut ").trim_start();
            let (name, after) = read_ident(rest);
            if !name.is_empty() && !trimmed.starts_with("const fn") {
                let ty = after
                    .trim_start()
                    .strip_prefix(':')
                    .map(|t| {
                        let end = t.find('=').unwrap_or(t.len());
                        t[..end].trim().to_string()
                    })
                    .unwrap_or_default();
                out.push(Variable {
                    kind: if is_const {
                        VarKind::Constant
                    } else {
                        VarKind::Static
                    },
                    name: name.to_string(),
                    ty,
                    value_preview: value_preview(after),
                    line: line_no,
                    depth: depth.max(0) as usize,
                    container: "top level".into(),
                });
            }
        } else if let Some(eq) = trimmed.find('=') {
            let bytes = trimmed.as_bytes();
            let prev_ok = eq == 0 || !matches!(bytes[eq - 1], b'=' | b'!' | b'<' | b'>' | b'+' | b'-' | b'*' | b'/');
            let next_ok = eq + 1 >= bytes.len() || !matches!(bytes[eq + 1], b'=' | b'>');
            if prev_ok && next_ok {
                let lhs = trimmed[..eq].trim();
                let (name, rest) = read_ident(lhs);
                if !name.is_empty()
                    && rest.trim().is_empty()
                    && !matches!(name, "if" | "while" | "for" | "return" | "say" | "show" | "print")
                {
                    let container = find_container(&symbols, line_no);
                    if seen_locals.insert((container.clone(), name.to_string())) {
                        out.push(Variable {
                            kind: VarKind::Local,
                            name: name.to_string(),
                            ty: String::new(),
                            value_preview: value_preview(&trimmed[eq..]),
                            line: line_no,
                            depth: depth.max(0) as usize,
                            container,
                        });
                    }
                }
            }
        }

        depth += brace_delta(&line);
        if depth < 0 {
            depth = 0;
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    const SAMPLE: &str = r#"
// A comment with fn fake() and struct Nope {
/* block struct Hidden { field: int } */
use std::collections::HashMap;

const MAX: i64 = 10;

struct Person {
    name: String,
    age: i64,
}

enum Color {
    Red,
    Blue,
}

trait Greeter {
    fn greet(&self) -> String;
}

impl Greeter for Person {
    fn greet(&self) -> String {
        let message = format!("hi {}", self.name);
        message
    }
}

fn helper(a: i64, b: i64) -> i64 {
    let total = a + b;
    total
}

fn main() {
    let p = Person { name: String::from("Ada"), age: 36 };
    let text = "fn not_a_function()";
    say(text);
}
"#;

    #[test]
    fn finds_items_and_fields() {
        let symbols = outline(SAMPLE);
        let names: Vec<&str> = symbols.iter().map(|s| s.name.as_str()).collect();
        assert!(names.contains(&"Person"));
        assert!(names.contains(&"Color"));
        assert!(names.contains(&"Greeter"));
        assert!(names.contains(&"helper"));
        assert!(names.contains(&"main"));
        assert!(!names.contains(&"fake"), "comment leaked: {names:?}");
        assert!(!names.contains(&"Hidden"), "block comment leaked: {names:?}");
        assert!(!names.contains(&"not_a_function"), "string leaked: {names:?}");
        assert!(names.contains(&"name"));
        assert!(names.contains(&"age"));
        let greet = symbols.iter().find(|s| s.name == "greet").unwrap();
        assert_eq!(greet.kind, SymbolKind::Function);
        assert!(greet.detail.contains("-> String"));
    }

    #[test]
    fn variables_include_params_locals_and_consts() {
        let vars = variables(SAMPLE);
        let names: Vec<&str> = vars.iter().map(|v| v.name.as_str()).collect();
        assert!(names.contains(&"a"), "{names:?}");
        assert!(names.contains(&"b"));
        assert!(names.contains(&"total"));
        assert!(names.contains(&"message"));
        assert!(names.contains(&"MAX"));
        assert!(names.contains(&"p"));
        let total = vars.iter().find(|v| v.name == "total").unwrap();
        assert!(total.ty.is_empty());
        assert_eq!(total.container, "helper");
        let max = vars.iter().find(|v| v.name == "MAX").unwrap();
        assert_eq!(max.kind, VarKind::Constant);
        assert_eq!(max.signature(), "MAX: i64");
    }

    #[test]
    fn incomplete_source_never_panics() {
        for src in [
            "struct",
            "fn ",
            "fn broken(",
            "let ",
            "impl",
            "/* unterminated",
            "fn café(naïve: text) -> text {\n",
            "say \"unterminated\n",
        ] {
            let _ = outline(src);
            let _ = variables(src);
        }
    }

    #[test]
    fn unicode_identifiers_and_strings_are_safe() {
        let src = "const CAFÉ: i64 = 1\nfn naïve(wörld: text) -> text {\n    let message = \"héllo — {wörld}\"\n    return message\n}\n";
        let symbols = outline(src);
        assert!(symbols.iter().any(|s| s.name == "CAFÉ"));
        assert!(symbols.iter().any(|s| s.name == "naïve"));
        let vars = variables(src);
        assert!(vars.iter().any(|v| v.name == "wörld"));
        assert!(vars.iter().any(|v| v.name == "message"));
    }

    #[test]
    fn source_order_and_lines_are_stable() {
        let symbols = outline(SAMPLE);
        let main = symbols.iter().find(|s| s.name == "main").unwrap();
        let raw_line = SAMPLE.lines().nth(main.line - 1).unwrap();
        assert!(raw_line.contains("fn main"), "line {} was {raw_line:?}", main.line);
        let mut previous = 0;
        for s in &symbols {
            assert!(s.line >= previous);
            previous = s.line;
        }
    }
}
