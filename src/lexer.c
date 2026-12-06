#include "ast.h"

const char *tok_kind_name(TokKind k) {
    switch (k) {
        case TOK_EOF: return "EOF";
        case TOK_NEWLINE: return "NEWLINE";
        case TOK_IDENT: return "IDENT";
        case TOK_INT: return "INT";
        case TOK_FLOAT: return "FLOAT";
        case TOK_STR: return "STR";
        case TOK_FN: return "FN";
        case TOK_LET: return "LET";
        case TOK_MUT: return "MUT";
        case TOK_STRUCT: return "STRUCT";
        case TOK_EXTERN: return "EXTERN";
        case TOK_IF: return "IF";
        case TOK_ELSE: return "ELSE";
        case TOK_WHILE: return "WHILE";
        case TOK_FOR: return "FOR";
        case TOK_IN: return "IN";
        case TOK_RETURN: return "RETURN";
        case TOK_BREAK: return "BREAK";
        case TOK_CONTINUE: return "CONTINUE";
        case TOK_TRUE: return "TRUE";
        case TOK_FALSE: return "FALSE";
        case TOK_NULL: return "NULL";
        case TOK_UNSAFE: return "UNSAFE";
        case TOK_DEFER: return "DEFER";
        case TOK_AS: return "AS";
        case TOK_IMPORT: return "IMPORT";
        case TOK_SIZEOF: return "SIZEOF";
        case TOK_CONST: return "CONST";
        case TOK_IMPL: return "IMPL";
        case TOK_ENUM: return "ENUM";
        case TOK_MATCH: return "MATCH";
        case TOK_TRAIT: return "TRAIT";
        case TOK_TRY: return "TRY";
        case TOK_DYN: return "DYN";
        case TOK_COMPTIME: return "COMPTIME";
        case TOK_ASYNC: return "ASYNC";
        case TOK_AWAIT: return "AWAIT";
        case TOK_MACRO: return "MACRO";
        case TOK_LPAREN: return "(";
        case TOK_RPAREN: return ")";
        case TOK_LBRACE: return "{";
        case TOK_RBRACE: return "}";
        case TOK_LBRACKET: return "[";
        case TOK_RBRACKET: return "]";
        case TOK_COMMA: return ",";
        case TOK_COLON: return ":";
        case TOK_COLONCOLON: return "::";
        case TOK_SEMI: return ";";
        case TOK_DOT: return ".";
        case TOK_DOTDOT: return "..";
        case TOK_ELLIPSIS: return "...";
        case TOK_ARROW: return "->";
        case TOK_FATARROW: return "=>";
        case TOK_QUESTION: return "?";
        case TOK_DOLLAR: return "$";
        case TOK_PLUS: return "+";
        case TOK_MINUS: return "-";
        case TOK_STAR: return "*";
        case TOK_SLASH: return "/";
        case TOK_PERCENT: return "%";
        case TOK_ASSIGN: return "=";
        case TOK_PLUSEQ: return "+=";
        case TOK_MINUSEQ: return "-=";
        case TOK_STAREQ: return "*=";
        case TOK_SLASHEQ: return "/=";
        case TOK_PERCENTEQ: return "%=";
        case TOK_AMPEQ: return "&=";
        case TOK_PIPEEQ: return "|=";
        case TOK_CARETEQ: return "^=";
        case TOK_SHLEQ: return "<<=";
        case TOK_SHREQ: return ">>=";
        case TOK_EQ: return "==";
        case TOK_NEQ: return "!=";
        case TOK_LT: return "<";
        case TOK_LTE: return "<=";
        case TOK_GT: return ">";
        case TOK_GTE: return ">=";
        case TOK_AND: return "&&";
        case TOK_OR: return "||";
        case TOK_BANG: return "!";
        case TOK_AMP: return "&";
        case TOK_PIPE: return "|";
        case TOK_CARET: return "^";
        case TOK_TILDE: return "~";
        case TOK_SHL: return "<<";
        case TOK_SHR: return ">>";
    }
    return "?";
}

static void push_tok(TokenList *list, Token t) {
    if (list->count == list->cap) {
        list->cap = list->cap ? list->cap * 2 : 128;
        list->items = (Token *)nx_realloc(list->items, list->cap * sizeof(Token));
    }
    list->items[list->count++] = t;
}

