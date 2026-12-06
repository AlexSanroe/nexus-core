#include "ast.h"

typedef struct {
    char **params;
    TypeNode **args;
    size_t count;
} TypeSubst;

typedef struct {
    Module *mod;
    const char *file;
    Decl **templates;
    size_t tmpl_count;
    Decl **impls;
    size_t impl_count;
    Decl **fn_templates;
    size_t fn_tmpl_count;

    char **inst_names;
    size_t inst_count;

    Decl **out_decls;
    size_t out_count;
    size_t out_cap;
} MonoCtx;

static void add_out_decl(MonoCtx *mc, Decl *d) {
    if (mc->out_count == mc->out_cap) {
        mc->out_cap = mc->out_cap ? mc->out_cap * 2 : 32;
        mc->out_decls = (Decl **)nx_realloc(mc->out_decls, mc->out_cap * sizeof(Decl *));
    }
    mc->out_decls[mc->out_count++] = d;
}

static bool has_inst(const MonoCtx *mc, const char *name) {
    for (size_t i = 0; i < mc->inst_count; i++) {
        if (strcmp(mc->inst_names[i], name) == 0) return true;
    }
    return false;
}

static void record_inst(MonoCtx *mc, const char *name) {
    mc->inst_names = (char **)nx_realloc(mc->inst_names, (mc->inst_count + 1) * sizeof(char *));
    mc->inst_names[mc->inst_count++] = nx_strdup(name);
}

static Decl *find_template(const MonoCtx *mc, const char *name) {
    for (size_t i = 0; i < mc->tmpl_count; i++) {
        if (strcmp(mc->templates[i]->name, name) == 0) return mc->templates[i];
    }
    return NULL;
}

static Decl *find_fn_template(const MonoCtx *mc, const char *name) {
    for (size_t i = 0; i < mc->fn_tmpl_count; i++) {
        if (strcmp(mc->fn_templates[i]->fn.name, name) == 0) return mc->fn_templates[i];
    }
    return NULL;
}

static void record_bound_checks(MonoCtx *mc, char **bounds, TypeNode **args, size_t cnt, Span span) {
    if (!mc || !mc->mod || !bounds) return;
    for (size_t i = 0; i < cnt; i++) {
        if (!bounds[i]) continue;
        Module *m = mc->mod;
        m->bound_checks = (GenericBoundCheck *)nx_realloc(
            m->bound_checks, (m->bound_check_count + 1) * sizeof(GenericBoundCheck));
        m->bound_checks[m->bound_check_count++] = (GenericBoundCheck){
            nx_strdup(bounds[i]), args[i], span
        };
    }
}

static void mangle_type_node(const TypeNode *t, char *buf, size_t sz) {
    if (!t) { snprintf(buf, sz, "void"); return; }
    char inner[128];
    switch (t->kind) {
        case TYPE_NAMED:
            if (t->type_arg_count == 0) {
                snprintf(buf, sz, "%.64s", t->name);
            } else {
                size_t pos = (size_t)snprintf(buf, sz, "%.48s", t->name);
                for (size_t i = 0; i < t->type_arg_count && pos + 8 < sz; i++) {
                    mangle_type_node(t->type_args[i], inner, sizeof(inner));
                    pos += (size_t)snprintf(buf + pos, sz - pos, "__%.48s", inner);
                }
            }
            break;
        case TYPE_PTR:
            mangle_type_node(t->inner, inner, sizeof(inner));
            snprintf(buf, sz, "ptr_%.64s", inner);
            break;
        case TYPE_REF:
            mangle_type_node(t->inner, inner, sizeof(inner));
            snprintf(buf, sz, "%s_%.64s", t->is_mut ? "refmut" : "ref", inner);
            break;
        case TYPE_DYN:
            snprintf(buf, sz, "dyn_%.64s", t->name ? t->name : "");
            break;
        case TYPE_SLICE:
            mangle_type_node(t->inner, inner, sizeof(inner));
            snprintf(buf, sz, "slice_%.64s", inner);
            break;
        case TYPE_FUTURE:
            mangle_type_node(t->inner, inner, sizeof(inner));
            snprintf(buf, sz, "fut_%.64s", inner);
            break;
        case TYPE_ARRAY:
            mangle_type_node(t->inner, inner, sizeof(inner));
            snprintf(buf, sz, "arr_%lld_%.48s", (long long)t->array_len, inner);
            break;
        case TYPE_FN:
        case TYPE_CLOSURE: {
            size_t pos = (size_t)snprintf(buf, sz, "%s", t->kind == TYPE_CLOSURE ? "Fn" : "fn");
            for (size_t i = 0; i < t->param_count && pos + 8 < sz; i++) {
                mangle_type_node(t->param_types[i], inner, sizeof(inner));
                pos += (size_t)snprintf(buf + pos, sz - pos, "_%.24s", inner);
            }
            mangle_type_node(t->inner, inner, sizeof(inner));
            snprintf(buf + pos, sz > pos ? sz - pos : 0, "_r_%.24s", inner);
            break;
        }
    }
}

