#include "ast.h"

typedef struct {
    char *enum_name;
    Decl *decl;
} TaggedEnum;

typedef struct {
    TaggedEnum *tes;
    size_t te_cnt;
    int mseq;
} TaggedCtx;

static bool is_tagged_enum(const Decl *d) {
    if (!d || d->kind != DECL_ENUM) return false;
    for (size_t v = 0; v < d->variant_count; v++) {
        if (d->variants[v].payload_type != NULL) return true;
    }
    return false;
}

static bool find_tagged_variant(const TaggedEnum *tes, size_t cnt, const char *full,
                                const TaggedEnum **out_te, size_t *out_vi) {
    if (!full) return false;
    for (size_t i = 0; i < cnt; i++) {
        size_t elen = strlen(tes[i].enum_name);
        if (strncmp(full, tes[i].enum_name, elen) == 0 &&
            full[elen] == '_' && full[elen + 1] == '_') {
            const char *vname = full + elen + 2;
            for (size_t v = 0; v < tes[i].decl->variant_count; v++) {
                if (strcmp(tes[i].decl->variants[v].name, vname) == 0) {
                    *out_te = &tes[i];
                    *out_vi = v;
                    return true;
                }
            }
        }
    }
    return false;
}

static TypeNode *tu_clone_type(const TypeNode *t) {
    if (!t) return NULL;
    TypeNode *n = (TypeNode *)nx_alloc(sizeof(TypeNode));
    *n = *t;
    n->name = t->name ? nx_strdup(t->name) : NULL;
    n->inner = tu_clone_type(t->inner);
    if (t->param_count > 0) {
        n->param_types = (TypeNode **)nx_alloc(t->param_count * sizeof(TypeNode *));
        for (size_t i = 0; i < t->param_count; i++) n->param_types[i] = tu_clone_type(t->param_types[i]);
    }
    if (t->type_arg_count > 0) {
        n->type_args = (TypeNode **)nx_alloc(t->type_arg_count * sizeof(TypeNode *));
        for (size_t i = 0; i < t->type_arg_count; i++) n->type_args[i] = tu_clone_type(t->type_args[i]);
    }
    return n;
}

static TypeNode *tu_named_type(const char *name, Span span) {
    TypeNode *t = (TypeNode *)nx_alloc(sizeof(TypeNode));
    t->kind = TYPE_NAMED;
    t->span = span;
    t->name = nx_strdup(name);
    return t;
}

static Expr *tu_ident(const char *name, Span span) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_IDENT;
    e->span = span;
    e->str_val = nx_strdup(name);
    return e;
}

static Expr *tu_int(int64_t val, Span span) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_INT;
    e->span = span;
    e->int_val = val;
    return e;
}

static Expr *tu_field(Expr *obj, const char *fname, Span span) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_FIELD;
    e->span = span;
    e->lhs = obj;
    e->str_val = nx_strdup(fname);
    return e;
}

static Expr *tu_index0(Expr *arr, Span span) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_INDEX;
    e->span = span;
    e->lhs = arr;
    e->rhs = tu_int(0, span);
    return e;
}

static Stmt *tu_rewrite_stmt(const char *file, Stmt *s, const TaggedEnum *tes, size_t cnt, int *mseq);

static Expr *tu_rewrite_expr(const char *file, Expr *e, const TaggedEnum *tes, size_t cnt, int *mseq, bool is_callee) {
    if (!e) return NULL;
    if (e->kind == EXPR_CALL) {
        e->lhs = tu_rewrite_expr(file, e->lhs, tes, cnt, mseq, true);
        for (size_t i = 0; i < e->arg_count; i++) {
            e->args[i] = tu_rewrite_expr(file, e->args[i], tes, cnt, mseq, false);
        }
        return e;
    }
    if (e->kind == EXPR_IDENT && !is_callee) {
        const TaggedEnum *te = NULL;
        size_t vi = 0;
        if (find_tagged_variant(tes, cnt, e->str_val, &te, &vi) &&
            te->decl->variants[vi].payload_type == NULL) {
            Expr *call = (Expr *)nx_alloc(sizeof(Expr));
            call->kind = EXPR_CALL;
            call->span = e->span;
            call->lhs = e;
            return call;
        }
        return e;
    }
    if (e->lhs) e->lhs = tu_rewrite_expr(file, e->lhs, tes, cnt, mseq, false);
    if (e->rhs) e->rhs = tu_rewrite_expr(file, e->rhs, tes, cnt, mseq, false);
    if (e->end_expr) e->end_expr = tu_rewrite_expr(file, e->end_expr, tes, cnt, mseq, false);
    for (size_t i = 0; i < e->match_arm_count; i++) {
        e->match_arms[i].pattern = tu_rewrite_expr(file, e->match_arms[i].pattern, tes, cnt, mseq, false);
        e->match_arms[i].value = tu_rewrite_expr(file, e->match_arms[i].value, tes, cnt, mseq, false);
    }
    for (size_t i = 0; i < e->arg_count; i++) e->args[i] = tu_rewrite_expr(file, e->args[i], tes, cnt, mseq, false);
    for (size_t i = 0; i < e->init_count; i++) e->inits[i].value = tu_rewrite_expr(file, e->inits[i].value, tes, cnt, mseq, false);
    if (e->lambda_fn && e->lambda_fn->body) {
        e->lambda_fn->body = tu_rewrite_stmt(file, e->lambda_fn->body, tes, cnt, mseq);
    }
    return e;
}

