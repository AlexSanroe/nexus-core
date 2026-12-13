//! Native code editor: documents, tabs data, line gutter, smart indentation,
//! auto-pairing, find/replace, autocomplete and UTF-8-safe text helpers.
//!
//! All helpers work on character indices so the UI never slices a string in
//! the middle of a multi-byte character. The only place byte offsets are used
//! is where egui itself requires them, and those conversions are centralised
//! in [`byte_of_char`] / [`char_of_byte`].

use crate::highlighter::{self, Language};
use crate::theme::ThemePalette;
use egui::text::LayoutJob;
use egui::{
    Align, Align2, FontId, Id, Key, Margin, Modifiers, Pos2, Rounding, ScrollArea, Sense, Stroke,
    TextEdit, Ui, Vec2,
};
use std::path::PathBuf;

// ---------------------------------------------------------------------------
// UTF-8 safe index helpers
// ---------------------------------------------------------------------------

/// Byte offset of a character index, clamped to the end of the text.
pub fn byte_of_char(text: &str, char_index: usize) -> usize {
    if char_index == 0 {
        return 0;
    }
    for (count, (byte, _)) in text.char_indices().enumerate() {
        if count == char_index {
            return byte;
        }
    }
    text.len()
}

/// Character index of a byte offset. Non-boundary offsets snap down.
pub fn char_of_byte(text: &str, byte: usize) -> usize {
    let mut byte = byte.min(text.len());
    while byte > 0 && !text.is_char_boundary(byte) {
        byte -= 1;
    }
    text[..byte].chars().count()
}

pub fn char_count(text: &str) -> usize {
    text.chars().count()
}

/// Byte offsets of the start of each line. Always starts with `0`.
pub fn line_starts(text: &str) -> Vec<usize> {
    let mut out = vec![0usize];
    for (i, b) in text.bytes().enumerate() {
        if b == b'\n' {
            out.push(i + 1);
        }
    }
    out
}

/// 0-based line and column (in characters) of a byte offset.
pub fn line_col(text: &str, byte: usize) -> (usize, usize) {
    let byte = byte.min(text.len());
    let starts = line_starts(text);
    let line = starts.partition_point(|&s| s <= byte).saturating_sub(1);
    let start = starts.get(line).copied().unwrap_or(0).min(text.len());
    let col = text[start..byte].chars().count();
    (line, col)
}

/// Byte range of a 0-based line, excluding the trailing newline.
pub fn line_byte_range(text: &str, line: usize) -> (usize, usize) {
    let starts = line_starts(text);
    let start = starts.get(line).copied().unwrap_or(text.len()).min(text.len());
    let end = starts
        .get(line + 1)
        .map(|&e| e.saturating_sub(1))
        .unwrap_or(text.len())
        .min(text.len());
    (start, end)
}

pub fn line_text<'a>(text: &'a str, line: usize) -> &'a str {
    let (s, e) = line_byte_range(text, line);
    &text[s..e]
}

pub fn line_count(text: &str) -> usize {
    text.bytes().filter(|&b| b == b'\n').count() + 1
}

/// Indentation (in leading spaces, tabs count as 4) of a line.
pub fn indent_width(line: &str) -> usize {
    let mut w = 0usize;
    for c in line.chars() {
        match c {
            ' ' => w += 1,
            '\t' => w += 4,
            _ => break,
        }
    }
    w
}

fn leading_whitespace(line: &str) -> &str {
    let end = line
        .char_indices()
        .find(|(_, c)| *c != ' ' && *c != '\t')
        .map(|(i, _)| i)
        .unwrap_or(line.len());
    &line[..end]
}

/// Result of an edit that changed the document text.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct EditOutcome {
    pub text: String,
    /// Selection in character indices.
    pub sel_start: usize,
    pub sel_end: usize,
}

impl EditOutcome {
    pub fn caret(&self) -> usize {
        self.sel_end
    }

    pub fn range(&self) -> (usize, usize) {
        (self.sel_start, self.sel_end)
    }
}

fn sorted(start: usize, end: usize) -> (usize, usize) {
    if start <= end {
        (start, end)
    } else {
        (end, start)
    }
}

/// Indent (or outdent) every line touched by the selection.
///
/// With an empty selection `Tab` inserts spaces at the caret and `Shift+Tab`
/// outdents the current line.
pub fn indent_selection(
    text: &str,
    start_char: usize,
    end_char: usize,
    outdent: bool,
    unit: usize,
) -> EditOutcome {
    let (start, end) = sorted(start_char, end_char);
    let start_byte = byte_of_char(text, start);
    let end_byte = byte_of_char(text, end);
    let (mut first_line, _) = line_col(text, start_byte);
    let (mut last_line, last_col) = line_col(text, end_byte);

    if !outdent && start == end {
        let at = byte_of_char(text, start);
        let mut out = String::with_capacity(text.len() + unit);
        out.push_str(&text[..at]);
        out.push_str(&" ".repeat(unit));
        out.push_str(&text[at..]);
        return EditOutcome {
            text: out,
            sel_start: start + unit,
            sel_end: start + unit,
        };
    }

    // A selection that ends exactly at a line start does not include that line.
    if end > start && last_col == 0 && last_line > first_line {
        last_line -= 1;
    }
    if first_line > last_line {
        std::mem::swap(&mut first_line, &mut last_line);
    }

    let starts = line_starts(text);
    let mut out = String::with_capacity(text.len() + 16);
    let mut cursor = 0usize;
    let mut new_start = start;
    let mut new_end = end;
    let mut line_index = 0usize;

    for &line_start in &starts {
        let line_end = starts
            .get(line_index + 1)
            .map(|&e| e.saturating_sub(1))
            .unwrap_or(text.len());
        if line_index >= first_line && line_index <= last_line {
            let line = &text[line_start..line_end];
            out.push_str(&text[cursor..line_start]);
            if outdent {
                let removed = if line.starts_with('\t') {
                    1
                } else {
                    line.chars().take_while(|&c| c == ' ').take(unit).count()
                };
                out.push_str(&line[removed.min(line.len())..]);
                if line_start < start_byte {
                    new_start = new_start.saturating_sub(removed);
                }
                if line_start < end_byte {
                    new_end = new_end.saturating_sub(removed);
                }
            } else {
                out.push_str(&" ".repeat(unit));
                out.push_str(line);
                if line_start < start_byte {
                    new_start += unit;
                }
                if line_start < end_byte || (line_start == end_byte && end > start) {
                    new_end += unit;
                }
            }
            cursor = line_end;
        }
        if line_index >= last_line {
            break;
        }
        line_index += 1;
    }
    out.push_str(&text[cursor..]);

    EditOutcome {
        text: out,
        sel_start: new_start.min(new_end),
        sel_end: new_start.max(new_end),
    }
}

