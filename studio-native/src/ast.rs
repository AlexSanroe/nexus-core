//! RUNEX AST pre-compiler pass (UTF-8 safe).
//! Validates strings/delimiters and coalesces multi-line (), [], and map {} expressions.
use crate::transpiler::{scan_string_end, strip_comments};

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LogicalLine { pub line: usize, pub text: String }

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SyntaxError { pub line: usize, pub col: usize, pub message: String }

#[derive(Clone, Debug, Default)]
pub struct AstPrep { pub lines: Vec<LogicalLine>, pub errors: Vec<SyntaxError> }

fn ends_with_map_open(clean: &str) -> bool {
    let Some(before) = clean.strip_suffix('{') else { return false; };
    let head = before.trim_end();
    if !head.ends_with("map") { return false; }
    let prefix = &head[..head.len() - 3];
    prefix.is_empty() || !prefix.chars().next_back().map(|c| c.is_alphanumeric() || c == '_').unwrap_or(false)
}

fn count_raw_braces(s: &str) -> i32 {
    s.chars().fold(0i32, |d, c| match c { '{' => d + 1, '}' => d - 1, _ => d })
}

pub fn prepare_logical_lines(src: &str, track_lines: bool) -> AstPrep {
    let normalized = src.replace("\r\n", "\n").replace('\r', "\n");
    let raw_lines: Vec<&str> = normalized.split('\n').collect();
    let mut out = AstPrep::default();
    let (mut in_block_comment, mut in_raw_rust, mut raw_rust_depth) = (false, false, 0i32);
    let (mut paren_depth, mut bracket_depth, mut map_brace_depth) = (0i32, 0i32, 0i32);
    let mut accum = String::new();
    let mut accum_line = 0usize;
    let mut delim_stack: Vec<(char, usize, usize)> = Vec::new();

    for (idx, raw_line) in raw_lines.iter().enumerate() {
        let line_no = if track_lines { idx + 1 } else { 0 };
        let err_line = idx + 1;
        if in_raw_rust {
            if raw_line.trim() == "}" && raw_rust_depth == 1 {
                in_raw_rust = false; raw_rust_depth = 0;
            } else {
                raw_rust_depth += count_raw_braces(raw_line);
                if raw_rust_depth <= 0 { in_raw_rust = false; raw_rust_depth = 0; }
            }
            out.lines.push(LogicalLine { line: line_no, text: (*raw_line).to_string() });
            continue;
        }
        let stripped = strip_comments(raw_line, &mut in_block_comment);
        let clean = stripped.trim();
        if accum.is_empty() && (clean == "rust {" || clean == "rust{") {
            in_raw_rust = true; raw_rust_depth = 1;
            out.lines.push(LogicalLine { line: line_no, text: (*raw_line).to_string() });
            continue;
        }
        if clean.is_empty() { continue; }

        let (mut i, mut col, mut line_has_open_str) = (0usize, 1usize, false);
        let mut entered_map = map_brace_depth == 0 && ends_with_map_open(clean);
        while i < stripped.len() {
            let ch = stripped[i..].chars().next().unwrap();
            let step = ch.len_utf8();
            if ch == '"' {
                if let Some(end) = scan_string_end(&stripped, i) {
                    col += stripped[i..end].chars().count(); i = end; continue;
                } else {
                    line_has_open_str = true;
                    out.errors.push(SyntaxError { line: err_line, col, message: "Unclosed string literal.".into() });
                    break;
                }
            }
            if ch == '\'' {
                let rest = &stripped[i + 1..];
                if rest.starts_with('\\') {
                    let mut it = rest.chars(); let _ = it.next();
                    if let Some(ec) = it.next() {
                        if it.next() == Some('\'') { i += 3 + ec.len_utf8(); col += 4; continue; }
                    }
                } else if let Some(mid) = rest.chars().next() {
                    if rest[mid.len_utf8()..].starts_with('\'') { i += 2 + mid.len_utf8(); col += 3; continue; }
                }
            }
            match ch {
                '(' => { paren_depth += 1; delim_stack.push(('(', err_line, col)); }
                '[' => { bracket_depth += 1; delim_stack.push(('[', err_line, col)); }
                '{' => {
                    if map_brace_depth > 0 || entered_map { map_brace_depth += 1; entered_map = false; }
                    delim_stack.push(('{', err_line, col));
                }
                ')' | ']' | '}' => {
                    let expected = match ch { ')' => '(', ']' => '[', _ => '{' };
                    match ch { ')' => paren_depth -= 1, ']' => bracket_depth -= 1, _ => if map_brace_depth > 0 { map_brace_depth -= 1; } }
                    if let Some((oc, oln, _)) = delim_stack.pop() {
                        if oc != expected {
                            out.errors.push(SyntaxError { line: err_line, col, message: format!("Mismatched delimiter: found `{ch}` for `{oc}` opened on line {oln}.") });
                        }
                    } else {
                        out.errors.push(SyntaxError { line: err_line, col, message: format!("Unexpected closing `{ch}` with no matching opener.") });
                    }
                }
                _ => {}
            }
            i += step; col += 1;
        }
        if line_has_open_str { accum.clear(); paren_depth = 0; bracket_depth = 0; map_brace_depth = 0; continue; }
        if accum.is_empty() { accum_line = line_no; accum.push_str(raw_line.trim_end()); }
        else { accum.push(' '); accum.push_str(clean); }
        if paren_depth <= 0 && bracket_depth <= 0 && map_brace_depth <= 0 {
            paren_depth = 0; bracket_depth = 0; map_brace_depth = 0;
            out.lines.push(LogicalLine { line: accum_line, text: std::mem::take(&mut accum) });
        }
    }
    if !accum.is_empty() { out.lines.push(LogicalLine { line: accum_line, text: accum }); }
    if in_block_comment {
        out.errors.push(SyntaxError { line: raw_lines.len().max(1), col: 1, message: "Unclosed `/* ... */` block comment.".into() });
    }
    for (oc, oln, ocol) in delim_stack {
        let cc = match oc { '(' => ')', '[' => ']', _ => '}' };
        out.errors.push(SyntaxError { line: oln, col: ocol, message: format!("Unclosed `{oc}` (missing matching `{cc}`).") });
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn joins_multiline_list_and_map_preserving_start_line() {
        let src = "nums = [\n    10,\n    20,\n    30,\n]\ncfg = map {\n    \"a\": \"1\",\n    \"b\": \"2\",\n}\nsay nums\n";
        let prep = prepare_logical_lines(src, true);
        assert!(prep.errors.is_empty(), "{:?}", prep.errors);
        assert_eq!(prep.lines.len(), 3);
        assert_eq!(prep.lines[0].line, 1);
        assert_eq!(prep.lines[1].line, 6);
        assert_eq!(prep.lines[2].line, 10);
    }
    #[test]
    fn detects_mismatched_delimiters_and_unclosed_strings() {
        assert!(!prepare_logical_lines("x = [1, 2)\n", true).errors.is_empty());
        assert!(!prepare_logical_lines("say \"hello\n", true).errors.is_empty());
    }
}