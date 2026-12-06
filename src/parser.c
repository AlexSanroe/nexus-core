#include "ast.h"

typedef struct {
    const char *file;
    Token *toks;
    size_t count;
    size_t pos;
    bool allow_struct_lit;
    bool pending_gt;
    size_t lambda_seq;
} Parser;

static Token peek_at(Parser *p, size_t off) {
    size_t idx = p->pos + off;
    if (idx >= p->count) return p->toks[p->count - 1];
    return p->toks[idx];
}

static Token peek(Parser *p) { return peek_at(p, 0); }

static Token advance(Parser *p) {
    Token t = peek(p);
    if (p->pos + 1 < p->count) p->pos++;
    return t;
}

static void skip_nl(Parser *p) {
    while (peek(p).kind == TOK_NEWLINE) advance(p);
}

static bool match(Parser *p, TokKind k) {
    if (peek(p).kind == k) { advance(p); return true; }
    return false;
}

static Token expect(Parser *p, TokKind k, const char *what) {
    if (peek(p).kind == k) return advance(p);
    nx_fatal(p->file, peek(p).span, "expected %s, got '%s'", what, peek(p).lexeme);
    return peek(p);
}

static bool at_gt(Parser *p) {
    return p->pending_gt || peek(p).kind == TOK_GT || peek(p).kind == TOK_SHR;
}

static void expect_gt(Parser *p) {
    if (p->pending_gt) { p->pending_gt = false; return; }
    if (peek(p).kind == TOK_GT) { advance(p); return; }
    if (peek(p).kind == TOK_SHR) { advance(p); p->pending_gt = true; return; }
    nx_fatal(p->file, peek(p).span, "expected '>', got '%s'", peek(p).lexeme);
}

static TypeNode *new_type(TypeKind k, Span sp) {
    TypeNode *t = (TypeNode *)nx_alloc(sizeof(TypeNode));
    t->kind = k; t->span = sp;
    return t;
}

static Expr *new_expr(ExprKind k, Span sp) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = k; e->span = sp;
    return e;
}

static Stmt *new_stmt(StmtKind k, Span sp) {
    Stmt *s = (Stmt *)nx_alloc(sizeof(Stmt));
    s->kind = k; s->span = sp;
    return s;
}

/* ---------------- Type Parser ---------------- */

static Expr *parse_expr(Parser *p);

static TypeNode *parse_type(Parser *p) {
    Token t = peek(p);
    if (match(p, TOK_AMP)) {
        bool is_mut = match(p, TOK_MUT);
        TypeNode *inner = parse_type(p);
        TypeNode *rt = new_type(TYPE_REF, t.span);
        rt->inner = inner;
        rt->is_mut = is_mut;
        return rt;
    }
    if (match(p, TOK_LBRACKET)) {
        TypeNode *elem = parse_type(p);
        expect(p, TOK_SEMI, "';'");
        TypeNode *arr = new_type(TYPE_ARRAY, t.span);
        arr->inner = elem;
        if (peek(p).kind == TOK_INT && peek_at(p, 1).kind == TOK_RBRACKET) {
            Token n = advance(p);
            expect(p, TOK_RBRACKET, "']'");
            arr->array_len = n.int_val;
        } else {
            bool prev = p->allow_struct_lit;
            p->allow_struct_lit = false;
            arr->len_expr = parse_expr(p);
            p->allow_struct_lit = prev;
            expect(p, TOK_RBRACKET, "']'");
        }
        return arr;
    }

    if (match(p, TOK_FN)) {
        TypeNode *ft = new_type(TYPE_FN, t.span);
        expect(p, TOK_LPAREN, "'('");
        skip_nl(p);
        while (peek(p).kind != TOK_RPAREN && peek(p).kind != TOK_EOF) {
            ft->param_types = (TypeNode **)nx_realloc(ft->param_types, (ft->param_count + 1) * sizeof(TypeNode *));
            ft->param_types[ft->param_count++] = parse_type(p);
            match(p, TOK_COMMA);
            skip_nl(p);
        }
        expect(p, TOK_RPAREN, "')'");
        if (match(p, TOK_ARROW)) ft->inner = parse_type(p);
        return ft;
    }

    if (match(p, TOK_DYN)) {
        Token tn = expect(p, TOK_IDENT, "trait name");
        TypeNode *dt = new_type(TYPE_DYN, t.span);
        dt->name = nx_strdup(tn.lexeme);
        return dt;
    }

    Token id = expect(p, TOK_IDENT, "type name");
    if (strcmp(id.lexeme, "ptr") == 0 && match(p, TOK_LT)) {
        TypeNode *pt = new_type(TYPE_PTR, id.span);
        pt->inner = parse_type(p);
        expect_gt(p);
        return pt;
    }
    if (strcmp(id.lexeme, "slice") == 0 && match(p, TOK_LT)) {
        TypeNode *sl = new_type(TYPE_SLICE, id.span);
        sl->inner = parse_type(p);
        expect_gt(p);
        return sl;
    }
    if (strcmp(id.lexeme, "Future") == 0 && match(p, TOK_LT)) {
        TypeNode *ft = new_type(TYPE_FUTURE, id.span);
        ft->inner = parse_type(p);
        expect_gt(p);
        return ft;
    }
    if (strcmp(id.lexeme, "Fn") == 0 && match(p, TOK_LPAREN)) {
        TypeNode *ct = new_type(TYPE_CLOSURE, id.span);
        skip_nl(p);
        while (peek(p).kind != TOK_RPAREN && peek(p).kind != TOK_EOF) {
            ct->param_types = (TypeNode **)nx_realloc(ct->param_types, (ct->param_count + 1) * sizeof(TypeNode *));
            ct->param_types[ct->param_count++] = parse_type(p);
            match(p, TOK_COMMA);
            skip_nl(p);
        }
        expect(p, TOK_RPAREN, "')'");
        if (match(p, TOK_ARROW)) ct->inner = parse_type(p);
        return ct;
    }
    TypeNode *nt = new_type(TYPE_NAMED, id.span);
    nt->name = nx_strdup(id.lexeme);
    if (match(p, TOK_LT)) {
        skip_nl(p);
        while (!at_gt(p) && peek(p).kind != TOK_EOF) {
            nt->type_args = (TypeNode **)nx_realloc(nt->type_args, (nt->type_arg_count + 1) * sizeof(TypeNode *));
            nt->type_args[nt->type_arg_count++] = parse_type(p);
            match(p, TOK_COMMA);
            skip_nl(p);
        }
        expect_gt(p);
    }
    return nt;
}

static bool looks_like_generic_expr(Parser *p) {
    if (peek(p).kind != TOK_LT) return false;
    size_t i = p->pos;
    int depth = 0;
    int bdepth = 0;
    int pdepth = 0;
    while (i < p->count) {
        TokKind k = p->toks[i].kind;
        if (k == TOK_LT && pdepth == 0) depth++;
        else if (k == TOK_GT && pdepth == 0) { depth--; if (depth == 0) { i++; break; } }
        else if (k == TOK_SHR && pdepth == 0) { depth -= 2; if (depth <= 0) { i++; break; } }
        else if (k == TOK_LBRACKET) bdepth++;
        else if (k == TOK_RBRACKET) { if (bdepth == 0) return false; bdepth--; }
        else if (k == TOK_LPAREN) pdepth++;
        else if (k == TOK_RPAREN) { if (pdepth == 0) return false; pdepth--; }
        else if (k == TOK_IDENT || k == TOK_FN || k == TOK_DYN || k == TOK_AMP || k == TOK_MUT ||
                 k == TOK_COMMA || k == TOK_ARROW ||
                 (bdepth > 0 && (k == TOK_SEMI || k == TOK_INT))) { /* valid type token */ }
        else return false;
        i++;
    }
    if (depth != 0 || bdepth != 0 || pdepth != 0 || i >= p->count) return false;
    TokKind next = p->toks[i].kind;
    return next == TOK_COLONCOLON || next == TOK_LBRACE || next == TOK_LPAREN;
}