/// Prefix inserted for an auto-indented newline. Returns the full replacement
/// for the selection and the caret position inside the new text.
pub fn newline_edit(text: &str, start_char: usize, end_char: usize) -> EditOutcome {
    let (start, end) = sorted(start_char, end_char);
    let start_byte = byte_of_char(text, start);
    let end_byte = byte_of_char(text, end);
    let (line, _) = line_col(text, start_byte);
    let line_start = line_starts(text).get(line).copied().unwrap_or(0);
    let current_line = &text[line_start..start_byte];
    let base = leading_whitespace(current_line);
    let before = text[..start_byte].trim_end();
    let after_next = text[end_byte..].chars().next();

    let opens_block = before.ends_with('{') || before.ends_with("=>");
    let closes_block = before.ends_with('}');
    let between_braces = before.ends_with('{') && after_next == Some('}');

    let mut insert = String::from("\n");
    insert.push_str(base);
    let mut caret = start + 1 + base.chars().count();
    if opens_block && !closes_block {
        insert.push_str("    ");
        caret += 4;
    }
    if between_braces {
        insert.push('\n');
        insert.push_str(base);
        // Caret stays on the indented middle line.
    }
    let mut out = String::with_capacity(text.len() + insert.len());
    out.push_str(&text[..start_byte]);
    out.push_str(&insert);
    out.push_str(&text[end_byte..]);
    EditOutcome {
        text: out,
        sel_start: caret,
        sel_end: caret,
    }
}

/// Opening character that has an automatic partner.
pub fn auto_pair(open: char) -> Option<char> {
    match open {
        '(' => Some(')'),
        '[' => Some(']'),
        '{' => Some('}'),
        '"' => Some('"'),
        '\'' => Some('\''),
        _ => None,
    }
}

pub fn should_skip_close(next: char, typed: char) -> bool {
    matches!(
        (typed, next),
        (')', ')') | (']', ']') | ('}', '}') | ('"', '"') | ('\'', '\'')
    )
}

/// Apply auto-pairing or close-character skipping to a freshly typed character.
///
/// `insert_byte` is where the character was inserted and `inserted` is the
/// character. Returns the new text, the new caret (character index) and whether
/// anything changed.
pub fn apply_auto_pair(
    text: &str,
    insert_byte: usize,
    inserted: char,
    open_quotes: bool,
) -> (String, usize, bool) {
    let insert_byte = insert_byte.min(text.len());
    if !text.is_char_boundary(insert_byte) {
        return (text.to_string(), char_of_byte(text, insert_byte), false);
    }
    let after_typed = insert_byte + inserted.len_utf8();
    if after_typed > text.len() {
        return (text.to_string(), char_of_byte(text, insert_byte), false);
    }
    let caret = char_of_byte(text, after_typed);
    let next = text[after_typed..].chars().next();
    if let Some(next) = next {
        if should_skip_close(next, inserted) {
            let mut out = String::with_capacity(text.len());
            out.push_str(&text[..insert_byte]);
            out.push_str(&text[after_typed..]);
            return (out, caret, true);
        }
    }
    if inserted == '\'' && !open_quotes {
        return (text.to_string(), caret, false);
    }
    let Some(close) = auto_pair(inserted) else {
        return (text.to_string(), caret, false);
    };
    // Avoid pairing when the next character is a quote/close bracket.
    if let Some(next) = next {
        if matches!(next, ')' | ']' | '}' | '"' | '\'' | ';' | ',') {
            return (text.to_string(), caret, false);
        }
    }
    let mut out = String::with_capacity(text.len() + close.len_utf8());
    out.push_str(&text[..after_typed]);
    out.push(close);
    out.push_str(&text[after_typed..]);
    (out, caret, true)
}

/// Toggle line comments for the selected lines.
pub fn toggle_comment(
    text: &str,
    start_char: usize,
    end_char: usize,
    language: Language,
) -> EditOutcome {
    let marker = match language {
        Language::Rust | Language::Runex => "// ",
        Language::Toml => "# ",
        Language::Asm => "; ",
        _ => "// ",
    };
    let (start, end) = sorted(start_char, end_char);
    let start_byte = byte_of_char(text, start);
    let end_byte = byte_of_char(text, end);
    let (first, _) = line_col(text, start_byte);
    let (mut last, last_col) = line_col(text, end_byte);
    if end > start && last_col == 0 && last > first {
        last -= 1;
    }

    let starts = line_starts(text);
    let mut lines: Vec<&str> = Vec::new();
    for line in first..=last {
        if let Some(&s) = starts.get(line) {
            let e = starts
                .get(line + 1)
                .map(|&x| x.saturating_sub(1))
                .unwrap_or(text.len());
            lines.push(&text[s..e]);
        }
    }
    let all_commented = !lines.is_empty()
        && lines.iter().all(|l| {
            let t = l.trim_start();
            t.is_empty() || t.starts_with(marker) || t.starts_with(marker.trim_end())
        });

    let raw_marker = marker.trim_end();
    let mut out = String::with_capacity(text.len() + lines.len() * marker.len());
    let mut cursor = 0usize;
    let mut delta_start = 0isize;
    let mut delta_end = 0isize;
    for (offset, line) in (first..=last).enumerate() {
        let Some(&line_start) = starts.get(line) else { break };
        let line_end = starts
            .get(line + 1)
            .map(|&x| x.saturating_sub(1))
            .unwrap_or(text.len());
        let body = &text[line_start..line_end];
        out.push_str(&text[cursor..line_start]);
        let ws = leading_whitespace(body).len();
        if all_commented {
            let t = &body[ws..];
            let mut remove = 0usize;
            if t.starts_with(marker) {
                remove = marker.len();
            } else if t.starts_with(raw_marker) {
                remove = raw_marker.len();
            }
            out.push_str(&body[..ws]);
            out.push_str(&body[ws + remove.min(t.len())..]);
            let removed = (remove.min(t.len())) as isize;
            if line_start < start_byte {
                delta_start -= removed;
            }
            if line_start < end_byte || line == first {
                delta_end -= removed;
            }
        } else if !body.trim().is_empty() {
            out.push_str(&body[..ws]);
            out.push_str(marker);
            out.push_str(&body[ws..]);
            if line_start < start_byte || (line_start == start_byte && start > 0) {
                delta_start += marker.len() as isize;
            }
            delta_end += marker.len() as isize;
        } else {
            out.push_str(body);
        }
        cursor = line_end;
        let _ = offset;
    }
    out.push_str(&text[cursor.min(text.len())..]);

    let ns = (start as isize + delta_start).max(0) as usize;
    let ne = (end as isize + delta_end).max(0) as usize;
    EditOutcome {
        text: out,
        sel_start: ns.min(ne),
        sel_end: ns.max(ne),
    }
}

// ---------------------------------------------------------------------------
// Find / replace
// ---------------------------------------------------------------------------

