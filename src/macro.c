#include "ast.h"

#define NX_MACRO_MAX_DEPTH 64

typedef enum {
    MFRAG_TT = 0,
    MFRAG_EXPR,
    MFRAG_IDENT,
    MFRAG_TY,
    MFRAG_STMT,
    MFRAG_BLOCK
} MacroFragKind;

typedef struct {
    char *name;
    MacroFragKind kind;
    bool has_dollar;
} MacroParam;

typedef struct {
    char *name;
    MacroParam *params;
    size_t param_count;
    Token *body;
    size_t body_count;
    Span span;
    char *file;
} MacroDef;

struct MacroTable {
    MacroDef *defs;
    size_t count;
    size_t cap;
    size_t hyg_seq;
};

MacroTable *nx_macro_table_new(void) {
    return (MacroTable *)nx_alloc(sizeof(MacroTable));
}

void nx_macro_table_free(MacroTable *mt) {
    if (!mt) return;
    for (size_t i = 0; i < mt->count; i++) {
        MacroDef *d = &mt->defs[i];
        free(d->name);
        free(d->file);
        for (size_t p = 0; p < d->param_count; p++) free(d->params[p].name);
        free(d->params);
        for (size_t b = 0; b < d->body_count; b++) free(d->body[b].lexeme);
        free(d->body);
    }
    free(mt->defs);
    free(mt);
}

static MacroDef *mt_find(MacroTable *mt, const char *name) {
    for (size_t i = 0; i < mt->count; i++) {
        if (strcmp(mt->defs[i].name, name) == 0) return &mt->defs[i];
    }
    return NULL;
}

static void tl_push(TokenList *tl, Token t) {
    if (tl->count == tl->cap) {
        tl->cap = tl->cap ? tl->cap * 2 : 64;
        tl->items = (Token *)nx_realloc(tl->items, tl->cap * sizeof(Token));
    }
    tl->items[tl->count++] = t;
}

static Token dup_tok_span(Token t, Span sp) {
    Token out = t;
    out.lexeme = nx_strdup(t.lexeme ? t.lexeme : "");
    out.span = sp;
    return out;
}

static size_t skip_nl_pos(const Token *toks, size_t count, size_t i) {
    while (i < count && toks[i].kind == TOK_NEWLINE) i++;
    return i;
}

static MacroFragKind parse_frag_kind(const char *file, Span sp, const char *kw) {
    if (strcmp(kw, "expr") == 0) return MFRAG_EXPR;
    if (strcmp(kw, "ident") == 0) return MFRAG_IDENT;
    if (strcmp(kw, "ty") == 0) return MFRAG_TY;
    if (strcmp(kw, "stmt") == 0) return MFRAG_STMT;
    if (strcmp(kw, "block") == 0) return MFRAG_BLOCK;
    if (strcmp(kw, "tt") == 0) return MFRAG_TT;
    nx_fatal(file, sp, "unknown macro fragment specifier '%s' (expected expr, ident, ty, stmt, block, or tt)", kw);
    return MFRAG_TT;
}

static int find_macro_param(const MacroDef *def, const char *name) {
    for (size_t i = 0; i < def->param_count; i++) {
        if (strcmp(def->params[i].name, name) == 0) return (int)i;
    }
    return -1;
}