/* ---------------- Expression Parser ---------------- */

static Expr *parse_expr(Parser *p);

static Stmt *parse_block(Parser *p);

static Expr *parse_primary(Parser *p) {
    Token t = advance(p);
    /* Anonymous Lambdas & Capturing Closures: |a: T, b| -> R => expr  |  |a| { ... }  |  || => expr */
    if (t.kind == TOK_PIPE || t.kind == TOK_OR) {
        FnDecl *fd = (FnDecl *)nx_alloc(sizeof(FnDecl));
        uint32_t fh = 2166136261U;
        if (p->file) {
            for (const char *q = p->file; *q; q++) fh = (fh ^ (uint8_t)*q) * 16777619U;
        }
        char lname[96];
        snprintf(lname, sizeof(lname), "__nx_lam_%08x_%zu", fh, p->lambda_seq++);
        fd->name = nx_strdup(lname);
        fd->span = t.span;
        fd->file = p->file;

        if (t.kind == TOK_PIPE) {
            skip_nl(p);
            while (peek(p).kind != TOK_PIPE && peek(p).kind != TOK_EOF) {
                Token pn = expect(p, TOK_IDENT, "lambda parameter name");
                TypeNode *pt = match(p, TOK_COLON) ? parse_type(p) : NULL;
                fd->params = (FieldDecl *)nx_realloc(fd->params, (fd->param_count + 1) * sizeof(FieldDecl));
                fd->params[fd->param_count++] = (FieldDecl){nx_strdup(pn.lexeme), pt, pn.span, NULL};
                match(p, TOK_COMMA);
                skip_nl(p);
            }
            expect(p, TOK_PIPE, "'|' closing lambda parameters");
        }

        if (match(p, TOK_ARROW)) {
            fd->ret_type = parse_type(p);
        }
        skip_nl(p);

        bool prev_sl = p->allow_struct_lit;
        p->allow_struct_lit = true;
        if (match(p, TOK_FATARROW)) {
            skip_nl(p);
            Expr *body_e = parse_expr(p);
            Stmt *inner = (Stmt *)nx_alloc(sizeof(Stmt));
            inner->kind = STMT_RETURN;
            inner->span = body_e->span;
            inner->expr = body_e;
            Stmt *blk = (Stmt *)nx_alloc(sizeof(Stmt));
            blk->kind = STMT_BLOCK;
            blk->span = body_e->span;
            blk->stmts = (Stmt **)nx_alloc(sizeof(Stmt *));
            blk->stmts[0] = inner;
            blk->stmt_count = 1;
            fd->body = blk;
            fd->lambda_expr_body = true;
        } else {
            fd->body = parse_block(p);
        }
        p->allow_struct_lit = prev_sl;

        Expr *lam = new_expr(EXPR_LAMBDA, t.span);
        lam->lambda_fn = fd;
        return lam;
    }
    if (t.kind == TOK_INT) {
        Expr *e = new_expr(EXPR_INT, t.span);
        e->int_val = t.int_val;
        return e;
    }
    if (t.kind == TOK_FLOAT) {
        Expr *e = new_expr(EXPR_FLOAT, t.span);
        e->float_val = t.float_val;
        return e;
    }
    if (t.kind == TOK_STR) {
        Expr *e = new_expr(EXPR_STR, t.span);
        e->str_val = nx_strdup(t.lexeme);
        return e;
    }
    if (t.kind == TOK_TRUE || t.kind == TOK_FALSE) {
        Expr *e = new_expr(EXPR_BOOL, t.span);
        e->bool_val = (t.kind == TOK_TRUE);
        return e;
    }
    if (t.kind == TOK_SIZEOF) {
        expect(p, TOK_LPAREN, "'('");
        TypeNode *tn = parse_type(p);
        expect(p, TOK_RPAREN, "')'");
        Expr *e = new_expr(EXPR_SIZEOF, t.span);
        e->cast_type = tn;
        return e;
    }
    if (t.kind == TOK_NULL) {
        return new_expr(EXPR_NULL, t.span);
    }
    if (t.kind == TOK_TRY) {
        Expr *e = new_expr(EXPR_TRY, t.span);
        e->lhs = parse_expr(p);
        return e;
    }
    if (t.kind == TOK_MATCH) {
        Expr *e = new_expr(EXPR_MATCH, t.span);
        bool prev = p->allow_struct_lit;
        p->allow_struct_lit = false;
        e->lhs = parse_expr(p);
        p->allow_struct_lit = prev;
        skip_nl(p);
        expect(p, TOK_LBRACE, "'{'");
        skip_nl(p);
        while (peek(p).kind != TOK_RBRACE && peek(p).kind != TOK_EOF) {
            Expr *pat = NULL;
            if (peek(p).kind == TOK_IDENT && strcmp(peek(p).lexeme, "_") == 0) {
                advance(p);
            } else {
                p->allow_struct_lit = false;
                pat = parse_expr(p);
                p->allow_struct_lit = true;
            }
            expect(p, TOK_FATARROW, "'=>'");
            skip_nl(p);
            bool prev2 = p->allow_struct_lit;
            p->allow_struct_lit = true;
            Expr *val = parse_expr(p);
            p->allow_struct_lit = prev2;
            e->match_arms = (ExprMatchArm *)nx_realloc(e->match_arms, (e->match_arm_count + 1) * sizeof(ExprMatchArm));
            e->match_arms[e->match_arm_count++] = (ExprMatchArm){ pat, val };
            match(p, TOK_COMMA);
            skip_nl(p);
        }
        expect(p, TOK_RBRACE, "'}'");
        return e;
    }
    if (t.kind == TOK_COMPTIME) {
        Expr *e = new_expr(EXPR_COMPTIME, t.span);
        skip_nl(p);
        if (peek(p).kind == TOK_LBRACE) {
            e->comptime_body = parse_block(p);
        } else {
            e->lhs = parse_expr(p);
        }
        return e;
    }
    if (t.kind == TOK_IF) {
        Expr *e = new_expr(EXPR_IF, t.span);
        bool prev = p->allow_struct_lit;
        p->allow_struct_lit = false;
        e->lhs = parse_expr(p);
        p->allow_struct_lit = prev;
        skip_nl(p);
        expect(p, TOK_LBRACE, "'{'");
        skip_nl(p);
        e->rhs = parse_expr(p);
        skip_nl(p);
        expect(p, TOK_RBRACE, "'}'");
        skip_nl(p);
        expect(p, TOK_ELSE, "'else' in if-expression");
        skip_nl(p);
        if (peek(p).kind == TOK_IF) {
            e->end_expr = parse_primary(p);
        } else {
            expect(p, TOK_LBRACE, "'{'");
            skip_nl(p);
            e->end_expr = parse_expr(p);
            skip_nl(p);
            expect(p, TOK_RBRACE, "'}'");
        }
        return e;
    }
/* NX_GEN_PRIMARY_V9 */
    if (t.kind == TOK_IDENT && looks_like_generic_expr(p)) {
        advance(p); /* '<' */
        TypeNode **targs = NULL;
        size_t tcnt = 0;
        skip_nl(p);
        while (!at_gt(p) && peek(p).kind != TOK_EOF) {
            targs = (TypeNode **)nx_realloc(targs, (tcnt + 1) * sizeof(TypeNode *));
            targs[tcnt++] = parse_type(p);
            match(p, TOK_COMMA);
            skip_nl(p);
        }
        expect_gt(p);
        if (match(p, TOK_COLONCOLON)) {
            Token member = expect(p, TOK_IDENT, "associated function name");
            Expr *e = new_expr(EXPR_IDENT, t.span);
            e->str_val = nx_strdup(t.lexeme);
            e->type_args = targs;
            e->type_arg_count = tcnt;
            e->member_name = nx_strdup(member.lexeme);
            return e;
        }
        if (match(p, TOK_LBRACE)) {
            Expr *sl = new_expr(EXPR_STRUCT_LIT, t.span);
            sl->str_val = nx_strdup(t.lexeme);
            sl->type_args = targs;
            sl->type_arg_count = tcnt;
            skip_nl(p);
            while (peek(p).kind != TOK_RBRACE && peek(p).kind != TOK_EOF) {
                Token fname = expect(p, TOK_IDENT, "field name");
                expect(p, TOK_COLON, "':'");
                skip_nl(p);
                bool prev = p->allow_struct_lit;
                p->allow_struct_lit = true;
                Expr *val = parse_expr(p);
                p->allow_struct_lit = prev;
                sl->inits = (FieldInit *)nx_realloc(sl->inits, (sl->init_count + 1) * sizeof(FieldInit));
                sl->inits[sl->init_count++] = (FieldInit){nx_strdup(fname.lexeme), val};
                match(p, TOK_COMMA);
                skip_nl(p);
            }
            expect(p, TOK_RBRACE, "'}'");
            return sl;
        }
        /* NX_GEN_FN_CALL_V13 */
        if (peek(p).kind == TOK_LPAREN) {
            Expr *e = new_expr(EXPR_IDENT, t.span);
            e->str_val = nx_strdup(t.lexeme);
            e->type_args = targs;
            e->type_arg_count = tcnt;
            e->member_name = NULL;
            return e;
        }
        nx_fatal(p->file, t.span, "expected '::', '{', or '(' after generic arguments");
    }
    if (t.kind == TOK_IDENT) {
        if (looks_like_generic_expr(p)) {
            advance(p); /* '<' */
            TypeNode **targs = NULL;
            size_t tcnt = 0;
            skip_nl(p);
            while (!at_gt(p) && peek(p).kind != TOK_EOF) {
                targs = (TypeNode **)nx_realloc(targs, (tcnt + 1) * sizeof(TypeNode *));
                targs[tcnt++] = parse_type(p);
                match(p, TOK_COMMA);
                skip_nl(p);
            }
            expect_gt(p);
            if (match(p, TOK_COLONCOLON)) {
                Token member = expect(p, TOK_IDENT, "associated function name");
                Expr *e = new_expr(EXPR_IDENT, t.span);
                e->str_val = nx_strdup(t.lexeme);
                e->type_args = targs;
                e->type_arg_count = tcnt;
                e->member_name = nx_strdup(member.lexeme);
                return e;
            }
            if (p->allow_struct_lit && match(p, TOK_LBRACE)) {
                Expr *sl = new_expr(EXPR_STRUCT_LIT, t.span);
                sl->str_val = nx_strdup(t.lexeme);
                sl->type_args = targs;
                sl->type_arg_count = tcnt;
                skip_nl(p);
                while (peek(p).kind != TOK_RBRACE && peek(p).kind != TOK_EOF) {
                    Token fname = expect(p, TOK_IDENT, "field name");
                    expect(p, TOK_COLON, "':'");
                    skip_nl(p);
                    bool prev = p->allow_struct_lit;
                    p->allow_struct_lit = true;
                    Expr *val = parse_expr(p);
                    p->allow_struct_lit = prev;
                    sl->inits = (FieldInit *)nx_realloc(sl->inits, (sl->init_count + 1) * sizeof(FieldInit));
                    sl->inits[sl->init_count++] = (FieldInit){nx_strdup(fname.lexeme), val};
                    match(p, TOK_COMMA);
                    skip_nl(p);
                }
                expect(p, TOK_RBRACE, "'}'");
                return sl;
            }
            /* NX_GEN_FN_CALL_V13 */
        if (peek(p).kind == TOK_LPAREN) {
            Expr *e = new_expr(EXPR_IDENT, t.span);
            e->str_val = nx_strdup(t.lexeme);
            e->type_args = targs;
            e->type_arg_count = tcnt;
            e->member_name = NULL;
            return e;
        }
        nx_fatal(p->file, t.span, "expected '::', '{', or '(' after generic arguments");
        }
        if (match(p, TOK_COLONCOLON)) {
            Token member = expect(p, TOK_IDENT, "associated function name");
            char mangled[256];
            snprintf(mangled, sizeof(mangled), "%.120s__%.120s", t.lexeme, member.lexeme);
            Expr *e = new_expr(EXPR_IDENT, t.span);
            e->str_val = nx_strdup(mangled);
            return e;
        }
        if (p->allow_struct_lit && peek(p).kind == TOK_LBRACE) {
            advance(p); /* '{' */
            Expr *sl = new_expr(EXPR_STRUCT_LIT, t.span);
            sl->str_val = nx_strdup(t.lexeme);
            skip_nl(p);
            while (peek(p).kind != TOK_RBRACE && peek(p).kind != TOK_EOF) {
                Token fname = expect(p, TOK_IDENT, "field name");
                expect(p, TOK_COLON, "':'");
                skip_nl(p);
                bool prev = p->allow_struct_lit;
                p->allow_struct_lit = true;
                Expr *val = parse_expr(p);
                p->allow_struct_lit = prev;
                sl->inits = (FieldInit *)nx_realloc(sl->inits, (sl->init_count + 1) * sizeof(FieldInit));
                sl->inits[sl->init_count++] = (FieldInit){nx_strdup(fname.lexeme), val};
                match(p, TOK_COMMA);
                skip_nl(p);
            }
            expect(p, TOK_RBRACE, "'}'");
            return sl;
        }
        Expr *e = new_expr(EXPR_IDENT, t.span);
        e->str_val = nx_strdup(t.lexeme);
        return e;
    }
    if (t.kind == TOK_LPAREN) {
        skip_nl(p);
        bool prev = p->allow_struct_lit;
        p->allow_struct_lit = true;
        Expr *inner = parse_expr(p);
        p->allow_struct_lit = prev;
        skip_nl(p);
        expect(p, TOK_RPAREN, "')'");
        return inner;
    }
    if (t.kind == TOK_LBRACKET) {
        Expr *arr = new_expr(EXPR_ARRAY_LIT, t.span);
        skip_nl(p);
        bool prev = p->allow_struct_lit;
        p->allow_struct_lit = true;
        while (peek(p).kind != TOK_RBRACKET && peek(p).kind != TOK_EOF) {
            arr->args = (Expr **)nx_realloc(arr->args, (arr->arg_count + 1) * sizeof(Expr *));
            arr->args[arr->arg_count++] = parse_expr(p);
            match(p, TOK_COMMA);
            skip_nl(p);
        }
        p->allow_struct_lit = prev;
        expect(p, TOK_RBRACKET, "']'");
        return arr;
    }
    nx_fatal(p->file, t.span, "unexpected token '%s' in expression", t.lexeme);
    return NULL;
}