static void mangle_generic_name(const char *base, TypeNode **args, size_t cnt, char *buf, size_t sz) {
    size_t pos = (size_t)snprintf(buf, sz, "%.64s", base);
    char inner[128];
    for (size_t i = 0; i < cnt && pos + 8 < sz; i++) {
        mangle_type_node(args[i], inner, sizeof(inner));
        pos += (size_t)snprintf(buf + pos, sz - pos, "__%.48s", inner);
    }
}

static TypeNode *clone_type(const TypeNode *t, const TypeSubst *sub) {
    if (!t) return NULL;
    if (t->kind == TYPE_NAMED && t->type_arg_count == 0 && sub) {
        for (size_t i = 0; i < sub->count; i++) {
            if (strcmp(t->name, sub->params[i]) == 0) {
                return clone_type(sub->args[i], NULL);
            }
        }
    }
    TypeNode *n = (TypeNode *)nx_alloc(sizeof(TypeNode));
    *n = *t;
    if (t->name) n->name = nx_strdup(t->name);
    if (t->inner) n->inner = clone_type(t->inner, sub);
    if (t->param_count > 0) {
        n->param_types = (TypeNode **)nx_alloc(t->param_count * sizeof(TypeNode *));
        for (size_t i = 0; i < t->param_count; i++) n->param_types[i] = clone_type(t->param_types[i], sub);
    }
    if (t->type_arg_count > 0) {
        n->type_args = (TypeNode **)nx_alloc(t->type_arg_count * sizeof(TypeNode *));
        for (size_t i = 0; i < t->type_arg_count; i++) n->type_args[i] = clone_type(t->type_args[i], sub);
    }
    return n;
}

static Stmt *clone_stmt(const Stmt *s, const TypeSubst *sub);
static FnDecl clone_fn(const FnDecl *f, const TypeSubst *sub);