static TokKind match_keyword(const char *w) {
    if (strcmp(w, "fn") == 0) return TOK_FN;
    if (strcmp(w, "let") == 0) return TOK_LET;
    if (strcmp(w, "mut") == 0) return TOK_MUT;
    if (strcmp(w, "struct") == 0) return TOK_STRUCT;
    if (strcmp(w, "extern") == 0) return TOK_EXTERN;
    if (strcmp(w, "if") == 0) return TOK_IF;
    if (strcmp(w, "else") == 0) return TOK_ELSE;
    if (strcmp(w, "while") == 0) return TOK_WHILE;
    if (strcmp(w, "for") == 0) return TOK_FOR;
    if (strcmp(w, "in") == 0) return TOK_IN;
    if (strcmp(w, "return") == 0) return TOK_RETURN;
    if (strcmp(w, "break") == 0) return TOK_BREAK;
    if (strcmp(w, "continue") == 0) return TOK_CONTINUE;
    if (strcmp(w, "true") == 0) return TOK_TRUE;
    if (strcmp(w, "false") == 0) return TOK_FALSE;
    if (strcmp(w, "null") == 0) return TOK_NULL;
    if (strcmp(w, "unsafe") == 0) return TOK_UNSAFE;
    if (strcmp(w, "defer") == 0) return TOK_DEFER;
    if (strcmp(w, "as") == 0) return TOK_AS;
    if (strcmp(w, "import") == 0) return TOK_IMPORT;
    if (strcmp(w, "sizeof") == 0) return TOK_SIZEOF;
    if (strcmp(w, "const") == 0) return TOK_CONST;
    if (strcmp(w, "impl") == 0) return TOK_IMPL;
    if (strcmp(w, "enum") == 0) return TOK_ENUM;
    if (strcmp(w, "match") == 0) return TOK_MATCH;
    if (strcmp(w, "trait") == 0) return TOK_TRAIT;
    if (strcmp(w, "try") == 0) return TOK_TRY;
    if (strcmp(w, "dyn") == 0) return TOK_DYN;
    if (strcmp(w, "comptime") == 0) return TOK_COMPTIME;
    if (strcmp(w, "async") == 0) return TOK_ASYNC;
    if (strcmp(w, "await") == 0) return TOK_AWAIT;
    if (strcmp(w, "macro") == 0) return TOK_MACRO;
    return TOK_IDENT;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static unsigned char decode_escape(const char *filename, Span sp, const char *src, size_t len, size_t *io_i, int *io_col) {
    char esc = src[(*io_i)++];
    (*io_col)++;
    switch (esc) {
        case 'n':  return '\n';
        case 'r':  return '\r';
        case 't':  return '\t';
        case '0':  return '\0';
        case 'a':  return '\a';
        case 'b':  return '\b';
        case 'f':  return '\f';
        case 'v':  return '\v';
        case '\\': return '\\';
        case '\'': return '\'';
        case '"':  return '"';
        case 'x': {
            if (*io_i + 1 >= len) nx_fatal_code("E1004", filename, sp, "incomplete hex escape sequence");
            int hi = hex_val(src[*io_i]);
            int lo = hex_val(src[*io_i + 1]);
            if (hi < 0 || lo < 0) nx_fatal_code("E1004", filename, sp, "invalid hex escape sequence");
            *io_i += 2;
            *io_col += 2;
            return (unsigned char)((hi << 4) | lo);
        }
        default: return (unsigned char)esc;
    }
}

TokenList nx_lex(const char *filename, const char *src) {
    nx_diag_register_source(filename, src);
    TokenList out = {0};
    size_t i = 0, len = strlen(src);
    int line = 1, col = 1;

    if (len >= 3 && (unsigned char)src[0] == 0xEF &&
        (unsigned char)src[1] == 0xBB && (unsigned char)src[2] == 0xBF) {
        i = 3;
    }

    while (i < len) {
        char c = src[i];

        if (c == ' ' || c == '\t' || c == '\r') {
            i++; col++;
            continue;
        }
        if (c == '\n') {
            push_tok(&out, (Token){TOK_NEWLINE, nx_strdup("\\n"), 0, 0.0, {line, col}});
            i++; line++; col = 1;
            continue;
        }

        if (c == '/' && i + 1 < len && src[i + 1] == '/') {
            i += 2; col += 2;
            while (i < len && src[i] != '\n') { i++; col++; }
            continue;
        }

        if (c == '/' && i + 1 < len && src[i + 1] == '*') {
            Span start = {line, col};
            i += 2; col += 2;
            int depth = 1;
            while (i + 1 < len && depth > 0) {
                if (src[i] == '/' && src[i + 1] == '*') {
                    depth++; i += 2; col += 2; continue;
                }
                if (src[i] == '*' && src[i + 1] == '/') {
                    depth--; i += 2; col += 2; continue;
                }
                if (src[i] == '\n') { line++; col = 1; } else { col++; }
                i++;
            }
            if (depth != 0) nx_fatal_code("E1001", filename, start, "unterminated block comment");
            continue;
        }

        Span sp = {line, col};

        if (c == 'r' && i + 2 < len && src[i + 1] == '#' && src[i + 2] == '"') {
            i += 3; col += 3;
            size_t cap = 128, slen = 0;
            char *buf = (char *)nx_alloc(cap);
            bool closed = false;
            while (i < len) {
                if (src[i] == '"' && i + 1 < len && src[i + 1] == '#') {
                    i += 2; col += 2; closed = true; break;
                }
                char ch = src[i++];
                if (ch == '\r') { col++; continue; }
                if (ch == '\n') { line++; col = 1; } else { col++; }
                if (slen + 2 >= cap) { cap *= 2; buf = (char *)nx_realloc(buf, cap); }
                buf[slen++] = ch;
            }
            if (!closed) nx_fatal_code("E1002", filename, sp, "unterminated raw string literal");
            buf[slen] = '\0';
            push_tok(&out, (Token){TOK_STR, buf, 0, 0.0, sp});
            continue;
        }

        if (isalpha((unsigned char)c) || c == '_') {
            size_t start = i;
            while (i < len && (isalnum((unsigned char)src[i]) || src[i] == '_')) { i++; col++; }
            char *word = nx_strdup_n(src + start, i - start);
            TokKind k = match_keyword(word);
            push_tok(&out, (Token){k, word, 0, 0.0, sp});
            continue;
        }

        if (isdigit((unsigned char)c)) {
            size_t start = i;
            if (c == '0' && i + 1 < len &&
                (src[i + 1] == 'x' || src[i + 1] == 'X' ||
                 src[i + 1] == 'b' || src[i + 1] == 'B' ||
                 src[i + 1] == 'o' || src[i + 1] == 'O')) {
                char pfx = (char)tolower((unsigned char)src[i + 1]);
                int base = (pfx == 'x') ? 16 : (pfx == 'b') ? 2 : 8;
                i += 2; col += 2;
                size_t digits_start = i;
                while (i < len) {
                    char d = src[i];
                    if (d == '_') { i++; col++; continue; }
                    if ((base == 16 && isxdigit((unsigned char)d)) ||
                        (base == 2 && (d == '0' || d == '1')) ||
                        (base == 8 && d >= '0' && d <= '7')) {
                        i++; col++;
                    } else {
                        break;
                    }
                }
                if (i == digits_start) {
                    nx_fatal_code("E1003", filename, sp, "expected digits after '0%c' prefix", pfx);
                }
                char *lex = nx_strdup_n(src + start, i - start);
                char *clean = (char *)nx_alloc((i - digits_start) + 1);
                size_t ci = 0;
                for (size_t k = digits_start; k < i; k++) if (src[k] != '_') clean[ci++] = src[k];
                clean[ci] = '\0';
                int64_t v = (int64_t)strtoull(clean, NULL, base);
                free(clean);
                push_tok(&out, (Token){TOK_INT, lex, v, 0.0, sp});
                continue;
            }

            bool is_float = false;
            while (i < len && (isdigit((unsigned char)src[i]) || src[i] == '_')) { i++; col++; }
            if (i < len && src[i] == '.' && i + 1 < len && isdigit((unsigned char)src[i + 1])) {
                is_float = true;
                i++; col++;
                while (i < len && (isdigit((unsigned char)src[i]) || src[i] == '_')) { i++; col++; }
            }
            if (i < len && (src[i] == 'e' || src[i] == 'E')) {
                bool valid_exp = (i + 1 < len && isdigit((unsigned char)src[i + 1])) ||
                                 (i + 2 < len && (src[i + 1] == '+' || src[i + 1] == '-') &&
                                  isdigit((unsigned char)src[i + 2]));
                if (valid_exp) {
                    is_float = true;
                    i++; col++;
                    if (src[i] == '+' || src[i] == '-') { i++; col++; }
                    while (i < len && (isdigit((unsigned char)src[i]) || src[i] == '_')) { i++; col++; }
                }
            }
            char *lex = nx_strdup_n(src + start, i - start);
            char *clean = (char *)nx_alloc(strlen(lex) + 1);
            size_t ci = 0;
            for (size_t k = 0; lex[k]; k++) if (lex[k] != '_') clean[ci++] = lex[k];
            clean[ci] = '\0';

            if (is_float) {
                push_tok(&out, (Token){TOK_FLOAT, lex, 0, strtod(clean, NULL), sp});
            } else {
                push_tok(&out, (Token){TOK_INT, lex, (int64_t)strtoll(clean, NULL, 10), 0.0, sp});
            }
            free(clean);
            continue;
        }

        if (c == '\'') {
            i++; col++;
            if (i >= len) nx_fatal_code("E1002", filename, sp, "unterminated character literal");
            unsigned char ch = (unsigned char)src[i++]; col++;
            if (ch == '\\' && i < len) {
                ch = decode_escape(filename, sp, src, len, &i, &col);
            }
            if (i >= len || src[i] != '\'') nx_fatal_code("E1002", filename, sp, "unterminated character literal");
            i++; col++;
            char lex[16];
            snprintf(lex, sizeof(lex), "%u", (unsigned)ch);
            push_tok(&out, (Token){TOK_INT, nx_strdup(lex), (int64_t)ch, 0.0, sp});
            continue;
        }

        if (c == '"' && i + 2 < len && src[i + 1] == '"' && src[i + 2] == '"') {
            i += 3; col += 3;
            if (i < len && src[i] == '\r') { i++; col++; }
            if (i < len && src[i] == '\n') { i++; line++; col = 1; }
            size_t cap = 256, slen = 0;
            char *buf = (char *)nx_alloc(cap);
            bool closed = false;
            while (i < len) {
                if (i + 2 < len && src[i] == '"' && src[i + 1] == '"' && src[i + 2] == '"') {
                    i += 3; col += 3; closed = true; break;
                }
                char ch = src[i++];
                if (ch == '\r') { col++; continue; }
                if (ch == '\n') { line++; col = 1; } else { col++; }
                if (slen + 2 >= cap) { cap *= 2; buf = (char *)nx_realloc(buf, cap); }
                buf[slen++] = ch;
            }
            if (!closed) nx_fatal_code("E1002", filename, sp, "unterminated multi-line string literal");
            buf[slen] = '\0';
            push_tok(&out, (Token){TOK_STR, buf, 0, 0.0, sp});
            continue;
        }

        if (c == '"') {
            i++; col++;
            size_t cap = 64, slen = 0;
            char *buf = (char *)nx_alloc(cap);
            bool closed = false;
            while (i < len) {
                char ch = src[i++]; col++;
                if (ch == '"') { closed = true; break; }
                if (ch == '\n') nx_fatal_code("E1002", filename, sp, "unterminated string literal");
                if (ch == '\\' && i < len) {
                    ch = (char)decode_escape(filename, sp, src, len, &i, &col);
                }
                if (slen + 2 >= cap) { cap *= 2; buf = (char *)nx_realloc(buf, cap); }
                buf[slen++] = ch;
            }
            if (!closed) nx_fatal_code("E1002", filename, sp, "unterminated string literal");
            buf[slen] = '\0';
            push_tok(&out, (Token){TOK_STR, buf, 0, 0.0, sp});
            continue;
        }

        if (i + 2 < len) {
            TokKind k3 = TOK_EOF;
            if (c == '.' && src[i + 1] == '.' && src[i + 2] == '.') k3 = TOK_ELLIPSIS;
            else if (c == '<' && src[i + 1] == '<' && src[i + 2] == '=') k3 = TOK_SHLEQ;
            else if (c == '>' && src[i + 1] == '>' && src[i + 2] == '=') k3 = TOK_SHREQ;
            if (k3 != TOK_EOF) {
                push_tok(&out, (Token){k3, nx_strdup_n(src + i, 3), 0, 0.0, sp});
                i += 3; col += 3;
                continue;
            }
        }

        if (i + 1 < len) {
            char b = src[i + 1];
            TokKind k2 = TOK_EOF;
            if (c == '-' && b == '>') k2 = TOK_ARROW;
            else if (c == '.' && b == '.') k2 = TOK_DOTDOT;
            else if (c == ':' && b == ':') k2 = TOK_COLONCOLON;
            else if (c == '=' && b == '>') k2 = TOK_FATARROW;
            else if (c == '+' && b == '=') k2 = TOK_PLUSEQ;
            else if (c == '-' && b == '=') k2 = TOK_MINUSEQ;
            else if (c == '*' && b == '=') k2 = TOK_STAREQ;
            else if (c == '/' && b == '=') k2 = TOK_SLASHEQ;
            else if (c == '%' && b == '=') k2 = TOK_PERCENTEQ;
            else if (c == '&' && b == '=') k2 = TOK_AMPEQ;
            else if (c == '|' && b == '=') k2 = TOK_PIPEEQ;
            else if (c == '^' && b == '=') k2 = TOK_CARETEQ;
            else if (c == '=' && b == '=') k2 = TOK_EQ;
            else if (c == '!' && b == '=') k2 = TOK_NEQ;
            else if (c == '<' && b == '=') k2 = TOK_LTE;
            else if (c == '>' && b == '=') k2 = TOK_GTE;
            else if (c == '&' && b == '&') k2 = TOK_AND;
            else if (c == '|' && b == '|') k2 = TOK_OR;
            else if (c == '<' && b == '<') k2 = TOK_SHL;
            else if (c == '>' && b == '>') k2 = TOK_SHR;
            if (k2 != TOK_EOF) {
                push_tok(&out, (Token){k2, nx_strdup_n(src + i, 2), 0, 0.0, sp});
                i += 2; col += 2;
                continue;
            }
        }

        TokKind k1 = TOK_EOF;
        switch (c) {
            case '(': k1 = TOK_LPAREN; break;
            case ')': k1 = TOK_RPAREN; break;
            case '{': k1 = TOK_LBRACE; break;
            case '}': k1 = TOK_RBRACE; break;
            case '[': k1 = TOK_LBRACKET; break;
            case ']': k1 = TOK_RBRACKET; break;
            case ',': k1 = TOK_COMMA; break;
            case ':': k1 = TOK_COLON; break;
            case ';': k1 = TOK_SEMI; break;
            case '.': k1 = TOK_DOT; break;
            case '?': k1 = TOK_QUESTION; break;
            case '$': k1 = TOK_DOLLAR; break;
            case '+': k1 = TOK_PLUS; break;
            case '-': k1 = TOK_MINUS; break;
            case '*': k1 = TOK_STAR; break;
            case '/': k1 = TOK_SLASH; break;
            case '%': k1 = TOK_PERCENT; break;
            case '=': k1 = TOK_ASSIGN; break;
            case '<': k1 = TOK_LT; break;
            case '>': k1 = TOK_GT; break;
            case '!': k1 = TOK_BANG; break;
            case '&': k1 = TOK_AMP; break;
            case '|': k1 = TOK_PIPE; break;
            case '^': k1 = TOK_CARET; break;
            case '~': k1 = TOK_TILDE; break;
            default: nx_fatal_code("E1005", filename, sp, "unexpected character '%c'", c);
        }
        push_tok(&out, (Token){k1, nx_strdup_n(src + i, 1), 0, 0.0, sp});
        i++; col++;
    }

    push_tok(&out, (Token){TOK_EOF, nx_strdup("EOF"), 0, 0.0, {line, col}});
    return out;
}

void nx_dump_tokens(const TokenList *tokens) {
    for (size_t i = 0; i < tokens->count; i++) {
        Token t = tokens->items[i];
        if (t.kind == TOK_NEWLINE) continue;
        printf("%3d:%-3d %-10s '%s'\n", t.span.line, t.span.col, tok_kind_name(t.kind), t.lexeme);
    }
}