static bool pattern_is_tagged(const Expr *pat, const TaggedEnum *tes, size_t cnt,
                              const TaggedEnum **out_te, size_t *out_vi, const char **out_bind) {
    if (!pat) return false;
    *out_bind = NULL;
    if (pat->kind == EXPR_IDENT) {
        return find_tagged_variant(tes, cnt, pat->str_val, out_te, out_vi);
    }
    if (pat->kind == EXPR_CALL && pat->lhs && pat->lhs->kind == EXPR_IDENT) {
        if (find_tagged_variant(tes, cnt, pat->lhs->str_val, out_te, out_vi)) {
            if (pat->arg_count == 1 && pat->args[0]->kind == EXPR_IDENT) {
                *out_bind = pat->args[0]->str_val;
            }
            return true;
        }
    }
    return false;
}

static Stmt *tu_rewrite_stmt(const char *file, Stmt *s, const TaggedEnum *tes, size_t cnt, int *mseq) {
    if (!s) return NULL;

    if (s->kind == STMT_MATCH) {
        bool is_tagged_match = false;
        for (size_t i = 0; i < s->arm_count; i++) {
            const TaggedEnum *te = NULL; size_t vi = 0; const char *bind = NULL;
            if (s->arms[i].pattern && pattern_is_tagged(s->arms[i].pattern, tes, cnt, &te, &vi, &bind)) {
                is_tagged_match = true;
                break;
            }
        }
        if (is_tagged_match) {
            Span sp = s->span;
            char scrut[64];
            snprintf(scrut, sizeof(scrut), "__nx_tu_m%d", (*mseq)++);

            Stmt *let_scrut = (Stmt *)nx_alloc(sizeof(Stmt));
            let_scrut->kind = STMT_LET;
            let_scrut->span = sp;
            let_scrut->name = nx_strdup(scrut);
            let_scrut->expr = tu_rewrite_expr(file, s->expr, tes, cnt, mseq, false);

            Stmt *wild_body = NULL;
            Stmt *chain_head = NULL;
            Stmt **chain_tail = &chain_head;

            for (size_t i = 0; i < s->arm_count; i++) {
                MatchArm *arm = &s->arms[i];
                Stmt *body = tu_rewrite_stmt(file, arm->body, tes, cnt, mseq);
                if (!arm->pattern) {
                    wild_body = body;
                    continue;
                }
                const TaggedEnum *te = NULL; size_t vi = 0; const char *bind = NULL;
                if (!pattern_is_tagged(arm->pattern, tes, cnt, &te, &vi, &bind)) {
                    nx_fatal(file, arm->pattern->span, "invalid pattern in tagged enum match");
                }

                Expr *cond = (Expr *)nx_alloc(sizeof(Expr));
                cond->kind = EXPR_BINARY;
                cond->span = arm->pattern->span;
                cond->op = TOK_EQ;
                cond->lhs = tu_field(tu_ident(scrut, sp), "__tag", sp);
                cond->rhs = tu_int((int64_t)vi, sp);

                Stmt *arm_blk = (Stmt *)nx_alloc(sizeof(Stmt));
                arm_blk->kind = STMT_BLOCK;
                arm_blk->span = body->span;

                if (bind && strcmp(bind, "_") != 0 && te->decl->variants[vi].payload_type != NULL) {
                    char fname[256];
                    snprintf(fname, sizeof(fname), "__v_%.200s", te->decl->variants[vi].name);
                    Stmt *bind_let = (Stmt *)nx_alloc(sizeof(Stmt));
                    bind_let->kind = STMT_LET;
                    bind_let->span = arm->pattern->span;
                    bind_let->name = nx_strdup(bind);
                    bind_let->expr = tu_field(tu_ident(scrut, sp), fname, sp);
                    arm_blk->stmts = (Stmt **)nx_alloc(2 * sizeof(Stmt *));
                    arm_blk->stmts[0] = bind_let;
                    arm_blk->stmts[1] = body;
                    arm_blk->stmt_count = 2;
                } else {
                    arm_blk->stmts = (Stmt **)nx_alloc(sizeof(Stmt *));
                    arm_blk->stmts[0] = body;
                    arm_blk->stmt_count = 1;
                }

                Stmt *ifs = (Stmt *)nx_alloc(sizeof(Stmt));
                ifs->kind = STMT_IF;
                ifs->span = arm->pattern->span;
                ifs->expr = cond;
                ifs->then_branch = arm_blk;
                *chain_tail = ifs;
                chain_tail = &ifs->else_branch;
            }

            if (wild_body) {
                if (chain_head) *chain_tail = wild_body;
                else chain_head = wild_body;
            }

            Stmt *outer = (Stmt *)nx_alloc(sizeof(Stmt));
            outer->kind = STMT_BLOCK;
            outer->span = sp;
            outer->stmts = (Stmt **)nx_alloc((chain_head ? 2 : 1) * sizeof(Stmt *));
            outer->stmts[0] = let_scrut;
            outer->stmt_count = 1;
            if (chain_head) { outer->stmts[1] = chain_head; outer->stmt_count = 2; }
            return outer;
        }

        s->expr = tu_rewrite_expr(file, s->expr, tes, cnt, mseq, false);
        for (size_t i = 0; i < s->arm_count; i++) {
            s->arms[i].pattern = tu_rewrite_expr(file, s->arms[i].pattern, tes, cnt, mseq, false);
            s->arms[i].body = tu_rewrite_stmt(file, s->arms[i].body, tes, cnt, mseq);
        }
        return s;
    }

    if (s->target) s->target = tu_rewrite_expr(file, s->target, tes, cnt, mseq, false);
    if (s->expr)   s->expr   = tu_rewrite_expr(file, s->expr, tes, cnt, mseq, false);
    if (s->then_branch) s->then_branch = tu_rewrite_stmt(file, s->then_branch, tes, cnt, mseq);
    if (s->else_branch) s->else_branch = tu_rewrite_stmt(file, s->else_branch, tes, cnt, mseq);
    if (s->body)        s->body        = tu_rewrite_stmt(file, s->body, tes, cnt, mseq);
    for (size_t i = 0; i < s->stmt_count; i++) {
        s->stmts[i] = tu_rewrite_stmt(file, s->stmts[i], tes, cnt, mseq);
    }
    return s;
}