TokenList nx_macro_collect_and_strip(MacroTable *mt, const char *filename, TokenList in) {
    TokenList out = {0};
    int depth = 0;
    size_t i = 0;

    while (i < in.count) {
        Token t = in.items[i];
        if (t.kind == TOK_EOF) {
            tl_push(&out, dup_tok_span(t, t.span));
            break;
        }
        if (depth == 0 && t.kind == TOK_IMPORT) {
            if (i + 1 < in.count && in.items[i + 1].kind == TOK_STR) {
                i += 2;
                continue;
            }
        }
        if (depth == 0 && t.kind == TOK_MACRO) {
            Span def_sp = t.span;
            i = skip_nl_pos(in.items, in.count, i + 1);
            if (i >= in.count || in.items[i].kind != TOK_IDENT) {
                nx_fatal(filename, i < in.count ? in.items[i].span : def_sp, "expected macro name after 'macro'");
            }
            char *mname = nx_strdup(in.items[i].lexeme);
            if (mt_find(mt, mname)) {
                nx_fatal(filename, in.items[i].span, "duplicate macro definition '%s'", mname);
            }
            i = skip_nl_pos(in.items, in.count, i + 1);
            if (i >= in.count || in.items[i].kind != TOK_LPAREN) {
                nx_fatal(filename, i < in.count ? in.items[i].span : def_sp, "expected '(' after macro name '%s'", mname);
            }
            i = skip_nl_pos(in.items, in.count, i + 1);

            MacroParam *params = NULL;
            size_t p_cnt = 0, p_cap = 0;
            while (i < in.count && in.items[i].kind != TOK_RPAREN && in.items[i].kind != TOK_EOF) {
                bool hd = false;
                if (in.items[i].kind == TOK_DOLLAR) {
                    hd = true;
                    i++;
                }
                if (i >= in.count || in.items[i].kind != TOK_IDENT) {
                    nx_fatal(filename, i < in.count ? in.items[i].span : def_sp, "expected parameter name in macro '%s'", mname);
                }
                char *pnm = nx_strdup(in.items[i].lexeme);
                for (size_t k = 0; k < p_cnt; k++) {
                    if (strcmp(params[k].name, pnm) == 0) {
                        nx_fatal(filename, in.items[i].span, "duplicate parameter '%s' in macro '%s'", pnm, mname);
                    }
                }
                MacroFragKind fk = MFRAG_TT;
                i = skip_nl_pos(in.items, in.count, i + 1);
                if (i < in.count && in.items[i].kind == TOK_COLON) {
                    i = skip_nl_pos(in.items, in.count, i + 1);
                    if (i >= in.count || in.items[i].kind != TOK_IDENT) {
                        nx_fatal(filename, i < in.count ? in.items[i].span : def_sp, "expected fragment specifier after ':' in macro '%s'", mname);
                    }
                    fk = parse_frag_kind(filename, in.items[i].span, in.items[i].lexeme);
                    i = skip_nl_pos(in.items, in.count, i + 1);
                }
                if (p_cnt == p_cap) {
                    p_cap = p_cap ? p_cap * 2 : 4;
                    params = (MacroParam *)nx_realloc(params, p_cap * sizeof(MacroParam));
                }
                params[p_cnt++] = (MacroParam){ pnm, fk, hd };
                if (i < in.count && in.items[i].kind == TOK_COMMA) {
                    i = skip_nl_pos(in.items, in.count, i + 1);
                } else if (i < in.count && in.items[i].kind != TOK_RPAREN) {
                    nx_fatal(filename, in.items[i].span, "expected ',' or ')' in macro '%s' parameter list", mname);
                }
            }
            if (i >= in.count || in.items[i].kind != TOK_RPAREN) {
                nx_fatal(filename, def_sp, "unterminated parameter list for macro '%s'", mname);
            }
            i = skip_nl_pos(in.items, in.count, i + 1);
            if (i >= in.count || in.items[i].kind != TOK_LBRACE) {
                nx_fatal(filename, i < in.count ? in.items[i].span : def_sp, "expected '{' before macro '%s' body", mname);
            }
            i++; /* consume '{' */
            int bd = 1;
            size_t b_start = i;
            while (i < in.count && in.items[i].kind != TOK_EOF && bd > 0) {
                if (in.items[i].kind == TOK_LBRACE) bd++;
                else if (in.items[i].kind == TOK_RBRACE) {
                    bd--;
                    if (bd == 0) break;
                }
                i++;
            }
            if (bd != 0) nx_fatal(filename, def_sp, "unterminated body for macro '%s'", mname);
            size_t b_end = i;
            i++; /* consume closing '}' */

            while (b_start < b_end && in.items[b_start].kind == TOK_NEWLINE) b_start++;
            while (b_end > b_start && in.items[b_end - 1].kind == TOK_NEWLINE) b_end--;

            size_t bc = b_end - b_start;
            Token *btoks = bc ? (Token *)nx_alloc(bc * sizeof(Token)) : NULL;
            for (size_t k = 0; k < bc; k++) {
                btoks[k] = dup_tok_span(in.items[b_start + k], in.items[b_start + k].span);
            }
            if (mt->count == mt->cap) {
                mt->cap = mt->cap ? mt->cap * 2 : 16;
                mt->defs = (MacroDef *)nx_realloc(mt->defs, mt->cap * sizeof(MacroDef));
            }
            mt->defs[mt->count++] = (MacroDef){
                mname, params, p_cnt, btoks, bc, def_sp, nx_strdup(filename)
            };
            continue;
        }

        if (t.kind == TOK_LBRACE) depth++;
        else if (t.kind == TOK_RBRACE && depth > 0) depth--;
        tl_push(&out, dup_tok_span(t, t.span));
        i++;
    }
    return out;
}