static Expr *clone_expr(const Expr *e, const TypeSubst *sub) {
    if (!e) return NULL;
    Expr *n = (Expr *)nx_alloc(sizeof(Expr));
    *n = *e;
    n->type = NULL;
    n->captures = NULL;
    n->capture_count = 0;
    n->closure_env_type = NULL;
    n->lambda_callee = NULL;
    n->move_guard_var = NULL;
    if (e->str_val) n->str_val = nx_strdup(e->str_val);
    if (e->member_name) n->member_name = nx_strdup(e->member_name);
    if (e->lhs) n->lhs = clone_expr(e->lhs, sub);
    if (e->rhs) n->rhs = clone_expr(e->rhs, sub);
    if (e->end_expr) n->end_expr = clone_expr(e->end_expr, sub);
    if (e->comptime_body) n->comptime_body = clone_stmt(e->comptime_body, sub);
    if (e->cast_type) n->cast_type = clone_type(e->cast_type, sub);
    if (e->match_arm_count > 0) {
        n->match_arms = (ExprMatchArm *)nx_alloc(e->match_arm_count * sizeof(ExprMatchArm));
        for (size_t i = 0; i < e->match_arm_count; i++) {
            n->match_arms[i].pattern = clone_expr(e->match_arms[i].pattern, sub);
            n->match_arms[i].value = clone_expr(e->match_arms[i].value, sub);
        }
    }
    if (e->arg_count > 0) {
        n->args = (Expr **)nx_alloc(e->arg_count * sizeof(Expr *));
        for (size_t i = 0; i < e->arg_count; i++) n->args[i] = clone_expr(e->args[i], sub);
    }
    if (e->init_count > 0) {
        n->inits = (FieldInit *)nx_alloc(e->init_count * sizeof(FieldInit));
        for (size_t i = 0; i < e->init_count; i++) {
            n->inits[i].name = nx_strdup(e->inits[i].name);
            n->inits[i].value = clone_expr(e->inits[i].value, sub);
        }
    }
    if (e->type_arg_count > 0) {
        n->type_args = (TypeNode **)nx_alloc(e->type_arg_count * sizeof(TypeNode *));
        for (size_t i = 0; i < e->type_arg_count; i++) n->type_args[i] = clone_type(e->type_args[i], sub);
    }
    if (e->lambda_fn) {
        n->lambda_fn = (FnDecl *)nx_alloc(sizeof(FnDecl));
        *n->lambda_fn = clone_fn(e->lambda_fn, sub);
    }
    return n;
}

static Stmt *clone_stmt(const Stmt *s, const TypeSubst *sub) {
    if (!s) return NULL;
    Stmt *n = (Stmt *)nx_alloc(sizeof(Stmt));
    *n = *s;
    n->resolved_type = NULL;
    n->reinit_guard_var = NULL;
    n->drop_old_fn = NULL;
    if (s->name) n->name = nx_strdup(s->name);
    if (s->type_ann) n->type_ann = clone_type(s->type_ann, sub);
    if (s->target) n->target = clone_expr(s->target, sub);
    if (s->expr) n->expr = clone_expr(s->expr, sub);
    if (s->then_branch) n->then_branch = clone_stmt(s->then_branch, sub);
    if (s->else_branch) n->else_branch = clone_stmt(s->else_branch, sub);
    if (s->body) n->body = clone_stmt(s->body, sub);
    if (s->stmt_count > 0) {
        n->stmts = (Stmt **)nx_alloc(s->stmt_count * sizeof(Stmt *));
        for (size_t i = 0; i < s->stmt_count; i++) n->stmts[i] = clone_stmt(s->stmts[i], sub);
    }
    if (s->arm_count > 0) {
        n->arms = (MatchArm *)nx_alloc(s->arm_count * sizeof(MatchArm));
        for (size_t i = 0; i < s->arm_count; i++) {
            n->arms[i].pattern = clone_expr(s->arms[i].pattern, sub);
            n->arms[i].body = clone_stmt(s->arms[i].body, sub);
        }
    }
    return n;
}

static FnDecl clone_fn(const FnDecl *f, const TypeSubst *sub) {
    FnDecl n = *f;
    n.name = nx_strdup(f->name);
    n.type_params = NULL;
    n.type_bounds = NULL;
    n.type_param_count = 0;
    n.captures = NULL;
    n.capture_count = 0;
    n.closure_env_type = NULL;
    n.resolved_ret = NULL;
    if (f->param_count > 0) {
        n.params = (FieldDecl *)nx_alloc(f->param_count * sizeof(FieldDecl));
        for (size_t i = 0; i < f->param_count; i++) {
            n.params[i].name = nx_strdup(f->params[i].name);
            n.params[i].type = clone_type(f->params[i].type, sub);
            n.params[i].span = f->params[i].span;
            n.params[i].resolved_type = NULL;
        }
    }
    n.ret_type = clone_type(f->ret_type, sub);
    n.body = clone_stmt(f->body, sub);
    return n;
}

