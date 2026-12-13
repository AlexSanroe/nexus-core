//! Byte-range syntax tokenizer and egui layout builder.
//!
//! Tokens always cover the entire input exactly once, every boundary is a valid
//! UTF-8 boundary, and adjacent tokens of the same kind are merged. The layout
//! builder can therefore walk tokens without ever slicing mid-character.

use crate::theme::ThemePalette;
use egui::text::LayoutJob;
use egui::{FontId, TextFormat};
use std::path::Path;

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Language {
    Runex,
    Rust,
    Toml,
    Json,
    Asm,
    Markdown,
    Text,
}

impl Language {
    pub fn from_path(path: &Path) -> Language {
        let ext = path
            .extension()
            .and_then(|s| s.to_str())
            .unwrap_or("")
            .to_ascii_lowercase();
        match ext.as_str() {
            "rx" | "runex" | "nx" => Language::Runex,
            "rs" => Language::Rust,
            "toml" | "lock" => Language::Toml,
            "json" => Language::Json,
            "asm" | "s" | "ll" | "ir" => Language::Asm,
            "md" | "markdown" => Language::Markdown,
            _ => Language::Text,
        }
    }

    pub fn label(self) -> &'static str {
        match self {
            Language::Runex => "RX",
            Language::Rust => "RS",
            Language::Toml => "TOML",
            Language::Json => "JSON",
            Language::Asm => "ASM",
            Language::Markdown => "MD",
            Language::Text => "TXT",
        }
    }

    pub fn is_code(self) -> bool {
        matches!(self, Language::Runex | Language::Rust)
    }
}

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum TokenKind {
    Plain,
    Keyword,
    Type,
    String,
    Number,
    Comment,
    Function,
    Macro,
    Punct,
    Var,
    Directive,
}