typedef struct {
    char *name;
    size_t start;
    size_t end;
    bool is_lambda_hdr;
} HygRange;

static size_t find_matching_brace_from(const Token *toks, size_t n, size_t open_idx) {
    int d = 0;
    for (size_t i = open_idx; i < n; i++) {
        if (toks[i].kind == TOK_LBRACE) d++;
        else if (toks[i].kind == TOK_RBRACE) {
            d--;
            if (d == 0) return i;
        }
    }
    return n > 0 ? n - 1 : 0;
}

static bool is_lambda_pipe_start(TokKind prev, size_t idx) {
    if (idx == 0) return true;
    switch (prev) {
        case TOK_ASSIGN: case TOK_LPAREN: case TOK_LBRACKET: case TOK_LBRACE:
        case TOK_COMMA: case TOK_COLON: case TOK_RETURN: case TOK_FATARROW:
        case TOK_ARROW: case TOK_NEWLINE: case TOK_SEMI: case TOK_BANG:
        case TOK_PLUS: case TOK_MINUS: case TOK_STAR: case TOK_SLASH:
        case TOK_PERCENT: case TOK_EQ: case TOK_NEQ: case TOK_LT:
        case TOK_LTE: case TOK_GT: case TOK_GTE: case TOK_AND: case TOK_OR:
        case TOK_AMP: case TOK_PIPE: case TOK_CARET: case TOK_SHL: case TOK_SHR:
            return true;
        default:
            return false;
    }
}