static void rewrite_type(MonoCtx *mc, TypeNode *t);
static void rewrite_expr(MonoCtx *mc, Expr *e);
static void rewrite_stmt(MonoCtx *mc, Stmt *s);
static void rewrite_fn(MonoCtx *mc, FnDecl *f);

static char *instantiate_generic(MonoCtx *mc, const char *base, TypeNode **args, size_t arg_cnt, Span span) {
    for (size_t i = 0; i < arg_cnt; i++) rewrite_type(mc, args[i]);

    Decl *tmpl = find_template(mc, base);
    if (!tmpl) {
        nx_fatal(mc->file, span, "unknown generic struct '%s'", base);
    }
    if (tmpl->type_param_count != arg_cnt) {
        nx_fatal(mc->file, span, "generic struct '%s' expects %zu type args, got %zu",
                 base, tmpl->type_param_count, arg_cnt);
    }

    char mangled[256];
    mangle_generic_name(base, args, arg_cnt, mangled, sizeof(mangled));
    if (has_inst(mc, mangled)) return nx_strdup(mangled);
    record_inst(mc, mangled);
    record_bound_checks(mc, tmpl->type_bounds, args, arg_cnt, span);

    TypeSubst sub = { tmpl->type_params, args, arg_cnt };

    if (tmpl->kind == DECL_ENUM) {
        TypeSubst esub = { tmpl->type_params, args, arg_cnt };
        Decl *ed = (Decl *)nx_alloc(sizeof(Decl));
        ed->kind = DECL_ENUM;
        ed->span = tmpl->span;
        ed->file = tmpl->file;
        ed->name = nx_strdup(mangled);
        ed->variant_count = tmpl->variant_count;
        if (ed->variant_count > 0) {
            ed->variants = (EnumVariant *)nx_alloc(ed->variant_count * sizeof(EnumVariant));
            for (size_t v = 0; v < ed->variant_count; v++) {
                ed->variants[v] = tmpl->variants[v];
                ed->variants[v].name = nx_strdup(tmpl->variants[v].name);
                if (tmpl->variants[v].payload_type) {
                    ed->variants[v].payload_type = clone_type(tmpl->variants[v].payload_type, &esub);
                    rewrite_type(mc, ed->variants[v].payload_type);
                }
            }
        }
        add_out_decl(mc, ed);
        for (size_t j = 0; j < mc->impl_count; j++) {
            Decl *imp = mc->impls[j];
            if (strcmp(imp->name, base) != 0) continue;
            TypeSubst isub = { imp->type_params, args, arg_cnt };
            Decl *id = (Decl *)nx_alloc(sizeof(Decl));
            id->kind = DECL_IMPL;
            id->span = imp->span;
            id->file = imp->file;
            id->name = nx_strdup(mangled);
            id->method_count = imp->method_count;
            if (id->method_count > 0) {
                id->methods = (FnDecl *)nx_alloc(id->method_count * sizeof(FnDecl));
                for (size_t m = 0; m < imp->method_count; m++) {
                    id->methods[m] = clone_fn(&imp->methods[m], &isub);
                    rewrite_fn(mc, &id->methods[m]);
                }
            }
            add_out_decl(mc, id);
        }
        return nx_strdup(mangled);
    }

    Decl *sd = (Decl *)nx_alloc(sizeof(Decl));
    sd->kind = DECL_STRUCT;
    sd->span = tmpl->span;
    sd->file = tmpl->file;
    sd->name = nx_strdup(mangled);
    sd->field_count = tmpl->field_count;
    if (tmpl->field_count > 0) {
        sd->fields = (FieldDecl *)nx_alloc(tmpl->field_count * sizeof(FieldDecl));
        for (size_t i = 0; i < tmpl->field_count; i++) {
            sd->fields[i].name = nx_strdup(tmpl->fields[i].name);
            sd->fields[i].type = clone_type(tmpl->fields[i].type, &sub);
            sd->fields[i].span = tmpl->fields[i].span;
            rewrite_type(mc, sd->fields[i].type);
        }
    }
    add_out_decl(mc, sd);

    for (size_t i = 0; i < mc->impl_count; i++) {
        Decl *imp = mc->impls[i];
        if (strcmp(imp->name, base) != 0) continue;
        if (imp->type_param_count != arg_cnt) continue;
        TypeSubst isub = { imp->type_params, args, arg_cnt };

        Decl *id = (Decl *)nx_alloc(sizeof(Decl));
        id->kind = DECL_IMPL;
        id->span = imp->span;
        id->file = imp->file;
        id->name = nx_strdup(mangled);
        if (imp->trait_name) id->trait_name = nx_strdup(imp->trait_name);
        id->method_count = imp->method_count;
        if (imp->method_count > 0) {
            id->methods = (FnDecl *)nx_alloc(imp->method_count * sizeof(FnDecl));
            for (size_t m = 0; m < imp->method_count; m++) {
                id->methods[m] = clone_fn(&imp->methods[m], &isub);
                rewrite_fn(mc, &id->methods[m]);
            }
        }
        add_out_decl(mc, id);
    }

    return nx_strdup(mangled);
}

