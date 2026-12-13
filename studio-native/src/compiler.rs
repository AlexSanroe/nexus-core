//! Compact RUNEX v2.3 Recursive-Descent AST Compiler Front-End.
//! Stages: Lexer -> Recursive-Descent Parser -> Type Inference & Checker -> Borrow Analyzer.

use crate::transpiler::scan_string_end;
use std::collections::{HashMap, HashSet};
use std::fmt;
use std::fs;
use std::path::Path;

#[derive(Clone, Debug, PartialEq)]
pub enum TokKind {
    Int(i64),
    Float(f64),
    Str(String),
    Ident(String),
    Sym(String),
    Newline,
    Eof,
}

#[derive(Clone, Debug)]
pub struct Token {
    pub kind: TokKind,
    pub line: usize,
    pub col: usize,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum RxType {
    Int,
    Float,
    Text,
    Bool,
    Void,
    List(Box<RxType>),
    Map(Box<RxType>, Box<RxType>),
    Named(String),
    Fn(Vec<RxType>, Box<RxType>),
    Unknown,
}

impl fmt::Display for RxType {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            RxType::Int => write!(f, "int"),
            RxType::Float => write!(f, "float"),
            RxType::Text => write!(f, "text"),
            RxType::Bool => write!(f, "bool"),
            RxType::Void => write!(f, "void"),
            RxType::List(t) => write!(f, "list<{t}>"),
            RxType::Map(k, v) => write!(f, "map<{k}, {v}>"),
            RxType::Named(n) => write!(f, "{n}"),
            RxType::Fn(ps, r) => {
                let s: Vec<String> = ps.iter().map(|p| p.to_string()).collect();
                write!(f, "fn({}) -> {r}", s.join(", "))
            }
            RxType::Unknown => write!(f, "any"),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BorrowState { ReadOnly, Mutated, Unused }
impl fmt::Display for BorrowState {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            BorrowState::ReadOnly => write!(f, "read-only (&T)"),
            BorrowState::Mutated => write!(f, "mutated (&mut T)"),
            BorrowState::Unused => write!(f, "unused"),
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct TypeError { pub line: usize, pub col: usize, pub message: String }

#[derive(Clone, Debug)]
pub struct InferredSymbol {
    pub name: String,
    pub line: usize,
    pub ty: RxType,
    pub borrow: BorrowState,
    pub is_fn: bool,
}

#[derive(Clone, Debug)]
pub struct AnalysisReport {
    pub stmts: Vec<Stmt>,
    pub symbols: Vec<InferredSymbol>,
    pub errors: Vec<TypeError>,
}

impl AnalysisReport {
    pub fn symbol(&self, name: &str) -> Option<&InferredSymbol> {
        self.symbols.iter().find(|s| s.name == name)
    }
    pub fn format_summary(&self) -> String {
        let mut out = format!("AST statements: {}\nInferred symbols ({}):\n", self.stmts.len(), self.symbols.len());
        for s in &self.symbols {
            let tag = if s.is_fn { "fn " } else { "var" };
            out.push_str(&format!("  L{:<3} [{tag}] {:<18} : {:<22} | {}\n", s.line, s.name, s.ty.to_string(), s.borrow));
        }
        if self.errors.is_empty() {
            out.push_str("Type check: OK (0 errors)\n");
        } else {
            out.push_str(&format!("Type errors ({}):\n", self.errors.len()));
            for e in &self.errors {
                out.push_str(&format!("  line {}:{} - {}\n", e.line, e.col, e.message));
            }
        }
        out
    }
}

#[derive(Clone, Debug)]
pub enum Expr {
    Int(i64, usize, usize),
    Float(f64, usize, usize),
    Str(String, usize, usize),
    Bool(bool, usize, usize),
    Ident(String, usize, usize),
    List(Vec<Expr>, usize, usize),
    Map(Vec<(Expr, Expr)>, usize, usize),
    Unary { op: String, rhs: Box<Expr>, line: usize, col: usize },
    Binary { op: String, lhs: Box<Expr>, rhs: Box<Expr>, line: usize, col: usize },
    Pipe { lhs: Box<Expr>, stage: String, arg: Option<Box<Expr>>, line: usize, col: usize },
    Call { callee: Box<Expr>, args: Vec<Expr>, line: usize, col: usize },
    Field { obj: Box<Expr>, field: String, line: usize, col: usize },
    Path { base: String, member: String, line: usize, col: usize },
    Index { obj: Box<Expr>, idx: Box<Expr>, line: usize, col: usize },
    Range { start: Box<Expr>, end: Box<Expr>, inclusive: bool, line: usize, col: usize },
    Lambda { param: String, body: Box<Expr>, line: usize, col: usize },
}

#[allow(dead_code)]
impl Expr {
    fn span(&self) -> (usize, usize) {
        match self {
            Expr::Int(_, l, c) | Expr::Float(_, l, c) | Expr::Str(_, l, c) | Expr::Bool(_, l, c)
            | Expr::Ident(_, l, c) | Expr::List(_, l, c) | Expr::Map(_, l, c)
            | Expr::Unary { line: l, col: c, .. } | Expr::Binary { line: l, col: c, .. }
            | Expr::Pipe { line: l, col: c, .. } | Expr::Call { line: l, col: c, .. }
            | Expr::Field { line: l, col: c, .. } | Expr::Path { line: l, col: c, .. }
            | Expr::Index { line: l, col: c, .. } | Expr::Range { line: l, col: c, .. }
            | Expr::Lambda { line: l, col: c, .. } => (*l, *c),
        }
    }
}

#[derive(Clone, Debug)]
pub enum Stmt {
    Fn { name: String, params: Vec<(String, RxType)>, ret: RxType, body: Vec<Stmt>, expr_body: Option<Expr>, line: usize },
    Model { name: String, fields: Vec<(String, RxType)>, line: usize },
    Choice { name: String, variants: Vec<(String, Vec<RxType>)>, line: usize },
    On { target: String, methods: Vec<Stmt>, line: usize },
    Assign { name: String, ty: Option<RxType>, value: Expr, compound: bool, line: usize },
    Say { value: Expr, line: usize },
    Return { value: Option<Expr>, line: usize },
    Assert { cond: Expr, line: usize },
    For { var: String, iter: Expr, body: Vec<Stmt>, line: usize },
    Block { kind: String, body: Vec<Stmt>, line: usize },
    If { cond: Expr, then_b: Vec<Stmt>, else_b: Vec<Stmt>, line: usize },
    Match { subject: Expr, arms: Vec<Vec<Stmt>>, line: usize },
    Import { path: String, line: usize },
    RawRust { line: usize },
    Expr(Expr, usize),
}

pub fn lex(src: &str) -> Vec<Token> {
    let norm = src.replace("\r\n", "\n").replace('\r', "\n");
    let bytes = norm.as_bytes();
    let mut out = Vec::new();
    let (mut i, mut line, mut col) = (0usize, 1usize, 1usize);

    while i < bytes.len() {
        let ch = norm[i..].chars().next().unwrap();
        if ch == ' ' || ch == '\t' { i += 1; col += 1; continue; }
        if ch == '\n' {
            out.push(Token { kind: TokKind::Newline, line, col });
            i += 1; line += 1; col = 1; continue;
        }
        if ch == '#' || (ch == '/' && bytes.get(i + 1) == Some(&b'/')) {
            while i < bytes.len() && bytes[i] != b'\n' { i += 1; }
            continue;
        }
        if ch == '/' && bytes.get(i + 1) == Some(&b'*') {
            i += 2; col += 2;
            while i + 1 < bytes.len() && !(bytes[i] == b'*' && bytes[i + 1] == b'/') {
                if bytes[i] == b'\n' { line += 1; col = 1; } else { col += 1; }
                i += 1;
            }
            if i + 1 < bytes.len() { i += 2; col += 2; }
            continue;
        }
        if ch == '"' {
            let start_col = col;
            let end = scan_string_end(&norm, i).unwrap_or(bytes.len());
            let raw = &norm[i..end];
            let inner = raw.strip_prefix('"').unwrap_or(raw).strip_suffix('"').unwrap_or(raw).to_string();
            col += raw.chars().count();
            out.push(Token { kind: TokKind::Str(inner), line, col: start_col });
            i = end; continue;
        }
        if ch.is_ascii_digit() {
            let start = i; let start_col = col;
            let mut is_float = false;
            while i < bytes.len() && (bytes[i].is_ascii_digit() || bytes[i] == b'_') { i += 1; col += 1; }
            if i + 1 < bytes.len() && bytes[i] == b'.' && bytes[i + 1].is_ascii_digit() {
                is_float = true; i += 1; col += 1;
                while i < bytes.len() && (bytes[i].is_ascii_digit() || bytes[i] == b'_') { i += 1; col += 1; }
            }
            let num_str = norm[start..i].replace('_', "");
            if !is_float && i < bytes.len() && matches!(bytes[i], b'K' | b'M' | b'B') {
                let mult = match bytes[i] { b'K' => 1_000, b'M' => 1_000_000, _ => 1_000_000_000 };
                i += 1; col += 1;
                let v = num_str.parse::<i64>().unwrap_or(0).saturating_mul(mult);
                out.push(Token { kind: TokKind::Int(v), line, col: start_col });
            } else if is_float {
                out.push(Token { kind: TokKind::Float(num_str.parse::<f64>().unwrap_or(0.0)), line, col: start_col });
            } else {
                out.push(Token { kind: TokKind::Int(num_str.parse::<i64>().unwrap_or(0)), line, col: start_col });
            }
            continue;
        }
        if ch.is_alphabetic() || ch == '_' {
            let start = i; let start_col = col;
            while i < bytes.len() {
                let c = norm[i..].chars().next().unwrap();
                if c.is_alphanumeric() || c == '_' { i += c.len_utf8(); col += 1; } else { break; }
            }
            out.push(Token { kind: TokKind::Ident(norm[start..i].to_string()), line, col: start_col });
            continue;
        }
        let start_col = col;
        let rest = &norm[i..];
        let multi = ["..=", "..", "|>", "=>", "->", "::", "==", "!=", "<=", ">=", "+=", "-=", "*=", "/=", "&&", "||"]
            .iter().find(|op| rest.starts_with(**op)).copied();
        if let Some(op) = multi {
            out.push(Token { kind: TokKind::Sym(op.to_string()), line, col: start_col });
            i += op.len(); col += op.len();
        } else {
            out.push(Token { kind: TokKind::Sym(ch.to_string()), line, col: start_col });
            i += ch.len_utf8(); col += 1;
        }
    }
    out.push(Token { kind: TokKind::Eof, line, col });
    out
}

fn parse_type_name(s: &str) -> RxType {
    match s {
        "int" | "i64" | "i32" | "usize" | "isize" | "u64" | "u32" => RxType::Int,
        "float" | "f64" | "f32" => RxType::Float,
        "text" | "str" | "string" | "String" => RxType::Text,
        "bool" => RxType::Bool,
        "void" => RxType::Void,
        other if !other.is_empty() => RxType::Named(other.to_string()),
        _ => RxType::Unknown,
    }
}

struct Parser { toks: Vec<Token>, pos: usize }

impl Parser {
    fn cur(&self) -> &Token { self.toks.get(self.pos).unwrap_or_else(|| self.toks.last().unwrap()) }
    fn peek(&self, off: usize) -> &Token { self.toks.get(self.pos + off).unwrap_or_else(|| self.toks.last().unwrap()) }
    fn bump(&mut self) -> Token { let t = self.cur().clone(); if self.pos + 1 < self.toks.len() { self.pos += 1; } t }
    fn is_eof(&self) -> bool { matches!(self.cur().kind, TokKind::Eof) }
    fn is_sym(&self, s: &str) -> bool { matches!(&self.cur().kind, TokKind::Sym(x) if x == s) }
    fn is_id(&self, s: &str) -> bool { matches!(&self.cur().kind, TokKind::Ident(x) if x == s) }
    fn eat_sym(&mut self, s: &str) -> bool { if self.is_sym(s) { self.bump(); true } else { false } }
    fn eat_id(&mut self, s: &str) -> bool { if self.is_id(s) { self.bump(); true } else { false } }
    fn skip_nl(&mut self) { while matches!(self.cur().kind, TokKind::Newline) || self.is_sym(";") { self.bump(); } }
    fn skip_to_eol(&mut self) { while !self.is_eof() && !matches!(self.cur().kind, TokKind::Newline) && !self.is_sym("}") { self.bump(); } }