static Expr *parse_postfix(Parser *p) {
    Expr *expr = parse_primary(p);
    for (;;) {
        if (peek(p).kind == TOK_LPAREN) {
            Token lp = advance(p);
            Expr *call = new_expr(EXPR_CALL, lp.span);
            call->lhs = expr;
            skip_nl(p);
            bool prev = p->allow_struct_lit;
            p->allow_struct_lit = true;
            while (peek(p).kind != TOK_RPAREN && peek(p).kind != TOK_EOF) {
                call->args = (Expr **)nx_realloc(call->args, (call->arg_count + 1) * sizeof(Expr *));
                call->args[call->arg_count++] = parse_expr(p);
                match(p, TOK_COMMA);
                skip_nl(p);
            }
            p->allow_struct_lit = prev;
            expect(p, TOK_RPAREN, "')'");
            expr = call;
        } else if (peek(p).kind == TOK_DOT) {
            Token dot = advance(p);
            if (match(p, TOK_AWAIT)) {
                Expr *ae = new_expr(EXPR_AWAIT, dot.span);
                ae->lhs = expr;
                expr = ae;
            } else {
                Token field = expect(p, TOK_IDENT, "field name");
                Expr *fe = new_expr(EXPR_FIELD, dot.span);
                fe->lhs = expr;
                fe->str_val = nx_strdup(field.lexeme);
                expr = fe;
            }
        } else if (peek(p).kind == TOK_LBRACKET) {
            Token lb = advance(p);
            skip_nl(p);
            bool prev = p->allow_struct_lit;
            p->allow_struct_lit = true;
            Expr *idx = parse_expr(p);
            if (match(p, TOK_DOTDOT)) {
                skip_nl(p);
                Expr *end_e = parse_expr(p);
                p->allow_struct_lit = prev;
                skip_nl(p);
                expect(p, TOK_RBRACKET, "']'");
                Expr *se = new_expr(EXPR_SLICE, lb.span);
                se->lhs = expr;
                se->rhs = idx;
                se->end_expr = end_e;
                expr = se;
            } else {
                p->allow_struct_lit = prev;
                skip_nl(p);
                expect(p, TOK_RBRACKET, "']'");
                Expr *ie = new_expr(EXPR_INDEX, lb.span);
                ie->lhs = expr;
                ie->rhs = idx;
                expr = ie;
            }
        } else {
            break;
        }
    }
    return expr;
}