static char *instantiate_generic_fn(MonoCtx *mc, const char *base, TypeNode **args, size_t arg_cnt, Span span) {
    for (size_t i = 0; i < arg_cnt; i++) rewrite_type(mc, args[i]);

    Decl *tmpl = find_fn_template(mc, base);
    if (!tmpl) {
        nx_fatal(mc->file, span, "unknown generic function '%s'", base);
    }
    if (tmpl->fn.type_param_count != arg_cnt) {
        nx_fatal(mc->file, span, "generic function '%s' expects %zu type args, got %zu",
                 base, tmpl->fn.type_param_count, arg_cnt);
    }

    char mangled[256];
    mangle_generic_name(base, args, arg_cnt, mangled, sizeof(mangled));
    if (has_inst(mc, mangled)) return nx_strdup(mangled);
    record_inst(mc, mangled);
    record_bound_checks(mc, tmpl->fn.type_bounds, args, arg_cnt, span);

    TypeSubst sub = { tmpl->fn.type_params, args, arg_cnt };
    Decl *fd = (Decl *)nx_alloc(sizeof(Decl));
    fd->kind = DECL_FN;
    fd->span = tmpl->span;
    fd->file = tmpl->file;
    fd->fn = clone_fn(&tmpl->fn, &sub);
    free(fd->fn.name);
    fd->fn.name = nx_strdup(mangled);
    rewrite_fn(mc, &fd->fn);
    add_out_decl(mc, fd);
    return nx_strdup(mangled);
}

static void rewrite_type(MonoCtx *mc, TypeNode *t) {
    if (!t) return;
    if (t->inner) rewrite_type(mc, t->inner);
    for (size_t i = 0; i < t->param_count; i++) rewrite_type(mc, t->param_types[i]);
    if (t->kind == TYPE_NAMED && t->type_arg_count > 0) {
        char *mangled = instantiate_generic(mc, t->name, t->type_args, t->type_arg_count, t->span);
        free(t->name);
        t->name = mangled;
        t->type_args = NULL;
        t->type_arg_count = 0;
    }
}

static void rewrite_stmt(MonoCtx *mc, Stmt *s);
static void rewrite_fn(MonoCtx *mc, FnDecl *f);