#[derive(Clone, Debug, Default)]
pub struct FindState {
    pub open: bool,
    pub replace_mode: bool,
    pub query: String,
    pub replacement: String,
    pub match_case: bool,
    pub whole_word: bool,
    pub current: usize,
    pub scroll_to: Option<usize>,
    pub focus_query: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FindMatch {
    /// Character indices.
    pub start: usize,
    pub end: usize,
}

impl FindMatch {
    pub fn range(&self) -> (usize, usize) {
        (self.start, self.end)
    }
}

fn is_word_char(c: char) -> bool {
    c.is_alphanumeric() || c == '_'
}

/// All non-overlapping matches of `query`, as character ranges.
pub fn find_matches(text: &str, query: &str, match_case: bool, whole_word: bool) -> Vec<FindMatch> {
    if query.is_empty() {
        return Vec::new();
    }
    let mut out = Vec::new();
    let mut start_byte = 0usize;
    while start_byte <= text.len() {
        let Some(rest) = text.get(start_byte..) else { break };
        let Some(found) = find_at(rest, query, match_case) else { break };
        let abs = start_byte + found;
        let end_byte = abs + query.len();
        if !text.is_char_boundary(abs) || !text.is_char_boundary(end_byte) {
            start_byte = abs + 1;
            while start_byte < text.len() && !text.is_char_boundary(start_byte) {
                start_byte += 1;
            }
            continue;
        }
        let boundary_ok = if whole_word {
            let before_ok = text[..abs]
                .chars()
                .next_back()
                .map(|c| !is_word_char(c))
                .unwrap_or(true);
            let after_ok = text[end_byte..]
                .chars()
                .next()
                .map(|c| !is_word_char(c))
                .unwrap_or(true);
            before_ok && after_ok
        } else {
            true
        };
        if boundary_ok {
            out.push(FindMatch {
                start: char_of_byte(text, abs),
                end: char_of_byte(text, end_byte),
            });
            start_byte = end_byte;
        } else {
            start_byte = abs + rest[found..].chars().next().map(|c| c.len_utf8()).unwrap_or(1);
        }
    }
    out
}

fn find_at(haystack: &str, needle: &str, match_case: bool) -> Option<usize> {
    if match_case {
        return haystack.find(needle);
    }
    let needle_chars = needle.chars().count();
    for (byte, _) in haystack.char_indices() {
        let rest = &haystack[byte..];
        let Some(candidate) = rest.get(..needle.len()) else { continue };
        if candidate.chars().count() != needle_chars {
            continue;
        }
        if candidate.eq_ignore_ascii_case(needle) {
            return Some(byte);
        }
        if !needle.is_ascii() && candidate.to_lowercase() == needle.to_lowercase() {
            return Some(byte);
        }
    }
    None
}

pub fn replace_range(text: &str, start_char: usize, end_char: usize, with: &str) -> EditOutcome {
    let (a, b) = sorted(start_char, end_char);
    let a_byte = byte_of_char(text, a);
    let b_byte = byte_of_char(text, b);
    let mut out = String::with_capacity(text.len() + with.len());
    out.push_str(&text[..a_byte]);
    out.push_str(with);
    out.push_str(&text[b_byte..]);
    let caret = a + with.chars().count();
    EditOutcome {
        text: out,
        sel_start: caret,
        sel_end: caret,
    }
}

// ---------------------------------------------------------------------------
// Autocomplete
// ---------------------------------------------------------------------------

const RX_COMPLETIONS: &[&str] = &[
    "let", "mut", "const", "global", "fn", "return", "give", "say", "show", "print", "if", "else",
    "while", "for", "repeat", "bench", "loop", "break", "continue", "struct", "enum", "trait",
    "impl", "use", "crate", "rust", "where", "select", "and", "or", "not", "true", "false",
    "match", "text", "int", "float", "num", "list", "map", "len", "push", "pop", "read_line",
    "read_file", "write_file", "append_file", "args", "format", "range", "sort", "split", "join",
    "trim", "parse_int", "parse_float", "time", "sleep", "exit", "env", "now", "min", "max", "abs",
    "try", "catch", "fail", "parallel", "spawn", "math", "sys", "net", "json", "file", "os", "timer",
    "when", "otherwise", "count", "from", "to", "each", "times", "wait", "save", "append", "with",
    "average", "biggest", "smallest", "total_of", "reverse", "length", "web", "open_url", "ask_yes_no",
    "import", "model", "on", "bytes", "csv", "vec", "pat", "http", "mat", "ai", "tbl", "sec", "time", "sys", "viz", "choice", "case", "default", "assert", "test", "db", "ui", "watch", "rep", "par", "go", "io",
];

const RUST_COMPLETIONS: &[&str] = &[
    "fn", "let", "mut", "const", "struct", "enum", "trait", "impl", "pub", "use", "crate", "mod",
    "match", "if", "else", "while", "for", "loop", "return", "break", "continue", "true", "false",
    "Some", "None", "Ok", "Err", "String", "Vec", "HashMap", "Option", "Result", "println!",
    "print!", "format!", "vec!", "panic!", "assert!", "assert_eq!", "read_line", "stdin", "stdout",
    "stderr", "fs", "io", "env", "args", "iter", "collect", "map", "filter", "unwrap", "expect",
    "to_string", "parse", "as_str", "as_bytes", "len", "push", "pop", "insert", "remove", "contains",
];

/// Prefix immediately before the caret (word characters only).
pub fn completion_prefix(text: &str, caret_char: usize) -> (usize, String) {
    let caret_byte = byte_of_char(text, caret_char);
    let before = &text[..caret_byte];
    let mut start = caret_byte;
    for (byte, c) in before.char_indices().rev() {
        if is_word_char(c) {
            start = byte;
        } else {
            break;
        }
    }
    let prefix = text[start..caret_byte].to_string();
    (char_of_byte(text, start), prefix)
}

/// Ranked completion candidates for the word being typed.
pub fn completions(text: &str, prefix: &str, language: Language, limit: usize) -> Vec<String> {
    if prefix.is_empty() {
        return Vec::new();
    }
    let mut seen = Vec::<String>::new();
    let base: &[&str] = match language {
        Language::Runex => RX_COMPLETIONS,
        Language::Rust => RUST_COMPLETIONS,
        _ => &[],
    };
    for &word in base {
        if word.starts_with(prefix) && word != prefix && !seen.iter().any(|s| s == word) {
            seen.push(word.to_string());
        }
    }
    // Words already present in the document (snake_case identifiers).
    let mut doc_words: Vec<String> = Vec::new();
    let mut current = String::new();
    for c in text.chars() {
        if is_word_char(c) {
            current.push(c);
        } else {
            if current.len() >= 3
                && current.starts_with(prefix)
                && current != prefix
                && !doc_words.iter().any(|s| s == &current)
            {
                doc_words.push(current.clone());
            }
            current.clear();
        }
    }
    if current.len() >= 3
        && current.starts_with(prefix)
        && current != prefix
        && !doc_words.iter().any(|s| s == &current)
    {
        doc_words.push(current);
    }
    doc_words.sort();
    for word in doc_words {
        if !seen.iter().any(|s| s == &word) {
            seen.push(word);
        }
    }
    seen.truncate(limit);
    seen
}

// ---------------------------------------------------------------------------
// Document
// ---------------------------------------------------------------------------

#[derive(Clone, Debug)]
pub struct Document {
    pub id: u64,
    pub path: PathBuf,
    pub text: String,
    pub language: Language,
    pub dirty: bool,
    pub saved_hash: u64,
    pub cursor: usize,
    pub cursor_line: usize,
    pub cursor_col: usize,
    pub selection: usize,
    pub find: FindState,
    pub completion_open: bool,
    pub completion_items: Vec<String>,
    pub completion_selected: usize,
    pub completion_start: usize,
    pub pending_goto: Option<(usize, usize)>,
    pub scroll_target: Option<usize>,
    pub read_only: bool,
    /// Which sidebar section last had a claim on this document (for inspector).
    pub outline_line: usize,
    /// 1-based line numbers with active debugger breakpoints.
    pub breakpoints: std::collections::BTreeSet<usize>,
    /// 1-based line where the live debugger is currently paused.
    pub paused_line: Option<usize>,
}

fn fnv1a(bytes: &[u8]) -> u64 {
    let mut hash = 0xcbf2_9ce4_8422_2325u64;
    for &b in bytes {
        hash ^= b as u64;
        hash = hash.wrapping_mul(0x1000_0000_01b3);
    }
    hash
}

impl Document {
    pub fn new(id: u64, path: PathBuf, text: String) -> Self {
        let language = Language::from_path(&path);
        let saved_hash = fnv1a(text.as_bytes());
        let (line, col) = line_col(&text, 0);
        Self {
            id,
            path,
            text,
            language,
            dirty: false,
            saved_hash,
            cursor: 0,
            cursor_line: line + 1,
            cursor_col: col + 1,
            selection: 0,
            find: FindState::default(),
            completion_open: false,
            completion_items: Vec::new(),
            completion_selected: 0,
            completion_start: 0,
            pending_goto: None,
            scroll_target: None,
            read_only: false,
            outline_line: 1,
            breakpoints: std::collections::BTreeSet::new(),
            paused_line: None,
        }
    }