static Decl *make_variant_ctor(const Decl *ed, size_t vi) {
    Span sp = ed->variants[vi].span;
    char cname[256];
    snprintf(cname, sizeof(cname), "%.120s__%.120s", ed->name, ed->variants[vi].name);

    Decl *fd = (Decl *)nx_alloc(sizeof(Decl));
    fd->kind = DECL_FN;
    fd->span = sp;
    fd->file = ed->file;
    fd->fn.name = nx_strdup(cname);
    fd->fn.span = sp;
    fd->fn.file = ed->file;
    fd->fn.ret_type = tu_named_type(ed->name, sp);

    bool has_payload = (ed->variants[vi].payload_type != NULL);
    if (has_payload) {
        fd->fn.param_count = 1;
        fd->fn.params = (FieldDecl *)nx_alloc(sizeof(FieldDecl));
        fd->fn.params[0] = (FieldDecl){ nx_strdup("__val"), tu_clone_type(ed->variants[vi].payload_type), sp, NULL };
    }

    /* let mut __z: [E; 1] = [] */
    TypeNode *arr_ty = (TypeNode *)nx_alloc(sizeof(TypeNode));
    arr_ty->kind = TYPE_ARRAY;
    arr_ty->span = sp;
    arr_ty->inner = tu_named_type(ed->name, sp);
    arr_ty->array_len = 1;

    Expr *empty_arr = (Expr *)nx_alloc(sizeof(Expr));
    empty_arr->kind = EXPR_ARRAY_LIT;
    empty_arr->span = sp;

    Stmt *s_let = (Stmt *)nx_alloc(sizeof(Stmt));
    s_let->kind = STMT_LET;
    s_let->span = sp;
    s_let->is_mut = true;
    s_let->name = nx_strdup("__z");
    s_let->type_ann = arr_ty;
    s_let->expr = empty_arr;

    /* __z[0].__tag = vi */
    Stmt *s_tag = (Stmt *)nx_alloc(sizeof(Stmt));
    s_tag->kind = STMT_ASSIGN;
    s_tag->span = sp;
    s_tag->op = TOK_ASSIGN;
    s_tag->target = tu_field(tu_index0(tu_ident("__z", sp), sp), "__tag", sp);
    s_tag->expr = tu_int((int64_t)vi, sp);

    /* return __z[0] */
    Stmt *s_ret = (Stmt *)nx_alloc(sizeof(Stmt));
    s_ret->kind = STMT_RETURN;
    s_ret->span = sp;
    s_ret->expr = tu_index0(tu_ident("__z", sp), sp);

    Stmt *blk = (Stmt *)nx_alloc(sizeof(Stmt));
    blk->kind = STMT_BLOCK;
    blk->span = sp;
    blk->stmts = (Stmt **)nx_alloc((has_payload ? 4 : 3) * sizeof(Stmt *));
    size_t k = 0;
    blk->stmts[k++] = s_let;
    blk->stmts[k++] = s_tag;
    if (has_payload) {
        char fname[256];
        snprintf(fname, sizeof(fname), "__v_%.200s", ed->variants[vi].name);
        Stmt *s_pay = (Stmt *)nx_alloc(sizeof(Stmt));
        s_pay->kind = STMT_ASSIGN;
        s_pay->span = sp;
        s_pay->op = TOK_ASSIGN;
        s_pay->target = tu_field(tu_index0(tu_ident("__z", sp), sp), fname, sp);
        s_pay->expr = tu_ident("__val", sp);
        blk->stmts[k++] = s_pay;
    }
    blk->stmts[k++] = s_ret;
    blk->stmt_count = k;
    fd->fn.body = blk;
    return fd;
}