static void rewrite_expr(MonoCtx *mc, Expr *e) {
    if (!e) return;
    if (e->lhs) rewrite_expr(mc, e->lhs);
    if (e->rhs) rewrite_expr(mc, e->rhs);
    if (e->end_expr) rewrite_expr(mc, e->end_expr);
    if (e->cast_type) rewrite_type(mc, e->cast_type);
    for (size_t i = 0; i < e->match_arm_count; i++) {
        rewrite_expr(mc, e->match_arms[i].pattern);
        rewrite_expr(mc, e->match_arms[i].value);
    }
    for (size_t i = 0; i < e->arg_count; i++) rewrite_expr(mc, e->args[i]);
    for (size_t i = 0; i < e->init_count; i++) rewrite_expr(mc, e->inits[i].value);
    if (e->lambda_fn) rewrite_fn(mc, e->lambda_fn);

    if (e->type_arg_count > 0) {
        if (e->kind == EXPR_IDENT && !e->member_name) {
            char *mangled = instantiate_generic_fn(mc, e->str_val, e->type_args, e->type_arg_count, e->span);
            free(e->str_val);
            e->str_val = mangled;
        } else {
            char *mangled = instantiate_generic(mc, e->str_val, e->type_args, e->type_arg_count, e->span);
            if (e->kind == EXPR_IDENT && e->member_name) {
                char full[256];
                snprintf(full, sizeof(full), "%.160s__%.80s", mangled, e->member_name);
                free(mangled);
                free(e->str_val);
                e->str_val = nx_strdup(full);
                free(e->member_name);
                e->member_name = NULL;
            } else {
                free(e->str_val);
                e->str_val = mangled;
            }
        }
        e->type_args = NULL;
        e->type_arg_count = 0;
    }
}

static void rewrite_stmt(MonoCtx *mc, Stmt *s) {
    if (!s) return;
    if (s->type_ann) rewrite_type(mc, s->type_ann);
    if (s->target) rewrite_expr(mc, s->target);
    if (s->expr) rewrite_expr(mc, s->expr);
    if (s->then_branch) rewrite_stmt(mc, s->then_branch);
    if (s->else_branch) rewrite_stmt(mc, s->else_branch);
    if (s->body) rewrite_stmt(mc, s->body);
    for (size_t i = 0; i < s->stmt_count; i++) rewrite_stmt(mc, s->stmts[i]);
    for (size_t i = 0; i < s->arm_count; i++) {
        rewrite_expr(mc, s->arms[i].pattern);
        rewrite_stmt(mc, s->arms[i].body);
    }
}

static void rewrite_fn(MonoCtx *mc, FnDecl *f) {
    for (size_t i = 0; i < f->param_count; i++) rewrite_type(mc, f->params[i].type);
    if (f->ret_type) rewrite_type(mc, f->ret_type);
    if (f->body) rewrite_stmt(mc, f->body);
}