static Expr *parse_unary(Parser *p) {
    TokKind k = peek(p).kind;
    if (k == TOK_AWAIT) {
        Token op = advance(p);
        Expr *ae = new_expr(EXPR_AWAIT, op.span);
        ae->lhs = parse_unary(p);
        return ae;
    }
    if (k == TOK_MINUS || k == TOK_BANG || k == TOK_TILDE || k == TOK_AMP || k == TOK_STAR) {
        Token op = advance(p);
        bool is_mut_ref = (k == TOK_AMP) ? match(p, TOK_MUT) : false;
        Expr *u = new_expr(EXPR_UNARY, op.span);
        u->op = op.kind;
        u->bool_val = is_mut_ref;
        u->lhs = parse_unary(p);
        return u;
    }
    return parse_postfix(p);
}

static Expr *parse_cast(Parser *p) {
    Expr *left = parse_unary(p);
    while (peek(p).kind == TOK_AS) {
        Token kw = advance(p);
        Expr *ce = new_expr(EXPR_CAST, kw.span);
        ce->lhs = left;
        ce->cast_type = parse_type(p);
        left = ce;
    }
    return left;
}

static Expr *parse_mul(Parser *p) {
    Expr *left = parse_cast(p);
    while (peek(p).kind == TOK_STAR || peek(p).kind == TOK_SLASH || peek(p).kind == TOK_PERCENT) {
        Token op = advance(p); skip_nl(p);
        Expr *b = new_expr(EXPR_BINARY, op.span);
        b->op = op.kind; b->lhs = left; b->rhs = parse_cast(p);
        left = b;
    }
    return left;
}

static Expr *parse_add(Parser *p) {
    Expr *left = parse_mul(p);
    while (peek(p).kind == TOK_PLUS || peek(p).kind == TOK_MINUS) {
        Token op = advance(p); skip_nl(p);
        Expr *b = new_expr(EXPR_BINARY, op.span);
        b->op = op.kind; b->lhs = left; b->rhs = parse_mul(p);
        left = b;
    }
    return left;
}

static Expr *parse_shift(Parser *p) {
    Expr *left = parse_add(p);
    while (peek(p).kind == TOK_SHL || peek(p).kind == TOK_SHR) {
        Token op = advance(p); skip_nl(p);
        Expr *b = new_expr(EXPR_BINARY, op.span);
        b->op = op.kind; b->lhs = left; b->rhs = parse_add(p);
        left = b;
    }
    return left;
}

static Expr *parse_cmp(Parser *p) {
    Expr *left = parse_shift(p);
    while (peek(p).kind == TOK_LT || peek(p).kind == TOK_LTE ||
           peek(p).kind == TOK_GT || peek(p).kind == TOK_GTE) {
        Token op = advance(p); skip_nl(p);
        Expr *b = new_expr(EXPR_BINARY, op.span);
        b->op = op.kind; b->lhs = left; b->rhs = parse_shift(p);
        left = b;
    }
    return left;
}

static Expr *parse_eq(Parser *p) {
    Expr *left = parse_cmp(p);
    while (peek(p).kind == TOK_EQ || peek(p).kind == TOK_NEQ) {
        Token op = advance(p); skip_nl(p);
        Expr *b = new_expr(EXPR_BINARY, op.span);
        b->op = op.kind; b->lhs = left; b->rhs = parse_cmp(p);
        left = b;
    }
    return left;
}

static Expr *parse_bitand(Parser *p) {
    Expr *left = parse_eq(p);
    while (peek(p).kind == TOK_AMP) {
        Token op = advance(p); skip_nl(p);
        Expr *b = new_expr(EXPR_BINARY, op.span);
        b->op = op.kind; b->lhs = left; b->rhs = parse_eq(p);
        left = b;
    }
    return left;
}

static Expr *parse_bitxor(Parser *p) {
    Expr *left = parse_bitand(p);
    while (peek(p).kind == TOK_CARET) {
        Token op = advance(p); skip_nl(p);
        Expr *b = new_expr(EXPR_BINARY, op.span);
        b->op = op.kind; b->lhs = left; b->rhs = parse_bitand(p);
        left = b;
    }
    return left;
}

static Expr *parse_bitor(Parser *p) {
    Expr *left = parse_bitxor(p);
    while (peek(p).kind == TOK_PIPE) {
        Token op = advance(p); skip_nl(p);
        Expr *b = new_expr(EXPR_BINARY, op.span);
        b->op = op.kind; b->lhs = left; b->rhs = parse_bitxor(p);
        left = b;
    }
    return left;
}

static Expr *parse_and(Parser *p) {
    Expr *left = parse_bitor(p);
    while (peek(p).kind == TOK_AND) {
        Token op = advance(p); skip_nl(p);
        Expr *b = new_expr(EXPR_BINARY, op.span);
        b->op = op.kind; b->lhs = left; b->rhs = parse_bitor(p);
        left = b;
    }
    return left;
}

static Expr *parse_or(Parser *p) {
    Expr *left = parse_and(p);
    while (peek(p).kind == TOK_OR) {
        Token op = advance(p); skip_nl(p);
        Expr *b = new_expr(EXPR_BINARY, op.span);
        b->op = op.kind; b->lhs = left; b->rhs = parse_and(p);
        left = b;
    }
    return left;
}

static Expr *parse_expr(Parser *p) { return parse_or(p); }

/* ---------------- Statement & Block Parser ---------------- */

static Stmt *parse_stmt(Parser *p);

static Stmt *parse_block(Parser *p) {
    Token lb = expect(p, TOK_LBRACE, "'{'");
    Stmt *blk = new_stmt(STMT_BLOCK, lb.span);
    skip_nl(p);
    while (peek(p).kind != TOK_RBRACE && peek(p).kind != TOK_EOF) {
        Stmt *s = parse_stmt(p);
        blk->stmts = (Stmt **)nx_realloc(blk->stmts, (blk->stmt_count + 1) * sizeof(Stmt *));
        blk->stmts[blk->stmt_count++] = s;
        skip_nl(p);
    }
    expect(p, TOK_RBRACE, "'}'");
    return blk;
}