    pub fn title(&self) -> String {
        self.path
            .file_name()
            .and_then(|s| s.to_str())
            .unwrap_or("untitled")
            .to_string()
    }

    pub fn mark_saved(&mut self) {
        self.saved_hash = fnv1a(self.text.as_bytes());
        self.dirty = false;
    }

    pub fn mark_dirty(&mut self) {
        self.dirty = fnv1a(self.text.as_bytes()) != self.saved_hash;
    }

    pub fn toggle_breakpoint(&mut self, line: usize) -> bool {
        let ln = line.max(1);
        if !self.breakpoints.remove(&ln) {
            self.breakpoints.insert(ln);
            true
        } else {
            false
        }
    }

    pub fn goto_line(&mut self, line: usize) {
        let starts = line_starts(&self.text);
        let idx = line.saturating_sub(1).min(starts.len().saturating_sub(1));
        let byte = starts.get(idx).copied().unwrap_or(0);
        let ch = char_of_byte(&self.text, byte);
        self.pending_goto = Some((ch, ch));
        self.scroll_target = Some(line.saturating_sub(1));
    }

    pub fn goto_char(&mut self, char_index: usize) {
        let ch = char_index.min(char_count(&self.text));
        self.pending_goto = Some((ch, ch));
        let byte = byte_of_char(&self.text, ch);
        self.scroll_target = Some(line_col(&self.text, byte).0);
    }

    pub fn refresh_matches(&self) -> Vec<FindMatch> {
        find_matches(
            &self.text,
            &self.find.query,
            self.find.match_case,
            self.find.whole_word,
        )
    }

    pub fn jump_find(&mut self, forward: bool) -> usize {
        let matches = self.refresh_matches();
        if matches.is_empty() {
            self.find.current = 0;
            return 0;
        }
        let cursor = self.cursor;
        let index = if forward {
            matches
                .iter()
                .position(|m| m.start > cursor)
                .unwrap_or(0)
        } else {
            matches
                .iter()
                .rposition(|m| m.end <= cursor.saturating_add(1))
                .unwrap_or(matches.len() - 1)
        };
        self.find.current = index;
        let m = matches[index];
        self.pending_goto = Some(m.range());
        let line = line_col(&self.text, byte_of_char(&self.text, m.start)).0;
        self.scroll_target = Some(line);
        matches.len()
    }

    pub fn find_match_count(&self) -> usize {
        self.refresh_matches().len()
    }

    pub fn replace_current(&mut self) -> bool {
        let matches = self.refresh_matches();
        if matches.is_empty() {
            return false;
        }
        let index = self.find.current.min(matches.len() - 1);
        let m = matches[index];
        let out = replace_range(&self.text, m.start, m.end, &self.find.replacement);
        let range = out.range();
        self.text = out.text;
        self.pending_goto = Some(range);
        self.mark_dirty();
        true
    }

    pub fn replace_all(&mut self) -> usize {
        let matches = self.refresh_matches();
        if matches.is_empty() {
            return 0;
        }
        let mut text = String::with_capacity(self.text.len());
        let mut cursor_byte = 0usize;
        for m in &matches {
            let s = byte_of_char(&self.text, m.start);
            let e = byte_of_char(&self.text, m.end);
            text.push_str(&self.text[cursor_byte..s]);
            text.push_str(&self.find.replacement);
            cursor_byte = e;
        }
        text.push_str(&self.text[cursor_byte..]);
        let count = matches.len();
        self.text = text;
        self.mark_dirty();
        count
    }

    pub fn accept_completion(&mut self, item: &str) {
        let end = self.cursor;
        let start = self.completion_start.min(end);
        let out = replace_range(&self.text, start, end, item);
        let range = out.range();
        self.text = out.text;
        self.completion_open = false;
        self.completion_items.clear();
        self.pending_goto = Some(range);
        self.mark_dirty();
    }