static size_t collect_hyg_ranges(const MacroDef *def, HygRange **out_ranges, bool **out_lam_hdr) {
    size_t n = def->body_count;
    const Token *b = def->body;
    bool *lam_hdr = n ? (bool *)nx_alloc(n * sizeof(bool)) : NULL;
    HygRange *ranges = NULL;
    size_t rcnt = 0, rcap = 0;

    size_t brace_stack[128];
    int bsp = 0;
    TokKind prev = TOK_EOF, prev2 = TOK_EOF;

    for (size_t j = 0; j < n; j++) {
        TokKind k = b[j].kind;
        if (k == TOK_LBRACE && bsp < 128) brace_stack[bsp++] = j;
        else if (k == TOK_RBRACE && bsp > 0) bsp--;

        if (k == TOK_IDENT) {
            bool is_binder = false;
            size_t sc_end = n > 0 ? n - 1 : 0;
            bool is_for = false;

            if (prev == TOK_LET && prev2 != TOK_DOLLAR) {
                is_binder = true;
            } else if (prev == TOK_MUT && prev2 == TOK_LET) {
                is_binder = true;
            } else if (prev == TOK_FOR) {
                size_t nxt = skip_nl_pos(b, n, j + 1);
                if (nxt < n && b[nxt].kind == TOK_IN) {
                    is_binder = true;
                    is_for = true;
                }
            }

            if (is_binder && find_macro_param(def, b[j].lexeme) < 0) {
                if (is_for) {
                    size_t scan = j + 1;
                    int pd = 0, bd = 0;
                    while (scan < n) {
                        if (b[scan].kind == TOK_LPAREN) pd++;
                        else if (b[scan].kind == TOK_RPAREN && pd > 0) pd--;
                        else if (b[scan].kind == TOK_LBRACKET) bd++;
                        else if (b[scan].kind == TOK_RBRACKET && bd > 0) bd--;
                        else if (b[scan].kind == TOK_LBRACE && pd == 0 && bd == 0) {
                            sc_end = find_matching_brace_from(b, n, scan);
                            break;
                        }
                        scan++;
                    }
                } else if (bsp > 0) {
                    sc_end = find_matching_brace_from(b, n, brace_stack[bsp - 1]);
                }
                if (rcnt == rcap) {
                    rcap = rcap ? rcap * 2 : 8;
                    ranges = (HygRange *)nx_realloc(ranges, rcap * sizeof(HygRange));
                }
                ranges[rcnt++] = (HygRange){ b[j].lexeme, j, sc_end, false };
            }
        } else if (k == TOK_PIPE && is_lambda_pipe_start(prev, j)) {
            size_t close_p = j + 1;
            bool ok_hdr = false;
            while (close_p < n && close_p - j < 48) {
                TokKind pk = b[close_p].kind;
                if (pk == TOK_PIPE) { ok_hdr = true; break; }
                if (pk == TOK_LBRACE || pk == TOK_RBRACE || pk == TOK_SEMI || pk == TOK_NEWLINE) break;
                close_p++;
            }
            if (ok_hdr) {
                size_t after = skip_nl_pos(b, n, close_p + 1);
                size_t sc_end = n > 0 ? n - 1 : 0;
                if (after < n && b[after].kind == TOK_LBRACE) {
                    sc_end = find_matching_brace_from(b, n, after);
                } else {
                    int pd = 0, ad = 0, bd = 0;
                    size_t scan = after;
                    while (scan < n) {
                        TokKind sk = b[scan].kind;
                        if (sk == TOK_LPAREN) pd++;
                        else if (sk == TOK_RPAREN) { if (pd > 0) pd--; else { sc_end = scan; break; } }
                        else if (sk == TOK_LBRACKET) ad++;
                        else if (sk == TOK_RBRACKET) { if (ad > 0) ad--; else { sc_end = scan; break; } }
                        else if (sk == TOK_LBRACE) bd++;
                        else if (sk == TOK_RBRACE) { if (bd > 0) bd--; else { sc_end = scan; break; } }
                        else if ((sk == TOK_COMMA || sk == TOK_SEMI || sk == TOK_NEWLINE) && pd == 0 && ad == 0 && bd == 0) {
                            sc_end = scan;
                            break;
                        }
                        scan++;
                    }
                }
                TokKind hp = TOK_PIPE;
                for (size_t h = j + 1; h < close_p; h++) {
                    lam_hdr[h] = true;
                    if (b[h].kind == TOK_IDENT && (hp == TOK_PIPE || hp == TOK_COMMA || hp == TOK_MUT)) {
                        if (find_macro_param(def, b[h].lexeme) < 0) {
                            if (rcnt == rcap) {
                                rcap = rcap ? rcap * 2 : 8;
                                ranges = (HygRange *)nx_realloc(ranges, rcap * sizeof(HygRange));
                            }
                            ranges[rcnt++] = (HygRange){ b[h].lexeme, h, sc_end, true };
                        }
                    }
                    if (b[h].kind != TOK_NEWLINE) hp = b[h].kind;
                }
            }
        }

        if (k != TOK_NEWLINE) { prev2 = prev; prev = k; }
    }

    *out_ranges = ranges;
    *out_lam_hdr = lam_hdr;
    return rcnt;
}

static bool has_active_hyg(const HygRange *ranges, size_t rcnt, const char *name, size_t idx) {
    for (size_t i = 0; i < rcnt; i++) {
        if (idx >= ranges[i].start && idx <= ranges[i].end && strcmp(ranges[i].name, name) == 0) {
            return true;
        }
    }
    return false;
}

typedef struct {
    const Token *items;
    size_t count;
} TokSlice;