static Stmt *parse_stmt(Parser *p) {
    skip_nl(p);
    Token cur = peek(p);

    if (cur.kind == TOK_LBRACE) {
        return parse_block(p);
    }

    if (match(p, TOK_CONST)) {
        Stmt *s = new_stmt(STMT_LET, cur.span);
        s->is_mut = false;
        Token name = expect(p, TOK_IDENT, "constant name");
        s->name = nx_strdup(name.lexeme);
        if (match(p, TOK_COLON)) s->type_ann = parse_type(p);
        expect(p, TOK_ASSIGN, "'='");
        s->expr = parse_expr(p);
        match(p, TOK_SEMI);
        return s;
    }

    if (match(p, TOK_LET)) {
        Stmt *s = new_stmt(STMT_LET, cur.span);
        s->is_mut = match(p, TOK_MUT);
        Token name = expect(p, TOK_IDENT, "variable name");
        s->name = nx_strdup(name.lexeme);
        if (match(p, TOK_COLON)) s->type_ann = parse_type(p);
        expect(p, TOK_ASSIGN, "'='");
        s->expr = parse_expr(p);
        match(p, TOK_SEMI);
        return s;
    }

    if (match(p, TOK_IF)) {
        Stmt *s = new_stmt(STMT_IF, cur.span);
        p->allow_struct_lit = false;
        s->expr = parse_expr(p);
        p->allow_struct_lit = true;
        skip_nl(p);
        s->then_branch = parse_block(p);
        skip_nl(p);
        if (match(p, TOK_ELSE)) {
            skip_nl(p);
            if (peek(p).kind == TOK_IF) s->else_branch = parse_stmt(p);
            else s->else_branch = parse_block(p);
        }
        return s;
    }

    if (match(p, TOK_WHILE)) {
        Stmt *s = new_stmt(STMT_WHILE, cur.span);
        p->allow_struct_lit = false;
        s->expr = parse_expr(p);
        p->allow_struct_lit = true;
        skip_nl(p);
        s->body = parse_block(p);
        return s;
    }

    if (match(p, TOK_FOR)) {
        Stmt *s = new_stmt(STMT_FOR_RANGE, cur.span);
        Token var = expect(p, TOK_IDENT, "loop variable");
        s->name = nx_strdup(var.lexeme);
        expect(p, TOK_IN, "'in'");
        p->allow_struct_lit = false;
        s->expr = parse_expr(p);
        expect(p, TOK_DOTDOT, "'..'");
        s->target = parse_expr(p);
        p->allow_struct_lit = true;
        skip_nl(p);
        s->body = parse_block(p);
        return s;
    }

    if (match(p, TOK_MATCH)) {
        Stmt *s = new_stmt(STMT_MATCH, cur.span);
        p->allow_struct_lit = false;
        s->expr = parse_expr(p);
        p->allow_struct_lit = true;
        skip_nl(p);
        expect(p, TOK_LBRACE, "'{'");
        skip_nl(p);
        while (peek(p).kind != TOK_RBRACE && peek(p).kind != TOK_EOF) {
            Expr *pat = NULL;
            if (peek(p).kind == TOK_IDENT && strcmp(peek(p).lexeme, "_") == 0) {
                advance(p);
            } else {
                p->allow_struct_lit = false;
                pat = parse_expr(p);
                p->allow_struct_lit = true;
            }
            expect(p, TOK_FATARROW, "'=>'");
            skip_nl(p);
            Stmt *body = (peek(p).kind == TOK_LBRACE) ? parse_block(p) : parse_stmt(p);
            s->arms = (MatchArm *)nx_realloc(s->arms, (s->arm_count + 1) * sizeof(MatchArm));
            s->arms[s->arm_count++] = (MatchArm){ pat, body };
            match(p, TOK_COMMA);
            skip_nl(p);
        }
        expect(p, TOK_RBRACE, "'}'");
        return s;
    }

    if (match(p, TOK_RETURN)) {
        Stmt *s = new_stmt(STMT_RETURN, cur.span);
        TokKind nk = peek(p).kind;
        if (nk != TOK_NEWLINE && nk != TOK_SEMI && nk != TOK_RBRACE && nk != TOK_EOF) {
            s->expr = parse_expr(p);
        }
        match(p, TOK_SEMI);
        return s;
    }

    if (match(p, TOK_BREAK)) { match(p, TOK_SEMI); return new_stmt(STMT_BREAK, cur.span); }
    if (match(p, TOK_CONTINUE)) { match(p, TOK_SEMI); return new_stmt(STMT_CONTINUE, cur.span); }

    if (match(p, TOK_DEFER)) {
        Stmt *s = new_stmt(STMT_DEFER, cur.span);
        skip_nl(p);
        s->body = (peek(p).kind == TOK_LBRACE) ? parse_block(p) : parse_stmt(p);
        return s;
    }

    if (match(p, TOK_UNSAFE)) {
        Stmt *s = new_stmt(STMT_UNSAFE, cur.span);
        skip_nl(p);
        s->body = parse_block(p);
        return s;
    }

    Expr *lhs = parse_expr(p);
    TokKind k = peek(p).kind;
    if (k == TOK_ASSIGN || k == TOK_PLUSEQ || k == TOK_MINUSEQ || k == TOK_STAREQ || k == TOK_SLASHEQ) {
        Token op = advance(p);
        Stmt *s = new_stmt(STMT_ASSIGN, op.span);
        s->op = op.kind;
        s->target = lhs;
        s->expr = parse_expr(p);
        match(p, TOK_SEMI);
        return s;
    }

    Stmt *s = new_stmt(STMT_EXPR, cur.span);
    s->expr = lhs;
    match(p, TOK_SEMI);
    return s;
}

/* ---------------- Top-Level Declarations ---------------- */

static FnDecl parse_fn_sig(Parser *p, bool allow_variadic, const char *impl_struct,
                           char **impl_tparams, size_t impl_tcount) {
    Token kw = expect(p, TOK_FN, "'fn'");
    Token name = expect(p, TOK_IDENT, "function name");
    FnDecl fn = {0};
    fn.name = nx_strdup(name.lexeme);
    fn.span = kw.span;

    if (!impl_struct && !allow_variadic && match(p, TOK_LT)) {
        skip_nl(p);
        while (peek(p).kind != TOK_GT && peek(p).kind != TOK_EOF) {
            Token tp = expect(p, TOK_IDENT, "function type parameter");
            char *bound = NULL;
            if (match(p, TOK_COLON)) {
                Token tr = expect(p, TOK_IDENT, "trait bound name");
                bound = nx_strdup(tr.lexeme);
            }
            size_t idx = fn.type_param_count++;
            fn.type_params = (char **)nx_realloc(fn.type_params, fn.type_param_count * sizeof(char *));
            fn.type_bounds = (char **)nx_realloc(fn.type_bounds, fn.type_param_count * sizeof(char *));
            fn.type_params[idx] = nx_strdup(tp.lexeme);
            fn.type_bounds[idx] = bound;
            match(p, TOK_COMMA);
            skip_nl(p);
        }
        expect_gt(p);
    }

    expect(p, TOK_LPAREN, "'('");
    skip_nl(p);
    while (peek(p).kind != TOK_RPAREN && peek(p).kind != TOK_EOF) {
        if (allow_variadic && match(p, TOK_ELLIPSIS)) {
            fn.is_variadic = true;
            skip_nl(p);
            break;
        }
        if (impl_struct && fn.param_count == 0) {
            if (peek(p).kind == TOK_MUT && peek_at(p, 1).kind == TOK_IDENT &&
                strcmp(peek_at(p, 1).lexeme, "self") == 0) {
                advance(p);
                Token st = advance(p);
                TypeNode *nt = new_type(TYPE_NAMED, st.span);
                nt->name = nx_strdup(impl_struct);
                if (impl_tcount > 0) {
                    nt->type_args = (TypeNode **)nx_alloc(impl_tcount * sizeof(TypeNode *));
                    nt->type_arg_count = impl_tcount;
                    for (size_t ti = 0; ti < impl_tcount; ti++) {
                        TypeNode *tp = new_type(TYPE_NAMED, st.span);
                        tp->name = nx_strdup(impl_tparams[ti]);
                        nt->type_args[ti] = tp;
                    }
                }
                TypeNode *pt = new_type(TYPE_PTR, st.span);
                pt->inner = nt;
                fn.params = (FieldDecl *)nx_realloc(fn.params, (fn.param_count + 1) * sizeof(FieldDecl));
                fn.params[fn.param_count++] = (FieldDecl){nx_strdup("self"), pt, st.span, NULL};
                match(p, TOK_COMMA);
                skip_nl(p);
                continue;
            }
            if (peek(p).kind == TOK_IDENT && strcmp(peek(p).lexeme, "self") == 0 &&
                peek_at(p, 1).kind != TOK_COLON) {
                Token st = advance(p);
                TypeNode *nt = new_type(TYPE_NAMED, st.span);
                nt->name = nx_strdup(impl_struct);
                if (impl_tcount > 0) {
                    nt->type_args = (TypeNode **)nx_alloc(impl_tcount * sizeof(TypeNode *));
                    nt->type_arg_count = impl_tcount;
                    for (size_t ti = 0; ti < impl_tcount; ti++) {
                        TypeNode *tp = new_type(TYPE_NAMED, st.span);
                        tp->name = nx_strdup(impl_tparams[ti]);
                        nt->type_args[ti] = tp;
                    }
                }
                fn.params = (FieldDecl *)nx_realloc(fn.params, (fn.param_count + 1) * sizeof(FieldDecl));
                fn.params[fn.param_count++] = (FieldDecl){nx_strdup("self"), nt, st.span, NULL};
                match(p, TOK_COMMA);
                skip_nl(p);
                continue;
            }
        }
        Token pname = expect(p, TOK_IDENT, "parameter name");
        expect(p, TOK_COLON, "':'");
        TypeNode *ptype = parse_type(p);
        fn.params = (FieldDecl *)nx_realloc(fn.params, (fn.param_count + 1) * sizeof(FieldDecl));
        fn.params[fn.param_count++] = (FieldDecl){nx_strdup(pname.lexeme), ptype, pname.span, NULL};
        match(p, TOK_COMMA);
        skip_nl(p);
    }
    expect(p, TOK_RPAREN, "')'");

    if (match(p, TOK_ARROW)) {
        fn.ret_type = parse_type(p);
    }
    return fn;
}