    fn skip_balanced_braces(&mut self) {
        if !self.eat_sym("{") { return; }
        let mut depth = 1i32;
        while !self.is_eof() && depth > 0 {
            if self.is_sym("{") { depth += 1; }
            else if self.is_sym("}") { depth -= 1; }
            self.bump();
        }
    }

    fn parse_program(&mut self) -> Vec<Stmt> {
        let mut out = Vec::new();
        while !self.is_eof() {
            self.skip_nl();
            if self.is_eof() { break; }
            let before = self.pos;
            if let Some(st) = self.parse_stmt() { out.push(st); }
            if self.pos == before { self.bump(); }
        }
        out
    }

    fn parse_block(&mut self) -> Vec<Stmt> {
        let mut out = Vec::new();
        if !self.eat_sym("{") { return out; }
        while !self.is_eof() {
            self.skip_nl();
            if self.eat_sym("}") || self.is_eof() { break; }
            let before = self.pos;
            if let Some(st) = self.parse_stmt() { out.push(st); }
            if self.pos == before { self.bump(); }
        }
        out
    }

    fn parse_type(&mut self) -> RxType {
        if self.eat_sym("[") {
            let inner = self.parse_type();
            self.eat_sym("]");
            return RxType::List(Box::new(inner));
        }
        if let TokKind::Ident(name) = self.cur().kind.clone() {
            self.bump();
            if (name == "list" || name == "Vec") && self.eat_sym("<") {
                let inner = self.parse_type();
                self.eat_sym(">");
                return RxType::List(Box::new(inner));
            }
            if name == "map" && self.eat_sym("<") {
                let k = self.parse_type(); self.eat_sym(","); let v = self.parse_type(); self.eat_sym(">");
                return RxType::Map(Box::new(k), Box::new(v));
            }
            return parse_type_name(&name);
        }
        RxType::Unknown
    }