static void expand_seq(MacroTable *mt, const char *filename, const Token *in, size_t count, int depth, TokenList *out) {
    for (size_t i = 0; i < count; ) {
        Token t = in[i];
        if (t.kind == TOK_IDENT && i + 2 < count && in[i + 1].kind == TOK_BANG &&
            (in[i + 2].kind == TOK_LPAREN || in[i + 2].kind == TOK_LBRACKET || in[i + 2].kind == TOK_LBRACE)) {
            Span call_sp = t.span;
            TokKind open_k = in[i + 2].kind;
            TokKind close_k = (open_k == TOK_LPAREN) ? TOK_RPAREN : (open_k == TOK_LBRACKET ? TOK_RBRACKET : TOK_RBRACE);

            int d = 1;
            size_t j = i + 3;
            while (j < count && in[j].kind != TOK_EOF && d > 0) {
                TokKind dk = in[j].kind;
                if (dk == TOK_LPAREN || dk == TOK_LBRACKET || dk == TOK_LBRACE) d++;
                else if (dk == TOK_RPAREN || dk == TOK_RBRACKET || dk == TOK_RBRACE) {
                    d--;
                    if (d == 0 && dk == close_k) break;
                }
                j++;
            }
            if (d != 0 || j >= count) {
                nx_fatal(filename, call_sp, "unterminated macro invocation '%s!'", t.lexeme);
            }
            if (depth >= NX_MACRO_MAX_DEPTH) {
                nx_fatal(filename, call_sp, "macro expansion recursion limit (%d) exceeded for '%s!'", NX_MACRO_MAX_DEPTH, t.lexeme);
            }
            MacroDef *def = mt_find(mt, t.lexeme);
            if (!def) {
                nx_fatal(filename, call_sp, "undefined macro '%s!'", t.lexeme);
            }

            size_t a_start = i + 3, a_end = j;
            while (a_start < a_end && in[a_start].kind == TOK_NEWLINE) a_start++;
            while (a_end > a_start && in[a_end - 1].kind == TOK_NEWLINE) a_end--;

            TokSlice *args = NULL;
            size_t acnt = 0, acap = 0;
            if (a_start < a_end) {
                size_t seg_s = a_start;
                int pd = 0, ad = 0, bd = 0;
                for (size_t k = a_start; k <= a_end; k++) {
                    bool is_sep = (k == a_end) || (in[k].kind == TOK_COMMA && pd == 0 && ad == 0 && bd == 0);
                    if (is_sep) {
                        size_t s0 = seg_s, s1 = k;
                        while (s0 < s1 && in[s0].kind == TOK_NEWLINE) s0++;
                        while (s1 > s0 && in[s1 - 1].kind == TOK_NEWLINE) s1--;
                        if (s0 == s1) {
                            if (k < a_end) nx_fatal(filename, in[k].span, "empty argument in macro '%s!' invocation", def->name);
                            /* trailing comma before closing delimiter: ignore empty trailing slice */
                        } else {
                            if (acnt == acap) {
                                acap = acap ? acap * 2 : 4;
                                args = (TokSlice *)nx_realloc(args, acap * sizeof(TokSlice));
                            }
                            args[acnt++] = (TokSlice){ &in[s0], s1 - s0 };
                        }
                        seg_s = k + 1;
                    } else {
                        TokKind sk = in[k].kind;
                        if (sk == TOK_LPAREN) pd++;
                        else if (sk == TOK_RPAREN && pd > 0) pd--;
                        else if (sk == TOK_LBRACKET) ad++;
                        else if (sk == TOK_RBRACKET && ad > 0) ad--;
                        else if (sk == TOK_LBRACE) bd++;
                        else if (sk == TOK_RBRACE && bd > 0) bd--;
                    }
                }
            }

            if (acnt != def->param_count) {
                nx_fatal(filename, call_sp, "macro '%s!' expects %zu argument(s), got %zu",
                         def->name, def->param_count, acnt);
            }
            for (size_t p = 0; p < def->param_count; p++) {
                if (def->params[p].kind == MFRAG_IDENT) {
                    if (args[p].count != 1 || args[p].items[0].kind != TOK_IDENT) {
                        nx_fatal(filename, args[p].items[0].span,
                                 "macro '%s!' parameter '%s' (: ident) requires a single identifier",
                                 def->name, def->params[p].name);
                    }
                }
            }

            size_t hyg_id = ++mt->hyg_seq;
            HygRange *ranges = NULL;
            bool *lam_hdr = NULL;
            size_t rcnt = collect_hyg_ranges(def, &ranges, &lam_hdr);

            TokenList inst = {0};
            TokKind prev_k = TOK_EOF;
            for (size_t bi = 0; bi < def->body_count; bi++) {
                Token bt = def->body[bi];
                if (bt.kind == TOK_DOLLAR && bi + 1 < def->body_count && def->body[bi + 1].kind == TOK_IDENT) {
                    int pi = find_macro_param(def, def->body[bi + 1].lexeme);
                    if (pi < 0) {
                        nx_fatal(filename, call_sp, "undefined parameter '$%s' in macro '%s!'",
                                 def->body[bi + 1].lexeme, def->name);
                    }
                    for (size_t ak = 0; ak < args[pi].count; ak++) {
                        tl_push(&inst, dup_tok_span(args[pi].items[ak], args[pi].items[ak].span));
                    }
                    bi++;
                    prev_k = (args[pi].count > 0) ? args[pi].items[args[pi].count - 1].kind : TOK_IDENT;
                    continue;
                }
                if (bt.kind == TOK_IDENT) {
                    int pi = (prev_k != TOK_DOT && prev_k != TOK_COLONCOLON) ? find_macro_param(def, bt.lexeme) : -1;
                    if (pi >= 0) {
                        for (size_t ak = 0; ak < args[pi].count; ak++) {
                            tl_push(&inst, dup_tok_span(args[pi].items[ak], args[pi].items[ak].span));
                        }
                        prev_k = (args[pi].count > 0) ? args[pi].items[args[pi].count - 1].kind : TOK_IDENT;
                        continue;
                    }
                    if (has_active_hyg(ranges, rcnt, bt.lexeme, bi) &&
                        prev_k != TOK_DOT && prev_k != TOK_COLONCOLON) {
                        size_t nbi = skip_nl_pos(def->body, def->body_count, bi + 1);
                        TokKind next_k = (nbi < def->body_count) ? def->body[nbi].kind : TOK_EOF;
                        bool is_fld_lit = (next_k == TOK_COLON && prev_k != TOK_LET && prev_k != TOK_MUT && !(lam_hdr && lam_hdr[bi]));
                        if (!is_fld_lit) {
                            Token rt = bt;
                            size_t rlen = strlen(bt.lexeme) + 32;
                            rt.lexeme = (char *)nx_alloc(rlen);
                            snprintf(rt.lexeme, rlen, "%s__nxm_%zu", bt.lexeme, hyg_id);
                            rt.span = call_sp;
                            tl_push(&inst, rt);
                            prev_k = TOK_IDENT;
                            continue;
                        }
                    }
                }
                tl_push(&inst, dup_tok_span(bt, call_sp));
                if (bt.kind != TOK_NEWLINE) prev_k = bt.kind;
            }

            free(args);
            free(ranges);
            free(lam_hdr);

            expand_seq(mt, filename, inst.items, inst.count, depth + 1, out);
            for (size_t k = 0; k < inst.count; k++) free(inst.items[k].lexeme);
            free(inst.items);
            i = j + 1;
            continue;
        }
        tl_push(out, dup_tok_span(t, t.span));
        i++;
    }
}

TokenList nx_macro_expand(MacroTable *mt, const char *filename, TokenList in) {
    TokenList out = {0};
    expand_seq(mt, filename, in.items, in.count, 0, &out);
    if (out.count == 0 || out.items[out.count - 1].kind != TOK_EOF) {
        Span eof_sp = in.count > 0 ? in.items[in.count - 1].span : (Span){1, 1};
        tl_push(&out, (Token){TOK_EOF, nx_strdup("EOF"), 0, 0.0, eof_sp});
    }
    return out;
}