static Decl *parse_decl(Parser *p) {
    skip_nl(p);
    Token cur = peek(p);

    if (match(p, TOK_IMPORT)) {
        Token path = expect(p, TOK_STR, "module path string");
        match(p, TOK_SEMI);
        Decl *d = (Decl *)nx_alloc(sizeof(Decl));
        d->kind = DECL_IMPORT;
        d->span = cur.span;
        d->name = nx_strdup(path.lexeme);
        return d;
    }

    if (match(p, TOK_STRUCT)) {
        Token name = expect(p, TOK_IDENT, "struct name");
        Decl *d = (Decl *)nx_alloc(sizeof(Decl));
        d->kind = DECL_STRUCT;
        d->span = cur.span;
        d->name = nx_strdup(name.lexeme);
        if (match(p, TOK_LT)) {
            skip_nl(p);
            while (peek(p).kind != TOK_GT && peek(p).kind != TOK_EOF) {
                Token tp = expect(p, TOK_IDENT, "type parameter");
                char *bound = NULL;
                if (match(p, TOK_COLON)) {
                    Token tr = expect(p, TOK_IDENT, "trait bound name");
                    bound = nx_strdup(tr.lexeme);
                }
                size_t idx = d->type_param_count++;
                d->type_params = (char **)nx_realloc(d->type_params, d->type_param_count * sizeof(char *));
                d->type_bounds = (char **)nx_realloc(d->type_bounds, d->type_param_count * sizeof(char *));
                d->type_params[idx] = nx_strdup(tp.lexeme);
                d->type_bounds[idx] = bound;
                match(p, TOK_COMMA);
                skip_nl(p);
            }
            expect_gt(p);
        }
        skip_nl(p);
        expect(p, TOK_LBRACE, "'{'");
        skip_nl(p);
        while (peek(p).kind != TOK_RBRACE && peek(p).kind != TOK_EOF) {
            Token fname = expect(p, TOK_IDENT, "field name");
            expect(p, TOK_COLON, "':'");
            TypeNode *ftype = parse_type(p);
            d->fields = (FieldDecl *)nx_realloc(d->fields, (d->field_count + 1) * sizeof(FieldDecl));
            d->fields[d->field_count++] = (FieldDecl){nx_strdup(fname.lexeme), ftype, fname.span, NULL};
            match(p, TOK_COMMA);
            match(p, TOK_SEMI);
            skip_nl(p);
        }
        expect(p, TOK_RBRACE, "'}'");
        return d;
    }

    if (match(p, TOK_EXTERN)) {
        Token lib = expect(p, TOK_STR, "library/ABI name string");
        skip_nl(p);
        expect(p, TOK_LBRACE, "'{'");
        Decl *d = (Decl *)nx_alloc(sizeof(Decl));
        d->kind = DECL_EXTERN;
        d->span = cur.span;
        d->name = nx_strdup(lib.lexeme);
        skip_nl(p);
        while (peek(p).kind != TOK_RBRACE && peek(p).kind != TOK_EOF) {
            FnDecl ef = parse_fn_sig(p, true, NULL, NULL, 0);
            match(p, TOK_SEMI);
            d->extern_fns = (FnDecl *)nx_realloc(d->extern_fns, (d->extern_count + 1) * sizeof(FnDecl));
            d->extern_fns[d->extern_count++] = ef;
            skip_nl(p);
        }
        expect(p, TOK_RBRACE, "'}'");
        return d;
    }

    if (match(p, TOK_CONST)) {
        if (peek(p).kind == TOK_FN) {
            Decl *d = (Decl *)nx_alloc(sizeof(Decl));
            d->kind = DECL_FN;
            d->span = cur.span;
            d->fn = parse_fn_sig(p, false, NULL, NULL, 0);
            d->fn.is_const = true;
            skip_nl(p);
            d->fn.body = parse_block(p);
            return d;
        }
        Token name = expect(p, TOK_IDENT, "constant name");
        TypeNode *tn = match(p, TOK_COLON) ? parse_type(p) : NULL;
        expect(p, TOK_ASSIGN, "'='");
        Expr *val = parse_expr(p);
        match(p, TOK_SEMI);
        Decl *d = (Decl *)nx_alloc(sizeof(Decl));
        d->kind = DECL_CONST;
        d->span = cur.span;
        d->name = nx_strdup(name.lexeme);
        d->const_type = tn;
        d->const_expr = val;
        return d;
    }

    if (match(p, TOK_LET)) {
        bool is_mut = match(p, TOK_MUT);
        Token name = expect(p, TOK_IDENT, "global variable name");
        TypeNode *tn = match(p, TOK_COLON) ? parse_type(p) : NULL;
        expect(p, TOK_ASSIGN, "'='");
        Expr *val = parse_expr(p);
        match(p, TOK_SEMI);
        Decl *d = (Decl *)nx_alloc(sizeof(Decl));
        d->kind = DECL_GLOBAL;
        d->span = cur.span;
        d->name = nx_strdup(name.lexeme);
        d->is_mut = is_mut;
        d->const_type = tn;
        d->const_expr = val;
        return d;
    }

    if (match(p, TOK_ENUM)) {
        Token name = expect(p, TOK_IDENT, "enum name");
        Decl *d = (Decl *)nx_alloc(sizeof(Decl));
        d->kind = DECL_ENUM;
        d->span = cur.span;
        d->name = nx_strdup(name.lexeme);
        if (match(p, TOK_LT)) {
            skip_nl(p);
            while (peek(p).kind != TOK_GT && peek(p).kind != TOK_EOF) {
                Token tp = expect(p, TOK_IDENT, "enum type parameter");
                char *bound = NULL;
                if (match(p, TOK_COLON)) {
                    Token tr = expect(p, TOK_IDENT, "trait bound name");
                    bound = nx_strdup(tr.lexeme);
                }
                size_t idx = d->type_param_count++;
                d->type_params = (char **)nx_realloc(d->type_params, d->type_param_count * sizeof(char *));
                d->type_bounds = (char **)nx_realloc(d->type_bounds, d->type_param_count * sizeof(char *));
                d->type_params[idx] = nx_strdup(tp.lexeme);
                d->type_bounds[idx] = bound;
                match(p, TOK_COMMA);
                skip_nl(p);
            }
            expect_gt(p);
        }
        skip_nl(p);
        expect(p, TOK_LBRACE, "'{'");
        skip_nl(p);
        while (peek(p).kind != TOK_RBRACE && peek(p).kind != TOK_EOF) {
            Token vname = expect(p, TOK_IDENT, "enum variant name");
            bool has_v = false;
            int64_t val = 0;
            TypeNode *payload = NULL;
            if (match(p, TOK_LPAREN)) {
                payload = parse_type(p);
                expect(p, TOK_RPAREN, "')'");
            } else if (match(p, TOK_ASSIGN)) {
                bool neg = match(p, TOK_MINUS);
                Token num = expect(p, TOK_INT, "integer enum value");
                val = neg ? -num.int_val : num.int_val;
                has_v = true;
            }
            d->variants = (EnumVariant *)nx_realloc(d->variants, (d->variant_count + 1) * sizeof(EnumVariant));
            d->variants[d->variant_count++] = (EnumVariant){ nx_strdup(vname.lexeme), has_v, val, payload, vname.span };
            match(p, TOK_COMMA);
            match(p, TOK_SEMI);
            skip_nl(p);
        }
        expect(p, TOK_RBRACE, "'}'");
        return d;
    }

    if (match(p, TOK_TRAIT)) {
        Token name = expect(p, TOK_IDENT, "trait name");
        Decl *d = (Decl *)nx_alloc(sizeof(Decl));
        d->kind = DECL_TRAIT;
        d->span = cur.span;
        d->name = nx_strdup(name.lexeme);
        skip_nl(p);
        expect(p, TOK_LBRACE, "'{'");
        skip_nl(p);
        while (peek(p).kind != TOK_RBRACE && peek(p).kind != TOK_EOF) {
            bool m_async = match(p, TOK_ASYNC);
            FnDecl m = parse_fn_sig(p, false, "Self", NULL, 0);
            m.is_async = m_async;
            match(p, TOK_SEMI);
            d->methods = (FnDecl *)nx_realloc(d->methods, (d->method_count + 1) * sizeof(FnDecl));
            d->methods[d->method_count++] = m;
            skip_nl(p);
        }
        expect(p, TOK_RBRACE, "'}'");
        return d;
    }

    if (match(p, TOK_IMPL)) {
        Token name = expect(p, TOK_IDENT, "struct or trait name");
        Decl *d = (Decl *)nx_alloc(sizeof(Decl));
        d->kind = DECL_IMPL;
        d->span = cur.span;
        if (match(p, TOK_FOR)) {
            d->trait_name = nx_strdup(name.lexeme);
            Token target = expect(p, TOK_IDENT, "struct name after 'for'");
            d->name = nx_strdup(target.lexeme);
        } else {
            d->name = nx_strdup(name.lexeme);
        }
        if (match(p, TOK_LT)) {
            skip_nl(p);
            while (peek(p).kind != TOK_GT && peek(p).kind != TOK_EOF) {
                Token tp = expect(p, TOK_IDENT, "type parameter");
                char *bound = NULL;
                if (match(p, TOK_COLON)) {
                    Token tr = expect(p, TOK_IDENT, "trait bound name");
                    bound = nx_strdup(tr.lexeme);
                }
                size_t idx = d->type_param_count++;
                d->type_params = (char **)nx_realloc(d->type_params, d->type_param_count * sizeof(char *));
                d->type_bounds = (char **)nx_realloc(d->type_bounds, d->type_param_count * sizeof(char *));
                d->type_params[idx] = nx_strdup(tp.lexeme);
                d->type_bounds[idx] = bound;
                match(p, TOK_COMMA);
                skip_nl(p);
            }
            expect_gt(p);
        }
        skip_nl(p);
        expect(p, TOK_LBRACE, "'{'");
        skip_nl(p);
        while (peek(p).kind != TOK_RBRACE && peek(p).kind != TOK_EOF) {
            bool m_const = match(p, TOK_CONST);
            bool m_async = !m_const && match(p, TOK_ASYNC);
            FnDecl m = parse_fn_sig(p, false, d->name, d->type_params, d->type_param_count);
            m.is_const = m_const;
            m.is_async = m_async;
            skip_nl(p);
            m.body = parse_block(p);
            d->methods = (FnDecl *)nx_realloc(d->methods, (d->method_count + 1) * sizeof(FnDecl));
            d->methods[d->method_count++] = m;
            skip_nl(p);
        }
        expect(p, TOK_RBRACE, "'}'");
        return d;
    }

    if (cur.kind == TOK_ASYNC) {
        advance(p);
        if (peek(p).kind != TOK_FN) nx_fatal(p->file, peek(p).span, "expected 'fn' after 'async'");
        Decl *d = (Decl *)nx_alloc(sizeof(Decl));
        d->kind = DECL_FN;
        d->span = cur.span;
        d->fn = parse_fn_sig(p, false, NULL, NULL, 0);
        d->fn.is_async = true;
        skip_nl(p);
        d->fn.body = parse_block(p);
        return d;
    }

    if (cur.kind == TOK_FN) {
        Decl *d = (Decl *)nx_alloc(sizeof(Decl));
        d->kind = DECL_FN;
        d->span = cur.span;
        d->fn = parse_fn_sig(p, false, NULL, NULL, 0);
        skip_nl(p);
        d->fn.body = parse_block(p);
        return d;
    }

    nx_fatal(p->file, cur.span, "expected top-level declaration (fn, struct, extern, import), got '%s'", cur.lexeme);
    return NULL;
}