    fn parse_stmt(&mut self) -> Option<Stmt> {
        let line = self.cur().line;
        self.eat_id("pub");

        if self.is_id("rust") && matches!(&self.peek(1).kind, TokKind::Sym(s) if s == "{") {
            self.bump(); self.skip_balanced_braces();
            return Some(Stmt::RawRust { line });
        }
        if self.eat_id("use") { self.skip_to_eol(); return Some(Stmt::RawRust { line }); }
        if self.eat_id("import") {
            let p = match self.cur().kind.clone() { TokKind::Str(s) => { self.bump(); s } _ => String::new() };
            return Some(Stmt::Import { path: p, line });
        }
        if self.eat_id("fn") || self.eat_id("func") {
            return Some(self.parse_fn(line));
        }
        if self.eat_id("model") || self.eat_id("struct") {
            return Some(self.parse_model(line));
        }
        if self.eat_id("choice") || self.eat_id("enum") {
            return Some(self.parse_choice(line));
        }
        if self.eat_id("on") || self.eat_id("impl") {
            let target = match self.cur().kind.clone() { TokKind::Ident(s) => { self.bump(); s } _ => String::new() };
            let methods = self.parse_block();
            return Some(Stmt::On { target, methods, line });
        }
        if self.eat_id("say") || self.eat_id("show") || self.eat_id("print") {
            let value = self.parse_expr(0);
            return Some(Stmt::Say { value, line });
        }
        if self.eat_id("watch") || self.eat_id("fail") {
            let value = self.parse_expr(0);
            return Some(Stmt::Expr(value, line));
        }
        if self.eat_id("return") || self.eat_id("give") {
            let val = if matches!(self.cur().kind, TokKind::Newline | TokKind::Eof) || self.is_sym("}") {
                None
            } else { Some(self.parse_expr(0)) };
            return Some(Stmt::Return { value: val, line });
        }
        if self.eat_id("assert") {
            let cond = self.parse_expr(0);
            if self.eat_sym(",") { let _ = self.parse_expr(0); }
            return Some(Stmt::Assert { cond, line });
        }
        if self.eat_id("for")
            || (self.is_id("count")
                && matches!(self.peek(1).kind, TokKind::Ident(_))
                && matches!(&self.peek(2).kind, TokKind::Ident(s) if s == "from"))
        {
            if self.is_id("count") { self.bump(); }
            let var = match self.cur().kind.clone() { TokKind::Ident(s) => { self.bump(); s } _ => "_".into() };
            if self.eat_id("in") {
                let iter = self.parse_expr(0);
                let body = self.parse_block();
                return Some(Stmt::For { var, iter, body, line });
            } else if self.eat_id("from") {
                let s = self.parse_expr(0);
                self.eat_id("to");
                let e = self.parse_expr(0);
                let body = self.parse_block();
                return Some(Stmt::For { var, iter: Expr::Range { start: Box::new(s), end: Box::new(e), inclusive: true, line, col: 1 }, body, line });
            } else {
                let iter = self.parse_expr(0);
                let body = self.parse_block();
                return Some(Stmt::For { var, iter, body, line });
            }
        }
        if self.eat_id("parallel") { self.eat_id("for"); return self.parse_par(line); }
        if self.eat_id("par") { return self.parse_par(line); }
        if self.eat_id("rep") || self.eat_id("repeat") {
            let _ = self.parse_expr(0);
            self.eat_id("times");
            let body = self.parse_block();
            return Some(Stmt::Block { kind: "rep".into(), body, line });
        }
        if self.eat_id("go") || self.eat_id("spawn") {
            return Some(Stmt::Block { kind: "go".into(), body: self.parse_block(), line });
        }
        if self.eat_id("bench") || self.eat_id("test") {
            if matches!(self.cur().kind, TokKind::Str(_)) { self.bump(); }
            return Some(Stmt::Block { kind: "block".into(), body: self.parse_block(), line });
        }
        if self.eat_id("try") {
            let mut body = self.parse_block();
            self.skip_nl();
            if self.eat_id("catch") {
                if matches!(self.cur().kind, TokKind::Ident(_)) { self.bump(); }
                body.extend(self.parse_block());
            }
            return Some(Stmt::Block { kind: "try".into(), body, line });
        }
        if self.eat_id("if") || self.eat_id("when") {
            let cond = self.parse_expr(0);
            let then_b = self.parse_block();
            let mut else_b = Vec::new();
            self.skip_nl();
            if self.eat_id("else") || self.eat_id("otherwise") {
                if self.is_id("if") || self.is_id("when") {
                    if let Some(nested) = self.parse_stmt() { else_b.push(nested); }
                } else { else_b = self.parse_block(); }
            }
            return Some(Stmt::If { cond, then_b, else_b, line });
        }
        if self.eat_id("match") {
            let subject = self.parse_expr(0);
            let mut arms = Vec::new();
            if self.eat_sym("{") {
                while !self.is_eof() {
                    self.skip_nl();
                    if self.eat_sym("}") || self.is_eof() { break; }
                    if self.eat_id("case") || self.eat_id("default") {
                        while !self.is_eof() && !self.is_sym("=>") && !matches!(self.cur().kind, TokKind::Newline) { self.bump(); }
                        if self.eat_sym("=>") {
                            if self.is_sym("{") { arms.push(self.parse_block()); }
                            else if let Some(s) = self.parse_stmt() { arms.push(vec![s]); }
                        }
                    } else { self.bump(); }
                }
            }
            return Some(Stmt::Match { subject, arms, line });
        }

        // Assignment (`let x = ...`, `x = ...`, `x += ...`)
        let is_let = self.eat_id("let");
        if is_let { self.eat_id("mut"); }
        if let TokKind::Ident(name) = self.cur().kind.clone() {
            let save = self.pos;
            self.bump();
            let ty = if self.eat_sym(":") { Some(self.parse_type()) } else { None };
            if self.eat_sym("=") {
                let value = self.parse_expr(0);
                return Some(Stmt::Assign { name, ty, value, compound: false, line });
            }
            if self.eat_sym("+=") || self.eat_sym("-=") || self.eat_sym("*=") || self.eat_sym("/=") {
                let value = self.parse_expr(0);
                return Some(Stmt::Assign { name, ty, value, compound: true, line });
            }
            self.pos = save;
        }

        let e = self.parse_expr(0);
        Some(Stmt::Expr(e, line))
    }