    pub fn apply_outcome(&mut self, out: EditOutcome) {
        self.text = out.text;
        self.pending_goto = Some((out.sel_start, out.sel_end));
        self.mark_dirty();
    }
}

// ---------------------------------------------------------------------------
// Rendering
// ---------------------------------------------------------------------------

#[derive(Clone, Debug, Default)]
pub struct EditorStats {
    pub changed: bool,
    pub cursor_line: usize,
    pub cursor_col: usize,
    pub selection: usize,
    pub focused: bool,
}

/// State for the completion popup rendered in a floating area.
struct PopupRequest {
    pos: Pos2,
    items: Vec<String>,
    selected: usize,
    anchor: Pos2,
}

fn editor_id(doc_id: u64) -> Id {
    Id::new(("runex-editor", doc_id))
}

fn find_bar(ui: &mut Ui, doc: &mut Document, pal: &ThemePalette) {
    let mut close = false;
    let mut jump: Option<bool> = None;
    let mut replace_one = false;
    let mut replace_all = false;
    let query_id = Id::new(("find-query", doc.id));
    if doc.find.focus_query {
        ui.memory_mut(|m| m.request_focus(query_id));
        doc.find.focus_query = false;
    }
    egui::Frame::none()
        .fill(pal.card_bg)
        .inner_margin(Margin::symmetric(8.0, 5.0))
        .stroke(Stroke::new(1.0_f32, pal.border_soft))
        .show(ui, |ui| {
            ui.horizontal(|ui| {
                ui.spacing_mut().item_spacing.x = 6.0;
                ui.add(
                    TextEdit::singleline(&mut doc.find.query)
                        .id(query_id)
                        .hint_text("Find")
                        .desired_width(190.0)
                        .font(FontId::proportional(12.5)),
                );
                let count = doc.find_match_count();
                let label = if doc.find.query.is_empty() {
                    "0".to_string()
                } else {
                    format!("{}/{}", count.min(doc.find.current + 1), count)
                };
                ui.label(
                    egui::RichText::new(label)
                        .size(11.0)
                        .color(pal.text_muted),
                );
                if ui
                    .small_button("Aa")
                    .on_hover_text("Match case")
                    .clicked()
                {
                    doc.find.match_case = !doc.find.match_case;
                }
                if ui
                    .small_button("ab")
                    .on_hover_text("Whole word")
                    .clicked()
                {
                    doc.find.whole_word = !doc.find.whole_word;
                }
                if ui.small_button("Prev").on_hover_text("Previous (Shift+F3)").clicked() {
                    jump = Some(false);
                }
                if ui.small_button("Next").on_hover_text("Next (F3)").clicked() {
                    jump = Some(true);
                }
                if ui
                    .small_button(if doc.find.replace_mode { "Hide Repl" } else { "Replace" })
                    .on_hover_text("Toggle replace")
                    .clicked()
                {
                    doc.find.replace_mode = !doc.find.replace_mode;
                }
                if ui.small_button("x").on_hover_text("Close (Esc)").clicked() {
                    close = true;
                }
            });
            if doc.find.replace_mode {
                ui.horizontal(|ui| {
                    ui.spacing_mut().item_spacing.x = 6.0;
                    let rid = Id::new(("replace-query", doc.id));
                    ui.add(
                        TextEdit::singleline(&mut doc.find.replacement)
                            .id(rid)
                            .hint_text("Replace with")
                            .desired_width(190.0)
                            .font(FontId::proportional(12.5)),
                    );
                    if ui.small_button("Replace").clicked() {
                        replace_one = true;
                    }
                    if ui.small_button("Replace all").clicked() {
                        replace_all = true;
                    }
                });
            }
        });
    if let Some(forward) = jump {
        doc.jump_find(forward);
    }
    if replace_one {
        doc.replace_current();
    }
    if replace_all {
        doc.replace_all();
    }
    if close {
        doc.find.open = false;
    }
}

fn begin_edit(ctx: &egui::Context, doc: &Document, id: Id) -> (egui::widgets::text_edit::TextEditState, usize, usize) {
    let state = egui::widgets::text_edit::TextEditState::load(ctx, id)
        .unwrap_or_default();
    let (start, end) = state
        .cursor
        .char_range()
        .map(|r| {
            let [min, max] = r.sorted();
            (min.index, max.index)
        })
        .unwrap_or((doc.cursor, doc.cursor));
    (state, start, end)
}

fn set_cursor(state: &mut egui::widgets::text_edit::TextEditState, start: usize, end: usize) {
    state
        .cursor
        .set_char_range(Some(egui::text::CCursorRange::two(
            egui::text::CCursor::new(start),
            egui::text::CCursor::new(end),
        )));
}

fn add_undo(
    ctx: &egui::Context,
    state: &mut egui::widgets::text_edit::TextEditState,
    doc: &Document,
    start: usize,
    end: usize,
) {
    let mut undoer = state.undoer();
    undoer.add_undo(&(
        egui::text::CCursorRange::two(
            egui::text::CCursor::new(start),
            egui::text::CCursor::new(end),
        ),
        doc.text.clone(),
    ));
    state.set_undoer(undoer);
    let _ = ctx;
}

/// Draw a complete editor for `doc`, including find bar, gutter, syntax
/// highlighting, smart indent, auto-pairing and completion popup.
pub fn show(ui: &mut Ui, doc: &mut Document, pal: &ThemePalette, font_size: f32) -> EditorStats {
    let mut stats = EditorStats::default();
    let id = editor_id(doc.id);
    let font = FontId::monospace(font_size);
    let row_h = ui.fonts(|f| f.row_height(&font));
    let char_w = ui.fonts(|f| f.glyph_width(&font, '0')).max(4.0);

    if doc.find.open {
        find_bar(ui, doc, pal);
    }

    let (mut state, sel_start, sel_end) = begin_edit(ui.ctx(), doc, id);
    let focused = ui.memory(|m| m.has_focus(id));

    // Pending navigation (diagnostics, find, outline).
    if let Some((s, e)) = doc.pending_goto.take() {
        let maxc = char_count(&doc.text);
        let s = s.min(maxc);
        let e = e.min(maxc);
        set_cursor(&mut state, s, e);
        state.clone().store(ui.ctx(), id);
        doc.scroll_target = doc
            .scroll_target
            .or_else(|| Some(line_col(&doc.text, byte_of_char(&doc.text, s)).0));
    }

    let mut handled = false;

    // --- Completion keyboard handling -------------------------------------
    if focused && doc.completion_open && !doc.completion_items.is_empty() {
        let mut close = false;
        let mut accept: Option<String> = None;
        ui.input_mut(|i| {
            if i.consume_key(Modifiers::NONE, Key::ArrowDown) {
                doc.completion_selected =
                    (doc.completion_selected + 1) % doc.completion_items.len();
                handled = true;
            }
            if i.consume_key(Modifiers::NONE, Key::ArrowUp) {
                doc.completion_selected = if doc.completion_selected == 0 {
                    doc.completion_items.len() - 1
                } else {
                    doc.completion_selected - 1
                };
                handled = true;
            }
            if i.consume_key(Modifiers::NONE, Key::Escape) {
                close = true;
                handled = true;
            }
            if i.consume_key(Modifiers::NONE, Key::Enter)
                || i.consume_key(Modifiers::NONE, Key::Tab)
            {
                accept = doc.completion_items.get(doc.completion_selected).cloned();
                handled = true;
            }
        });
        if close {
            doc.completion_open = false;
            doc.completion_items.clear();
        }
        if let Some(item) = accept {
            let end = doc.cursor;
            let start = doc.completion_start.min(end);
            add_undo(ui.ctx(), &mut state, doc, start, end);
            doc.accept_completion(&item);
            set_cursor(
                &mut state,
                doc.cursor_after_edit(),
                doc.cursor_after_edit(),
            );
            state.clone().store(ui.ctx(), id);
            stats.changed = true;
            handled = true;
        }
    }

    // --- Smart Tab / Shift+Tab --------------------------------------------
    if focused && !handled {
        let mut do_indent = 0i8;
        ui.input_mut(|i| {
            if i.consume_key(Modifiers::NONE, Key::Tab) {
                do_indent = 1;
            } else if i.consume_key(Modifiers::SHIFT, Key::Tab) {
                do_indent = -1;
            }
        });
        if do_indent != 0 {
            add_undo(ui.ctx(), &mut state, doc, sel_start, sel_end);
            let out = indent_selection(&doc.text, sel_start, sel_end, do_indent < 0, 4);
            doc.apply_outcome(out);
            if do_indent > 0 && sel_start == sel_end {
                let c = doc.cursor_after_edit();
                set_cursor(&mut state, c, c);
            } else {
                let (s, e) = doc.pending_selection();
                set_cursor(&mut state, s, e);
            }
            state.clone().store(ui.ctx(), id);
            stats.changed = true;
            handled = true;
        }
    }

    // --- Smart Enter -------------------------------------------------------
    if focused && !handled && !doc.completion_open {
        let mut newline = false;
        ui.input_mut(|i| {
            if i.consume_key(Modifiers::NONE, Key::Enter) {
                newline = true;
            }
        });
        if newline {
            add_undo(ui.ctx(), &mut state, doc, sel_start, sel_end);
            let out = newline_edit(&doc.text, sel_start, sel_end);
            doc.apply_outcome(out);
            let (s, e) = doc.pending_selection();
            set_cursor(&mut state, s, e);
            state.clone().store(ui.ctx(), id);
            stats.changed = true;
            handled = true;
        }
    }

    // --- Toggle comment ----------------------------------------------------
    if focused && !handled {
        let mut toggle = false;
        ui.input_mut(|i| {
            if i.consume_key(Modifiers::CTRL, Key::Slash) {
                toggle = true;
            }
        });
        if toggle {
            add_undo(ui.ctx(), &mut state, doc, sel_start, sel_end);
            let out = toggle_comment(&doc.text, sel_start, sel_end, doc.language);
            doc.apply_outcome(out);
            let (s, e) = doc.pending_selection();
            set_cursor(&mut state, s, e);
            state.clone().store(ui.ctx(), id);
            stats.changed = true;
        }
    }

    // Detect text-producing input before the widget draws, so auto-pair has a
    // trustworthy "before" snapshot without cloning every frame.
    let typed_events = ui.input(|i| {
        i.events
            .iter()
            .any(|e| matches!(e, egui::Event::Text(_) | egui::Event::Paste(_)))
    });
    let pre_text = if focused && typed_events {
        Some(doc.text.clone())
    } else {
        None
    };
    let pre_range = (sel_start, sel_end);

    // --- Scroll area with gutter + text -----------------------------------
    let scroll_id = Id::new(("editor-scroll", doc.id));
    let lines = line_count(&doc.text);
    let digits = lines.max(1).to_string().len().max(2);
    let gutter_w = 24.0 + digits as f32 * char_w + 12.0;
    let text_h = (lines.max(1) as f32 * row_h + 24.0).max(ui.available_height());

    let mut pending_popup: Option<PopupRequest> = None;

    egui::Frame::none()
        .fill(pal.editor_bg)
        .show(ui, |ui| {
            ScrollArea::both()
                .id_salt(scroll_id)
                .auto_shrink([false, false])
                .show(ui, |ui| {
                    ui.horizontal_top(|ui| {
                        ui.spacing_mut().item_spacing.x = 0.0;
                        // Gutter (clickable for debugger breakpoints)
                        let (gutter_rect, gutter_resp) =
                            ui.allocate_exact_size(Vec2::new(gutter_w, text_h), Sense::click());
                        let text_top = gutter_rect.top() + 10.0;
                        if gutter_resp.clicked() {
                            if let Some(pos) = gutter_resp.interact_pointer_pos() {
                                if pos.y >= text_top {
                                    let clicked_ln = (((pos.y - text_top) / row_h).floor() as usize + 1).clamp(1, lines.max(1));
                                    doc.toggle_breakpoint(clicked_ln);
                                }
                            }
                        }
                        if gutter_resp.hovered() {
                            ui.ctx().set_cursor_icon(egui::CursorIcon::PointingHand);
                        }
                        let painter = ui.painter();
                        painter.rect_filled(gutter_rect, Rounding::ZERO, pal.gutter_bg);
                        painter.line_segment(
                            [
                                Pos2::new(gutter_rect.right() - 0.5, gutter_rect.top()),
                                Pos2::new(gutter_rect.right() - 0.5, gutter_rect.bottom()),
                            ],
                            Stroke::new(1.0_f32, pal.border_soft),
                        );
                        let clip = ui.clip_rect().intersect(gutter_rect);
                        let first = ((clip.top() - text_top) / row_h)
                            .floor()
                            .max(0.0) as usize;
                        let last = (((clip.bottom() - text_top) / row_h).ceil() as usize)
                            .min(lines);
                        let num_font = FontId::monospace((font_size - 1.0).max(9.0));
                        for line in first..last {
                            let ln = line + 1;
                            let y = text_top + line as f32 * row_h;
                            let is_paused = doc.paused_line == Some(ln);
                            let is_bp = doc.breakpoints.contains(&ln);
                            if is_paused {
                                let hi = egui::Rect::from_min_size(
                                    Pos2::new(gutter_rect.left(), y),
                                    Vec2::new(gutter_rect.width(), row_h),
                                );
                                painter.rect_filled(hi, Rounding::ZERO, pal.warning.gamma_multiply(0.28));
                            }
                            if is_bp {
                                painter.circle_filled(
                                    Pos2::new(gutter_rect.left() + 9.0, y + row_h * 0.5),
                                    4.0,
                                    pal.danger,
                                );
                            } else if is_paused {
                                painter.circle_filled(
                                    Pos2::new(gutter_rect.left() + 9.0, y + row_h * 0.5),
                                    3.5,
                                    pal.warning,
                                );
                            }
                            let active = ln == doc.cursor_line;
                            let color = if is_paused { pal.warning } else if active { pal.accent } else { pal.text_dim };
                            painter.text(
                                Pos2::new(gutter_rect.right() - 8.0, y),
                                Align2::RIGHT_TOP,
                                format!("{}", ln),
                                num_font.clone(),
                                color,
                            );
                        }

                        // Text editor
                        let language = doc.language;
                        let pal_c = pal.clone();
                        let font_c = font.clone();
                        let mut layouter =
                            move |ui: &Ui, text: &str, _wrap_width: f32| -> std::sync::Arc<egui::Galley> {
                                let job: LayoutJob =
                                    highlighter::layout_job(text, language, &pal_c, font_c.clone(), f32::INFINITY);
                                ui.fonts(|f| f.layout_job(job))
                            };
                        let mut edit = TextEdit::multiline(&mut doc.text)
                            .id(id)
                            .font(font.clone())
                            .text_color(pal.text)
                            .desired_width(f32::INFINITY)
                            .desired_rows(1)
                            .margin(Margin::symmetric(10.0, 10.0))
                            .frame(false)
                            .lock_focus(true)
                            .layouter(&mut layouter);
                        if doc.read_only {
                            edit = edit.interactive(false);
                        }
                        let output = edit.show(ui);
                        if output.response.changed() {
                            stats.changed = true;
                        }
                        let mut out_state = output.state.clone();
                        if let Some(range) = out_state.cursor.char_range() {
                            let [min, max] = range.sorted();
                            doc.cursor = max.index;
                            let byte = byte_of_char(&doc.text, max.index);
                            let (line, col) = line_col(&doc.text, byte);
                            doc.cursor_line = line + 1;
                            doc.cursor_col = col + 1;
                            doc.selection = max.index.abs_diff(min.index);
                        }
                        stats.focused = output.response.has_focus();

                        // --- Auto-pairing -----------------------------------
                        if let (Some(before), true) = (pre_text.as_ref(), output.response.has_focus()) {
                            if before != &doc.text && pre_range.0 == pre_range.1 && !doc.read_only {
                                if let Some((insert_byte, inserted)) =
                                    single_insertion(before, &doc.text)
                                {
                                    let (new_text, caret, changed) = apply_auto_pair(
                                        &doc.text,
                                        insert_byte,
                                        inserted,
                                        doc.language == Language::Runex,
                                    );
                                    if changed {
                                        doc.text = new_text;
                                        set_cursor(&mut out_state, caret, caret);
                                        stats.changed = true;
                                        doc.cursor = caret;
                                    }
                                }
                            }
                        }

                        // --- Find scrolling ---------------------------------
                        if let Some(line) = doc.scroll_target.take() {
                            if let Some(row) = output.galley.rows.get(line.min(output.galley.rows.len().saturating_sub(1))) {
                                let rect = row.rect.translate(output.galley_pos.to_vec2());
                                ui.scroll_to_rect(rect, Some(Align::Center));
                            }
                        }

                        // --- Completion popup position ----------------------
                        if output.response.has_focus() && !doc.read_only {
                            let caret = doc.cursor;
                            let (start, prefix) = completion_prefix(&doc.text, caret);
                            let show_now = doc.completion_open
                                || (typed_events && prefix.len() >= 2 && stats.changed);
                            if show_now && !prefix.is_empty() {
                                let items = completions(&doc.text, &prefix, doc.language, 12);
                                if !items.is_empty() {
                                    doc.completion_open = true;
                                    doc.completion_items = items.clone();
                                    doc.completion_start = start;
                                    doc.completion_selected =
                                        doc.completion_selected.min(items.len() - 1);
                                    let row = output
                                        .galley
                                        .rows
                                        .get(doc.cursor_line.saturating_sub(1))
                                        .or_else(|| output.galley.rows.first());
                                    if let Some(row) = row {
                                        let x = row.rect.left()
                                            + doc.cursor_col.saturating_sub(1) as f32 * char_w;
                                        let anchor = Pos2::new(
                                            output.galley_pos.x + x,
                                            output.galley_pos.y + row.rect.bottom(),
                                        );
                                        pending_popup = Some(PopupRequest {
                                            pos: anchor + Vec2::new(0.0, 2.0),
                                            items,
                                            selected: doc.completion_selected,
                                            anchor,
                                        });
                                    }
                                } else {
                                    doc.completion_open = false;
                                }
                            } else {
                                doc.completion_open = false;
                            }
                        }

                        out_state.clone().store(ui.ctx(), id);
                    });
                });
        });

    if stats.changed {
        doc.mark_dirty();
    }

    // --- Completion popup --------------------------------------------------
    if let Some(popup) = pending_popup {
        let screen = ui.ctx().screen_rect();
        let width = 230.0f32;
        let height = (popup.items.len() as f32 * 20.0 + 16.0).min(260.0);
        let mut pos = popup.pos;
        if pos.x + width > screen.right() {
            pos.x = (screen.right() - width - 4.0).max(4.0);
        }
        if pos.y + height > screen.bottom() {
            pos.y = popup.anchor.y - height - 6.0;
        }
        let mut accept_click: Option<String> = None;
        let mut hovered = None;
        egui::Area::new(Id::new(("completion-popup", doc.id)))
            .order(egui::Order::Foreground)
            .fixed_pos(pos)
            .show(ui.ctx(), |ui| {
                egui::Frame::popup(ui.style())
                    .fill(pal.card_bg)
                    .stroke(Stroke::new(1.0_f32, pal.border))
                    .rounding(Rounding::same(6.0))
                    .inner_margin(Margin::same(4.0))
                    .show(ui, |ui| {
                        ui.set_min_width(width);
                        ScrollArea::vertical()
                            .max_height(240.0)
                            .show(ui, |ui| {
                                for (i, item) in popup.items.iter().enumerate() {
                                    let selected = i == popup.selected;
                                    let resp = ui.selectable_label(selected, item);
                                    if resp.hovered() {
                                        hovered = Some(i);
                                    }
                                    if resp.clicked() {
                                        accept_click = Some(item.clone());
                                    }
                                }
                            });
                    });
            });
        if let Some(i) = hovered {
            doc.completion_selected = i;
        }
        if let Some(item) = accept_click {
            doc.accept_completion(&item);
            stats.changed = true;
            ui.ctx().request_repaint();
        }
    }

    // --- Find keyboard shortcuts (while editor focused) --------------------
    if stats.focused {
        let mut jump: Option<bool> = None;
        ui.input_mut(|i| {
            if i.consume_key(Modifiers::NONE, Key::F3) {
                jump = Some(true);
            }
            if i.consume_key(Modifiers::SHIFT, Key::F3) {
                jump = Some(false);
            }
            if i.consume_key(Modifiers::NONE, Key::Escape) && doc.find.open {
                doc.find.open = false;
            }
            if i.consume_key(Modifiers::CTRL, Key::F) {
                doc.find.open = true;
                doc.find.focus_query = true;
            }
        });
        if let Some(forward) = jump {
            if !doc.find.open {
                doc.find.open = true;
            }
            doc.jump_find(forward);
        }
    }

    doc.outline_line = doc.cursor_line;
    stats.cursor_line = doc.cursor_line;
    stats.cursor_col = doc.cursor_col;
    stats.selection = doc.selection;
    stats
}

/// Detect a single-character insertion between two text snapshots.
/// Returns the byte offset of the inserted character and the character.
pub fn single_insertion(before: &str, after: &str) -> Option<(usize, char)> {
    if after.len() <= before.len() {
        return None;
    }
    let b = before.as_bytes();
    let a = after.as_bytes();
    let mut prefix = 0usize;
    while prefix < b.len() && prefix < a.len() && b[prefix] == a[prefix] {
        prefix += 1;
    }
    let mut suffix = 0usize;
    while suffix < b.len() - prefix
        && suffix < a.len() - prefix
        && b[b.len() - 1 - suffix] == a[a.len() - 1 - suffix]
    {
        suffix += 1;
    }
    let inserted_len = after.len() - prefix - suffix;
    let inserted = after.get(prefix..prefix + inserted_len)?;
    let mut chars = inserted.chars();
    let ch = chars.next()?;
    if chars.next().is_some() {
        return None;
    }
    if !before.is_char_boundary(prefix) || !after.is_char_boundary(prefix) {
        return None;
    }
    Some((prefix, ch))
}

impl Document {
    fn cursor_after_edit(&self) -> usize {
        self.pending_goto.map(|(_, e)| e).unwrap_or(self.cursor)
    }