void nx_lower_tagged_enums_on_decl(Module *mod, Decl *d) {
    if (!mod || !mod->tagged_ctx || !d) return;
    TaggedCtx *tc = (TaggedCtx *)mod->tagged_ctx;
    if (tc->te_cnt == 0) return;
    const char *f = d->file ? d->file : mod->filename;
    if (d->kind == DECL_FN && d->fn.body) {
        d->fn.body = tu_rewrite_stmt(f, d->fn.body, tc->tes, tc->te_cnt, &tc->mseq);
    } else if (d->kind == DECL_IMPL) {
        for (size_t m = 0; m < d->method_count; m++) {
            if (d->methods[m].body) {
                d->methods[m].body = tu_rewrite_stmt(f, d->methods[m].body, tc->tes, tc->te_cnt, &tc->mseq);
            }
        }
    }
}

void nx_lower_tagged_enums(Module *mod) {
    TaggedCtx *tc = (TaggedCtx *)nx_alloc(sizeof(TaggedCtx));
    for (size_t i = 0; i < mod->count; i++) {
        if (is_tagged_enum(mod->decls[i])) {
            tc->tes = (TaggedEnum *)nx_realloc(tc->tes, (tc->te_cnt + 1) * sizeof(TaggedEnum));
            tc->tes[tc->te_cnt++] = (TaggedEnum){ nx_strdup(mod->decls[i]->name), mod->decls[i] };
        }
    }
    mod->tagged_ctx = tc;
    if (tc->te_cnt == 0) return;

    /* 1. Rewrite all function & method bodies before converting enum decls */
    for (size_t i = 0; i < mod->count; i++) {
        nx_lower_tagged_enums_on_decl(mod, mod->decls[i]);
    }

    /* 2. Replace tagged DECL_ENUM with DECL_STRUCT + variant constructor functions */
    Decl **new_decls = NULL;
    size_t new_cnt = 0;
    for (size_t i = 0; i < mod->count; i++) {
        Decl *d = mod->decls[i];
        if (!is_tagged_enum(d)) {
            new_decls = (Decl **)nx_realloc(new_decls, (new_cnt + 1) * sizeof(Decl *));
            new_decls[new_cnt++] = d;
            continue;
        }

        Decl *sd = (Decl *)nx_alloc(sizeof(Decl));
        sd->kind = DECL_STRUCT;
        sd->span = d->span;
        sd->file = d->file;
        sd->name = nx_strdup(d->name);

        size_t fcnt = 1;
        for (size_t v = 0; v < d->variant_count; v++) {
            if (d->variants[v].payload_type) fcnt++;
        }
        sd->fields = (FieldDecl *)nx_alloc(fcnt * sizeof(FieldDecl));
        sd->fields[0] = (FieldDecl){ nx_strdup("__tag"), tu_named_type("i32", d->span), d->span, NULL };
        size_t fi = 1;
        for (size_t v = 0; v < d->variant_count; v++) {
            if (!d->variants[v].payload_type) continue;
            char fname[256];
            snprintf(fname, sizeof(fname), "__v_%.200s", d->variants[v].name);
            sd->fields[fi++] = (FieldDecl){
                nx_strdup(fname), tu_clone_type(d->variants[v].payload_type), d->variants[v].span, NULL
            };
        }
        sd->field_count = fcnt;

        new_decls = (Decl **)nx_realloc(new_decls, (new_cnt + 1 + d->variant_count) * sizeof(Decl *));
        new_decls[new_cnt++] = sd;
        for (size_t v = 0; v < d->variant_count; v++) {
            new_decls[new_cnt++] = make_variant_ctor(d, v);
        }
    }

    free(mod->decls);
    mod->decls = new_decls;
    mod->count = new_cnt;
}