    fn parse_par(&mut self, line: usize) -> Option<Stmt> {
        let var = match self.cur().kind.clone() { TokKind::Ident(s) => { self.bump(); s } _ => "_".into() };
        self.eat_id("in");
        let iter = self.parse_expr(0);
        let body = self.parse_block();
        Some(Stmt::For { var, iter, body, line })
    }

    fn parse_fn(&mut self, line: usize) -> Stmt {
        let name = match self.cur().kind.clone() { TokKind::Ident(s) => { self.bump(); s } _ => "_anon".into() };
        let mut params = Vec::new();
        if self.eat_sym("(") {
            while !self.is_eof() && !self.is_sym(")") {
                self.skip_nl();
                self.eat_sym("&"); self.eat_id("mut");
                if let TokKind::Ident(pn) = self.cur().kind.clone() {
                    self.bump();
                    let pty = if self.eat_sym(":") { self.parse_type() } else { RxType::Unknown };
                    params.push((pn, pty));
                } else { self.bump(); }
                if !self.eat_sym(",") { break; }
            }
            self.eat_sym(")");
        }
        let ret = if self.eat_sym("->") { self.parse_type() } else { RxType::Unknown };
        if self.eat_sym("=") {
            let expr = self.parse_expr(0);
            Stmt::Fn { name, params, ret, body: Vec::new(), expr_body: Some(expr), line }
        } else {
            let body = self.parse_block();
            Stmt::Fn { name, params, ret, body, expr_body: None, line }
        }
    }

    fn parse_model(&mut self, line: usize) -> Stmt {
        let name = match self.cur().kind.clone() { TokKind::Ident(s) => { self.bump(); s } _ => "_Model".into() };
        let mut fields = Vec::new();
        if self.eat_sym("{") {
            while !self.is_eof() && !self.is_sym("}") {
                self.skip_nl();
                if self.is_sym("}") { break; }
                self.eat_id("pub");
                if let TokKind::Ident(fnm) = self.cur().kind.clone() {
                    self.bump();
                    let fty = if self.eat_sym(":") { self.parse_type() } else { RxType::Unknown };
                    fields.push((fnm, fty));
                    self.eat_sym(",");
                } else { self.bump(); }
            }
            self.eat_sym("}");
        }
        Stmt::Model { name, fields, line }
    }

    fn parse_choice(&mut self, line: usize) -> Stmt {
        let name = match self.cur().kind.clone() { TokKind::Ident(s) => { self.bump(); s } _ => "_Choice".into() };
        let mut variants = Vec::new();
        if self.eat_sym("{") {
            while !self.is_eof() && !self.is_sym("}") {
                self.skip_nl();
                if self.is_sym("}") { break; }
                if let TokKind::Ident(vnm) = self.cur().kind.clone() {
                    self.bump();
                    let mut tys = Vec::new();
                    if self.eat_sym("(") {
                        while !self.is_eof() && !self.is_sym(")") {
                            tys.push(self.parse_type());
                            if !self.eat_sym(",") { break; }
                        }
                        self.eat_sym(")");
                    }
                    variants.push((vnm, tys));
                    self.eat_sym(",");
                } else { self.bump(); }
            }
            self.eat_sym("}");
        }
        Stmt::Choice { name, variants, line }
    }

    fn infix_prec(&self) -> Option<(u8, String)> {
        match &self.cur().kind {
            TokKind::Sym(s) => match s.as_str() {
                "|>" => Some((1, s.clone())),
                "||" => Some((2, s.clone())),
                "&&" => Some((3, s.clone())),
                "==" | "!=" | "<" | "<=" | ">" | ">=" => Some((4, s.clone())),
                ".." | "..=" => Some((5, s.clone())),
                "+" | "-" => Some((6, s.clone())),
                "*" | "/" | "%" => Some((7, s.clone())),
                _ => None,
            },
            TokKind::Ident(s) => match s.as_str() {
                "or" => Some((2, "||".into())),
                "and" => Some((3, "&&".into())),
                "where" => Some((1, "where".into())),
                _ => None,
            },
            _ => None,
        }
    }

    fn parse_expr(&mut self, min_prec: u8) -> Expr {
        let mut lhs = self.parse_unary();
        while let Some((prec, op)) = self.infix_prec() {
            if prec < min_prec { break; }
            let (line, col) = (self.cur().line, self.cur().col);
            self.bump();
            if op == "|>" {
                let stage = match self.cur().kind.clone() {
                    TokKind::Ident(s) => { self.bump(); s }
                    _ => String::new(),
                };
                let arg = if stage == "where" || stage == "map" {
                    Some(Box::new(self.parse_expr(2)))
                } else if self.eat_sym("(") {
                    let mut a = None;
                    if !self.is_sym(")") { a = Some(Box::new(self.parse_expr(0))); while self.eat_sym(",") { let _ = self.parse_expr(0); } }
                    self.eat_sym(")");
                    a
                } else { None };
                lhs = Expr::Pipe { lhs: Box::new(lhs), stage, arg, line, col };
                continue;
            }
            if op == "where" {
                let pred = self.parse_expr(2);
                lhs = Expr::Pipe { lhs: Box::new(lhs), stage: "where".into(), arg: Some(Box::new(pred)), line, col };
                continue;
            }
            let rhs = self.parse_expr(prec + 1);
            if op == ".." || op == "..=" {
                lhs = Expr::Range { start: Box::new(lhs), end: Box::new(rhs), inclusive: op == "..=", line, col };
            } else {
                lhs = Expr::Binary { op, lhs: Box::new(lhs), rhs: Box::new(rhs), line, col };
            }
        }
        lhs
    }

    fn parse_unary(&mut self) -> Expr {
        let (line, col) = (self.cur().line, self.cur().col);
        if self.eat_sym("-") { return Expr::Unary { op: "-".into(), rhs: Box::new(self.parse_unary()), line, col }; }
        if self.eat_sym("!") || self.eat_id("not") { return Expr::Unary { op: "!".into(), rhs: Box::new(self.parse_unary()), line, col }; }
        self.parse_postfix()
    }