    fn pending_selection(&self) -> (usize, usize) {
        self.pending_goto.unwrap_or((self.cursor, self.cursor))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn utf8_byte_and_char_conversions() {
        let text = "aé✓𝄞z";
        for (ci, (bi, _)) in text.char_indices().enumerate() {
            assert_eq!(byte_of_char(text, ci), bi);
            assert_eq!(char_of_byte(text, bi), ci);
        }
        assert_eq!(byte_of_char(text, 999), text.len());
        assert_eq!(char_of_byte(text, 1), 1);
        assert_eq!(char_of_byte(text, 2), 1);
    }

    #[test]
    fn line_math_handles_final_newline_and_unicode() {
        let text = "one\ntwö\n\nfour✓";
        assert_eq!(line_count(text), 4);
        assert_eq!(line_byte_range(text, 1), (4, 8));
        assert_eq!(line_text(text, 2), "");
        assert_eq!(line_col(text, text.len()), (3, 5));
        assert_eq!(line_col("a\n", 2), (1, 0));
    }

    #[test]
    fn indent_and_outdent_multiline_keep_selection_sane() {
        let text = "alpha\nbeta\nγamma";
        let out = indent_selection(text, 0, char_count(text), false, 4);
        assert_eq!(out.text, "    alpha\n    beta\n    γamma");
        assert_eq!(out.sel_start, 0);
        assert_eq!(out.sel_end, char_count(text) + 12);
        let back = indent_selection(&out.text, out.sel_start, out.sel_end, true, 4);
        assert_eq!(back.text, text);
        assert_eq!(back.sel_end, char_count(text));
    }

    #[test]
    fn tab_without_selection_inserts_at_caret() {
        let out = indent_selection("ab", 1, 1, false, 4);
        assert_eq!(out.text, "a    b");
        assert_eq!((out.sel_start, out.sel_end), (5, 5));
    }

    #[test]
    fn outdent_removes_only_leading_spaces() {
        let text = "      x\n\ty\nplain";
        let out = indent_selection(text, 0, char_count(text), true, 4);
        assert_eq!(out.text, "  x\ny\nplain");
    }

    #[test]
    fn newline_auto_indent_after_brace() {
        let text = "fn main() {\n    let x = 1;\n}";
        // Put the caret right after the opening brace.
        let brace = char_of_byte(text, text.find('{').unwrap() + 1);
        let out = newline_edit(text, brace, brace);
        assert!(out.text.contains("{\n    \n"));
        assert_eq!(out.sel_start, out.sel_end);
    }

    #[test]
    fn newline_between_braces_opens_a_block() {
        let text = "if x {}";
        let at = char_of_byte(text, 6);
        let out = newline_edit(text, at, at);
        assert_eq!(out.text, "if x {\n    \n}");
        assert_eq!(out.sel_end, 11);
        assert!(out.text[..byte_of_char(&out.text, out.sel_end)].ends_with("    "));
    }

    #[test]
    fn auto_pair_and_skip_closing() {
        let (text, caret, changed) = apply_auto_pair("let x = (", 8, '(', true);
        assert!(changed);
        assert_eq!(text, "let x = ()");
        assert_eq!(caret, 9);
        let (text2, caret2, changed2) = apply_auto_pair("let x = ())", 9, ')', true);
        assert!(changed2);
        assert_eq!(text2, "let x = ()");
        assert_eq!(caret2, 10);
        let (_, _, changed3) = apply_auto_pair("x ", 2, '\'', false);
        assert!(!changed3);
    }

    #[test]
    fn toggle_comment_adds_and_removes() {
        let text = "let a = 1;\nlet b = 2;";
        let out = toggle_comment(text, 0, char_count(text), Language::Rust);
        assert_eq!(out.text, "// let a = 1;\n// let b = 2;");
        let back = toggle_comment(&out.text, 0, char_count(&out.text), Language::Rust);
        assert_eq!(back.text, text);
    }

    #[test]
    fn find_matches_are_utf8_safe_and_wrap() {
        let text = "héllo wörld HELLO hello";
        let m = find_matches(text, "hello", false, false);
        assert_eq!(m.len(), 2);
        assert_eq!(m[0].start, 12);
        let m2 = find_matches(text, "wörld", true, false);
        assert_eq!(m2.len(), 1);
        assert_eq!(m2[0].range(), (6, 11));
        let m3 = find_matches("abc abc abcd", "abc", true, true);
        assert_eq!(m3.len(), 2);
    }

    #[test]
    fn replace_one_and_all() {
        let out = replace_range("a✓b✓", 1, 2, "X");
        assert_eq!(out.text, "aXb✓");
        assert_eq!(out.sel_end, 2);
        let mut doc = Document::new(1, PathBuf::from("x.rx"), "say 1\nsay 2\n".into());
        doc.find.query = "say".into();
        doc.find.replacement = "show".into();
        assert_eq!(doc.replace_all(), 2);
        assert_eq!(doc.text, "show 1\nshow 2\n");
    }

    #[test]
    fn completion_prefix_and_candidates() {
        let text = "let counter = 0;\nco";
        let (start, prefix) = completion_prefix(text, char_count(text));
        assert_eq!(prefix, "co");
        assert_eq!(start, 17);
        let items = completions(text, &prefix, Language::Runex, 20);
        assert!(items.iter().any(|s| s == "const"));
        assert!(items.iter().any(|s| s == "counter"));
        assert!(completions("", "x", Language::Runex, 5).is_empty());
    }

    #[test]
    fn single_insertion_detection_is_utf8_safe() {
        assert_eq!(single_insertion("ab", "aXb"), Some((1, 'X')));
        assert_eq!(single_insertion("a✓b", "a✓éb"), Some((4, 'é')));
        assert_eq!(single_insertion("ab", "ab"), None);
        assert_eq!(single_insertion("ab", "aXYb"), None);
        assert_eq!(single_insertion("abc", "ac"), None);
    }

    #[test]
    fn comment_toggle_on_selection_uses_marker() {
        let out = toggle_comment("alpha\nbeta\ngamma", 6, 10, Language::Runex);
        assert_eq!(out.text, "alpha\n// beta\ngamma");
    }

    #[test]
    fn indent_empty_selection_shift_tab_removes_indent() {
        let text = "        value";
        let caret = 8;
        let out = indent_selection(text, caret, caret, true, 4);
        assert_eq!(out.text, "    value");
        assert_eq!(out.sel_end, 4);
    }
}