impl TokenKind {
    pub fn color(self, pal: &ThemePalette) -> egui::Color32 {
        match self {
            TokenKind::Plain | TokenKind::Var => pal.syntax_var,
            TokenKind::Keyword => pal.syntax_keyword,
            TokenKind::Type => pal.syntax_type,
            TokenKind::String => pal.syntax_string,
            TokenKind::Number => pal.syntax_number,
            TokenKind::Comment => pal.syntax_comment,
            TokenKind::Function => pal.syntax_function,
            TokenKind::Macro => pal.syntax_macro,
            TokenKind::Punct => pal.syntax_punct,
            TokenKind::Directive => pal.syntax_directive,
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Token {
    pub start: usize,
    pub end: usize,
    pub kind: TokenKind,
}

impl Token {
    pub fn slice<'a>(&self, code: &'a str) -> &'a str {
        &code[self.start..self.end]
    }
}

const RUST_KEYWORDS: &[&str] = &[
    "as", "async", "await", "break", "const", "continue", "crate", "dyn", "else", "enum", "extern",
    "false", "fn", "for", "if", "impl", "in", "let", "loop", "match", "mod", "move", "mut", "pub",
    "ref", "return", "self", "Self", "static", "struct", "super", "trait", "true", "type",
    "unsafe", "use", "where", "while", "yield", "union", "unsized", "macro_rules", "box", "try",
];

const RX_KEYWORDS: &[&str] = &[
    "let", "mut", "const", "global", "fn", "func", "return", "give", "say", "show", "print", "if",
    "else", "while", "for", "in", "repeat", "bench", "loop", "break", "continue", "struct", "enum",
    "trait", "impl", "use", "crate", "rust", "where", "select", "and", "or", "not", "true", "false",
    "match", "mod", "pub", "type", "static", "union", "async", "await",
    "try", "catch", "fail", "parallel", "spawn",
    "when", "otherwise", "count", "from", "to", "each", "times", "wait", "save", "append", "with",
    "import", "model", "on", "bytes", "par", "go", "io", "csv", "vec", "pat", "http", "mat", "ai", "tbl", "fs", "env", "net", "kv", "zip", "stat", "task", "sec", "time", "sys", "viz", "choice", "case", "default", "assert", "test", "db", "ui", "watch",
];

const RUST_TYPES: &[&str] = &[
    "Str", "String", "Vec", "HashMap", "HashSet", "Option", "Result", "Box", "Rc", "Arc", "Cell",
    "RefCell", "Mutex", "RwLock", "Path", "PathBuf", "File", "Instant", "Duration", "Self",
    "i8", "i16", "i32", "i64", "i128", "isize", "u8", "u16", "u32", "u64", "u128", "usize", "f32",
    "f64", "bool", "char", "str", "Send", "Sync", "Sized", "Iterator", "IntoIterator", "Clone",
    "Copy", "Debug", "Display", "Default", "PartialEq", "Eq", "PartialOrd", "Ord", "Hash",
];

const ASM_REGISTERS: &[&str] = &[
    "rax", "rbx", "rcx", "rdx", "rsi", "rdi", "rbp", "rsp", "r8", "r9", "r10", "r11", "r12",
    "r13", "r14", "r15", "eax", "ebx", "ecx", "edx", "esi", "edi", "ebp", "esp", "r8d", "r9d",
    "r10d", "r11d", "r12d", "r13d", "r14d", "r15d", "ax", "bx", "cx", "dx", "al", "ah", "bl",
    "bh", "cl", "ch", "dl", "dh", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
    "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15", "rip", "eflags",
];

fn is_ident_start(c: char) -> bool {
    c.is_alphabetic() || c == '_' || c == '$'
}

fn is_ident_char(c: char) -> bool {
    c.is_alphanumeric() || c == '_' || c == '$'
}

const ASM_MNEMONICS: &[&str] = &[
    "mov", "movabs", "lea", "push", "pop", "add", "sub", "mul", "imul", "div", "idiv", "inc",
    "dec", "and", "or", "xor", "not", "neg", "shl", "shr", "sar", "sal", "cmp", "test", "jmp",
    "je", "jne", "jz", "jnz", "jg", "jge", "jl", "jle", "ja", "jae", "jb", "jbe", "call", "ret",
    "nop", "leave", "enter", "syscall", "int", "cld", "std", "rep", "movs", "stos", "lods",
    "cmov", "sete", "setne", "setg", "setl", "xchg", "adc", "sbb", "loop", "cmpxchg",
];

fn is_keyword(word: &str, language: Language) -> bool {
    match language {
        Language::Runex => RX_KEYWORDS.contains(&word) || RUST_KEYWORDS.contains(&word),
        Language::Rust => RUST_KEYWORDS.contains(&word),
        _ => false,
    }
}

fn is_type(word: &str) -> bool {
    RUST_TYPES.contains(&word)
        || (word
            .chars()
            .next()
            .map(|c| c.is_uppercase())
            .unwrap_or(false)
            && !word.chars().all(|c| c.is_uppercase()))
}

fn char_at(code: &str, at: usize) -> Option<char> {
    code[at..].chars().next()
}

fn next_char(code: &str, at: usize) -> Option<char> {
    let c = char_at(code, at)?;
    char_at(code, at + c.len_utf8())
}

struct Emitter {
    tokens: Vec<Token>,
}

impl Emitter {
    fn push(&mut self, start: usize, end: usize, kind: TokenKind) {
        if start >= end {
            return;
        }
        if let Some(last) = self.tokens.last_mut() {
            if last.kind == kind && last.end == start {
                last.end = end;
                return;
            }
        }
        self.tokens.push(Token { start, end, kind });
    }
}

fn scan_quoted(code: &str, start: usize, quote: char) -> usize {
    let mut i = start + quote.len_utf8();
    let mut esc = false;
    while i < code.len() {
        let Some(c) = char_at(code, i) else { break };
        if esc {
            esc = false;
            i += c.len_utf8();
            continue;
        }
        if c == '\\' {
            esc = true;
            i += c.len_utf8();
            continue;
        }
        if c == quote {
            return i + c.len_utf8();
        }
        i += c.len_utf8();
    }
    code.len()
}

fn scan_raw_string(code: &str, start: usize) -> Option<usize> {
    // r"..." / r#"..."# / br#"..."#
    let mut i = start;
    let mut prefix = String::new();
    while i < code.len() {
        let c = char_at(code, i)?;
        if c == 'r' || c == 'b' || c == '#' {
            prefix.push(c);
            i += c.len_utf8();
        } else {
            break;
        }
    }
    if !prefix.contains('r') {
        return None;
    }
    let hashes = prefix.chars().filter(|&c| c == '#').count();
    let quote = char_at(code, i)?;
    if quote != '"' {
        return None;
    }
    i += 1;
    while i < code.len() {
        let c = char_at(code, i)?;
        if c == '"' {
            let mut j = i + 1;
            let mut seen = 0usize;
            while seen < hashes && j < code.len() && char_at(code, j) == Some('#') {
                seen += 1;
                j += 1;
            }
            if seen == hashes {
                return Some(j);
            }
        }
        i += c.len_utf8();
    }
    Some(code.len())
}

fn classify_ident(word: &str, code: &str, end: usize, language: Language) -> TokenKind {
    if matches!(language, Language::Runex | Language::Rust) {
        if char_at(code, end) == Some('!') && !word.is_empty() {
            return TokenKind::Macro;
        }
        if is_keyword(word, language) {
            return TokenKind::Keyword;
        }
        if word.starts_with('$') {
            return TokenKind::Macro;
        }
        if char_at(code, end) == Some('(') {
            return TokenKind::Function;
        }
        // Go back over whitespace before `(` for `foo (args)`.
        let mut k = end;
        while k < code.len() {
            match char_at(code, k) {
                Some(c) if c.is_whitespace() && c != '\n' => k += c.len_utf8(),
                Some('(') => return TokenKind::Function,
                _ => break,
            }
        }
        if is_type(word) {
            return TokenKind::Type;
        }
        if matches!(word, "true" | "false" | "None" | "Some" | "Ok" | "Err") {
            return TokenKind::Keyword;
        }
        if language == Language::Runex
            && matches!(
                word,
                "text" | "int" | "float" | "num" | "list" | "map" | "option"
            )
        {
            return TokenKind::Type;
        }
        return TokenKind::Var;
    }
    if language == Language::Asm {
        if ASM_REGISTERS.contains(&word) {
            return TokenKind::Type;
        }
        if ASM_MNEMONICS.contains(&word) {
            return TokenKind::Keyword;
        }
        if char_at(code, end) == Some(':') {
            return TokenKind::Function;
        }
        return TokenKind::Var;
    }
    TokenKind::Plain
}

fn tokenize_json_like(code: &str, language: Language) -> Vec<Token> {
    let mut out = Emitter { tokens: Vec::new() };
    let mut i = 0usize;
    while i < code.len() {
        let c = char_at(code, i).unwrap();
        if c == '\n' || c.is_whitespace() {
            let start = i;
            i += c.len_utf8();
            out.push(start, i, TokenKind::Plain);
            continue;
        }
        if language == Language::Toml && c == '#' {
            let start = i;
            while i < code.len() && char_at(code, i) != Some('\n') {
                i += char_at(code, i).unwrap().len_utf8();
            }
            out.push(start, i, TokenKind::Comment);
            continue;
        }
        if c == '[' && language == Language::Toml {
            let start = i;
            while i < code.len() && char_at(code, i) != Some(']') {
                i += char_at(code, i).unwrap().len_utf8();
            }
            if i < code.len() {
                i += 1;
            }
            out.push(start, i, TokenKind::Type);
            continue;
        }
        if c == '"' || c == '\'' {
            let start = i;
            i = scan_quoted(code, i, c);
            out.push(start, i, TokenKind::String);
            continue;
        }
        if c.is_ascii_digit() || (c == '-' && next_char(code, i).map(|n| n.is_ascii_digit()).unwrap_or(false)) {
            let start = i;
            i += c.len_utf8();
            while i < code.len() {
                let Some(n) = char_at(code, i) else { break };
                if n.is_alphanumeric() || matches!(n, '.' | '_' | '+' | '-') {
                    i += n.len_utf8();
                } else {
                    break;
                }
            }
            out.push(start, i, TokenKind::Number);
            continue;
        }
        if is_ident_start(c) {
            let start = i;
            i += c.len_utf8();
            while i < code.len() {
                let Some(n) = char_at(code, i) else { break };
                if is_ident_char(n) {
                    i += n.len_utf8();
                } else {
                    break;
                }
            }
            let word = &code[start..i];
            // TOML key before `=`
            let mut k = i;
            while k < code.len() && matches!(char_at(code, k), Some(c) if c == ' ' || c == '\t') {
                k += 1;
            }
            let kind = if language == Language::Toml && char_at(code, k) == Some('=') {
                TokenKind::Function
            } else if matches!(word, "true" | "false" | "null") {
                TokenKind::Keyword
            } else {
                TokenKind::Plain
            };
            out.push(start, i, kind);
            continue;
        }
        let start = i;
        i += c.len_utf8();
        out.push(start, i, TokenKind::Punct);
    }
    out.tokens
}

/// Tokenize a full document. Tokens cover `0..code.len()` with no gaps or
/// overlaps, and each range is on UTF-8 character boundaries.
pub fn tokenize(code: &str, language: Language) -> Vec<Token> {
    match language {
        Language::Toml | Language::Json => return tokenize_json_like(code, language),
        Language::Markdown => return tokenize_markdown(code),
        Language::Text => {
            return vec![Token {
                start: 0,
                end: code.len(),
                kind: TokenKind::Plain,
            }]
        }
        _ => {}
    }

    let mut out = Emitter { tokens: Vec::new() };
    let mut i = 0usize;
    let mut block_comment = false;
    while i < code.len() {
        let c = char_at(code, i).unwrap();
        if block_comment {
            let start = i;
            while i < code.len() {
                if code[i..].starts_with("*/") {
                    i += 2;
                    block_comment = false;
                    break;
                }
                let n = char_at(code, i).unwrap();
                i += n.len_utf8();
            }
            out.push(start, i, TokenKind::Comment);
            continue;
        }
        if c == '/' && next_char(code, i) == Some('*') {
            block_comment = true;
            let start = i;
            i += 2;
            while i < code.len() {
                if code[i..].starts_with("*/") {
                    i += 2;
                    block_comment = false;
                    break;
                }
                let n = char_at(code, i).unwrap();
                i += n.len_utf8();
            }
            out.push(start, i, TokenKind::Comment);
            continue;
        }
        if c == '/' && next_char(code, i) == Some('/') {
            let start = i;
            while i < code.len() && char_at(code, i) != Some('\n') {
                i += char_at(code, i).unwrap().len_utf8();
            }
            out.push(start, i, TokenKind::Comment);
            continue;
        }
        if c == '#' && next_char(code, i) == Some('[') {
            let start = i;
            let mut depth = 0i32;
            while i < code.len() {
                let n = char_at(code, i).unwrap();
                match n {
                    '[' => depth += 1,
                    ']' => {
                        depth -= 1;
                        i += 1;
                        if depth == 0 {
                            break;
                        }
                        continue;
                    }
                    '\n' => break,
                    _ => {}
                }
                i += n.len_utf8();
            }
            out.push(start, i, TokenKind::Directive);
            continue;
        }
        if c == '#' && language == Language::Runex {
            let start = i;
            while i < code.len() && char_at(code, i) != Some('\n') {
                i += char_at(code, i).unwrap().len_utf8();
            }
            out.push(start, i, TokenKind::Comment);
            continue;
        }
        if c == '.' && language == Language::Asm {
            let start = i;
            i += 1;
            while i < code.len() {
                let Some(n) = char_at(code, i) else { break };
                if is_ident_char(n) {
                    i += n.len_utf8();
                } else {
                    break;
                }
            }
            out.push(start, i, TokenKind::Directive);
            continue;
        }
        if c == '"' {
            let start = i;
            i = scan_quoted(code, i, '"');
            out.push(start, i, TokenKind::String);
            continue;
        }
        if c == 'r' || c == 'b' {
            if let Some(end) = scan_raw_string(code, i) {
                out.push(i, end, TokenKind::String);
                i = end;
                continue;
            }
        }
        if c == '\'' {
            let start = i;
            let mut end = i + 1;
            let mut simple_char = false;
            if let Some(n) = char_at(code, end) {
                if n == '\\' {
                    end = scan_quoted(code, i, '\'');
                    simple_char = true;
                } else if is_ident_start(n) {
                    end += n.len_utf8();
                    if char_at(code, end) == Some('\'') {
                        end += 1;
                        simple_char = true;
                    }
                } else {
                    end += n.len_utf8();
                    if char_at(code, end) == Some('\'') {
                        end += 1;
                        simple_char = true;
                    } else {
                        end = scan_quoted(code, i, '\'');
                        simple_char = true;
                    }
                }
            }
            if simple_char {
                out.push(start, end, TokenKind::String);
                i = end;
                continue;
            }
            // Lifetime such as 'a: scan the identifier, keep the apostrophe.
            let mut life_end = i + 1;
            while life_end < code.len() {
                let n = char_at(code, life_end).unwrap();
                if is_ident_char(n) {
                    life_end += n.len_utf8();
                } else {
                    break;
                }
            }
            out.push(start, life_end, TokenKind::Var);
            i = life_end;
            continue;
        }
        if c.is_ascii_digit() {
            let start = i;
            i += c.len_utf8();
            while i < code.len() {
                let Some(n) = char_at(code, i) else { break };
                if n.is_alphanumeric() || matches!(n, '.' | '_' | 'x' | 'o' | 'b') {
                    i += n.len_utf8();
                } else {
                    break;
                }
            }
            out.push(start, i, TokenKind::Number);
            continue;
        }
        if is_ident_start(c) {
            let start = i;
            i += c.len_utf8();
            while i < code.len() {
                let Some(n) = char_at(code, i) else { break };
                if is_ident_char(n) {
                    i += n.len_utf8();
                } else {
                    break;
                }
            }
            let word = &code[start..i];
            let kind = classify_ident(word, code, i, language);
            out.push(start, i, kind);
            if kind == TokenKind::Macro && next_char(code, i) == Some('!') {
                let bang = i;
                i += 1;
                out.push(bang, i, TokenKind::Macro);
            }
            continue;
        }
        if c.is_whitespace() {
            let start = i;
            i += c.len_utf8();
            out.push(start, i, TokenKind::Plain);
            continue;
        }
        let start = i;
        i += c.len_utf8();
        out.push(start, i, TokenKind::Punct);
    }
    out.tokens
}

fn tokenize_markdown(code: &str) -> Vec<Token> {
    let mut out = Emitter { tokens: Vec::new() };
    let mut i = 0usize;
    let mut line_start = true;
    while i < code.len() {
        let c = char_at(code, i).unwrap();
        if c == '\n' {
            out.push(i, i + 1, TokenKind::Plain);
            i += 1;
            line_start = true;
            continue;
        }
        if line_start {
            let rest = &code[i..];
            let trimmed = rest.trim_start();
            let offset = rest.len() - trimmed.len();
            if trimmed.starts_with('#') {
                let start = i + offset;
                let mut end = start;
                while end < code.len() && char_at(code, end) != Some('\n') {
                    end += char_at(code, end).unwrap().len_utf8();
                }
                out.push(i, start, TokenKind::Plain);
                out.push(start, end, TokenKind::Directive);
                i = end;
                line_start = false;
                continue;
            }
            if trimmed.starts_with("```") {
                let start = i + offset;
                let mut end = start;
                while end < code.len() && char_at(code, end) != Some('\n') {
                    end += char_at(code, end).unwrap().len_utf8();
                }
                out.push(i, start, TokenKind::Plain);
                out.push(start, end, TokenKind::String);
                i = end;
                line_start = false;
                continue;
            }
        }
        if c == '`' {
            let start = i;
            i += 1;
            while i < code.len() && char_at(code, i) != Some('`') && char_at(code, i) != Some('\n') {
                i += char_at(code, i).unwrap().len_utf8();
            }
            if i < code.len() && char_at(code, i) == Some('`') {
                i += 1;
            }
            out.push(start, i, TokenKind::String);
            line_start = false;
            continue;
        }
        if c == '*' || c == '_' {
            let start = i;
            i += c.len_utf8();
            out.push(start, i, TokenKind::Punct);
            line_start = false;
            continue;
        }
        let start = i;
        while i < code.len() {
            let n = char_at(code, i).unwrap();
            if matches!(n, '`' | '*' | '_' | '\n' | '#') {
                break;
            }
            i += n.len_utf8();
        }
        if i == start {
            i += c.len_utf8();
            out.push(start, i, TokenKind::Plain);
        } else {
            out.push(start, i, TokenKind::Plain);
        }
        line_start = false;
    }
    out.tokens
}

fn format_for(kind: TokenKind, pal: &ThemePalette, font: FontId) -> TextFormat {
    TextFormat::simple(font, kind.color(pal))
}

/// Build a syntax-coloured layout job covering the whole document.
pub fn layout_job(
    code: &str,
    language: Language,
    pal: &ThemePalette,
    font: FontId,
    wrap_width: f32,
) -> LayoutJob {
    let mut job = LayoutJob::default();
    job.wrap.max_width = wrap_width;
    job.wrap.break_anywhere = false;
    job.break_on_newline = true;
    let tokens = tokenize(code, language);
    for token in tokens {
        if token.start >= token.end || token.end > code.len() {
            continue;
        }
        job.append(
            &code[token.start..token.end],
            0.0,
            format_for(token.kind, pal, font.clone()),
        );
    }
    job
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::theme::ThemeKind;

    fn pal() -> ThemePalette {
        ThemeKind::RunexObsidian.palette()
    }

    fn kinds_for(code: &str, language: Language) -> Vec<(String, TokenKind)> {
        tokenize(code, language)
            .into_iter()
            .map(|t| (t.slice(code).to_string(), t.kind))
            .collect()
    }

    #[test]
    fn tokens_cover_input_contiguously() {
        for (code, lang) in [
            ("fn main() { let x = 1; }", Language::Rust),
            ("say \"héllo — ✓\"\n# note\nlet n = 42\n", Language::Runex),
            ("[dependencies]\nregex = { version = \"1\" }\n", Language::Toml),
            ("; comment\nmov rax, 1\n", Language::Asm),
            ("# Title\n**bold** and `code`\n", Language::Markdown),
            ("", Language::Rust),
        ] {
            let tokens = tokenize(code, lang);
            let mut pos = 0usize;
            for t in &tokens {
                assert_eq!(t.start, pos, "gap for {code:?} {lang:?}");
                assert!(t.end > t.start);
                assert!(code.is_char_boundary(t.start));
                assert!(code.is_char_boundary(t.end));
                pos = t.end;
            }
            assert_eq!(pos, code.len(), "incomplete coverage for {code:?}");
        }
    }

    #[test]
    fn rust_keywords_strings_and_comments() {
        let code = "fn main() { // hi\n    let s = \"text\";\n    /* block */ let n = 0x2a;\n}";
        let kinds = kinds_for(code, Language::Rust);
        assert!(kinds.iter().any(|(t, k)| t == "fn" && *k == TokenKind::Keyword));
        assert!(kinds.iter().any(|(t, k)| t == "main" && *k == TokenKind::Function));
        assert!(kinds.iter().any(|(t, k)| t == "\"text\"" && *k == TokenKind::String));
        assert!(kinds.iter().any(|(t, k)| t.contains("// hi") && *k == TokenKind::Comment));
        assert!(kinds.iter().any(|(t, k)| t.contains("/* block */") && *k == TokenKind::Comment));
        assert!(kinds.iter().any(|(t, k)| t == "0x2a" && *k == TokenKind::Number));
    }

    #[test]
    fn runex_hash_comments_and_types() {
        let code = "# café — comment\nlet name: text = \"Ada ✓\"\nsay \"hi {name}\"";
        let kinds = kinds_for(code, Language::Runex);
        assert!(kinds.iter().any(|(t, k)| t.contains("# café") && *k == TokenKind::Comment));
        assert!(kinds.iter().any(|(t, k)| t == "let" && *k == TokenKind::Keyword));
        assert!(kinds.iter().any(|(t, k)| t == "text" && *k == TokenKind::Type));
        assert!(kinds.iter().any(|(t, k)| t == "say" && *k == TokenKind::Keyword));
        assert!(kinds.iter().any(|(t, k)| t.contains("Ada ✓") && *k == TokenKind::String));
    }

    #[test]
    fn raw_strings_and_lifetimes_are_safe() {
        let code = "let s = r#\"raw \" quote\"#;\nfn f<'a>(x: &'a str) -> &'a str { x }";
        let tokens = tokenize(code, Language::Rust);
        assert!(tokens
            .iter()
            .any(|t| t.kind == TokenKind::String && t.slice(code).starts_with("r#\"")));
        let mut pos = 0;
        for t in &tokens {
            assert!(code.is_char_boundary(t.start));
            assert_eq!(t.start, pos);
            pos = t.end;
        }
        assert_eq!(pos, code.len());
    }

    #[test]
    fn asm_labels_registers_directives() {
        let kinds = kinds_for(".text\nmain:\n    mov rax, 42\n", Language::Asm);
        assert!(kinds.iter().any(|(t, k)| t == ".text" && *k == TokenKind::Directive));
        assert!(kinds.iter().any(|(t, k)| t == "main" && *k == TokenKind::Function));
        assert!(kinds.iter().any(|(t, k)| t == "mov" && *k == TokenKind::Keyword));
        assert!(kinds.iter().any(|(t, k)| t == "rax" && *k == TokenKind::Type));
        assert!(kinds.iter().any(|(t, k)| t == "42" && *k == TokenKind::Number));
    }

    #[test]
    fn toml_sections_keys_and_comments() {
        let code = "[package]\nname = \"runex\"\n# c\nversion = \"0.1.0\"\n";
        let kinds = kinds_for(code, Language::Toml);
        assert!(kinds.iter().any(|(t, k)| t == "[package]" && *k == TokenKind::Type));
        assert!(kinds.iter().any(|(t, k)| t == "name" && *k == TokenKind::Function));
        assert!(kinds.iter().any(|(t, k)| t == "\"runex\"" && *k == TokenKind::String));
        assert!(kinds.iter().any(|(t, k)| t.contains("# c") && *k == TokenKind::Comment));
    }

    #[test]
    fn layout_job_keeps_text_identical() {
        let code = "# héllo — ✓\nlet name = \"Wörld\"\nsay \"{name}\"\n";
        let job = layout_job(code, Language::Runex, &pal(), FontId::monospace(13.0), 900.0);
        assert_eq!(job.text, code);
        assert!(!job.sections.is_empty());
        for section in &job.sections {
            assert!(code.is_char_boundary(section.byte_range.start));
            assert!(code.is_char_boundary(section.byte_range.end));
        }
    }

    #[test]
    fn language_from_extension() {
        assert_eq!(Language::from_path(Path::new("a/b/main.rx")), Language::Runex);
        assert_eq!(Language::from_path(Path::new("main.rs")), Language::Rust);
        assert_eq!(Language::from_path(Path::new("Cargo.toml")), Language::Toml);
        assert_eq!(Language::from_path(Path::new("x.asm")), Language::Asm);
        assert_eq!(Language::from_path(Path::new("README.md")), Language::Markdown);
        assert_eq!(Language::from_path(Path::new("no-extension")), Language::Text);
    }
}