    fn parse_postfix(&mut self) -> Expr {
        let mut expr = self.parse_primary();
        loop {
            let (line, col) = (self.cur().line, self.cur().col);
            if self.eat_sym("(") {
                let mut args = Vec::new();
                while !self.is_eof() && !self.is_sym(")") {
                    self.skip_nl();
                    if self.is_sym(")") { break; }
                    args.push(self.parse_expr(0));
                    self.skip_nl();
                    if !self.eat_sym(",") { break; }
                }
                self.eat_sym(")");
                expr = Expr::Call { callee: Box::new(expr), args, line, col };
            } else if self.eat_sym(".") {
                let field = match self.cur().kind.clone() { TokKind::Ident(s) => { self.bump(); s } _ => String::new() };
                expr = Expr::Field { obj: Box::new(expr), field, line, col };
            } else if self.eat_sym("::") {
                let member = match self.cur().kind.clone() { TokKind::Ident(s) => { self.bump(); s } _ => String::new() };
                let base = match expr { Expr::Ident(b, _, _) => b, _ => String::new() };
                expr = Expr::Path { base, member, line, col };
            } else if self.eat_sym("[") {
                let idx = self.parse_expr(0);
                self.eat_sym("]");
                expr = Expr::Index { obj: Box::new(expr), idx: Box::new(idx), line, col };
            } else { break; }
        }
        expr
    }

    fn parse_primary(&mut self) -> Expr {
        let (line, col) = (self.cur().line, self.cur().col);
        match self.cur().kind.clone() {
            TokKind::Int(n) => { self.bump(); Expr::Int(n, line, col) }
            TokKind::Float(f) => { self.bump(); Expr::Float(f, line, col) }
            TokKind::Str(s) => { self.bump(); Expr::Str(s, line, col) }
            TokKind::Ident(s) if s == "true" => { self.bump(); Expr::Bool(true, line, col) }
            TokKind::Ident(s) if s == "false" => { self.bump(); Expr::Bool(false, line, col) }
            TokKind::Ident(s) if s == "map" && matches!(&self.peek(1).kind, TokKind::Sym(b) if b == "{") => {
                self.bump(); self.bump();
                let mut pairs = Vec::new();
                while !self.is_eof() && !self.is_sym("}") {
                    self.skip_nl();
                    if self.is_sym("}") { break; }
                    let k = self.parse_expr(0);
                    self.eat_sym(":");
                    let v = self.parse_expr(0);
                    pairs.push((k, v));
                    self.skip_nl();
                    self.eat_sym(",");
                }
                self.eat_sym("}");
                Expr::Map(pairs, line, col)
            }
            TokKind::Ident(s) => {
                self.bump();
                if self.eat_sym("=>") {
                    let body = self.parse_expr(2);
                    return Expr::Lambda { param: s, body: Box::new(body), line, col };
                }
                Expr::Ident(s, line, col)
            }
            TokKind::Sym(ref s) if s == "(" => {
                self.bump();
                let inner = self.parse_expr(0);
                self.eat_sym(")");
                inner
            }
            TokKind::Sym(ref s) if s == "[" => {
                self.bump();
                let mut items = Vec::new();
                while !self.is_eof() && !self.is_sym("]") {
                    self.skip_nl();
                    if self.is_sym("]") { break; }
                    items.push(self.parse_expr(0));
                    self.skip_nl();
                    if !self.eat_sym(",") { break; }
                }
                self.eat_sym("]");
                Expr::List(items, line, col)
            }
            _ => { Expr::Int(0, line, col) }
        }
    }
}

pub fn parse(src: &str) -> Vec<Stmt> {
    Parser { toks: lex(src), pos: 0 }.parse_program()
}

fn types_strictly_incompatible(expected: &RxType, actual: &RxType) -> bool {
    match (expected, actual) {
        (RxType::Unknown, _) | (_, RxType::Unknown) => false,
        (RxType::Float, RxType::Int) | (RxType::Int, RxType::Float) => false,
        (RxType::Int, RxType::Text | RxType::Bool | RxType::List(_) | RxType::Map(_, _))
        | (RxType::Float, RxType::Text | RxType::Bool | RxType::List(_) | RxType::Map(_, _))
        | (RxType::Text, RxType::Int | RxType::Float | RxType::Bool | RxType::List(_) | RxType::Map(_, _))
        | (RxType::Bool, RxType::Int | RxType::Float | RxType::Text | RxType::List(_) | RxType::Map(_, _)) => true,
        _ => false,
    }
}

struct TypeChecker {
    vars: HashMap<String, (usize, RxType)>,
    reads: HashMap<String, usize>,
    muts: HashSet<String>,
    fns: HashMap<String, (usize, Vec<RxType>, RxType)>,
    models: HashMap<String, Vec<(String, RxType)>>,
    errors: Vec<TypeError>,
    emit_errors: bool,
}

impl TypeChecker {
    fn new(emit_errors: bool) -> Self {
        Self {
            vars: HashMap::new(), reads: HashMap::new(), muts: HashSet::new(),
            fns: HashMap::new(), models: HashMap::new(), errors: Vec::new(), emit_errors,
        }
    }
    fn err(&mut self, line: usize, col: usize, msg: impl Into<String>) {
        if self.emit_errors { self.errors.push(TypeError { line, col, message: msg.into() }); }
    }
    fn register_decls(&mut self, stmts: &[Stmt]) {
        for s in stmts {
            match s {
                Stmt::Fn { name, params, ret, expr_body, line, .. } => {
                    let ptys: Vec<RxType> = params.iter().map(|(_, t)| t.clone()).collect();
                    let rty = if *ret != RxType::Unknown { ret.clone() }
                        else if let Some(eb) = expr_body { self.infer_expr_quick(eb, params) }
                        else { RxType::Unknown };
                    self.fns.insert(name.clone(), (*line, ptys, rty));
                }
                Stmt::Model { name, fields, .. } => { self.models.insert(name.clone(), fields.clone()); }
                _ => {}
            }
        }
    }
    fn infer_expr_quick(&self, e: &Expr, params: &[(String, RxType)]) -> RxType {
        match e {
            Expr::Int(_, _, _) => RxType::Int,
            Expr::Float(_, _, _) => RxType::Float,
            Expr::Str(_, _, _) => RxType::Text,
            Expr::Bool(_, _, _) => RxType::Bool,
            Expr::Ident(n, _, _) => params.iter().find(|(p, _)| p == n).map(|(_, t)| t.clone()).unwrap_or(RxType::Unknown),
            Expr::Binary { op, lhs, rhs, .. } => {
                if matches!(op.as_str(), "==" | "!=" | "<" | "<=" | ">" | ">=" | "&&" | "||") { return RxType::Bool; }
                let lt = self.infer_expr_quick(lhs, params);
                let rt = self.infer_expr_quick(rhs, params);
                if lt == RxType::Float || rt == RxType::Float { RxType::Float } else { RxType::Int }
            }
            _ => RxType::Unknown,
        }
    }
    fn check_stmts(&mut self, stmts: &[Stmt]) {
        for s in stmts { self.check_stmt(s); }
    }
    fn check_stmt(&mut self, s: &Stmt) {
        match s {
            Stmt::Fn { params, body, expr_body, .. } => {
                let saved = self.vars.clone();
                for (pn, pt) in params { self.vars.insert(pn.clone(), (0, pt.clone())); }
                if let Some(eb) = expr_body { let _ = self.check_expr(eb); }
                self.check_stmts(body);
                self.vars = saved;
            }
            Stmt::On { methods, .. } => {
                for m in methods { self.check_stmt(m); }
            }
            Stmt::Assign { name, ty, value, compound, line } => {
                let vt = self.check_expr(value);
                if *compound || self.vars.contains_key(name) {
                    self.muts.insert(name.clone());
                }
                let final_ty = match ty {
                    Some(ann) if *ann != RxType::Unknown => {
                        if types_strictly_incompatible(ann, &vt) {
                            self.err(*line, 1, format!("Cannot assign `{vt}` to `{name}: {ann}`."));
                        }
                        ann.clone()
                    }
                    _ => if vt != RxType::Unknown { vt } else { self.vars.get(name).map(|(_, t)| t.clone()).unwrap_or(RxType::Unknown) },
                };
                self.vars.entry(name.clone()).and_modify(|(_, t)| { if *t == RxType::Unknown { *t = final_ty.clone(); } }).or_insert((*line, final_ty));
            }
            Stmt::Say { value, .. } => { let _ = self.check_expr(value); }
            Stmt::Return { value: Some(v), .. } => { let _ = self.check_expr(v); }
            Stmt::Assert { cond, line } => {
                let ct = self.check_expr(cond);
                if matches!(ct, RxType::Text | RxType::Int | RxType::Float) {
                    self.err(*line, 1, format!("`assert` expects a boolean condition, found `{ct}`."));
                }
            }
            Stmt::For { var, iter, body, line } => {
                let it = self.check_expr(iter);
                let elem = match it { RxType::List(el) => *el, _ => RxType::Int };
                self.vars.insert(var.clone(), (*line, elem));
                self.check_stmts(body);
            }
            Stmt::Block { body, .. } => self.check_stmts(body),
            Stmt::If { cond, then_b, else_b, .. } => {
                let _ = self.check_expr(cond);
                self.check_stmts(then_b);
                self.check_stmts(else_b);
            }
            Stmt::Match { subject, arms, .. } => {
                let _ = self.check_expr(subject);
                for a in arms { self.check_stmts(a); }
            }
            Stmt::Expr(e, _) => { let _ = self.check_expr(e); }
            _ => {}
        }
    }

