//! Deterministic canonical formatter for Compact RUNEX (`.rx`) files.
use crate::transpiler::scan_string_end;
use std::fs;
use std::path::Path;

fn brace_delta(line: &str) -> (i32, i32) {
    let bytes = line.as_bytes();
    let (mut i, mut leading_close, mut net, mut seen_non_close) = (0usize, 0i32, 0i32, false);
    while i < bytes.len() {
        let ch = line[i..].chars().next().unwrap();
        if ch == '"' {
            i = scan_string_end(line, i).unwrap_or(line.len());
            seen_non_close = true;
            continue;
        }
        if ch == '#' || (ch == '/' && i + 1 < bytes.len() && bytes[i + 1] == b'/') {
            break;
        }
        match ch {
            '}' => {
                if !seen_non_close { leading_close += 1; }
                net -= 1;
            }
            '{' => { seen_non_close = true; net += 1; }
            c if !c.is_whitespace() => { seen_non_close = true; }
            _ => {}
        }
        i += ch.len_utf8();
    }
    (leading_close, net)
}

pub fn format_rx(src: &str) -> String {
    let normalized = src.replace("\r\n", "\n").replace('\r', "\n");
    let mut out = Vec::new();
    let mut indent = 0i32;
    let mut prev_blank = false;

    for raw in normalized.split('\n') {
        let trimmed = raw.trim();
        if trimmed.is_empty() {
            if !out.is_empty() && !prev_blank {
                out.push(String::new());
                prev_blank = true;
            }
            continue;
        }
        prev_blank = false;
        let (lead_close, net) = brace_delta(trimmed);
        let line_indent = (indent - lead_close).max(0) as usize;
        let pad = "    ".repeat(line_indent);
        out.push(format!("{pad}{trimmed}"));
        indent = (indent + net).max(0);
    }
    while out.last().map(|s| s.is_empty()).unwrap_or(false) {
        out.pop();
    }
    let mut res = out.join("\n");
    if !res.is_empty() { res.push('\n'); }
    res
}

pub fn format_path(path: &Path) -> Result<usize, String> {
    if path.is_file() {
        let raw = fs::read_to_string(path).map_err(|e| format!("{}: {e}", path.display()))?;
        let formatted = format_rx(&raw);
        if formatted != raw {
            fs::write(path, formatted).map_err(|e| format!("{}: {e}", path.display()))?;
            return Ok(1);
        }
        return Ok(0);
    }
    if path.is_dir() {
        let mut changed = 0usize;
        for entry in fs::read_dir(path).map_err(|e| e.to_string())?.flatten() {
            let p = entry.path();
            if p.is_dir() {
                changed += format_path(&p)?;
            } else if p.extension().and_then(|s| s.to_str()) == Some("rx") {
                changed += format_path(&p)?;
            }
        }
        return Ok(changed);
    }
    Err(format!("Path not found: {}", path.display()))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn formats_blocks_and_is_idempotent() {
        let ugly = "for i 1..=5 {\n   say i\n\n\n  if i == 3 {\n say \"mid\"\n}\n}\n";
        let clean = format_rx(ugly);
        assert_eq!(clean, "for i 1..=5 {\n    say i\n\n    if i == 3 {\n        say \"mid\"\n    }\n}\n");
        assert_eq!(format_rx(&clean), clean);
    }
}