void nx_monomorphize(Module *mod) {
    MonoCtx *mc = (MonoCtx *)nx_alloc(sizeof(MonoCtx));
    mc->mod = mod;
    mc->file = mod->filename;

    for (size_t i = 0; i < mod->count; i++) {
        Decl *d = mod->decls[i];
        if (d->kind == DECL_STRUCT && d->type_param_count > 0) {
            mc->templates = (Decl **)nx_realloc(mc->templates, (mc->tmpl_count + 1) * sizeof(Decl *));
            mc->templates[mc->tmpl_count++] = d;
        } else if (d->kind == DECL_ENUM && d->type_param_count > 0) {
            mc->templates = (Decl **)nx_realloc(mc->templates, (mc->tmpl_count + 1) * sizeof(Decl *));
            mc->templates[mc->tmpl_count++] = d;
        } else if (d->kind == DECL_IMPL && d->type_param_count > 0) {
            mc->impls = (Decl **)nx_realloc(mc->impls, (mc->impl_count + 1) * sizeof(Decl *));
            mc->impls[mc->impl_count++] = d;
        } else if (d->kind == DECL_FN && d->fn.type_param_count > 0) {
            mc->fn_templates = (Decl **)nx_realloc(mc->fn_templates, (mc->fn_tmpl_count + 1) * sizeof(Decl *));
            mc->fn_templates[mc->fn_tmpl_count++] = d;
        } else {
            add_out_decl(mc, d);
        }
    }

    size_t orig_out = mc->out_count;
    for (size_t i = 0; i < orig_out; i++) {
        Decl *d = mc->out_decls[i];
        if (d->kind == DECL_STRUCT) {
            for (size_t f = 0; f < d->field_count; f++) rewrite_type(mc, d->fields[f].type);
        } else if (d->kind == DECL_ENUM) {
            for (size_t v = 0; v < d->variant_count; v++) {
                if (d->variants[v].payload_type) rewrite_type(mc, d->variants[v].payload_type);
            }
        } else if (d->kind == DECL_GLOBAL) {
            if (d->const_type) rewrite_type(mc, d->const_type);
            rewrite_expr(mc, d->const_expr);
        } else if (d->kind == DECL_FN) {
            rewrite_fn(mc, &d->fn);
        } else if (d->kind == DECL_EXTERN) {
            for (size_t f = 0; f < d->extern_count; f++) rewrite_fn(mc, &d->extern_fns[f]);
        } else if (d->kind == DECL_IMPL) {
            for (size_t m = 0; m < d->method_count; m++) rewrite_fn(mc, &d->methods[m]);
        } else if (d->kind == DECL_CONST) {
            if (d->const_type) rewrite_type(mc, d->const_type);
            rewrite_expr(mc, d->const_expr);
        }
    }

    free(mod->decls);
    mod->decls = mc->out_decls;
    mod->count = mc->out_count;
    mc->out_decls = NULL;
    mc->out_count = 0;
    mc->out_cap = 0;
    mod->mono_ctx = mc;
}

bool nx_mono_has_fn_template(const Module *mod, const char *base) {
    if (!mod || !mod->mono_ctx) return false;
    return find_fn_template((const MonoCtx *)mod->mono_ctx, base) != NULL;
}

Decl *nx_mono_find_fn_template(const Module *mod, const char *base) {
    if (!mod || !mod->mono_ctx) return NULL;
    return find_fn_template((const MonoCtx *)mod->mono_ctx, base);
}

Decl *nx_mono_instantiate_fn_runtime(Module *mod, const char *base, TypeNode **args, size_t arg_cnt,
                                     Span span, Decl ***out_extra, size_t *out_extra_cnt) {
    *out_extra = NULL;
    *out_extra_cnt = 0;
    if (!mod || !mod->mono_ctx) return NULL;
    MonoCtx *mc = (MonoCtx *)mod->mono_ctx;
    char mangled[256];
    mangle_generic_name(base, args, arg_cnt, mangled, sizeof(mangled));
    if (has_inst(mc, mangled)) return NULL;

    (void)instantiate_generic_fn(mc, base, args, arg_cnt, span);
    Decl *result_fn = NULL;
    for (size_t i = 0; i < mc->out_count; i++) {
        Decl *d = mc->out_decls[i];
        nx_lower_tagged_enums_on_decl(mod, d);
        if (d->kind == DECL_FN && strcmp(d->fn.name, mangled) == 0) result_fn = d;
        mod->decls = (Decl **)nx_realloc(mod->decls, (mod->count + 1) * sizeof(Decl *));
        mod->decls[mod->count++] = d;
    }
    *out_extra = mc->out_decls;
    *out_extra_cnt = mc->out_count;
    mc->out_decls = NULL;
    mc->out_count = 0;
    mc->out_cap = 0;
    return result_fn;
}

void nx_mono_mangle_name(const char *base, TypeNode **args, size_t arg_cnt, char *buf, size_t sz) {
    mangle_generic_name(base, args, arg_cnt, buf, sz);
}