    fn check_expr(&mut self, e: &Expr) -> RxType {
        match e {
            Expr::Int(_, _, _) => RxType::Int,
            Expr::Float(_, _, _) => RxType::Float,
            Expr::Str(s, _, _) => {
                let bytes = s.as_bytes();
                let mut i = 0usize;
                while i < bytes.len() {
                    if bytes[i] == b'{' {
                        if bytes.get(i + 1) == Some(&b'{') { i += 2; continue; }
                        let start = i + 1;
                        let mut depth = 1i32;
                        let mut p = start;
                        while p < bytes.len() && depth > 0 {
                            if bytes[p] == b'{' { depth += 1; }
                            else if bytes[p] == b'}' { depth -= 1; }
                            p += 1;
                        }
                        if depth == 0 && p > start {
                            for tok in lex(&s[start..p - 1]) {
                                if let TokKind::Ident(id) = tok.kind {
                                    *self.reads.entry(id).or_insert(0) += 1;
                                }
                            }
                            i = p;
                            continue;
                        }
                    }
                    i += 1;
                }
                RxType::Text
            }
            Expr::Bool(_, _, _) => RxType::Bool,
            Expr::Ident(n, _, _) => {
                *self.reads.entry(n.clone()).or_insert(0) += 1;
                self.vars.get(n).map(|(_, t)| t.clone()).unwrap_or(RxType::Unknown)
            }
            Expr::List(items, _, _) => {
                let mut elem = RxType::Unknown;
                for it in items {
                    let t = self.check_expr(it);
                    if elem == RxType::Unknown { elem = t; }
                    else if elem == RxType::Int && t == RxType::Float { elem = RxType::Float; }
                }
                RxType::List(Box::new(elem))
            }
            Expr::Map(pairs, _, _) => {
                let (mut kt, mut vt) = (RxType::Unknown, RxType::Unknown);
                for (k, v) in pairs {
                    let k1 = self.check_expr(k); let v1 = self.check_expr(v);
                    if kt == RxType::Unknown { kt = k1; }
                    if vt == RxType::Unknown { vt = v1; }
                }
                RxType::Map(Box::new(kt), Box::new(vt))
            }
            Expr::Unary { op, rhs, .. } => {
                let t = self.check_expr(rhs);
                if op == "!" { RxType::Bool } else { t }
            }
            Expr::Binary { op, lhs, rhs, line, col } => {
                let lt = self.check_expr(lhs);
                let rt = self.check_expr(rhs);
                if matches!(op.as_str(), "==" | "!=" | "<" | "<=" | ">" | ">=" | "&&" | "||") {
                    return RxType::Bool;
                }
                if matches!(op.as_str(), "-" | "/" | "%" | "*") {
                    if matches!(lt, RxType::Text | RxType::Bool) || matches!(rt, RxType::Text | RxType::Bool) {
                        self.err(*line, *col, format!("Operator `{op}` cannot be applied to `{lt}` and `{rt}`."));
                    }
                }
                if op == "+" && ((lt == RxType::Bool || rt == RxType::Bool) || (lt == RxType::Text && matches!(rt, RxType::Int | RxType::Float)) || (matches!(lt, RxType::Int | RxType::Float) && rt == RxType::Text)) {
                    self.err(*line, *col, format!("Cannot add `{lt}` and `{rt}` (use string interpolation `\"{{x}}\"`)."));
                }
                if lt == RxType::Float || rt == RxType::Float { RxType::Float }
                else if lt == RxType::Int || rt == RxType::Int { RxType::Int }
                else { lt }
            }
            Expr::Pipe { lhs, stage, arg, line, col } => {
                let lt = self.check_expr(lhs);
                if let Some(a) = arg { let _ = self.check_expr(a); }
                let needs_list = matches!(stage.as_str(), "where" | "map" | "sort" | "rev" | "avg" | "sum" | "min" | "max" | "vsum" | "vmean" | "vnorm");
                if needs_list && matches!(lt, RxType::Int | RxType::Float | RxType::Text | RxType::Bool) {
                    self.err(*line, *col, format!("Pipe stage `|> {stage}` requires a list, found `{lt}`."));
                }
                match stage.as_str() {
                    "avg" | "vsum" | "vmean" | "vnorm" => RxType::Float,
                    "len" | "argmax" => RxType::Int,
                    "relu" | "sigmoid" | "softmax" | "zscore" => RxType::List(Box::new(RxType::Float)),
                                __st if __st.starts_with("tbl.filter") || __st.starts_with("tbl.sort") || __st.starts_with("tbl.join") || __st.starts_with("tbl.top") || __st.starts_with("tbl.count_by") => RxType::List(Box::new(RxType::List(Box::new(RxType::Text)))),
                                __st if __st.starts_with("tbl.sum") || __st.starts_with("tbl.avg") || __st.starts_with("stat.median") || __st.starts_with("stat.std") || __st.starts_with("stat.corr") || __st.starts_with("stat.pct") || __st.starts_with("task.psum") || __st.starts_with("task.pdot") || __st.starts_with("ai.pred") => RxType::Float,
                                __st if __st.starts_with("tbl.nums") || __st.starts_with("stat.fft_mag") => RxType::List(Box::new(RxType::Float)),
                                __st if __st.starts_with("tbl.col") => RxType::List(Box::new(RxType::Text)),
                                __st if __st.starts_with("tbl.csv") || __st.starts_with("zip.pack") || __st.starts_with("zip.unpack") || __st.starts_with("sec.sha256") || __st.starts_with("sec.b64e") || __st.starts_with("sec.b64d") || __st.starts_with("sec.hmac") || __st.starts_with("net.get") || __st.starts_with("net.post") => RxType::Text,
                                __st if __st.starts_with("mat.t") || __st.starts_with("mat.mul") || __st.starts_with("mat.pmul") || __st.starts_with("mat.scale") || __st.starts_with("mat.add") => RxType::List(Box::new(RxType::List(Box::new(RxType::Float)))),
                                __st if __st.starts_with("ai.cluster") || __st.starts_with("ai.knn") || __st.starts_with("mat.shape") => RxType::List(Box::new(RxType::Int)),
                    "json" => RxType::Text,
                    "sum" | "min" | "max" => match lt { RxType::List(el) => *el, _ => RxType::Int },
                    "where" | "map" | "sort" | "rev" => lt,
                    other => self.fns.get(other).map(|(_, _, r)| r.clone()).unwrap_or(RxType::Unknown),
                }
            }
            Expr::Call { callee, args, line, col } => {
                let atys: Vec<RxType> = args.iter().map(|a| self.check_expr(a)).collect();
                match callee.as_ref() {
                    Expr::Ident(fname, _, _) => {
                        if let Some((_, ptys, rty)) = self.fns.get(fname).cloned() {
                            if args.len() != ptys.len() {
                                self.err(*line, *col, format!("Function `{fname}` expects {} argument(s), got {}.", ptys.len(), args.len()));
                            } else {
                                for (idx, (exp, got)) in ptys.iter().zip(atys.iter()).enumerate() {
                                    if types_strictly_incompatible(exp, got) {
                                        self.err(*line, *col, format!("Argument {} of `{fname}` expects `{exp}`, got `{got}`.", idx + 1));
                                    }
                                }
                            }
                            return rty;
                        }
                        match fname.as_str() {
                            "average" => RxType::Float,
                            "biggest" | "smallest" | "total" => RxType::Int,
                            _ => RxType::Unknown,
                        }
                    }
                    Expr::Field { obj, field, .. } => {
                        let _ = self.check_expr(obj);
                        if let Expr::Ident(m, _, _) = obj.as_ref() {
                            return match (m.as_str(), field.as_str()) {
                                ("io", "r") | ("pat", "sub") | ("http", "get" | "post") | ("json", "from") | ("bytes", "hex" | "hash") => RxType::Text,
                                ("io", "w" | "a") | ("csv", "w") | ("pat", "match") | ("ui", "confirm") => RxType::Bool,
                                ("vec", "dot" | "sum" | "mean" | "norm") => RxType::Float,
                                ("vec", "add" | "sub" | "scale" | "zeros" | "ones" | "range") | ("pat", "nums") => RxType::List(Box::new(RxType::Float)),
                                ("csv", "p" | "r") => RxType::List(Box::new(RxType::List(Box::new(RxType::Text)))),
                                ("db", "open") => RxType::Named("NxDb".into()),
                                ("json", "p" | "parse") => RxType::Named("NxJsonVal".into()),
                                ("os", "cpus") | ("ai", "argmax") => RxType::Int,
                                ("ai", "cosine" | "mse" | "predict_linear" | "mlp_predict" | "pred") | ("tbl", "sum" | "avg") | ("net", "ping") | ("stat", "median" | "std" | "corr" | "pct") | ("task", "psum" | "pdot") => RxType::Float,
                                ("ai", "relu" | "sigmoid" | "softmax" | "linear" | "fit_linear" | "mlp_train" | "fit" | "zscore") | ("tbl", "nums") | ("stat", "fft_mag") => RxType::List(Box::new(RxType::Float)),
                                ("ai", "knn" | "kmeans" | "cluster") | ("mat", "shape") => RxType::List(Box::new(RxType::Int)),
                                ("tbl", "col") => RxType::List(Box::new(RxType::Text)),
                                ("tbl", "filter" | "count_by" | "sort" | "join" | "top") => RxType::List(Box::new(RxType::List(Box::new(RxType::Text)))),
                                ("sec", "sha256" | "b64e" | "b64d" | "uuid" | "hmac" | "rand_hex") | ("sys", "env" | "cwd" | "exec") | ("tbl", "csv") | ("net", "get" | "post") | ("zip", "pack" | "unpack") | ("kv", "get") => RxType::Text,
                                ("time", "now") | ("task", "cores") => RxType::Int,
                                ("time", "sleep") => RxType::Void,
                                ("viz", "bar" | "line" | "report") | ("fs", "exists" | "mkdir" | "rm") | ("kv", "set" | "del") => RxType::Bool,
("fs", "ls") | ("kv", "keys") => RxType::List(Box::new(RxType::Text)),
                                ("env", "home") => RxType::Text,
("env", "set") => RxType::Void,
                                ("mat", "zeros" | "ones" | "eye" | "t" | "add" | "scale" | "mul" | "pmul") => RxType::List(Box::new(RxType::List(Box::new(RxType::Float)))),
                                _ => RxType::Unknown,
                            };
                        }
                        match field.as_str() {
                            "len" | "count" => RxType::Int,
                            "as_text" | "get" => RxType::Text,
                            "as_bool" | "has" | "set" => RxType::Bool,
                            _ => RxType::Unknown,
                        }
                    }
                    Expr::Path { base, member, .. } => {
                        if member == "new" && self.models.contains_key(base) {
                            return RxType::Named(base.clone());
                        }
                        RxType::Named(base.clone())
                    }
                    _ => RxType::Unknown,
                }
            }
            Expr::Field { obj, .. } => { let _ = self.check_expr(obj); RxType::Unknown }
            Expr::Path { base, .. } => RxType::Named(base.clone()),
            Expr::Index { obj, idx, .. } => {
                let ot = self.check_expr(obj);
                let _ = self.check_expr(idx);
                match ot { RxType::List(el) => *el, _ => RxType::Unknown }
            }
            Expr::Range { start, end, .. } => {
                let _ = self.check_expr(start); let _ = self.check_expr(end);
                RxType::List(Box::new(RxType::Int))
            }
            Expr::Lambda { body, .. } => self.check_expr(body),
        }
    }
}

pub fn analyze_with_imports(src: &str, imported_sources: &[String]) -> AnalysisReport {
    let mut tc = TypeChecker::new(false);
    for imp in imported_sources {
        let is = parse(imp);
        tc.register_decls(&is);
    }
    let stmts = parse(src);
    tc.emit_errors = true;
    tc.register_decls(&stmts);
    tc.check_stmts(&stmts);

    let mut symbols = Vec::new();
    for (name, (line, ptys, rty)) in &tc.fns {
        if *line > 0 {
            symbols.push(InferredSymbol {
                name: name.clone(),
                line: *line,
                ty: RxType::Fn(ptys.clone(), Box::new(rty.clone())),
                borrow: BorrowState::ReadOnly,
                is_fn: true,
            });
        }
    }
    for (name, (line, ty)) in &tc.vars {
        if *line > 0 {
            let borrow = if tc.muts.contains(name) { BorrowState::Mutated }
                else if tc.reads.get(name).copied().unwrap_or(0) > 0 { BorrowState::ReadOnly }
                else { BorrowState::Unused };
            symbols.push(InferredSymbol { name: name.clone(), line: *line, ty: ty.clone(), borrow, is_fn: false });
        }
    }
    symbols.sort_by_key(|s| (s.line, s.name.clone()));
    AnalysisReport { stmts, symbols, errors: tc.errors }
}

pub fn analyze(src: &str) -> AnalysisReport { analyze_with_imports(src, &[]) }

pub fn analyze_file(path: &Path, src: &str) -> AnalysisReport {
    let mut imported = Vec::new();
    if let Some(base) = path.parent() {
        for stmt in parse(src) {
            if let Stmt::Import { path: rel, .. } = stmt {
                if let Ok(raw) = fs::read_to_string(base.join(&rel)) { imported.push(raw); }
            }
        }
    }
    analyze_with_imports(src, &imported)
}

pub fn check_source(src: &str, imported_sources: &[String]) -> Vec<TypeError> {
    analyze_with_imports(src, imported_sources).errors
}

pub fn generate_docs(src: &str, title: &str) -> String {
    let rep = analyze(src);
    let mut out = format!("# API Documentation: {title}\n\n");
    let fns: Vec<&InferredSymbol> = rep.symbols.iter().filter(|s| s.is_fn).collect();
    let vars: Vec<&InferredSymbol> = rep.symbols.iter().filter(|s| !s.is_fn).collect();
    out.push_str(&format!("## Functions ({})\n", fns.len()));
    if fns.is_empty() {
        out.push_str("- *(none)*\n");
    } else {
        for f in fns {
            out.push_str(&format!("- `{}` : `{}` (line {})\n", f.name, f.ty, f.line));
        }
    }
    out.push_str(&format!("\n## Top-Level Symbols ({})\n", vars.len()));
    if vars.is_empty() {
        out.push_str("- *(none)*\n");
    } else {
        for v in vars {
            out.push_str(&format!("- `{}` : `{}` | {} (line {})\n", v.name, v.ty, v.borrow, v.line));
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn infers_compact_types_pipes_and_borrows() {
        let src = "fn sq(x: int) = x * x\nscores = [72, 95, 88]\ntop = scores |> where x >= 85 |> sort\navg_v = scores |> avg\ncount = 0\ncount += 1\nsay \"{top} {avg_v} {sq(count)}\"\n";
        let rep = analyze(src);
        assert!(rep.errors.is_empty(), "{:?}", rep.errors);
        assert_eq!(rep.symbol("scores").unwrap().ty.to_string(), "list<int>");
        assert_eq!(rep.symbol("scores").unwrap().borrow, BorrowState::ReadOnly);
        assert_eq!(rep.symbol("avg_v").unwrap().ty, RxType::Float);
        assert_eq!(rep.symbol("count").unwrap().borrow, BorrowState::Mutated);
        assert_eq!(rep.symbol("sq").unwrap().ty.to_string(), "fn(int) -> int");
    }

    #[test]
    fn generates_markdown_api_docs() {
        let md = generate_docs("fn add(a: int, b: int) = a + b\nx = add(2, 3)\nsay \"{x}\"\n", "math.rx");
        assert!(md.contains("# API Documentation: math.rx") && md.contains("`add`") && md.contains("`x`"));
    }

    #[test]
    fn marks_interpolated_vars_as_read_only() {
        let src = "a = 10\nb = 20\nsay \"a={a} sum={a + b}\"\n";
        let rep = analyze(src);
        assert!(rep.errors.is_empty(), "{:?}", rep.errors);
        assert_eq!(rep.symbol("a").unwrap().borrow, BorrowState::ReadOnly);
        assert_eq!(rep.symbol("b").unwrap().borrow, BorrowState::ReadOnly);
    }

    #[test]
    fn catches_arity_type_and_operator_errors_natively() {
        let bad = "fn greet(who: text) = \"Hi {who}\"\nx = greet(42)\ny = greet(\"a\", \"b\")\nz = \"text\" - 5\nassert \"not_bool\"\n";
        let errs = check_source(bad, &[]);
        assert!(errs.iter().any(|e| e.message.contains("expects `text`, got `int`")), "{errs:?}");
        assert!(errs.iter().any(|e| e.message.contains("expects 1 argument")), "{errs:?}");
        assert!(errs.iter().any(|e| e.message.contains("Operator `-` cannot be applied")), "{errs:?}");
        assert!(errs.iter().any(|e| e.message.contains("`assert` expects a boolean")), "{errs:?}");
    }
}