Module nx_parse(const char *filename, TokenList tokens) {
    Parser p = {
        .file = filename,
        .toks = tokens.items,
        .count = tokens.count,
        .pos = 0,
        .allow_struct_lit = true,
        .pending_gt = false
    };
    Module mod = {.filename = filename, .decls = NULL, .count = 0};
    skip_nl(&p);
    while (peek(&p).kind != TOK_EOF) {
        Decl *d = parse_decl(&p);
        mod.decls = (Decl **)nx_realloc(mod.decls, (mod.count + 1) * sizeof(Decl *));
        mod.decls[mod.count++] = d;
        skip_nl(&p);
    }
    return mod;
}

/* ---------------- AST Dumper ---------------- */

static void ind(int n) { for (int i = 0; i < n; i++) printf("  "); }

static void dump_type(const TypeNode *t) {
    if (!t) { printf("void"); return; }
    switch (t->kind) {
        case TYPE_NAMED: printf("%s", t->name); break;
        case TYPE_DYN:   printf("dyn %s", t->name); break;
        case TYPE_PTR:   printf("ptr<"); dump_type(t->inner); putchar('>'); break;
        case TYPE_REF:   printf("&%s", t->is_mut ? "mut " : ""); dump_type(t->inner); break;
        case TYPE_SLICE: printf("slice<"); dump_type(t->inner); putchar('>'); break;
        case TYPE_FUTURE: printf("Future<"); dump_type(t->inner); putchar('>'); break;
        case TYPE_ARRAY: putchar('['); dump_type(t->inner); printf("; %lld]", (long long)t->array_len); break;
        case TYPE_FN:
            printf("fn(");
            for (size_t i = 0; i < t->param_count; i++) {
                if (i > 0) printf(", ");
                dump_type(t->param_types[i]);
            }
            printf(") -> ");
            dump_type(t->inner);
            break;
        case TYPE_CLOSURE:
            printf("Fn(");
            for (size_t i = 0; i < t->param_count; i++) {
                if (i > 0) printf(", ");
                dump_type(t->param_types[i]);
            }
            printf(") -> ");
            dump_type(t->inner);
            break;
    }
}

static void dump_expr(const Expr *e) {
    if (!e) { printf("null"); return; }
    switch (e->kind) {
        case EXPR_INT:   printf("%lld", (long long)e->int_val); break;
        case EXPR_FLOAT: printf("%.15g", e->float_val); break;
        case EXPR_STR:   printf("\"%s\"", e->str_val); break;
        case EXPR_BOOL:  printf("%s", e->bool_val ? "true" : "false"); break;
        case EXPR_NULL:  printf("null"); break;
        case EXPR_IDENT: printf("%s", e->str_val); break;
        case EXPR_UNARY:
            printf("(%s", tok_kind_name(e->op)); dump_expr(e->lhs); putchar(')'); break;
        case EXPR_BINARY:
            putchar('('); dump_expr(e->lhs); printf(" %s ", tok_kind_name(e->op));
            dump_expr(e->rhs); putchar(')'); break;
        case EXPR_CAST:
            putchar('('); dump_expr(e->lhs); printf(" as "); dump_type(e->cast_type); putchar(')'); break;
        case EXPR_CALL:
            dump_expr(e->lhs); putchar('(');
            for (size_t i = 0; i < e->arg_count; i++) {
                if (i > 0) printf(", ");
                dump_expr(e->args[i]);
            }
            putchar(')'); break;
        case EXPR_FIELD:
            dump_expr(e->lhs); printf(".%s", e->str_val); break;
        case EXPR_INDEX:
            dump_expr(e->lhs); putchar('['); dump_expr(e->rhs); putchar(']'); break;
        case EXPR_SLICE:
            dump_expr(e->lhs); putchar('['); dump_expr(e->rhs); printf(".."); dump_expr(e->end_expr); putchar(']'); break;
        case EXPR_STRUCT_LIT:
            printf("%s{", e->str_val);
            for (size_t i = 0; i < e->init_count; i++) {
                if (i > 0) printf(", ");
                printf("%s: ", e->inits[i].name); dump_expr(e->inits[i].value);
            }
            putchar('}'); break;
        case EXPR_MATCH:
            printf("MatchExpr\n");
            break;
        case EXPR_TRY:
            printf("TryExpr\n");
            break;
        case EXPR_COMPTIME:
            printf("ComptimeExpr\n");
            break;
        case EXPR_AWAIT:
            printf("Await("); dump_expr(e->lhs); putchar(')'); break;
        case EXPR_IF:
            printf("IfExpr\n");
            break;
        case EXPR_SIZEOF:
            printf("sizeof("); dump_type(e->cast_type); putchar(')'); break;
        case EXPR_ARRAY_LIT:
            putchar('[');
            for (size_t i = 0; i < e->arg_count; i++) {
                if (i > 0) printf(", ");
                dump_expr(e->args[i]);
            }
            putchar(']'); break;
        case EXPR_LAMBDA:
            printf("Lambda(%s)", e->lambda_fn ? e->lambda_fn->name : "?"); break;
        case EXPR_FN_TO_CLOSURE:
            printf("WrapClosure("); dump_expr(e->lhs); putchar(')'); break;
    }
}

static void dump_stmt(const Stmt *s, int d) {
    if (!s) return;
    switch (s->kind) {
        case STMT_BLOCK:
            for (size_t i = 0; i < s->stmt_count; i++) dump_stmt(s->stmts[i], d);
            break;
        case STMT_LET:
            ind(d); printf("Let(%s%s", s->is_mut ? "mut " : "", s->name);
            if (s->type_ann) { printf(": "); dump_type(s->type_ann); }
            printf(" = "); dump_expr(s->expr); printf(")\n");
            break;
        case STMT_ASSIGN:
            ind(d); printf("Assign("); dump_expr(s->target);
            printf(" %s ", tok_kind_name(s->op)); dump_expr(s->expr); printf(")\n");
            break;
        case STMT_IF:
            ind(d); printf("If("); dump_expr(s->expr); printf(")\n");
            dump_stmt(s->then_branch, d + 1);
            if (s->else_branch) { ind(d); printf("Else\n"); dump_stmt(s->else_branch, d + 1); }
            break;
        case STMT_WHILE:
            ind(d); printf("While("); dump_expr(s->expr); printf(")\n");
            dump_stmt(s->body, d + 1);
            break;
        case STMT_FOR_RANGE:
            ind(d); printf("For(%s in ", s->name); dump_expr(s->expr);
            printf(".."); dump_expr(s->target); printf(")\n");
            dump_stmt(s->body, d + 1);
            break;
        case STMT_MATCH:
            ind(d); printf("Match("); dump_expr(s->expr); printf(")\n");
            for (size_t i = 0; i < s->arm_count; i++) {
                ind(d + 1);
                if (s->arms[i].pattern) { dump_expr(s->arms[i].pattern); printf(" =>\n"); }
                else printf("_ =>\n");
                dump_stmt(s->arms[i].body, d + 2);
            }
            break;
        case STMT_RETURN:
            ind(d); printf("Return("); if (s->expr) dump_expr(s->expr); printf(")\n");
            break;
        case STMT_BREAK:    ind(d); printf("Break\n"); break;
        case STMT_CONTINUE: ind(d); printf("Continue\n"); break;
        case STMT_DEFER:    ind(d); printf("Defer\n"); dump_stmt(s->body, d + 1); break;
        case STMT_UNSAFE:   ind(d); printf("Unsafe\n"); dump_stmt(s->body, d + 1); break;
        case STMT_EXPR:
            ind(d); printf("Expr("); dump_expr(s->expr); printf(")\n");
            break;
    }
}

static void dump_fn(const FnDecl *f, int d) {
    ind(d); printf("Fn %s(", f->name);
    for (size_t i = 0; i < f->param_count; i++) {
        if (i > 0) printf(", ");
        printf("%s: ", f->params[i].name); dump_type(f->params[i].type);
    }
    if (f->is_variadic) printf("%s...", f->param_count ? ", " : "");
    printf(") -> "); dump_type(f->ret_type); putchar('\n');
    if (f->body) dump_stmt(f->body, d + 1);
}

void nx_dump_module(const Module *mod) {
    printf("Module '%s' (%zu decls)\n", mod->filename, mod->count);
    for (size_t i = 0; i < mod->count; i++) {
        const Decl *d = mod->decls[i];
        switch (d->kind) {
            case DECL_IMPORT:
                ind(1); printf("Import \"%s\"\n", d->name); break;
            case DECL_STRUCT:
                ind(1); printf("Struct %s {\n", d->name);
                for (size_t f = 0; f < d->field_count; f++) {
                    ind(2); printf("%s: ", d->fields[f].name);
                    dump_type(d->fields[f].type); putchar('\n');
                }
                ind(1); printf("}\n"); break;
            case DECL_EXTERN:
                ind(1); printf("Extern \"%s\" {\n", d->name);
                for (size_t f = 0; f < d->extern_count; f++) dump_fn(&d->extern_fns[f], 2);
                ind(1); printf("}\n"); break;
            case DECL_GLOBAL: printf("  Global(%s %s)\n", d->is_mut ? "mut" : "let", d->name); break;
            case DECL_TRAIT:  printf("  Trait(%s, %zu methods)\n", d->name, d->method_count); break;
            case DECL_CONST:
                ind(1); printf("Const %s = ", d->name); dump_expr(d->const_expr); putchar('\n'); break;
            case DECL_IMPL:
                ind(1); printf("Impl %s {\n", d->name);
                for (size_t f = 0; f < d->method_count; f++) dump_fn(&d->methods[f], 2);
                ind(1); printf("}\n"); break;
            case DECL_ENUM:
                ind(1); printf("Enum %s (%zu variants)\n", d->name, d->variant_count); break;
            case DECL_FN:
                dump_fn(&d->fn, 1); break;
        }
    }
}