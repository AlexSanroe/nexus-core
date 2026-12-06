#include "sema.h"

/* Canonical Primitive Singletons (64-bit x86_64/ARM64 ABI) */
static Type g_ty_void  = { .kind = TY_VOID,  .size = 0, .align = 1 };
static Type g_ty_bool  = { .kind = TY_BOOL,  .size = 1, .align = 1 };
static Type g_ty_i8    = { .kind = TY_I8,    .size = 1, .align = 1 };
static Type g_ty_i16   = { .kind = TY_I16,   .size = 2, .align = 2 };
static Type g_ty_i32   = { .kind = TY_I32,   .size = 4, .align = 4 };
static Type g_ty_i64   = { .kind = TY_I64,   .size = 8, .align = 8 };
static Type g_ty_isize = { .kind = TY_ISIZE, .size = 8, .align = 8 };
static Type g_ty_u8    = { .kind = TY_U8,    .size = 1, .align = 1 };
static Type g_ty_u16   = { .kind = TY_U16,   .size = 2, .align = 2 };
static Type g_ty_u32   = { .kind = TY_U32,   .size = 4, .align = 4 };
static Type g_ty_u64   = { .kind = TY_U64,   .size = 8, .align = 8 };
static Type g_ty_usize = { .kind = TY_USIZE, .size = 8, .align = 8 };
static Type g_ty_f32   = { .kind = TY_F32,   .size = 4, .align = 4 };
static Type g_ty_f64   = { .kind = TY_F64,   .size = 8, .align = 8 };
static Type g_ty_null  = { .kind = TY_NULL,  .size = 8, .align = 8 };

bool ty_is_signed(const Type *t) {
    if (!t) return false;
    return t->kind == TY_I8 || t->kind == TY_I16 || t->kind == TY_I32 ||
           t->kind == TY_I64 || t->kind == TY_ISIZE;
}

bool ty_is_unsigned(const Type *t) {
    if (!t) return false;
    return t->kind == TY_U8 || t->kind == TY_U16 || t->kind == TY_U32 ||
           t->kind == TY_U64 || t->kind == TY_USIZE;
}

bool ty_is_int(const Type *t) { return ty_is_signed(t) || ty_is_unsigned(t); }

bool ty_is_float(const Type *t) {
    if (!t) return false;
    return t->kind == TY_F32 || t->kind == TY_F64;
}

bool ty_is_num(const Type *t) { return ty_is_int(t) || ty_is_float(t); }

bool ty_equal(const Type *a, const Type *b) {
    if (a == b) return true;
    if (!a || !b || a->kind != b->kind) return false;
    switch (a->kind) {
        case TY_PTR:
            return a->is_ref == b->is_ref &&
                   (!a->is_ref || a->is_mut_ref == b->is_mut_ref) &&
                   ty_equal(a->inner, b->inner);
        case TY_SLICE:
            return ty_equal(a->inner, b->inner);
        case TY_ARRAY:
            return a->array_len == b->array_len && ty_equal(a->inner, b->inner);
        case TY_FN:
            if (a->param_count != b->param_count || !ty_equal(a->inner, b->inner)) return false;
            for (size_t i = 0; i < a->param_count; i++) {
                if (!ty_equal(a->param_types[i], b->param_types[i])) return false;
            }
            return true;
        case TY_STRUCT:
            if (a->is_dyn || b->is_dyn) {
                return a->is_dyn && b->is_dyn &&
                       a->is_ref == b->is_ref &&
                       a->is_mut_ref == b->is_mut_ref &&
                       a->dyn_trait && b->dyn_trait &&
                       strcmp(a->dyn_trait, b->dyn_trait) == 0;
            }
            if (a->is_future || b->is_future) {
                return a->is_future && b->is_future && ty_equal(a->inner, b->inner);
            }
            if (a->is_str || b->is_str) {
                return a->is_str && b->is_str;
            }
            if (a->is_simd || b->is_simd) {
                return a->is_simd && b->is_simd && a->simd_lanes == b->simd_lanes &&
                       ty_equal(a->inner, b->inner);
            }
            return a == b;
        default:
            return true;
    }
}

void ty_format(const Type *t, char *buf, size_t sz) {
    if (!t) { snprintf(buf, sz, "void"); return; }
    char inner[128];
    switch (t->kind) {
        case TY_VOID:  snprintf(buf, sz, "void"); break;
        case TY_BOOL:  snprintf(buf, sz, "bool"); break;
        case TY_I8:    snprintf(buf, sz, "i8"); break;
        case TY_I16:   snprintf(buf, sz, "i16"); break;
        case TY_I32:   snprintf(buf, sz, "i32"); break;
        case TY_I64:   snprintf(buf, sz, "i64"); break;
        case TY_ISIZE: snprintf(buf, sz, "isize"); break;
        case TY_U8:    snprintf(buf, sz, "u8"); break;
        case TY_U16:   snprintf(buf, sz, "u16"); break;
        case TY_U32:   snprintf(buf, sz, "u32"); break;
        case TY_U64:   snprintf(buf, sz, "u64"); break;
        case TY_USIZE: snprintf(buf, sz, "usize"); break;
        case TY_F32:   snprintf(buf, sz, "f32"); break;
        case TY_F64:   snprintf(buf, sz, "f64"); break;
        case TY_NULL:  snprintf(buf, sz, "null"); break;
        case TY_FN: {
            size_t pos = (size_t)snprintf(buf, sz, "fn(");
            for (size_t i = 0; i < t->param_count && pos + 8 < sz; i++) {
                char pt[64];
                ty_format(t->param_types[i], pt, sizeof(pt));
                pos += (size_t)snprintf(buf + pos, sz - pos, "%s%.48s", i > 0 ? ", " : "", pt);
            }
            char rt[64];
            ty_format(t->inner, rt, sizeof(rt));
            snprintf(buf + pos, sz > pos ? sz - pos : 0, ") -> %.48s", rt);
            break;
        }
        case TY_STRUCT:
            if (t->is_dyn) {
                snprintf(buf, sz, "%sdyn %s%s",
                         t->is_ref ? (t->is_mut_ref ? "&mut " : "&") : "ptr<",
                         t->dyn_trait ? t->dyn_trait : "",
                         t->is_ref ? "" : ">");
            } else if (t->is_closure) {
                size_t pos = (size_t)snprintf(buf, sz, "Fn(");
                for (size_t i = 0; i < t->param_count && pos + 8 < sz; i++) {
                    char pt[64];
                    ty_format(t->param_types[i], pt, sizeof(pt));
                    pos += (size_t)snprintf(buf + pos, sz - pos, "%s%.48s", i > 0 ? ", " : "", pt);
                }
                char rt[64];
                ty_format(t->inner, rt, sizeof(rt));
                snprintf(buf + pos, sz > pos ? sz - pos : 0, ") -> %.48s", rt);
            } else if (t->is_future) {
                char ft[64];
                ty_format(t->inner, ft, sizeof(ft));
                snprintf(buf, sz, "Future<%s>", ft);
            } else if (t->is_str) {
                snprintf(buf, sz, "str");
            } else if (t->is_simd) {
                snprintf(buf, sz, "%s", t->name + 8);
            } else {
                snprintf(buf, sz, "%s", t->name);
            }
            break;
        case TY_PTR:
            ty_format(t->inner, inner, sizeof(inner));
            if (t->is_ref) snprintf(buf, sz, "&%s%s", t->is_mut_ref ? "mut " : "", inner);
            else           snprintf(buf, sz, "ptr<%s>", inner);
            break;
        case TY_SLICE:
            ty_format(t->inner, inner, sizeof(inner));
            snprintf(buf, sz, "slice<%s>", inner);
            break;
        case TY_ARRAY:
            ty_format(t->inner, inner, sizeof(inner));
            snprintf(buf, sz, "[%s; %lld]", inner, (long long)t->array_len);
            break;
    }
}

static Type *make_ptr_type(Type *inner) {
    Type *t = (Type *)nx_alloc(sizeof(Type));
    t->kind = TY_PTR; t->size = 8; t->align = 8; t->inner = inner;
    return t;
}

static Type *make_ref_type(Type *inner, bool is_mut) {
    Type *t = (Type *)nx_alloc(sizeof(Type));
    t->kind = TY_PTR; t->size = 8; t->align = 8; t->inner = inner;
    t->is_ref = true; t->is_mut_ref = is_mut;
    return t;
}

static Type *make_slice_type(Type *inner) {
    Type *t = (Type *)nx_alloc(sizeof(Type));
    t->kind = TY_SLICE; t->size = 16; t->align = 8; t->inner = inner;
    return t;
}

static Type *make_array_type(Type *inner, int64_t len) {
    Type *t = (Type *)nx_alloc(sizeof(Type));
    t->kind = TY_ARRAY;
    t->inner = inner;
    t->array_len = len;
    t->align = inner->align ? inner->align : 1;
    t->size = inner->size * (size_t)len;
    t->is_owned = inner->is_owned;
    return t;
}

static Type *make_fn_type(Type **params, size_t count, Type *ret) {
    Type *t = (Type *)nx_alloc(sizeof(Type));
    t->kind = TY_FN;
    t->size = 8;
    t->align = 8;
    t->inner = ret ? ret : &g_ty_void;
    t->param_count = count;
    if (count > 0) {
        t->param_types = (Type **)nx_alloc(count * sizeof(Type *));
        memcpy(t->param_types, params, count * sizeof(Type *));
    }
    return t;
}

Type *ty_void(void) { return &g_ty_void; }
Type *ty_bool(void) { return &g_ty_bool; }
Type *ty_u8(void) { return &g_ty_u8; }
Type *ty_u64(void) { return &g_ty_u64; }
Type *ty_usize(void) { return &g_ty_usize; }
Type *ty_ptr_of(Type *inner) { return make_ptr_type(inner); }
Type *ty_fn_of(Type **params, size_t count, Type *ret) { return make_fn_type(params, count, ret); }

static size_t align_up(size_t val, size_t align) {
    if (align <= 1) return val;
    return (val + align - 1) & ~(align - 1);
}

/* ---------------- Checker State & Scopes ---------------- */

typedef enum {
    OWN_ALIVE = 0,
    OWN_MOVED = 1,
    OWN_MAYBE_MOVED = 2
} OwnState;

typedef struct {
    char *name;
    Type *type;
    bool is_mut;
    int scope_depth;
    Span span;
    bool is_owned;
    OwnState own_state;
    bool ever_moved;
    bool had_early_exit;
    Span moved_span;
    Expr **move_sites;
    size_t move_site_count;
    CaptureVar **cap_move_sites;
    size_t cap_move_site_count;
    Stmt **reinit_sites;
    size_t reinit_site_count;
    bool borrow_is_ref;
    bool borrow_is_mut;
    int borrow_depth;
    char *borrow_root;
} VarSym;

typedef struct {
    char *target_name;
    char *holder_name;
    bool is_mut;
    int scope_depth;
    Span span;
} BorrowRec;

typedef struct {
    char *name;
    Type *type;
    int64_t iv;
    double fv;
    bool bv;
} ConstSym;

typedef struct {
    char *struct_name;
    char *trait_name;
} TraitImplEntry;

typedef struct {
    Module *mod;
    SemaResult sr;
    ConstSym *consts;
    size_t const_count;
    char **enums;
    size_t enum_count;
    TraitImplEntry *trait_impls;
    size_t trait_impl_count;
    Type **dyn_variants;
    size_t dyn_variant_count;
    const char **eval_consts;
    size_t eval_const_count;
    size_t live_flag_seq;
    size_t closure_seq;
    size_t env_seq;
    size_t wrap_seq;
    size_t async_seq;
} SemaShared;

typedef struct {
    OwnState own_state;
    Span moved_span;
} CapOwnState;

typedef struct Checker Checker;
struct Checker {
    const char *file;
    SemaShared *sh;
    Checker *parent;
    VarSym *vars;
    size_t var_count;
    size_t var_cap;
    CaptureVar *captures;
    size_t capture_count;
    CapOwnState *cap_states;
    BorrowRec *borrows;
    size_t borrow_count;
    size_t borrow_cap;
    size_t cur_fn_idx;
    bool has_cur_fn;
    int scope_depth;
    int loop_depth;
    int unsafe_depth;
    int defer_depth;
    bool in_const_fn;
    bool in_comptime;
    bool in_async_fn;
    Type *async_ret_type;
    Type *comptime_expected;
    Type *comptime_ret;
};

static FnSym *cur_fn(Checker *c) {
    if (!c->has_cur_fn || c->cur_fn_idx >= c->sh->sr.fn_count) return NULL;
    return &c->sh->sr.fns[c->cur_fn_idx];
}

static Type *find_struct(Checker *c, const char *name) {
    for (size_t i = 0; i < c->sh->sr.struct_count; i++) {
        if (strcmp(c->sh->sr.structs[i]->name, name) == 0) return c->sh->sr.structs[i];
    }
    return NULL;
}

static GlobalSym *find_global(Checker *c, const char *name) {
    for (size_t i = 0; i < c->sh->sr.global_count; i++) {
        if (strcmp(c->sh->sr.globals[i].name, name) == 0) return &c->sh->sr.globals[i];
    }
    return NULL;
}

static FnSym *find_fn(Checker *c, const char *name) {
    for (size_t i = 0; i < c->sh->sr.fn_count; i++) {
        if (strcmp(c->sh->sr.fns[i].name, name) == 0) return &c->sh->sr.fns[i];
    }
    return NULL;
}

static bool has_enum(Checker *c, const char *name) {
    for (size_t i = 0; i < c->sh->enum_count; i++) {
        if (strcmp(c->sh->enums[i], name) == 0) return true;
    }
    return false;
}

static ConstSym *find_const(Checker *c, const char *name) {
    for (size_t i = 0; i < c->sh->const_count; i++) {
        if (strcmp(c->sh->consts[i].name, name) == 0) return &c->sh->consts[i];
    }
    return NULL;
}

static VarSym *find_var(Checker *c, const char *name) {
    for (size_t i = c->var_count; i > 0; i--) {
        if (strcmp(c->vars[i - 1].name, name) == 0) return &c->vars[i - 1];
    }
    return NULL;
}

static CaptureVar *find_capture(Checker *c, const char *name) {
    for (size_t i = 0; i < c->capture_count; i++) {
        if (strcmp(c->captures[i].name, name) == 0) return &c->captures[i];
    }
    return NULL;
}

static bool has_trait_impl(Checker *c, const Type *t, const char *trait_name) {
    if (!t || t->kind != TY_STRUCT || !t->name) return false;
    for (size_t i = 0; i < c->sh->trait_impl_count; i++) {
        if (strcmp(c->sh->trait_impls[i].struct_name, t->name) == 0 &&
            strcmp(c->sh->trait_impls[i].trait_name, trait_name) == 0) {
            return true;
        }
    }
    return false;
}

static void push_scope(Checker *c) { c->scope_depth++; }

static void pop_scope(Checker *c) {
    while (c->borrow_count > 0 && c->borrows[c->borrow_count - 1].scope_depth == c->scope_depth) {
        c->borrow_count--;
        free(c->borrows[c->borrow_count].target_name);
        free(c->borrows[c->borrow_count].holder_name);
    }
    while (c->var_count > 0 && c->vars[c->var_count - 1].scope_depth == c->scope_depth) {
        c->var_count--;
    }
    c->scope_depth--;
}

static void release_borrows_held_by(Checker *c, const char *holder_name) {
    if (!holder_name) return;
    size_t w = 0;
    for (size_t i = 0; i < c->borrow_count; i++) {
        if (strcmp(c->borrows[i].holder_name, holder_name) == 0) {
            free(c->borrows[i].target_name);
            free(c->borrows[i].holder_name);
            continue;
        }
        c->borrows[w++] = c->borrows[i];
    }
    c->borrow_count = w;
}

static void check_borrow_conflict(Checker *c, const char *target_name, bool want_mut, Span sp) {
    if (!target_name) return;
    for (size_t i = 0; i < c->borrow_count; i++) {
        const BorrowRec *b = &c->borrows[i];
        if (strcmp(b->target_name, target_name) != 0) continue;
        if (want_mut && b->is_mut) {
            nx_fatal(c->file, sp, "cannot borrow '%s' as mutable more than once at a time (already borrowed at line %d)",
                     target_name, b->span.line);
        }
        if (want_mut && !b->is_mut) {
            nx_fatal(c->file, sp, "cannot borrow '%s' as mutable because it is also borrowed as immutable (at line %d)",
                     target_name, b->span.line);
        }
        if (!want_mut && b->is_mut) {
            nx_fatal(c->file, sp, "cannot borrow '%s' as immutable because it is also borrowed as mutable (at line %d)",
                     target_name, b->span.line);
        }
    }
}

static void add_active_borrow(Checker *c, const char *target_name, const char *holder_name,
                              bool is_mut, int depth, Span sp) {
    if (!target_name || !holder_name) return;
    check_borrow_conflict(c, target_name, is_mut, sp);
    if (c->borrow_count == c->borrow_cap) {
        c->borrow_cap = c->borrow_cap ? c->borrow_cap * 2 : 16;
        c->borrows = (BorrowRec *)nx_realloc(c->borrows, c->borrow_cap * sizeof(BorrowRec));
    }
    c->borrows[c->borrow_count++] = (BorrowRec){
        nx_strdup(target_name), nx_strdup(holder_name), is_mut, depth, sp
    };
}

static void check_var_not_borrowed(Checker *c, const char *var_name, Span sp, const char *action) {
    if (!var_name) return;
    for (size_t i = 0; i < c->borrow_count; i++) {
        if (strcmp(c->borrows[i].target_name, var_name) == 0) {
            nx_fatal(c->file, sp, "cannot %s '%s' because it is borrowed (at line %d)",
                     action, var_name, c->borrows[i].span.line);
        }
    }
}

static bool type_is_owned(const Type *t) {
    if (!t) return false;
    if (t->kind == TY_STRUCT) return t->is_owned;
    if (t->kind == TY_ARRAY) return type_is_owned(t->inner);
    return false;
}

static void define_var(Checker *c, const char *name, Type *type, bool is_mut, Span span) {
    for (size_t i = c->var_count; i > 0; i--) {
        if (c->vars[i - 1].scope_depth < c->scope_depth) break;
        if (strcmp(c->vars[i - 1].name, name) == 0) {
            nx_fatal(c->file, span, "redefinition of variable '%s' in same scope", name);
        }
    }
    if (c->var_count == c->var_cap) {
        c->var_cap = c->var_cap ? c->var_cap * 2 : 32;
        c->vars = (VarSym *)nx_realloc(c->vars, c->var_cap * sizeof(VarSym));
    }
    VarSym vs = {0};
    vs.name = nx_strdup(name);
    vs.type = type;
    vs.is_mut = is_mut;
    vs.scope_depth = c->scope_depth;
    vs.span = span;
    vs.is_owned = type_is_owned(type);
    vs.own_state = OWN_ALIVE;
    c->vars[c->var_count++] = vs;
}

static StructField *find_struct_field(Type *st, const char *name) {
    for (size_t i = 0; i < st->field_count; i++) {
        if (strcmp(st->fields[i].name, name) == 0) return &st->fields[i];
    }
    return NULL;
}

static void compute_struct_layout(Checker *c, Type *st);

static uint64_t fnv1a_ty(const Type *t, uint64_t h) {
    if (!t) return (h ^ 0xFFULL) * 1099511628211ULL;
    h = (h ^ (uint64_t)t->kind) * 1099511628211ULL;
    if (t->kind == TY_STRUCT && t->name) {
        for (const char *p = t->name; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    } else if (t->kind == TY_PTR || t->kind == TY_SLICE) {
        h = fnv1a_ty(t->inner, h);
    } else if (t->kind == TY_ARRAY) {
        h = (h ^ (uint64_t)t->array_len) * 1099511628211ULL;
        h = fnv1a_ty(t->inner, h);
    } else if (t->kind == TY_FN) {
        h = (h ^ (uint64_t)t->param_count) * 1099511628211ULL;
        h = fnv1a_ty(t->inner, h);
        for (size_t i = 0; i < t->param_count; i++) h = fnv1a_ty(t->param_types[i], h);
    }
    return h;
}

static Type *resolve_type(Checker *c, TypeNode *tn, bool need_complete);
static TypeNode *type_to_typenode(const Type *t, Span sp);
static ConstSym *find_or_eval_const(Checker *c, const char *name);
static int64_t ctfe_eval_array_len(Checker *c, Expr *e);
static Type *check_comptime_expr(Checker *c, Expr *e, Type *expected);
static Type *get_or_make_future_type(Checker *c, Type *inner);
static Type *get_or_make_str_type(Checker *c);
static Type *get_or_make_simd_type(Checker *c, Type *elem, uint8_t lanes);
static Type *resolve_named_builtin_type(Checker *c, const char *n);
static void rewrite_expr_to_call(Checker *c, Expr *e, const char *fn_name, Expr **args, size_t arg_count);
static void ensure_libc_alloc_externs(Checker *c, Span sp);
static const char *ensure_yield_now_fn(Checker *c, Span sp);
static const char *ensure_block_on_fn(Checker *c, Type *fut_ty, Span sp);
static void lower_async_fn(Checker *c, size_t fn_idx);

static Decl *find_trait_decl(Checker *c, const char *trait_name) {
    if (!c || !c->sh || !c->sh->mod || !trait_name) return NULL;
    for (size_t i = 0; i < c->sh->mod->count; i++) {
        Decl *d = c->sh->mod->decls[i];
        if (d->kind == DECL_TRAIT && strcmp(d->name, trait_name) == 0) return d;
    }
    return NULL;
}

static bool dyn_method_is_mut(const FnDecl *req) {
    if (!req || req->param_count == 0 || !req->params[0].type) return false;
    const TypeNode *t = req->params[0].type;
    return t->kind == TYPE_PTR || (t->kind == TYPE_REF && t->is_mut);
}

static bool typenode_uses_self(const TypeNode *t) {
    if (!t) return false;
    if (t->kind == TYPE_NAMED && t->name && strcmp(t->name, "Self") == 0) return true;
    if (typenode_uses_self(t->inner)) return true;
    for (size_t i = 0; i < t->param_count; i++) {
        if (typenode_uses_self(t->param_types[i])) return true;
    }
    for (size_t i = 0; i < t->type_arg_count; i++) {
        if (typenode_uses_self(t->type_args[i])) return true;
    }
    return false;
}

static void register_synth_fn(Checker *c, FnDecl *fd) {
    Type **pts = fd->param_count ? (Type **)nx_alloc(fd->param_count * sizeof(Type *)) : NULL;
    for (size_t i = 0; i < fd->param_count; i++) pts[i] = fd->params[i].resolved_type;
    c->sh->sr.fns = (FnSym *)nx_realloc(c->sh->sr.fns, (c->sh->sr.fn_count + 1) * sizeof(FnSym));
    c->sh->sr.fns[c->sh->sr.fn_count++] = (FnSym){
        .name = nx_strdup(fd->name),
        .param_types = pts,
        .param_count = fd->param_count,
        .ret_type = fd->resolved_ret,
        .is_variadic = false,
        .is_extern = false,
        .is_synth = true,
        .checked = true,
        .extern_abi = NULL,
        .decl = fd
    };
}

static Type *get_or_make_dyn_type(Checker *c, const char *trait_name, bool is_ref, bool is_mut, Span sp) {
    Decl *tr = find_trait_decl(c, trait_name);
    if (!tr) nx_fatal(c->file, sp, "unknown trait '%s'", trait_name);
    for (size_t i = 0; i < c->sh->dyn_variant_count; i++) {
        Type *v = c->sh->dyn_variants[i];
        if (v->is_ref == is_ref && v->is_mut_ref == is_mut && strcmp(v->dyn_trait, trait_name) == 0) return v;
    }
    char dname[192];
    snprintf(dname, sizeof(dname), "__NxDyn_%.170s", trait_name);
    Type *base = find_struct(c, dname);
    if (!base) {
        for (size_t m = 0; m < tr->method_count; m++) {
            const FnDecl *req = &tr->methods[m];
            if (req->type_param_count > 0 || req->param_count == 0 || strcmp(req->params[0].name, "self") != 0) {
                nx_fatal(c->file, req->span, "trait '%s' method '%s' is not object-safe for 'dyn %s'",
                         trait_name, req->name, trait_name);
            }
            for (size_t p = 1; p < req->param_count; p++) {
                if (typenode_uses_self(req->params[p].type)) {
                    nx_fatal(c->file, req->span, "trait '%s' method '%s' cannot use 'Self' in parameter '%s' for 'dyn %s'",
                             trait_name, req->name, req->params[p].name, trait_name);
                }
            }
            if (typenode_uses_self(req->ret_type)) {
                nx_fatal(c->file, req->span, "trait '%s' method '%s' cannot return 'Self' for 'dyn %s'",
                         trait_name, req->name, trait_name);
            }
        }
        Type *pu8 = make_ptr_type(&g_ty_u8);
        Type *vt_p = &g_ty_usize;
        Type *vtbl_fn_ty = make_fn_type(&vt_p, 1, pu8);

        base = (Type *)nx_alloc(sizeof(Type));
        base->kind = TY_STRUCT;
        base->is_dyn = true;
        base->is_ref = true;
        base->is_mut_ref = false;
        base->dyn_trait = nx_strdup(trait_name);
        base->name = nx_strdup(dname);
        base->field_count = 2;
        base->fields = (StructField *)nx_alloc(2 * sizeof(StructField));
        base->fields[0] = (StructField){ nx_strdup("data"), pu8, 0 };
        base->fields[1] = (StructField){ nx_strdup("vtable"), vtbl_fn_ty, 8 };
        base->size = 16;
        base->align = 8;
        base->layout_state = 2;
        c->sh->sr.structs = (Type **)nx_realloc(c->sh->sr.structs, (c->sh->sr.struct_count + 1) * sizeof(Type *));
        c->sh->sr.structs[c->sh->sr.struct_count++] = base;

        for (size_t m = 0; m < tr->method_count; m++) {
            const FnDecl *req = &tr->methods[m];
            char stub_name[256];
            snprintf(stub_name, sizeof(stub_name), "__nx_dyn_%.100s__%.100s", trait_name, req->name);
            FnDecl *fd = (FnDecl *)nx_alloc(sizeof(FnDecl));
            fd->name = nx_strdup(stub_name);
            fd->span = req->span;
            fd->file = c->file;
            fd->param_count = req->param_count;
            fd->params = (FieldDecl *)nx_alloc(fd->param_count * sizeof(FieldDecl));
            fd->params[0] = (FieldDecl){ nx_strdup("__dyn"), NULL, req->span, base };
            Type **fp_pts = (Type **)nx_alloc(req->param_count * sizeof(Type *));
            fp_pts[0] = pu8;
            for (size_t p = 1; p < req->param_count; p++) {
                Type *pt = resolve_type(c, req->params[p].type, true);
                char pn[32]; snprintf(pn, sizeof(pn), "__p%zu", p);
                fd->params[p] = (FieldDecl){ nx_strdup(pn), type_to_typenode(pt, req->span), req->span, pt };
                fp_pts[p] = pt;
            }
            Type *ret = resolve_type(c, req->ret_type, true);
            fd->resolved_ret = ret;
            Type *fp_ty = make_fn_type(fp_pts, req->param_count, ret);
            free(fp_pts);

            Expr *dyn_v = (Expr *)nx_alloc(sizeof(Expr));
            dyn_v->kind = EXPR_IDENT; dyn_v->span = req->span; dyn_v->str_val = nx_strdup("__dyn"); dyn_v->type = base;
            Expr *f_vt = (Expr *)nx_alloc(sizeof(Expr));
            f_vt->kind = EXPR_FIELD; f_vt->span = req->span; f_vt->lhs = dyn_v; f_vt->str_val = nx_strdup("vtable"); f_vt->type = vtbl_fn_ty;
            Expr *slot_i = (Expr *)nx_alloc(sizeof(Expr));
            slot_i->kind = EXPR_INT; slot_i->span = req->span; slot_i->int_val = (int64_t)m; slot_i->type = &g_ty_usize;
            Expr *call_vt = (Expr *)nx_alloc(sizeof(Expr));
            call_vt->kind = EXPR_CALL; call_vt->span = req->span; call_vt->lhs = f_vt;
            call_vt->arg_count = 1; call_vt->args = (Expr **)nx_alloc(sizeof(Expr *)); call_vt->args[0] = slot_i;
            call_vt->type = pu8;

            Expr *cast_fp = (Expr *)nx_alloc(sizeof(Expr));
            cast_fp->kind = EXPR_CAST; cast_fp->span = req->span; cast_fp->lhs = call_vt;
            cast_fp->cast_type = type_to_typenode(fp_ty, req->span); cast_fp->type = fp_ty;

            Expr *dyn_d = (Expr *)nx_alloc(sizeof(Expr));
            dyn_d->kind = EXPR_IDENT; dyn_d->span = req->span; dyn_d->str_val = nx_strdup("__dyn"); dyn_d->type = base;
            Expr *f_data = (Expr *)nx_alloc(sizeof(Expr));
            f_data->kind = EXPR_FIELD; f_data->span = req->span; f_data->lhs = dyn_d; f_data->str_val = nx_strdup("data"); f_data->type = pu8;

            Expr *call_m = (Expr *)nx_alloc(sizeof(Expr));
            call_m->kind = EXPR_CALL; call_m->span = req->span; call_m->lhs = cast_fp;
            call_m->arg_count = req->param_count;
            call_m->args = (Expr **)nx_alloc(req->param_count * sizeof(Expr *));
            call_m->args[0] = f_data;
            for (size_t p = 1; p < req->param_count; p++) {
                Expr *pa = (Expr *)nx_alloc(sizeof(Expr));
                pa->kind = EXPR_IDENT; pa->span = req->span;
                pa->str_val = nx_strdup(fd->params[p].name); pa->type = fd->params[p].resolved_type;
                call_m->args[p] = pa;
            }
            call_m->type = ret;

            Stmt *inner_st = (Stmt *)nx_alloc(sizeof(Stmt));
            inner_st->span = req->span;
            inner_st->kind = (ret->kind == TY_VOID) ? STMT_EXPR : STMT_RETURN;
            inner_st->expr = call_m;
            Stmt *blk = (Stmt *)nx_alloc(sizeof(Stmt));
            blk->kind = STMT_BLOCK; blk->span = req->span;
            blk->stmts = (Stmt **)nx_alloc(sizeof(Stmt *));
            blk->stmts[0] = inner_st; blk->stmt_count = 1;
            fd->body = blk;
            register_synth_fn(c, fd);
        }
    }
    Type *res = base;
    if (!(is_ref && !is_mut)) {
        res = (Type *)nx_alloc(sizeof(Type));
        *res = *base;
        res->is_ref = is_ref;
        res->is_mut_ref = is_mut;
    }
    c->sh->dyn_variants = (Type **)nx_realloc(c->sh->dyn_variants, (c->sh->dyn_variant_count + 1) * sizeof(Type *));
    c->sh->dyn_variants[c->sh->dyn_variant_count++] = res;
    return res;
}

static const char *ensure_dyn_vtable(Checker *c, Type *concrete_st, const char *trait_name, Span sp) {
    char vt_name[256];
    snprintf(vt_name, sizeof(vt_name), "__nx_vtbl_%.110s__%.110s", concrete_st->name, trait_name);
    if (find_fn(c, vt_name)) return nx_strdup(vt_name);

    Decl *tr = find_trait_decl(c, trait_name);
    Type *pu8 = make_ptr_type(&g_ty_u8);
    Type *pst = make_ptr_type(concrete_st);

    Stmt *vt_blk = (Stmt *)nx_alloc(sizeof(Stmt));
    vt_blk->kind = STMT_BLOCK; vt_blk->span = sp;
    size_t n_stmts = tr->method_count + 1;
    vt_blk->stmts = (Stmt **)nx_alloc(n_stmts * sizeof(Stmt *));
    vt_blk->stmt_count = n_stmts;

    for (size_t m = 0; m < tr->method_count; m++) {
        const FnDecl *req = &tr->methods[m];
        char cm[256], wn[256];
        snprintf(cm, sizeof(cm), "%.120s__%.120s", concrete_st->name, req->name);
        snprintf(wn, sizeof(wn), "__nx_dwrap_%.70s__%.70s__%.70s", concrete_st->name, trait_name, req->name);
        FnSym *impl_fn = find_fn(c, cm);
        size_t ipc = impl_fn->param_count;
        Type *ret = impl_fn->ret_type;

        FnDecl *wfd = (FnDecl *)nx_alloc(sizeof(FnDecl));
        wfd->name = nx_strdup(wn); wfd->span = sp; wfd->file = c->file;
        wfd->param_count = ipc;
        wfd->params = (FieldDecl *)nx_alloc(ipc * sizeof(FieldDecl));
        wfd->params[0] = (FieldDecl){ nx_strdup("__self"), type_to_typenode(pu8, sp), sp, pu8 };
        Type **wpts = (Type **)nx_alloc(ipc * sizeof(Type *));
        wpts[0] = pu8;
        for (size_t p = 1; p < ipc; p++) {
            char pn[32]; snprintf(pn, sizeof(pn), "__a%zu", p);
            wfd->params[p] = (FieldDecl){ nx_strdup(pn), type_to_typenode(impl_fn->param_types[p], sp), sp, impl_fn->param_types[p] };
            wpts[p] = impl_fn->param_types[p];
        }
        wfd->ret_type = type_to_typenode(ret, sp); wfd->resolved_ret = ret;
        Type *wfn_ty = make_fn_type(wpts, ipc, ret);
        free(wpts);

        Expr *self_id = (Expr *)nx_alloc(sizeof(Expr));
        self_id->kind = EXPR_IDENT; self_id->span = sp; self_id->str_val = nx_strdup("__self"); self_id->type = pu8;
        Expr *cast_s = (Expr *)nx_alloc(sizeof(Expr));
        cast_s->kind = EXPR_CAST; cast_s->span = sp; cast_s->lhs = self_id;
        cast_s->cast_type = type_to_typenode(pst, sp); cast_s->type = pst;

        Expr *arg0 = cast_s;
        if (impl_fn->param_types[0]->kind == TY_STRUCT) {
            Expr *der = (Expr *)nx_alloc(sizeof(Expr));
            der->kind = EXPR_UNARY; der->span = sp; der->op = TOK_STAR; der->lhs = cast_s; der->type = concrete_st;
            arg0 = der;
        } else if (!ty_equal(pst, impl_fn->param_types[0])) {
            Expr *c0 = (Expr *)nx_alloc(sizeof(Expr));
            c0->kind = EXPR_CAST; c0->span = sp; c0->lhs = cast_s;
            c0->cast_type = type_to_typenode(impl_fn->param_types[0], sp); c0->type = impl_fn->param_types[0];
            arg0 = c0;
        }

        Expr *call_c = (Expr *)nx_alloc(sizeof(Expr));
        call_c->kind = EXPR_CALL; call_c->span = sp;
        Expr *cid = (Expr *)nx_alloc(sizeof(Expr));
        cid->kind = EXPR_IDENT; cid->span = sp; cid->str_val = nx_strdup(cm);
        call_c->lhs = cid;
        call_c->arg_count = ipc;
        call_c->args = (Expr **)nx_alloc(ipc * sizeof(Expr *));
        call_c->args[0] = arg0;
        for (size_t p = 1; p < ipc; p++) {
            Expr *pa = (Expr *)nx_alloc(sizeof(Expr));
            pa->kind = EXPR_IDENT; pa->span = sp;
            pa->str_val = nx_strdup(wfd->params[p].name); pa->type = wfd->params[p].resolved_type;
            call_c->args[p] = pa;
        }
        call_c->type = ret;

        Stmt *ws = (Stmt *)nx_alloc(sizeof(Stmt));
        ws->span = sp; ws->kind = (ret->kind == TY_VOID) ? STMT_EXPR : STMT_RETURN; ws->expr = call_c;
        Stmt *wb = (Stmt *)nx_alloc(sizeof(Stmt));
        wb->kind = STMT_BLOCK; wb->span = sp; wb->stmt_count = 1;
        wb->stmts = (Stmt **)nx_alloc(sizeof(Stmt *)); wb->stmts[0] = ws;
        wfd->body = wb;
        register_synth_fn(c, wfd);

        Expr *slot_id = (Expr *)nx_alloc(sizeof(Expr));
        slot_id->kind = EXPR_IDENT; slot_id->span = sp; slot_id->str_val = nx_strdup("__slot"); slot_id->type = &g_ty_usize;
        Expr *m_lit = (Expr *)nx_alloc(sizeof(Expr));
        m_lit->kind = EXPR_INT; m_lit->span = sp; m_lit->int_val = (int64_t)m; m_lit->type = &g_ty_usize;
        Expr *cond = (Expr *)nx_alloc(sizeof(Expr));
        cond->kind = EXPR_BINARY; cond->span = sp; cond->op = TOK_EQ; cond->lhs = slot_id; cond->rhs = m_lit; cond->type = &g_ty_bool;

        Expr *wid = (Expr *)nx_alloc(sizeof(Expr));
        wid->kind = EXPR_IDENT; wid->span = sp; wid->str_val = nx_strdup(wn); wid->type = wfn_ty;
        Expr *wcast = (Expr *)nx_alloc(sizeof(Expr));
        wcast->kind = EXPR_CAST; wcast->span = sp; wcast->lhs = wid;
        wcast->cast_type = type_to_typenode(pu8, sp); wcast->type = pu8;

        Stmt *ret_w = (Stmt *)nx_alloc(sizeof(Stmt));
        ret_w->kind = STMT_RETURN; ret_w->span = sp; ret_w->expr = wcast;
        Stmt *thn = (Stmt *)nx_alloc(sizeof(Stmt));
        thn->kind = STMT_BLOCK; thn->span = sp; thn->stmt_count = 1;
        thn->stmts = (Stmt **)nx_alloc(sizeof(Stmt *)); thn->stmts[0] = ret_w;
        Stmt *ifs = (Stmt *)nx_alloc(sizeof(Stmt));
        ifs->kind = STMT_IF; ifs->span = sp; ifs->expr = cond; ifs->then_branch = thn;
        vt_blk->stmts[m] = ifs;
    }

    Expr *nlit = (Expr *)nx_alloc(sizeof(Expr));
    nlit->kind = EXPR_NULL; nlit->span = sp; nlit->type = pu8;
    Stmt *nret = (Stmt *)nx_alloc(sizeof(Stmt));
    nret->kind = STMT_RETURN; nret->span = sp; nret->expr = nlit;
    vt_blk->stmts[tr->method_count] = nret;

    FnDecl *vfd = (FnDecl *)nx_alloc(sizeof(FnDecl));
    vfd->name = nx_strdup(vt_name); vfd->span = sp; vfd->file = c->file;
    vfd->param_count = 1;
    vfd->params = (FieldDecl *)nx_alloc(sizeof(FieldDecl));
    vfd->params[0] = (FieldDecl){ nx_strdup("__slot"), type_to_typenode(&g_ty_usize, sp), sp, &g_ty_usize };
    vfd->ret_type = type_to_typenode(pu8, sp); vfd->resolved_ret = pu8;
    vfd->body = vt_blk;
    register_synth_fn(c, vfd);
    return nx_strdup(vt_name);
}

static Type *get_or_make_closure_type(Checker *c, Type **params, size_t count, Type *ret) {
    Type *r = ret ? ret : &g_ty_void;
    uint64_t h = 14695981039346656037ULL;
    h = (h ^ (uint64_t)count) * 1099511628211ULL;
    h = fnv1a_ty(r, h);
    for (size_t i = 0; i < count; i++) h = fnv1a_ty(params[i], h);

    char cname[64];
    snprintf(cname, sizeof(cname), "__NxClos_%016llx", (unsigned long long)h);
    Type *existing = find_struct(c, cname);
    if (existing) return existing;

    Type *st = (Type *)nx_alloc(sizeof(Type));
    st->kind = TY_STRUCT;
    st->is_closure = true;
    st->name = nx_strdup(cname);
    st->inner = r;
    st->param_count = count;
    if (count > 0) {
        st->param_types = (Type **)nx_alloc(count * sizeof(Type *));
        memcpy(st->param_types, params, count * sizeof(Type *));
    }
    st->field_count = 2;
    st->fields = (StructField *)nx_alloc(2 * sizeof(StructField));
    st->fields[0] = (StructField){ nx_strdup("__fn"), make_ptr_type(&g_ty_u8), 0 };
    st->fields[1] = (StructField){ nx_strdup("__env"), make_array_type(&g_ty_u64, 16), 8 };
    st->size = 8 + 16 * 8;
    st->align = 8;
    st->layout_state = 2;

    c->sh->sr.structs = (Type **)nx_realloc(c->sh->sr.structs, (c->sh->sr.struct_count + 1) * sizeof(Type *));
    c->sh->sr.structs[c->sh->sr.struct_count++] = st;
    return st;
}

static Type *resolve_type(Checker *c, TypeNode *tn, bool need_complete) {
    if (!tn) return &g_ty_void;
    switch (tn->kind) {
        case TYPE_NAMED: {
            const char *n = tn->name;
            if (strcmp(n, "void") == 0)  return &g_ty_void;
            if (strcmp(n, "bool") == 0)  return &g_ty_bool;
            if (strcmp(n, "i8") == 0)    return &g_ty_i8;
            if (strcmp(n, "i16") == 0)   return &g_ty_i16;
            if (strcmp(n, "i32") == 0)   return &g_ty_i32;
            if (strcmp(n, "i64") == 0)   return &g_ty_i64;
            if (strcmp(n, "isize") == 0) return &g_ty_isize;
            if (strcmp(n, "u8") == 0)    return &g_ty_u8;
            if (strcmp(n, "u16") == 0)   return &g_ty_u16;
            if (strcmp(n, "u32") == 0)   return &g_ty_u32;
            if (strcmp(n, "u64") == 0)   return &g_ty_u64;
            if (strcmp(n, "usize") == 0) return &g_ty_usize;
            if (strcmp(n, "f32") == 0)   return &g_ty_f32;
            if (strcmp(n, "f64") == 0)   return &g_ty_f64;
            Type *builtin = resolve_named_builtin_type(c, n);
            if (builtin) return builtin;

            if (has_enum(c, n)) return &g_ty_i32;
            Type *st = find_struct(c, n);
            if (!st) nx_fatal(c->file, tn->span, "unknown type '%s'", n);
            if (need_complete) compute_struct_layout(c, st);
            return st;
        }
        case TYPE_PTR: {
            if (tn->inner && tn->inner->kind == TYPE_DYN) {
                return get_or_make_dyn_type(c, tn->inner->name, false, false, tn->span);
            }
            Type *inner = resolve_type(c, tn->inner, false);
            return make_ptr_type(inner);
        }
        case TYPE_REF: {
            if (tn->inner && tn->inner->kind == TYPE_DYN) {
                return get_or_make_dyn_type(c, tn->inner->name, true, tn->is_mut, tn->span);
            }
            Type *inner = resolve_type(c, tn->inner, false);
            return make_ref_type(inner, tn->is_mut);
        }
        case TYPE_DYN:
            nx_fatal(c->file, tn->span,
                     "trait object 'dyn %s' has unknown size at compile time; use '&dyn %s', '&mut dyn %s', or 'ptr<dyn %s>'",
                     tn->name, tn->name, tn->name, tn->name);
            return &g_ty_void;
        case TYPE_SLICE: {
            Type *inner = resolve_type(c, tn->inner, true);
            if (inner->kind == TY_VOID) nx_fatal(c->file, tn->span, "cannot create slice<void>");
            return make_slice_type(inner);
        }
        case TYPE_FUTURE: {
            Type *inner = resolve_type(c, tn->inner, true);
            return get_or_make_future_type(c, inner);
        }
        case TYPE_ARRAY: {
            int64_t len = tn->array_len;
            if (tn->len_expr) {
                len = ctfe_eval_array_len(c, tn->len_expr);
                tn->array_len = len;
            }
            if (len < 0) nx_fatal(c->file, tn->span, "array length cannot be negative");
            Type *inner = resolve_type(c, tn->inner, true);
            if (inner->kind == TY_VOID) nx_fatal(c->file, tn->span, "cannot create array of void");
            return make_array_type(inner, len);
        }
        case TYPE_FN: {
            Type **pts = tn->param_count ? (Type **)nx_alloc(tn->param_count * sizeof(Type *)) : NULL;
            for (size_t i = 0; i < tn->param_count; i++) {
                pts[i] = resolve_type(c, tn->param_types[i], true);
                if (pts[i]->kind == TY_VOID) {
                    nx_fatal(c->file, tn->span, "function pointer parameter cannot have type void");
                }
            }
            Type *ret = resolve_type(c, tn->inner, true);
            Type *ft = make_fn_type(pts, tn->param_count, ret);
            free(pts);
            return ft;
        }
        case TYPE_CLOSURE: {
            Type **pts = tn->param_count ? (Type **)nx_alloc(tn->param_count * sizeof(Type *)) : NULL;
            for (size_t i = 0; i < tn->param_count; i++) {
                pts[i] = resolve_type(c, tn->param_types[i], true);
                if (pts[i]->kind == TY_VOID) {
                    nx_fatal(c->file, tn->span, "closure parameter cannot have type void");
                }
            }
            Type *ret = resolve_type(c, tn->inner, true);
            Type *ct = get_or_make_closure_type(c, pts, tn->param_count, ret);
            free(pts);
            return ct;
        }
    }
    return &g_ty_void;
}

static TypeNode *type_to_typenode(const Type *t, Span sp) {
    if (!t || t->kind == TY_VOID) {
        TypeNode *n = (TypeNode *)nx_alloc(sizeof(TypeNode));
        n->kind = TYPE_NAMED; n->span = sp; n->name = nx_strdup("void");
        return n;
    }
    TypeNode *n = (TypeNode *)nx_alloc(sizeof(TypeNode));
    n->span = sp;
    switch (t->kind) {
        case TY_VOID:  n->kind = TYPE_NAMED; n->name = nx_strdup("void"); break;
        case TY_BOOL:  n->kind = TYPE_NAMED; n->name = nx_strdup("bool"); break;
        case TY_I8:    n->kind = TYPE_NAMED; n->name = nx_strdup("i8"); break;
        case TY_I16:   n->kind = TYPE_NAMED; n->name = nx_strdup("i16"); break;
        case TY_I32:   n->kind = TYPE_NAMED; n->name = nx_strdup("i32"); break;
        case TY_I64:   n->kind = TYPE_NAMED; n->name = nx_strdup("i64"); break;
        case TY_ISIZE: n->kind = TYPE_NAMED; n->name = nx_strdup("isize"); break;
        case TY_U8:    n->kind = TYPE_NAMED; n->name = nx_strdup("u8"); break;
        case TY_U16:   n->kind = TYPE_NAMED; n->name = nx_strdup("u16"); break;
        case TY_U32:   n->kind = TYPE_NAMED; n->name = nx_strdup("u32"); break;
        case TY_U64:   n->kind = TYPE_NAMED; n->name = nx_strdup("u64"); break;
        case TY_USIZE: n->kind = TYPE_NAMED; n->name = nx_strdup("usize"); break;
        case TY_F32:   n->kind = TYPE_NAMED; n->name = nx_strdup("f32"); break;
        case TY_F64:   n->kind = TYPE_NAMED; n->name = nx_strdup("f64"); break;
        case TY_NULL:  n->kind = TYPE_NAMED; n->name = nx_strdup("ptr"); break;
        case TY_PTR:
            n->kind = t->is_ref ? TYPE_REF : TYPE_PTR;
            n->is_mut = t->is_mut_ref;
            n->inner = type_to_typenode(t->inner, sp);
            break;
        case TY_SLICE:
            n->kind = TYPE_SLICE; n->inner = type_to_typenode(t->inner, sp); break;
        case TY_ARRAY:
            n->kind = TYPE_ARRAY; n->inner = type_to_typenode(t->inner, sp); n->array_len = t->array_len; break;
        case TY_FN:
            n->kind = TYPE_FN;
            n->param_count = t->param_count;
            if (t->param_count > 0) {
                n->param_types = (TypeNode **)nx_alloc(t->param_count * sizeof(TypeNode *));
                for (size_t i = 0; i < t->param_count; i++) n->param_types[i] = type_to_typenode(t->param_types[i], sp);
            }
            n->inner = type_to_typenode(t->inner, sp);
            break;
        case TY_STRUCT:
            if (t->is_dyn) {
                TypeNode *dt = (TypeNode *)nx_alloc(sizeof(TypeNode));
                dt->kind = TYPE_DYN; dt->span = sp; dt->name = nx_strdup(t->dyn_trait);
                n->kind = t->is_ref ? TYPE_REF : TYPE_PTR;
                n->is_mut = t->is_mut_ref;
                n->inner = dt;
            } else if (t->is_future) {
                n->kind = TYPE_FUTURE;
                n->inner = type_to_typenode(t->inner, sp);
            } else if (t->is_closure) {
                n->kind = TYPE_CLOSURE;
                n->param_count = t->param_count;
                if (t->param_count > 0) {
                    n->param_types = (TypeNode **)nx_alloc(t->param_count * sizeof(TypeNode *));
                    for (size_t i = 0; i < t->param_count; i++) n->param_types[i] = type_to_typenode(t->param_types[i], sp);
                }
                n->inner = type_to_typenode(t->inner, sp);
            } else if (t->is_str) {
                n->kind = TYPE_NAMED; n->name = nx_strdup("str");
            } else if (t->is_simd) {
                n->kind = TYPE_NAMED; n->name = nx_strdup(t->name + 8);
            } else {
                n->kind = TYPE_NAMED; n->name = nx_strdup(t->name);
            }
            break;
    }
    return n;
}

static void compute_struct_layout(Checker *c, Type *st) {
    if (st->layout_state == 2) return;
    if (st->layout_state == 1) {
        nx_fatal(c->file, st->struct_decl->span,
                 "recursive struct '%s' has infinite size (wrap recursive fields in ptr<%s>)",
                 st->name, st->name);
    }
    st->layout_state = 1;
    Decl *d = st->struct_decl;
    st->field_count = d->field_count;
    st->fields = d->field_count ? (StructField *)nx_alloc(d->field_count * sizeof(StructField)) : NULL;

    size_t offset = 0;
    size_t max_align = 1;
    for (size_t i = 0; i < d->field_count; i++) {
        for (size_t j = 0; j < i; j++) {
            if (strcmp(d->fields[j].name, d->fields[i].name) == 0) {
                nx_fatal(c->file, d->fields[i].span,
                         "duplicate field '%s' in struct '%s'", d->fields[i].name, st->name);
            }
        }
        Type *ft = resolve_type(c, d->fields[i].type, true);
        if (ft->kind == TY_VOID) {
            nx_fatal(c->file, d->fields[i].span, "struct field '%s' cannot have type void", d->fields[i].name);
        }
        d->fields[i].resolved_type = ft;
        size_t fa = ft->align ? ft->align : 1;
        if (fa > max_align) max_align = fa;
        offset = align_up(offset, fa);
        st->fields[i] = (StructField){ nx_strdup(d->fields[i].name), ft, offset };
        offset += ft->size;
    }

    st->align = max_align;
    st->size = offset ? align_up(offset, max_align) : 1;
    st->layout_state = 2;
}

static bool fn_matches_closure(const Type *clos_ty, const Type *fn_ty) {
    if (!clos_ty || !clos_ty->is_closure || !fn_ty || fn_ty->kind != TY_FN) return false;
    if (clos_ty->param_count != fn_ty->param_count) return false;
    if (!ty_equal(clos_ty->inner, fn_ty->inner)) return false;
    for (size_t i = 0; i < fn_ty->param_count; i++) {
        if (!ty_equal(clos_ty->param_types[i], fn_ty->param_types[i])) return false;
    }
    return true;
}

static FnSym *register_fn_sig(Checker *c, FnDecl *f, bool is_extern, const char *abi);

static const char *get_or_make_fn_wrap_thunk(Checker *c, Type *clos_ty, Type *fn_ty, Span sp) {
    uint64_t h = fnv1a_ty(clos_ty, 14695981039346656037ULL);
    h = fnv1a_ty(fn_ty, h);
    char wname[64];
    snprintf(wname, sizeof(wname), "__nx_wrap_%016llx", (unsigned long long)h);
    if (find_fn(c, wname)) return nx_strdup(wname);

    FnDecl *fd = (FnDecl *)nx_alloc(sizeof(FnDecl));
    fd->name = nx_strdup(wname);
    fd->span = sp;
    fd->file = c->file;
    fd->param_count = 1 + fn_ty->param_count;
    fd->params = (FieldDecl *)nx_alloc(fd->param_count * sizeof(FieldDecl));

    Type *env_ptr_ty = make_ptr_type(&g_ty_u8);
    fd->params[0] = (FieldDecl){ nx_strdup("__nx_env"), type_to_typenode(env_ptr_ty, sp), sp, env_ptr_ty };
    for (size_t i = 0; i < fn_ty->param_count; i++) {
        char pn[32];
        snprintf(pn, sizeof(pn), "__a%zu", i);
        fd->params[i + 1] = (FieldDecl){ nx_strdup(pn), type_to_typenode(fn_ty->param_types[i], sp), sp, fn_ty->param_types[i] };
    }
    fd->ret_type = type_to_typenode(fn_ty->inner, sp);
    fd->resolved_ret = fn_ty->inner;

    /* Body: return ((*(__nx_env as ptr<usize>)) as fn_ty)(__a0, ...) */
    Expr *env_id = (Expr *)nx_alloc(sizeof(Expr));
    env_id->kind = EXPR_IDENT; env_id->span = sp; env_id->str_val = nx_strdup("__nx_env"); env_id->type = env_ptr_ty;

    Type *pusize_ty = make_ptr_type(&g_ty_usize);
    Expr *cast_ptr = (Expr *)nx_alloc(sizeof(Expr));
    cast_ptr->kind = EXPR_CAST; cast_ptr->span = sp; cast_ptr->lhs = env_id;
    cast_ptr->cast_type = type_to_typenode(pusize_ty, sp); cast_ptr->type = pusize_ty;

    Expr *deref_u = (Expr *)nx_alloc(sizeof(Expr));
    deref_u->kind = EXPR_UNARY; deref_u->span = sp; deref_u->op = TOK_STAR;
    deref_u->lhs = cast_ptr; deref_u->type = &g_ty_usize;

    Expr *cast_fn = (Expr *)nx_alloc(sizeof(Expr));
    cast_fn->kind = EXPR_CAST; cast_fn->span = sp; cast_fn->lhs = deref_u;
    cast_fn->cast_type = type_to_typenode(fn_ty, sp); cast_fn->type = fn_ty;

    Expr *call_e = (Expr *)nx_alloc(sizeof(Expr));
    call_e->kind = EXPR_CALL; call_e->span = sp; call_e->lhs = cast_fn;
    call_e->arg_count = fn_ty->param_count;
    call_e->type = fn_ty->inner;
    if (fn_ty->param_count > 0) {
        call_e->args = (Expr **)nx_alloc(fn_ty->param_count * sizeof(Expr *));
        for (size_t i = 0; i < fn_ty->param_count; i++) {
            Expr *ai = (Expr *)nx_alloc(sizeof(Expr));
            ai->kind = EXPR_IDENT; ai->span = sp; ai->str_val = nx_strdup(fd->params[i + 1].name);
            ai->type = fn_ty->param_types[i];
            call_e->args[i] = ai;
        }
    }

    Stmt *inner = (Stmt *)nx_alloc(sizeof(Stmt));
    inner->span = sp;
    if (fn_ty->inner->kind == TY_VOID) {
        inner->kind = STMT_EXPR; inner->expr = call_e;
    } else {
        inner->kind = STMT_RETURN; inner->expr = call_e;
    }
    Stmt *blk = (Stmt *)nx_alloc(sizeof(Stmt));
    blk->kind = STMT_BLOCK; blk->span = sp;
    blk->stmts = (Stmt **)nx_alloc(sizeof(Stmt *));
    blk->stmts[0] = inner; blk->stmt_count = 1;
    fd->body = blk;

    /* Register directly into sr.fns (already fully typed) */
    Type **pts = (Type **)nx_alloc(fd->param_count * sizeof(Type *));
    for (size_t i = 0; i < fd->param_count; i++) pts[i] = fd->params[i].resolved_type;
    c->sh->sr.fns = (FnSym *)nx_realloc(c->sh->sr.fns, (c->sh->sr.fn_count + 1) * sizeof(FnSym));
    c->sh->sr.fns[c->sh->sr.fn_count++] = (FnSym){
        .name = nx_strdup(fd->name),
        .param_types = pts,
        .param_count = fd->param_count,
        .ret_type = fn_ty->inner,
        .is_variadic = false,
        .is_extern = false,
        .is_synth = true,
        .checked = true,
        .extern_abi = NULL,
        .decl = fd
    };
    return nx_strdup(wname);
}

static Type *coerce_to_expected(Checker *c, Expr *e, Type *expected, Type *actual) {
    if (expected && expected->is_str && e->kind == EXPR_STR && actual && actual->kind == TY_PTR) {
        Span sp = e->span;
        char *raw = e->str_val ? e->str_val : nx_strdup("");
        size_t slen = strlen(raw);
        Expr *pe = (Expr *)nx_alloc(sizeof(Expr));
        pe->kind = EXPR_STR; pe->span = sp; pe->str_val = raw; pe->type = actual;
        Expr *le = (Expr *)nx_alloc(sizeof(Expr));
        le->kind = EXPR_INT; le->span = sp; le->int_val = (int64_t)slen; le->type = &g_ty_usize;
        Expr *ce = (Expr *)nx_alloc(sizeof(Expr));
        ce->kind = EXPR_INT; ce->span = sp; ce->int_val = 0; ce->type = &g_ty_usize;
        memset(e, 0, sizeof(Expr));
        e->kind = EXPR_STRUCT_LIT;
        e->span = sp;
        e->str_val = nx_strdup("__NxStr");
        e->type = expected;
        e->init_count = 3;
        e->inits = (FieldInit *)nx_alloc(3 * sizeof(FieldInit));
        e->inits[0] = (FieldInit){ nx_strdup("ptr"), pe };
        e->inits[1] = (FieldInit){ nx_strdup("len"), le };
        e->inits[2] = (FieldInit){ nx_strdup("cap"), ce };
        return expected;
    }
    if (expected && expected->is_closure && actual && actual->kind == TY_FN && fn_matches_closure(expected, actual)) {
        const char *wname = get_or_make_fn_wrap_thunk(c, expected, actual, e->span);
        Expr *inner = (Expr *)nx_alloc(sizeof(Expr));
        *inner = *e;
        memset(e, 0, sizeof(Expr));
        e->kind = EXPR_FN_TO_CLOSURE;
        e->span = inner->span;
        e->lhs = inner;
        e->lambda_callee = nx_strdup(wname);
        e->type = expected;
        return expected;
    }
    if (expected && expected->is_dyn && actual) {
        if (actual->is_dyn && expected->dyn_trait && actual->dyn_trait &&
            strcmp(expected->dyn_trait, actual->dyn_trait) == 0) {
            if (!expected->is_ref || (actual->is_ref && (!expected->is_mut_ref || actual->is_mut_ref))) {
                e->type = expected;
                return expected;
            }
            return actual;
        }
        if (actual->kind == TY_PTR && actual->inner && actual->inner->kind == TY_STRUCT && !actual->inner->is_dyn) {
            if (expected->is_ref && expected->is_mut_ref) {
                if (actual->is_ref && !actual->is_mut_ref) {
                    nx_fatal(c->file, e->span, "cannot convert immutable '&%s' to '&mut dyn %s'",
                             actual->inner->name, expected->dyn_trait);
                }
                if (!actual->is_ref && c->unsafe_depth == 0) {
                    nx_fatal(c->file, e->span, "converting raw pointer to '&mut dyn %s' requires 'unsafe'",
                             expected->dyn_trait);
                }
            } else if (expected->is_ref && !actual->is_ref && c->unsafe_depth == 0) {
                nx_fatal(c->file, e->span, "converting raw pointer to '&dyn %s' requires 'unsafe'",
                         expected->dyn_trait);
            }
            if (!has_trait_impl(c, actual->inner, expected->dyn_trait)) {
                nx_fatal(c->file, e->span, "type '%s' does not implement trait '%s'",
                         actual->inner->name, expected->dyn_trait);
            }
            const char *vt_name = ensure_dyn_vtable(c, actual->inner, expected->dyn_trait, e->span);
            bool b_ref = e->borrow_is_ref;
            bool b_mut = e->borrow_is_mut;
            int b_dep = e->borrow_depth;
            char *b_root = e->borrow_root;
            Span sp = e->span;

            Expr *inner = (Expr *)nx_alloc(sizeof(Expr));
            *inner = *e;
            Type *pu8 = make_ptr_type(&g_ty_u8);
            Expr *data_cast = (Expr *)nx_alloc(sizeof(Expr));
            data_cast->kind = EXPR_CAST; data_cast->span = sp; data_cast->lhs = inner;
            data_cast->cast_type = type_to_typenode(pu8, sp); data_cast->type = pu8;

            FnSym *vtf = find_fn(c, vt_name);
            Type *vt_p = &g_ty_usize;
            Type *vt_fn_ty = make_fn_type(&vt_p, 1, pu8);
            Expr *vt_id = (Expr *)nx_alloc(sizeof(Expr));
            vt_id->kind = EXPR_IDENT; vt_id->span = sp; vt_id->str_val = nx_strdup(vtf ? vtf->name : vt_name);
            vt_id->type = vt_fn_ty;

            memset(e, 0, sizeof(Expr));
            e->kind = EXPR_STRUCT_LIT;
            e->span = sp;
            e->type = expected;
            e->init_count = 2;
            e->inits = (FieldInit *)nx_alloc(2 * sizeof(FieldInit));
            e->inits[0] = (FieldInit){ nx_strdup("data"), data_cast };
            e->inits[1] = (FieldInit){ nx_strdup("vtable"), vt_id };
            e->borrow_is_ref = b_ref;
            e->borrow_is_mut = b_mut;
            e->borrow_depth = b_dep;
            e->borrow_root = b_root;
            return expected;
        }
    }
    return actual;
}

static void expect_type_match(Checker *c, const Type *expected, const Type *actual, Span span, const char *ctx) {
    if (ty_equal(expected, actual)) return;
    /* Safe covariant downgrade: &mut T may reborrow as &T */
    if (expected && actual && expected->kind == TY_PTR && actual->kind == TY_PTR &&
        expected->is_ref && actual->is_ref && (!expected->is_mut_ref || actual->is_mut_ref) &&
        ty_equal(expected->inner, actual->inner)) {
        return;
    }
    /* Safe dyn downgrade: &mut dyn T -> &dyn T / &dyn T -> ptr<dyn T> */
    if (expected && actual && expected->is_dyn && actual->is_dyn &&
        expected->dyn_trait && actual->dyn_trait && strcmp(expected->dyn_trait, actual->dyn_trait) == 0 &&
        (!expected->is_ref || (actual->is_ref && (!expected->is_mut_ref || actual->is_mut_ref)))) {
        return;
    }
    char eb[128], ab[128];
    ty_format(expected, eb, sizeof(eb));
    ty_format(actual, ab, sizeof(ab));
    nx_fatal(c->file, span, "type mismatch in %s: expected '%s', got '%s'", ctx, eb, ab);
}

static bool is_literal_expr(const Expr *e) {
    return e->kind == EXPR_INT || e->kind == EXPR_FLOAT || e->kind == EXPR_NULL;
}

/* ---------------- Checker Forward Declarations ---------------- */

static Type *check_expr_ctx(Checker *c, Expr *e, Type *expected, bool consume);
static Type *check_expr(Checker *c, Expr *e, Type *expected);
static void check_lvalue_mut(Checker *c, Expr *target, Span span);
static void check_call_borrows(Checker *c, Expr *call_e, const Type *ret_ty);
static int extract_lval_depth(Checker *c, Expr *target);
static void check_stmt(Checker *c, Stmt *s);
static void check_fn_body(Checker *c, size_t fn_idx);
static void inject_param_raii_drops(Checker *c, Stmt *body, size_t param_count);

static bool stmt_always_exits(const Stmt *s) {
    if (!s) return false;
    switch (s->kind) {
        case STMT_RETURN:
        case STMT_BREAK:
        case STMT_CONTINUE:
            return true;
        case STMT_BLOCK:
            for (size_t i = 0; i < s->stmt_count; i++) {
                if (stmt_always_exits(s->stmts[i])) return true;
            }
            return false;
        case STMT_IF:
            return s->else_branch && stmt_always_exits(s->then_branch) && stmt_always_exits(s->else_branch);
        case STMT_UNSAFE:
            return stmt_always_exits(s->body);
        default:
            return false;
    }
}

static void mark_early_exit_live_vars(Checker *c, int min_depth) {
    for (size_t i = 0; i < c->var_count; i++) {
        VarSym *v = &c->vars[i];
        if (v->scope_depth >= min_depth && v->is_owned && v->own_state != OWN_MOVED) {
            v->had_early_exit = true;
        }
    }
}

static void record_var_move(VarSym *v, Expr *site, Span sp) {
    v->own_state = OWN_MOVED;
    v->ever_moved = true;
    v->moved_span = sp;
    if (site) {
        v->move_sites = (Expr **)nx_realloc(v->move_sites, (v->move_site_count + 1) * sizeof(Expr *));
        v->move_sites[v->move_site_count++] = site;
    }
}

static VarSym *resolve_or_capture(Checker *c, const char *name, Span sp, bool consume, Expr *ref_expr,
                                  bool *out_is_capture, CaptureVar **out_cap) {
    *out_is_capture = false;
    *out_cap = NULL;
    VarSym *v = find_var(c, name);
    if (v) return v;

    CaptureVar *cv = find_capture(c, name);
    if (cv) {
        *out_is_capture = true;
        *out_cap = cv;
        return NULL;
    }

    if (c->parent) {
        bool p_is_cap = false;
        CaptureVar *p_cap = NULL;
        VarSym *pv = resolve_or_capture(c->parent, name, sp, consume, NULL, &p_is_cap, &p_cap);
        if (pv || p_cap) {
            Type *cty = pv ? pv->type : p_cap->type;
            bool cmut = pv ? pv->is_mut : p_cap->is_mut;
            if (pv && pv->is_owned) {
                if (pv->own_state == OWN_MOVED) {
                    nx_fatal(c->file, sp, "use of moved value '%s' in closure (previously moved at line %d)",
                             name, pv->moved_span.line);
                }
                if (pv->own_state == OWN_MAYBE_MOVED) {
                    nx_fatal(c->file, sp, "use of possibly moved value '%s' in closure (moved at line %d)",
                             name, pv->moved_span.line);
                }
                record_var_move(pv, NULL, sp);
            } else if (p_is_cap && p_cap && type_is_owned(p_cap->type)) {
                size_t pc_idx = (size_t)(p_cap - c->parent->captures);
                CapOwnState *pcs = &c->parent->cap_states[pc_idx];
                if (pcs->own_state == OWN_MOVED) {
                    nx_fatal(c->file, sp, "use of moved value '%s' in closure (previously moved at line %d)",
                             name, pcs->moved_span.line);
                }
                if (pcs->own_state == OWN_MAYBE_MOVED) {
                    nx_fatal(c->file, sp, "use of possibly moved value '%s' in closure (moved at line %d)",
                             name, pcs->moved_span.line);
                }
                pcs->own_state = OWN_MOVED;
                pcs->moved_span = sp;
            }
            size_t nc = c->capture_count++;
            c->captures = (CaptureVar *)nx_realloc(c->captures, c->capture_count * sizeof(CaptureVar));
            c->cap_states = (CapOwnState *)nx_realloc(c->cap_states, c->capture_count * sizeof(CapOwnState));
            c->captures[nc] = (CaptureVar){ nx_strdup(name), cty, cmut, NULL };
            c->cap_states[nc] = (CapOwnState){ OWN_ALIVE, {0, 0} };
            *out_is_capture = true;
            *out_cap = &c->captures[nc];
            return NULL;
        }
    }
    (void)ref_expr;
    return NULL;
}

typedef struct {
    OwnState *vars;
    size_t var_cnt;
    OwnState *caps;
    size_t cap_cnt;
} OwnSnap;

static OwnSnap snap_own(const Checker *c) {
    OwnSnap s = {0};
    s.var_cnt = c->var_count;
    if (s.var_cnt) {
        s.vars = (OwnState *)nx_alloc(s.var_cnt * sizeof(OwnState));
        for (size_t k = 0; k < s.var_cnt; k++) s.vars[k] = c->vars[k].own_state;
    }
    s.cap_cnt = c->capture_count;
    if (s.cap_cnt) {
        s.caps = (OwnState *)nx_alloc(s.cap_cnt * sizeof(OwnState));
        for (size_t k = 0; k < s.cap_cnt; k++) s.caps[k] = c->cap_states[k].own_state;
    }
    return s;
}

static void restore_own(Checker *c, const OwnSnap *s) {
    for (size_t k = 0; k < s->var_cnt && k < c->var_count; k++) c->vars[k].own_state = s->vars[k];
    for (size_t k = 0; k < c->capture_count; k++) {
        c->cap_states[k].own_state = (k < s->cap_cnt) ? s->caps[k] : OWN_ALIVE;
    }
}

static void merge_branch_own(Checker *c, const OwnSnap *other, bool then_exits, bool else_exits) {
    if (then_exits && !else_exits) return;
    if (!then_exits && else_exits) {
        restore_own(c, other);
        return;
    }
    if (!then_exits && !else_exits) {
        for (size_t k = 0; k < other->var_cnt && k < c->var_count; k++) {
            if (other->vars[k] != c->vars[k].own_state) c->vars[k].own_state = OWN_MAYBE_MOVED;
        }
        for (size_t k = 0; k < c->capture_count; k++) {
            OwnState ov = (k < other->cap_cnt) ? other->caps[k] : OWN_ALIVE;
            if (ov != c->cap_states[k].own_state) c->cap_states[k].own_state = OWN_MAYBE_MOVED;
        }
    }
}

static void merge_arm_own(Checker *c, OwnSnap *merged, bool *first) {
    size_t old_caps = merged->cap_cnt;
    if (c->capture_count > old_caps) {
        merged->caps = (OwnState *)nx_realloc(merged->caps, c->capture_count * sizeof(OwnState));
        for (size_t k = old_caps; k < c->capture_count; k++) {
            merged->caps[k] = *first ? c->cap_states[k].own_state
                                     : (c->cap_states[k].own_state != OWN_ALIVE ? OWN_MAYBE_MOVED : OWN_ALIVE);
        }
        merged->cap_cnt = c->capture_count;
    }
    for (size_t k = 0; k < merged->var_cnt && k < c->var_count; k++) {
        if (*first) merged->vars[k] = c->vars[k].own_state;
        else if (merged->vars[k] != c->vars[k].own_state) merged->vars[k] = OWN_MAYBE_MOVED;
    }
    for (size_t k = 0; k < old_caps; k++) {
        if (merged->caps[k] != c->cap_states[k].own_state) merged->caps[k] = OWN_MAYBE_MOVED;
    }
    *first = false;
}

static void check_loop_own(Checker *c, const OwnSnap *snap) {
    for (size_t k = 0; k < snap->var_cnt && k < c->var_count; k++) {
        if (snap->vars[k] == OWN_ALIVE && c->vars[k].own_state != OWN_ALIVE) {
            nx_fatal(c->file, c->vars[k].moved_span,
                     "use of moved value '%s' in loop (moved without reinitialization)", c->vars[k].name);
        }
    }
    for (size_t k = 0; k < c->capture_count; k++) {
        OwnState init_s = (k < snap->cap_cnt) ? snap->caps[k] : OWN_ALIVE;
        if (init_s == OWN_ALIVE && c->cap_states[k].own_state != OWN_ALIVE) {
            nx_fatal(c->file, c->cap_states[k].moved_span,
                     "use of moved captured value '%s' in loop", c->captures[k].name);
        }
    }
}

static void free_own_snap(OwnSnap *s) {
    free(s->vars);
    free(s->caps);
    s->vars = NULL;
    s->caps = NULL;
}

/* ---------------- Generic Function Inference Unification ---------------- */

static bool unify_type_node(const TypeNode *pat, const Type *actual,
                            char **tparams, size_t tp_cnt, Type **solved) {
    if (!pat || !actual) return true;
    if (pat->kind == TYPE_NAMED && pat->type_arg_count == 0) {
        for (size_t k = 0; k < tp_cnt; k++) {
            if (strcmp(pat->name, tparams[k]) == 0) {
                if (!solved[k]) { solved[k] = (Type *)actual; return true; }
                return ty_equal(solved[k], actual);
            }
        }
        return true;
    }
    if ((pat->kind == TYPE_PTR || pat->kind == TYPE_REF) && actual->kind == TY_PTR) {
        return unify_type_node(pat->inner, actual->inner, tparams, tp_cnt, solved);
    }
    if (pat->kind == TYPE_SLICE && actual->kind == TY_SLICE) {
        return unify_type_node(pat->inner, actual->inner, tparams, tp_cnt, solved);
    }
    if (pat->kind == TYPE_FUTURE && actual->is_future) {
        return unify_type_node(pat->inner, actual->inner, tparams, tp_cnt, solved);
    }
    if (pat->kind == TYPE_ARRAY && actual->kind == TY_ARRAY && pat->array_len == actual->array_len) {
        return unify_type_node(pat->inner, actual->inner, tparams, tp_cnt, solved);
    }
    if (pat->kind == TYPE_FN && actual->kind == TY_FN && pat->param_count == actual->param_count) {
        for (size_t i = 0; i < pat->param_count; i++) {
            if (!unify_type_node(pat->param_types[i], actual->param_types[i], tparams, tp_cnt, solved)) return false;
        }
        return unify_type_node(pat->inner, actual->inner, tparams, tp_cnt, solved);
    }
    if (pat->kind == TYPE_CLOSURE && actual->is_closure && pat->param_count == actual->param_count) {
        for (size_t i = 0; i < pat->param_count; i++) {
            if (!unify_type_node(pat->param_types[i], actual->param_types[i], tparams, tp_cnt, solved)) return false;
        }
        return unify_type_node(pat->inner, actual->inner, tparams, tp_cnt, solved);
    }
    return true;
}

static Type *resolve_partial_subst(Checker *c, const TypeNode *pat, char **tparams,
                                   Type **solved, size_t tp_cnt) {
    if (!pat) return NULL;
    if (pat->kind == TYPE_NAMED && pat->type_arg_count == 0) {
        for (size_t k = 0; k < tp_cnt; k++) {
            if (strcmp(pat->name, tparams[k]) == 0) return solved[k];
        }
        return resolve_type(c, (TypeNode *)pat, true);
    }
    if (pat->kind == TYPE_PTR) {
        if (pat->inner && pat->inner->kind == TYPE_DYN) return resolve_type(c, (TypeNode *)pat, true);
        Type *in = resolve_partial_subst(c, pat->inner, tparams, solved, tp_cnt);
        return in ? make_ptr_type(in) : NULL;
    }
    if (pat->kind == TYPE_REF) {
        if (pat->inner && pat->inner->kind == TYPE_DYN) return resolve_type(c, (TypeNode *)pat, true);
        Type *in = resolve_partial_subst(c, pat->inner, tparams, solved, tp_cnt);
        return in ? make_ref_type(in, pat->is_mut) : NULL;
    }
    if (pat->kind == TYPE_SLICE) {
        Type *in = resolve_partial_subst(c, pat->inner, tparams, solved, tp_cnt);
        return in ? make_slice_type(in) : NULL;
    }
    if (pat->kind == TYPE_FUTURE) {
        Type *in = resolve_partial_subst(c, pat->inner, tparams, solved, tp_cnt);
        return in ? get_or_make_future_type(c, in) : NULL;
    }
    if (pat->kind == TYPE_ARRAY) {
        Type *in = resolve_partial_subst(c, pat->inner, tparams, solved, tp_cnt);
        return in ? make_array_type(in, pat->array_len) : NULL;
    }
    return NULL;
}

static void register_runtime_decls(Checker *c, Decl **decls, size_t count) {
    for (size_t i = 0; i < count; i++) {
        Decl *d = decls[i];
        if (d->kind == DECL_STRUCT) {
            if (!find_struct(c, d->name)) {
                Type *st = (Type *)nx_alloc(sizeof(Type));
                st->kind = TY_STRUCT; st->name = nx_strdup(d->name); st->struct_decl = d;
                d->resolved_struct = st;
                c->sh->sr.structs = (Type **)nx_realloc(c->sh->sr.structs, (c->sh->sr.struct_count + 1) * sizeof(Type *));
                c->sh->sr.structs[c->sh->sr.struct_count++] = st;
                compute_struct_layout(c, st);
            }
        } else if (d->kind == DECL_IMPL) {
            for (size_t m = 0; m < d->method_count; m++) {
                FnDecl *mf = &d->methods[m];
                char mangled[256];
                snprintf(mangled, sizeof(mangled), "%.120s__%.120s", d->name, mf->name);
                free(mf->name);
                mf->name = nx_strdup(mangled);
                (void)register_fn_sig(c, mf, false, NULL);
            }
            if (d->trait_name) {
                c->sh->trait_impls = (TraitImplEntry *)nx_realloc(
                    c->sh->trait_impls, (c->sh->trait_impl_count + 1) * sizeof(TraitImplEntry));
                c->sh->trait_impls[c->sh->trait_impl_count++] = (TraitImplEntry){
                    nx_strdup(d->name), nx_strdup(d->trait_name)
                };
            }
        } else if (d->kind == DECL_FN) {
            (void)register_fn_sig(c, &d->fn, false, NULL);
        }
    }
    /* Type-check newly added functions & methods */
    for (size_t i = 0; i < count; i++) {
        Decl *d = decls[i];
        if (d->kind == DECL_FN) {
            FnSym *fs = find_fn(c, d->fn.name);
            if (fs) check_fn_body(c, (size_t)(fs - c->sh->sr.fns));
        } else if (d->kind == DECL_IMPL) {
            for (size_t m = 0; m < d->method_count; m++) {
                FnSym *fs = find_fn(c, d->methods[m].name);
                if (fs) check_fn_body(c, (size_t)(fs - c->sh->sr.fns));
            }
        }
    }
}

/* ---------------- Expression Type Checker ---------------- */

static Type *check_expr(Checker *c, Expr *e, Type *expected) {
    return check_expr_ctx(c, e, expected, true);
}

static Type *check_expr_ctx(Checker *c, Expr *e, Type *expected, bool consume) {
    Type *res = &g_ty_void;
    switch (e->kind) {
        case EXPR_INT:
            res = (expected && ty_is_int(expected)) ? expected : &g_ty_i64;
            break;
        case EXPR_FLOAT:
            res = (expected && ty_is_float(expected)) ? expected : &g_ty_f64;
            break;
        case EXPR_BOOL:
            res = &g_ty_bool;
            break;
        case EXPR_STR:
            res = make_ptr_type(&g_ty_u8);
            break;
        case EXPR_NULL:
            if (expected && (expected->kind == TY_PTR || expected->kind == TY_FN)) res = expected;
            else res = &g_ty_null;
            break;
        case EXPR_IDENT: {
            bool is_cap = false;
            CaptureVar *cv = NULL;
            VarSym *v = resolve_or_capture(c, e->str_val, e->span, consume, e, &is_cap, &cv);
            if (v) {
                if (v->is_owned) {
                    if (v->own_state == OWN_MOVED) {
                        nx_fatal(c->file, e->span, "use of moved value '%s' (moved at line %d)",
                                 v->name, v->moved_span.line);
                    }
                    if (v->own_state == OWN_MAYBE_MOVED) {
                        nx_fatal(c->file, e->span, "use of possibly moved value '%s' (moved at line %d)",
                                 v->name, v->moved_span.line);
                    }
                    if (consume) {
                        check_var_not_borrowed(c, v->name, e->span, "move");
                        record_var_move(v, e, e->span);
                    }
                }
                if (v->borrow_is_ref) {
                    e->borrow_is_ref = true;
                    e->borrow_is_mut = v->borrow_is_mut;
                    e->borrow_depth = v->borrow_depth;
                    e->borrow_root = v->borrow_root;
                }
                res = v->type;
                break;
            }
            if (is_cap && cv) {
                size_t cidx = (size_t)(cv - c->captures);
                if (type_is_owned(cv->type)) {
                    CapOwnState *cs = &c->cap_states[cidx];
                    if (cs->own_state == OWN_MOVED) {
                        nx_fatal(c->file, e->span, "use of moved value '%s' (moved at line %d)",
                                 cv->name, cs->moved_span.line);
                    }
                    if (cs->own_state == OWN_MAYBE_MOVED) {
                        nx_fatal(c->file, e->span, "use of possibly moved value '%s' (moved at line %d)",
                                 cv->name, cs->moved_span.line);
                    }
                    if (consume) {
                        cs->own_state = OWN_MOVED;
                        cs->moved_span = e->span;
                    }
                }
                res = cv->type;
                break;
            }
            ConstSym *cs = find_or_eval_const(c, e->str_val);
            if (cs) {
                if (ty_is_int(cs->type)) {
                    e->kind = EXPR_INT; e->int_val = cs->iv;
                } else if (ty_is_float(cs->type)) {
                    e->kind = EXPR_FLOAT; e->float_val = cs->fv;
                } else if (cs->type->kind == TY_BOOL) {
                    e->kind = EXPR_BOOL; e->bool_val = cs->bv;
                }
                res = cs->type;
                break;
            }
            GlobalSym *gs = find_global(c, e->str_val);
            if (gs) {
                if (c->in_const_fn || c->in_comptime) {
                    nx_fatal(c->file, e->span, "cannot access runtime global '%s' in const/comptime context", gs->name);
                }
                res = gs->type; break;
            }
            FnSym *fs = find_fn(c, e->str_val);
            if (fs && !fs->is_variadic) {
                res = make_fn_type(fs->param_types, fs->param_count, fs->ret_type);
                break;
            }
            nx_fatal(c->file, e->span, "undefined variable '%s'", e->str_val);
            break;
        }
        case EXPR_LAMBDA: {
            FnDecl *fd = e->lambda_fn;
            if (fd && fd->name && strncmp(fd->name, "__nx_clos_", 10) == 0 && e->type) {
                res = e->type;
                break;
            }
            Type *exp_fn = (expected && (expected->kind == TY_FN || expected->is_closure)) ? expected : NULL;
            Type **ptypes = fd->param_count ? (Type **)nx_alloc(fd->param_count * sizeof(Type *)) : NULL;
            for (size_t i = 0; i < fd->param_count; i++) {
                if (fd->params[i].type) {
                    ptypes[i] = resolve_type(c, fd->params[i].type, true);
                } else if (exp_fn && i < exp_fn->param_count) {
                    ptypes[i] = exp_fn->param_types[i];
                    fd->params[i].type = type_to_typenode(ptypes[i], fd->params[i].span);
                } else {
                    nx_fatal(c->file, fd->params[i].span,
                             "cannot infer type of lambda parameter '%s'; add ': Type'", fd->params[i].name);
                }
                if (ptypes[i]->kind == TY_VOID) {
                    nx_fatal(c->file, fd->params[i].span, "lambda parameter '%s' cannot have type void", fd->params[i].name);
                }
                fd->params[i].resolved_type = ptypes[i];
            }

            bool infer_ret = (fd->ret_type == NULL && fd->lambda_expr_body);
            Type *ret = NULL;
            if (fd->ret_type) ret = resolve_type(c, fd->ret_type, true);
            else if (!infer_ret) ret = &g_ty_void;
            else ret = (exp_fn && exp_fn->inner) ? exp_fn->inner : &g_ty_void;

            size_t fn_idx = c->sh->sr.fn_count;
            c->sh->sr.fns = (FnSym *)nx_realloc(c->sh->sr.fns, (c->sh->sr.fn_count + 1) * sizeof(FnSym));
            c->sh->sr.fns[fn_idx] = (FnSym){
                .name = nx_strdup(fd->name),
                .param_types = ptypes,
                .param_count = fd->param_count,
                .ret_type = ret,
                .is_variadic = false,
                .is_extern = false,
                .extern_abi = NULL,
                .decl = fd
            };
            c->sh->sr.fn_count++;

            Checker lc = {0};
            lc.file = c->file;
            lc.sh = c->sh;
            lc.parent = c;
            lc.cur_fn_idx = fn_idx;
            lc.has_cur_fn = true;
            lc.unsafe_depth = c->unsafe_depth;

            push_scope(&lc);
            for (size_t i = 0; i < fd->param_count; i++) {
                define_var(&lc, fd->params[i].name, ptypes[i], false, fd->params[i].span);
            }

            if (infer_ret && fd->body && fd->body->stmt_count == 1 && fd->body->stmts[0]->kind == STMT_RETURN) {
                Expr *body_e = fd->body->stmts[0]->expr;
                Type *exp_r = (exp_fn && exp_fn->inner && exp_fn->inner->kind != TY_VOID) ? exp_fn->inner : NULL;
                ret = check_expr(&lc, body_e, exp_r);
                c->sh->sr.fns[fn_idx].ret_type = ret;
                if (ret->kind == TY_VOID) {
                    fd->body->stmts[0]->kind = STMT_EXPR;
                }
            } else {
                check_stmt(&lc, fd->body);
            }
            inject_param_raii_drops(&lc, fd->body, fd->param_count);
            pop_scope(&lc);
            free(lc.vars);
            free(lc.cap_states);
            free(lc.borrows);

            fd->resolved_ret = ret;
            bool force_closure = (expected && expected->is_closure);

            if (lc.capture_count == 0 && !force_closure) {
                e->kind = EXPR_IDENT;
                e->str_val = nx_strdup(fd->name);
                e->lambda_fn = NULL;
                res = make_fn_type(ptypes, fd->param_count, ret);
            } else {
                Type *clos_ty = get_or_make_closure_type(c, ptypes, fd->param_count, ret);
                Type *env_st = NULL;
                if (lc.capture_count > 0) {
                    char ename[64];
                    snprintf(ename, sizeof(ename), "__NxEnv_%zu", c->sh->env_seq++);
                    Decl *ed = (Decl *)nx_alloc(sizeof(Decl));
                    ed->kind = DECL_STRUCT; ed->span = e->span; ed->file = c->file; ed->name = nx_strdup(ename);
                    ed->field_count = lc.capture_count;
                    ed->fields = (FieldDecl *)nx_alloc(lc.capture_count * sizeof(FieldDecl));
                    for (size_t k = 0; k < lc.capture_count; k++) {
                        ed->fields[k] = (FieldDecl){
                            nx_strdup(lc.captures[k].name),
                            type_to_typenode(lc.captures[k].type, e->span),
                            e->span,
                            lc.captures[k].type
                        };
                    }
                    env_st = (Type *)nx_alloc(sizeof(Type));
                    env_st->kind = TY_STRUCT; env_st->name = nx_strdup(ename); env_st->struct_decl = ed;
                    c->sh->sr.structs = (Type **)nx_realloc(c->sh->sr.structs, (c->sh->sr.struct_count + 1) * sizeof(Type *));
                    c->sh->sr.structs[c->sh->sr.struct_count++] = env_st;
                    compute_struct_layout(c, env_st);
                    if (env_st->size > 128) {
                        nx_fatal(c->file, e->span, "closure captures exceed 128-byte inline limit (%zu bytes)", env_st->size);
                    }
                }

                char cname[64];
                snprintf(cname, sizeof(cname), "__nx_clos_%zu", c->sh->closure_seq++);
                free(fd->name);
                fd->name = nx_strdup(cname);

                /* Prepend hidden __nx_env: ptr<u8> parameter */
                Type *env_ptr_ty = make_ptr_type(&g_ty_u8);
                size_t new_pc = fd->param_count + 1;
                FieldDecl *new_params = (FieldDecl *)nx_alloc(new_pc * sizeof(FieldDecl));
                Type **new_ptypes = (Type **)nx_alloc(new_pc * sizeof(Type *));
                new_params[0] = (FieldDecl){ nx_strdup("__nx_env"), type_to_typenode(env_ptr_ty, e->span), e->span, env_ptr_ty };
                new_ptypes[0] = env_ptr_ty;
                for (size_t i = 0; i < fd->param_count; i++) {
                    new_params[i + 1] = fd->params[i];
                    new_ptypes[i + 1] = ptypes[i];
                }
                free(fd->params);
                fd->params = new_params;
                fd->param_count = new_pc;
                fd->captures = lc.captures;
                fd->capture_count = lc.capture_count;
                fd->closure_env_type = env_st;

                free(c->sh->sr.fns[fn_idx].name);
                free(c->sh->sr.fns[fn_idx].param_types);
                c->sh->sr.fns[fn_idx].name = nx_strdup(cname);
                c->sh->sr.fns[fn_idx].param_types = new_ptypes;
                c->sh->sr.fns[fn_idx].param_count = new_pc;

                e->captures = lc.captures;
                e->capture_count = lc.capture_count;
                for (size_t k = 0; k < lc.capture_count; k++) {
                    VarSym *ov = find_var(c, lc.captures[k].name);
                    if (ov && ov->is_owned) {
                        ov->cap_move_sites = (CaptureVar **)nx_realloc(
                            ov->cap_move_sites, (ov->cap_move_site_count + 1) * sizeof(CaptureVar *));
                        ov->cap_move_sites[ov->cap_move_site_count++] = &e->captures[k];
                    }
                    if (ov && ov->borrow_is_ref && ov->borrow_depth > e->borrow_depth) {
                        e->borrow_is_ref = true;
                        e->borrow_depth = ov->borrow_depth;
                        e->borrow_root = ov->borrow_root;
                    }
                }
                e->closure_env_type = env_st;
                e->lambda_callee = nx_strdup(cname);
                res = clos_ty;
            }
            break;
        }
        case EXPR_FN_TO_CLOSURE:
            res = e->type;
            break;
        case EXPR_UNARY: {
            if (e->op == TOK_MINUS) {
                Type *op_ty = check_expr(c, e->lhs, expected);
                if (!ty_is_signed(op_ty) && !ty_is_float(op_ty) && !op_ty->is_simd) {
                    char tb[128]; ty_format(op_ty, tb, sizeof(tb));
                    nx_fatal(c->file, e->span, "cannot apply unary '-' to type '%s'", tb);
                }
                res = op_ty;
            } else if (e->op == TOK_BANG) {
                Type *op_ty = check_expr(c, e->lhs, &g_ty_bool);
                expect_type_match(c, &g_ty_bool, op_ty, e->span, "logical '!'");
                res = &g_ty_bool;
            } else if (e->op == TOK_TILDE) {
                Type *op_ty = check_expr(c, e->lhs, expected);
                if (!ty_is_int(op_ty)) {
                    char tb[128]; ty_format(op_ty, tb, sizeof(tb));
                    nx_fatal(c->file, e->span, "bitwise '~' requires integer type, got '%s'", tb);
                }
                res = op_ty;
            } else if (e->op == TOK_AMP) {
                if (e->lhs->kind != EXPR_IDENT && e->lhs->kind != EXPR_FIELD &&
                    e->lhs->kind != EXPR_INDEX && !(e->lhs->kind == EXPR_UNARY && e->lhs->op == TOK_STAR)) {
                    nx_fatal(c->file, e->span, "cannot take address of non-lvalue expression");
                }
                Type *inner = check_expr_ctx(c, e->lhs, NULL, false);
                bool want_mut = e->bool_val;
                if (want_mut) check_lvalue_mut(c, e->lhs, e->span);

                /* Resolve root borrowed variable and region depth */
                int orig_depth = 0;
                char *orig_root = NULL;
                Expr *cur_l = e->lhs;
                while (cur_l && (cur_l->kind == EXPR_FIELD || cur_l->kind == EXPR_INDEX ||
                                 (cur_l->kind == EXPR_UNARY && cur_l->op == TOK_STAR))) {
                    cur_l = cur_l->lhs;
                }
                if (cur_l && cur_l->kind == EXPR_IDENT) {
                    VarSym *rv = find_var(c, cur_l->str_val);
                    if (rv) {
                        if (rv->type->kind == TY_PTR && rv->type->is_ref) {
                            orig_depth = rv->borrow_depth;
                            orig_root = rv->borrow_root;
                        } else {
                            orig_depth = rv->scope_depth;
                            orig_root = rv->name;
                        }
                    }
                }

                if (expected && expected->kind == TY_PTR && !expected->is_ref) {
                    res = make_ptr_type(inner);
                } else {
                    res = make_ref_type(inner, want_mut);
                    e->borrow_is_ref = true;
                    e->borrow_is_mut = want_mut;
                    e->borrow_depth = orig_depth;
                    e->borrow_root = orig_root;
                    if (orig_root) check_borrow_conflict(c, orig_root, want_mut, e->span);
                }
            } else if (e->op == TOK_STAR) {
                Type *pt = check_expr(c, e->lhs, NULL);
                if (pt->kind != TY_PTR || pt->inner->kind == TY_VOID) {
                    char tb[128]; ty_format(pt, tb, sizeof(tb));
                    nx_fatal(c->file, e->span, "cannot dereference type '%s'", tb);
                }
                if (!pt->is_ref && c->unsafe_depth == 0) {
                    nx_fatal(c->file, e->span, "dereferencing raw pointer requires an 'unsafe' block");
                }
                res = pt->inner;
            } else {
                nx_fatal(c->file, e->span, "unsupported unary operator");
            }
            break;
        }
        case EXPR_BINARY: {
            if (e->op == TOK_AND || e->op == TOK_OR) {
                Type *lt = check_expr(c, e->lhs, &g_ty_bool);
                Type *rt = check_expr(c, e->rhs, &g_ty_bool);
                expect_type_match(c, &g_ty_bool, lt, e->lhs->span, "logical operator");
                expect_type_match(c, &g_ty_bool, rt, e->rhs->span, "logical operator");
                res = &g_ty_bool;
                break;
            }

            Type *lt = NULL, *rt = NULL;
            bool l_lit = is_literal_expr(e->lhs);
            bool r_lit = is_literal_expr(e->rhs);
            bool arith = (e->op == TOK_PLUS || e->op == TOK_MINUS || e->op == TOK_STAR ||
                          e->op == TOK_SLASH || e->op == TOK_PERCENT || e->op == TOK_AMP ||
                          e->op == TOK_PIPE || e->op == TOK_CARET || e->op == TOK_SHL || e->op == TOK_SHR);

            if (l_lit && !r_lit) {
                rt = check_expr(c, e->rhs, arith ? expected : NULL);
                lt = check_expr(c, e->lhs, rt);
            } else {
                lt = check_expr(c, e->lhs, arith ? expected : NULL);
                if (lt->kind == TY_STRUCT && !lt->is_closure && !lt->is_str && !lt->is_simd) {
                    const char *opm = NULL;
                    bool negate_eq = false;
                    switch (e->op) {
                        case TOK_PLUS:  opm = "op_add"; break;
                        case TOK_MINUS: opm = "op_sub"; break;
                        case TOK_STAR:  opm = "op_mul"; break;
                        case TOK_SLASH: opm = "op_div"; break;
                        case TOK_EQ:    opm = "op_eq";  break;
                        case TOK_NEQ:   opm = "op_neq"; break;
                        case TOK_LT:    opm = "op_lt";  break;
                        case TOK_LTE:   opm = "op_lte"; break;
                        case TOK_GT:    opm = "op_gt";  break;
                        case TOK_GTE:   opm = "op_gte"; break;
                        default: break;
                    }
                    if (opm) {
                        char om[256];
                        snprintf(om, sizeof(om), "%.180s__%.60s", lt->name, opm);
                        FnSym *ofs = find_fn(c, om);
                        if (!ofs && e->op == TOK_NEQ) {
                            snprintf(om, sizeof(om), "%.180s__op_eq", lt->name);
                            ofs = find_fn(c, om);
                            if (ofs) negate_eq = true;
                        }
                        if (ofs && ofs->param_count == 2 && ty_equal(ofs->param_types[0], lt)) {
                            rt = check_expr(c, e->rhs, ofs->param_types[1]);
                            expect_type_match(c, ofs->param_types[1], rt, e->rhs->span, om);
                            Expr *callee = (Expr *)nx_alloc(sizeof(Expr));
                            callee->kind = EXPR_IDENT;
                            callee->span = e->span;
                            callee->str_val = nx_strdup(om);
                            callee->type = make_fn_type(ofs->param_types, ofs->param_count, ofs->ret_type);
                            Expr *call = (Expr *)nx_alloc(sizeof(Expr));
                            call->kind = EXPR_CALL;
                            call->span = e->span;
                            call->lhs = callee;
                            call->args = (Expr **)nx_alloc(2 * sizeof(Expr *));
                            call->args[0] = e->lhs;
                            call->args[1] = e->rhs;
                            call->arg_count = 2;
                            call->type = ofs->ret_type;
                            if (negate_eq) {
                                e->kind = EXPR_UNARY;
                                e->op = TOK_BANG;
                                e->lhs = call;
                                e->rhs = NULL;
                                res = &g_ty_bool;
                            } else {
                                *e = *call;
                                free(call);
                                res = ofs->ret_type;
                            }
                            break;
                        }
                    }
                }
                rt = check_expr(c, e->rhs, lt);
            }

            if (lt->is_str || rt->is_str ||
                (e->op == TOK_PLUS && expected && expected->is_str &&
                 e->lhs->kind == EXPR_STR && e->rhs->kind == EXPR_STR)) {
                Type *st_str = lt->is_str ? lt : (rt->is_str ? rt : expected);
                lt = coerce_to_expected(c, e->lhs, st_str, lt);
                rt = coerce_to_expected(c, e->rhs, st_str, rt);
                expect_type_match(c, st_str, lt, e->lhs->span, "string operation");
                expect_type_match(c, st_str, rt, e->rhs->span, "string operation");
                Expr *sa[2] = { e->lhs, e->rhs };
                if (e->op == TOK_PLUS) {
                    rewrite_expr_to_call(c, e, "str__concat", sa, 2);
                    res = st_str;
                } else if (e->op == TOK_EQ) {
                    rewrite_expr_to_call(c, e, "str__eq", sa, 2);
                    res = &g_ty_bool;
                } else if (e->op == TOK_NEQ) {
                    rewrite_expr_to_call(c, e, "str__neq", sa, 2);
                    res = &g_ty_bool;
                } else if (e->op == TOK_LT || e->op == TOK_LTE || e->op == TOK_GT || e->op == TOK_GTE) {
                    TokKind op = e->op;
                    Span sp = e->span;
                    Expr *cmp_call = (Expr *)nx_alloc(sizeof(Expr));
                    cmp_call->span = sp;
                    rewrite_expr_to_call(c, cmp_call, "str__cmp", sa, 2);
                    Expr *zero = (Expr *)nx_alloc(sizeof(Expr));
                    zero->kind = EXPR_INT; zero->span = sp; zero->int_val = 0; zero->type = cmp_call->type;
                    memset(e, 0, sizeof(Expr));
                    e->kind = EXPR_BINARY; e->span = sp; e->op = op; e->lhs = cmp_call; e->rhs = zero;
                    res = &g_ty_bool;
                } else {
                    nx_fatal(c->file, e->span, "operator '%s' not supported for type 'str'", tok_kind_name(e->op));
                }
                break;
            }

            if (lt->is_simd || rt->is_simd) {
                expect_type_match(c, lt, rt, e->span, "SIMD vector operation");
                bool is_flt_vec = (lt->inner && ty_is_float(lt->inner));
                bool ok_op = (e->op == TOK_PLUS || e->op == TOK_MINUS || e->op == TOK_STAR ||
                              e->op == TOK_EQ || e->op == TOK_NEQ);
                if (is_flt_vec && e->op == TOK_SLASH) ok_op = true;
                if (!is_flt_vec && (e->op == TOK_AMP || e->op == TOK_PIPE ||
                                    e->op == TOK_CARET || e->op == TOK_SHL || e->op == TOK_SHR)) {
                    ok_op = true;
                }
                if (!ok_op) {
                    char tb[128]; ty_format(lt, tb, sizeof(tb));
                    nx_fatal(c->file, e->span, "operator '%s' not supported for SIMD vector '%s'",
                             tok_kind_name(e->op), tb);
                }
                res = (e->op == TOK_EQ || e->op == TOK_NEQ) ? &g_ty_bool : lt;
                break;
            }

            if (e->op == TOK_EQ || e->op == TOK_NEQ) {
                if (((lt->kind == TY_PTR || lt->kind == TY_FN) && rt->kind == TY_NULL) ||
                    (lt->kind == TY_NULL && (rt->kind == TY_PTR || rt->kind == TY_FN))) {
                    res = &g_ty_bool;
                } else {
                    expect_type_match(c, lt, rt, e->span, "equality comparison");
                    if (lt->kind == TY_STRUCT || lt->kind == TY_ARRAY || lt->kind == TY_SLICE || lt->kind == TY_VOID) {
                        char tb[128]; ty_format(lt, tb, sizeof(tb));
                        nx_fatal(c->file, e->span, "cannot compare type '%s' with '%s'", tb, tok_kind_name(e->op));
                    }
                    res = &g_ty_bool;
                }
            } else if (e->op == TOK_LT || e->op == TOK_LTE || e->op == TOK_GT || e->op == TOK_GTE) {
                expect_type_match(c, lt, rt, e->span, "comparison");
                if (!ty_is_num(lt)) {
                    char tb[128]; ty_format(lt, tb, sizeof(tb));
                    nx_fatal(c->file, e->span, "ordered comparison requires numeric type, got '%s'", tb);
                }
                res = &g_ty_bool;
            } else if (e->op == TOK_PLUS || e->op == TOK_MINUS || e->op == TOK_STAR || e->op == TOK_SLASH) {
                expect_type_match(c, lt, rt, e->span, "arithmetic");
                if (!ty_is_num(lt)) {
                    char tb[128]; ty_format(lt, tb, sizeof(tb));
                    nx_fatal(c->file, e->span, "arithmetic operator '%s' requires numeric type, got '%s'",
                             tok_kind_name(e->op), tb);
                }
                res = lt;
            } else if (e->op == TOK_PERCENT || e->op == TOK_AMP || e->op == TOK_PIPE ||
                       e->op == TOK_CARET || e->op == TOK_SHL || e->op == TOK_SHR) {
                expect_type_match(c, lt, rt, e->span, "integer operation");
                if (!ty_is_int(lt)) {
                    char tb[128]; ty_format(lt, tb, sizeof(tb));
                    nx_fatal(c->file, e->span, "operator '%s' requires integer type, got '%s'",
                             tok_kind_name(e->op), tb);
                }
                res = lt;
            } else {
                nx_fatal(c->file, e->span, "unsupported binary operator '%s'", tok_kind_name(e->op));
            }
            break;
        }
        case EXPR_CAST: {
            Type *dst = resolve_type(c, e->cast_type, true);
            Type *src = check_expr(c, e->lhs, dst);
            if (dst->is_dyn) {
                bool dyn_compat = (src->is_dyn && src->dyn_trait && dst->dyn_trait &&
                                   strcmp(src->dyn_trait, dst->dyn_trait) == 0 &&
                                   (!dst->is_ref || (src->is_ref && (!dst->is_mut_ref || src->is_mut_ref)))) ||
                                  (src->kind == TY_PTR && src->inner && src->inner->kind == TY_STRUCT && !src->inner->is_dyn);
                if (!dyn_compat) {
                    char sb[128], db[128];
                    ty_format(src, sb, sizeof(sb)); ty_format(dst, db, sizeof(db));
                    nx_fatal(c->file, e->span, "invalid cast from '%s' to '%s'", sb, db);
                }
                Expr *inner = e->lhs;
                *e = *inner;
                res = coerce_to_expected(c, e, dst, src);
                break;
            }
            if (dst->is_str) {
                if (src->is_str) {
                    Expr *inner = e->lhs;
                    *e = *inner;
                    res = dst;
                    break;
                }
                if (e->lhs->kind == EXPR_STR) {
                    Expr *inner = e->lhs;
                    (void)coerce_to_expected(c, inner, dst, src);
                    *e = *inner;
                    res = dst;
                    break;
                }
                if (src->kind == TY_PTR && src->inner && src->inner->kind == TY_U8) {
                    if (c->unsafe_depth == 0) {
                        nx_fatal(c->file, e->span, "casting raw 'ptr<u8>' to 'str' requires an 'unsafe' block");
                    }
                    Expr *sa[1] = { e->lhs };
                    rewrite_expr_to_call(c, e, "str__from_cstr", sa, 1);
                    res = dst;
                    break;
                }
            }
            if (src->is_str && dst->kind == TY_PTR && dst->inner && dst->inner->kind == TY_U8) {
                if (c->unsafe_depth == 0) {
                    nx_fatal(c->file, e->span, "casting 'str' to raw 'ptr<u8>' requires an 'unsafe' block");
                }
                Expr *lhs = e->lhs;
                Span sp = e->span;
                memset(e, 0, sizeof(Expr));
                e->kind = EXPR_FIELD; e->span = sp; e->lhs = lhs; e->str_val = nx_strdup("ptr"); e->type = dst;
                res = dst;
                break;
            }
            bool ok = false;
            if (ty_equal(src, dst)) ok = true;
            else if (ty_is_num(src) && ty_is_num(dst)) ok = true;
            else if (src->kind == TY_BOOL && ty_is_int(dst)) ok = true;
            else if ((src->kind == TY_PTR || src->kind == TY_FN) && (dst->kind == TY_PTR || dst->kind == TY_FN)) {
                if (c->unsafe_depth == 0) nx_fatal(c->file, e->span, "pointer/function cast requires an 'unsafe' block");
                ok = true;
            } else if (((src->kind == TY_PTR || src->kind == TY_FN) && ty_is_int(dst)) ||
                       (ty_is_int(src) && (dst->kind == TY_PTR || dst->kind == TY_FN))) {
                if (c->unsafe_depth == 0) nx_fatal(c->file, e->span, "pointer-integer cast requires an 'unsafe' block");
                ok = true;
            }
            if (!ok) {
                char sb[128], db[128];
                ty_format(src, sb, sizeof(sb));
                ty_format(dst, db, sizeof(db));
                nx_fatal(c->file, e->span, "invalid cast from '%s' to '%s'", sb, db);
            }
            res = dst;
            break;
        }
        case EXPR_CALL: {
            FnSym *fn = NULL;
            if (e->lhs->kind == EXPR_IDENT && !find_var(c, e->lhs->str_val) && !find_capture(c, e->lhs->str_val)) {
                if (strcmp(e->lhs->str_val, "yield_now") == 0 && !find_fn(c, "yield_now")) {
                    (void)ensure_yield_now_fn(c, e->span);
                }
                if (strcmp(e->lhs->str_val, "block_on") == 0 && !find_fn(c, "block_on")) {
                    if (e->arg_count != 1) {
                        nx_fatal(c->file, e->span, "block_on() expects 1 argument, got %zu", e->arg_count);
                    }
                    Type *ft = check_expr_ctx(c, e->args[0], NULL, true);
                    if (!ft || !ft->is_future) {
                        char tb[128]; ty_format(ft, tb, sizeof(tb));
                        nx_fatal(c->file, e->args[0]->span, "block_on() expects Future<T>, got '%s'", tb);
                    }
                    const char *bn = ensure_block_on_fn(c, ft, e->span);
                    free(e->lhs->str_val);
                    e->lhs->str_val = nx_strdup(bn);
                    FnSym *bfn = find_fn(c, bn);
                    res = bfn->ret_type;
                    check_call_borrows(c, e, res);
                    break;
                }
                fn = find_fn(c, e->lhs->str_val);
                if (!fn && nx_mono_has_fn_template(c->sh->mod, e->lhs->str_val)) {
                    /* Generic Function Type Inference at call site */
                    Decl *tmpl = nx_mono_find_fn_template(c->sh->mod, e->lhs->str_val);
                    size_t tp_cnt = tmpl->fn.type_param_count;
                    if (e->arg_count != tmpl->fn.param_count) {
                        nx_fatal(c->file, e->span, "generic function '%s' expects %zu args, got %zu",
                                 e->lhs->str_val, tmpl->fn.param_count, e->arg_count);
                    }
                    Type **solved = (Type **)nx_alloc(tp_cnt * sizeof(Type *));
                    bool *checked = e->arg_count ? (bool *)nx_alloc(e->arg_count * sizeof(bool)) : NULL;

                    /* Pass A: non-literal args first */
                    for (size_t i = 0; i < e->arg_count; i++) {
                        if (!is_literal_expr(e->args[i])) {
                            Type *at = check_expr(c, e->args[i], NULL);
                            checked[i] = true;
                            if (!unify_type_node(tmpl->fn.params[i].type, at, tmpl->fn.type_params, tp_cnt, solved)) {
                                nx_fatal(c->file, e->args[i]->span, "conflicting inferred type arguments for '%s'", e->lhs->str_val);
                            }
                        }
                    }
                    /* Pass B: literal args using solved hints */
                    for (size_t i = 0; i < e->arg_count; i++) {
                        if (!checked[i]) {
                            Type *hint = resolve_partial_subst(c, tmpl->fn.params[i].type, tmpl->fn.type_params, solved, tp_cnt);
                            Type *at = check_expr(c, e->args[i], hint);
                            checked[i] = true;
                            if (!unify_type_node(tmpl->fn.params[i].type, at, tmpl->fn.type_params, tp_cnt, solved)) {
                                nx_fatal(c->file, e->args[i]->span, "conflicting inferred type arguments for '%s'", e->lhs->str_val);
                            }
                        }
                    }
                    free(checked);

                    TypeNode **targs = (TypeNode **)nx_alloc(tp_cnt * sizeof(TypeNode *));
                    for (size_t k = 0; k < tp_cnt; k++) {
                        if (!solved[k]) {
                            nx_fatal(c->file, e->span, "cannot infer generic type parameter '%s' in call to '%s'",
                                     tmpl->fn.type_params[k], e->lhs->str_val);
                        }
                        if (tmpl->fn.type_bounds && tmpl->fn.type_bounds[k]) {
                            if (!has_trait_impl(c, solved[k], tmpl->fn.type_bounds[k])) {
                                char tb[128]; ty_format(solved[k], tb, sizeof(tb));
                                nx_fatal(c->file, e->span, "type '%s' does not implement trait '%s' required by '%s'",
                                         tb, tmpl->fn.type_bounds[k], e->lhs->str_val);
                            }
                        }
                        targs[k] = type_to_typenode(solved[k], e->span);
                    }

                    Decl **extra = NULL; size_t extra_cnt = 0;
                    Decl *inst = nx_mono_instantiate_fn_runtime(c->sh->mod, e->lhs->str_val, targs, tp_cnt, e->span, &extra, &extra_cnt);
                    if (extra_cnt > 0) register_runtime_decls(c, extra, extra_cnt);

                    /* Compute mangled name and rewrite callee */
                    char mangled[256];
                    if (inst) snprintf(mangled, sizeof(mangled), "%s", inst->fn.name);
                    else nx_mono_mangle_name(e->lhs->str_val, targs, tp_cnt, mangled, sizeof(mangled));
                    free(solved);
                    free(targs);

                    fn = find_fn(c, mangled);
                    if (!fn) nx_fatal(c->file, e->span, "failed instantiating generic function '%s'", e->lhs->str_val);
                    size_t fn_idx = (size_t)(fn - c->sh->sr.fns);
                    free(e->lhs->str_val);
                    e->lhs->str_val = nx_strdup(mangled);
                    for (size_t i = 0; i < e->arg_count; i++) {
                        Type *pt = c->sh->sr.fns[fn_idx].param_types[i];
                        e->args[i]->type = coerce_to_expected(c, e->args[i], pt, e->args[i]->type);
                        expect_type_match(c, pt, e->args[i]->type, e->args[i]->span, c->sh->sr.fns[fn_idx].name);
                    }
                    res = c->sh->sr.fns[fn_idx].ret_type;
                    break;
                }
            }
            /* Callable Structs / Stateful Functors: obj(args...) -> StructName__op_call(obj, args...) */
            if (!fn && e->lhs->kind == EXPR_IDENT && (find_var(c, e->lhs->str_val) || find_capture(c, e->lhs->str_val))) {
                Type *ct = check_expr_ctx(c, e->lhs, NULL, false);
                Type *base_ct = (ct->kind == TY_PTR && ct->inner->kind == TY_STRUCT) ? ct->inner : ct;
                if (base_ct->kind == TY_STRUCT && !base_ct->is_closure) {
                    char cm[256];
                    snprintf(cm, sizeof(cm), "%.180s__op_call", base_ct->name);
                    FnSym *cfn = find_fn(c, cm);
                    if (cfn) {
                        size_t cfn_idx = (size_t)(cfn - c->sh->sr.fns);
                        if (cfn->param_count == 0 || e->arg_count + 1 != cfn->param_count) {
                            nx_fatal(c->file, e->span, "callable '%s.op_call' expects %zu args, got %zu",
                                     base_ct->name, cfn->param_count > 0 ? cfn->param_count - 1 : 0, e->arg_count);
                        }
                        Expr *recv = e->lhs;
                        Type *r_exp = cfn->param_types[0];
                        if (r_exp->kind == TY_PTR && ct->kind == TY_STRUCT) {
                            expect_type_match(c, r_exp->inner, ct, recv->span, cfn->name);
                            check_lvalue_mut(c, recv, e->span);
                            Expr *addr = (Expr *)nx_alloc(sizeof(Expr));
                            addr->kind = EXPR_UNARY; addr->span = recv->span;
                            addr->op = TOK_AMP; addr->lhs = recv; addr->type = r_exp;
                            recv = addr;
                        } else if (r_exp->kind == TY_STRUCT && ct->kind == TY_PTR) {
                            expect_type_match(c, r_exp, ct->inner, recv->span, cfn->name);
                            Expr *deref = (Expr *)nx_alloc(sizeof(Expr));
                            deref->kind = EXPR_UNARY; deref->span = recv->span;
                            deref->op = TOK_STAR; deref->lhs = recv; deref->type = r_exp;
                            recv = deref;
                        } else {
                            expect_type_match(c, r_exp, ct, recv->span, cfn->name);
                        }
                        Expr **nargs = (Expr **)nx_alloc((e->arg_count + 1) * sizeof(Expr *));
                        nargs[0] = recv;
                        for (size_t i = 0; i < e->arg_count; i++) {
                            Type *exp_p = c->sh->sr.fns[cfn_idx].param_types[i + 1];
                            Type *at = check_expr(c, e->args[i], exp_p);
                            at = coerce_to_expected(c, e->args[i], exp_p, at);
                            expect_type_match(c, exp_p, at, e->args[i]->span, c->sh->sr.fns[cfn_idx].name);
                            nargs[i + 1] = e->args[i];
                        }
                        free(e->args);
                        e->args = nargs;
                        e->arg_count += 1;
                        Expr *callee = (Expr *)nx_alloc(sizeof(Expr));
                        callee->kind = EXPR_IDENT; callee->span = e->span;
                        callee->str_val = nx_strdup(cm);
                        FnSym *cfn_now = &c->sh->sr.fns[cfn_idx];
                        callee->type = make_fn_type(cfn_now->param_types, cfn_now->param_count, cfn_now->ret_type);
                        e->lhs = callee;
                        res = cfn_now->ret_type;
                        break;
                    }
                }
            }
            if (fn) {
                size_t fn_idx = (size_t)(fn - c->sh->sr.fns);
                if (fn->is_extern && c->unsafe_depth == 0) {
                    nx_fatal(c->file, e->span,
                             "calling extern function '%s' requires an 'unsafe' block", fn->name);
                }
                if ((c->in_const_fn || c->in_comptime) && !fn->is_const) {
                    nx_fatal(c->file, e->span, "cannot call non-const function '%s' in const/comptime context", fn->name);
                }
                if (fn->is_variadic) {
                    if (e->arg_count < fn->param_count) {
                        nx_fatal(c->file, e->span, "function '%s' expects at least %zu args, got %zu",
                                 fn->name, fn->param_count, e->arg_count);
                    }
                } else if (e->arg_count != fn->param_count) {
                    nx_fatal(c->file, e->span, "function '%s' expects %zu args, got %zu",
                             fn->name, fn->param_count, e->arg_count);
                }
                for (size_t i = 0; i < e->arg_count; i++) {
                    if (i < c->sh->sr.fns[fn_idx].param_count) {
                        Type *exp_p = c->sh->sr.fns[fn_idx].param_types[i];
                        Type *at = check_expr(c, e->args[i], exp_p);
                        at = coerce_to_expected(c, e->args[i], exp_p, at);
                        expect_type_match(c, exp_p, at, e->args[i]->span, c->sh->sr.fns[fn_idx].name);
                    } else {
                        (void)check_expr(c, e->args[i], NULL);
                    }
                }
                res = c->sh->sr.fns[fn_idx].ret_type;
            } else if (e->lhs->kind == EXPR_FIELD) {
                Expr *fe = e->lhs;
                Type *obj_ty = check_expr_ctx(c, fe->lhs, NULL, false);
                if (obj_ty->is_dyn) {
                    Decl *tr = find_trait_decl(c, obj_ty->dyn_trait);
                    const FnDecl *req = NULL;
                    if (tr) {
                        for (size_t m = 0; m < tr->method_count; m++) {
                            if (strcmp(tr->methods[m].name, fe->str_val) == 0) { req = &tr->methods[m]; break; }
                        }
                    }
                    if (!req) {
                        nx_fatal(c->file, e->span, "trait '%s' has no method '%s'", obj_ty->dyn_trait, fe->str_val);
                    }
                    bool m_mut = dyn_method_is_mut(req);
                    if (m_mut) {
                        if (obj_ty->is_ref && !obj_ty->is_mut_ref) {
                            nx_fatal(c->file, e->span, "cannot call mutating method '%s' through immutable reference '&dyn %s'",
                                     fe->str_val, obj_ty->dyn_trait);
                        }
                        if (!obj_ty->is_ref && c->unsafe_depth == 0) {
                            nx_fatal(c->file, e->span, "calling mutating method '%s' through raw 'ptr<dyn %s>' requires 'unsafe'",
                                     fe->str_val, obj_ty->dyn_trait);
                        }
                    } else if (!obj_ty->is_ref && c->unsafe_depth == 0) {
                        nx_fatal(c->file, e->span, "calling method '%s' through raw 'ptr<dyn %s>' requires 'unsafe'",
                                 fe->str_val, obj_ty->dyn_trait);
                    }
                    char stub_name[256];
                    snprintf(stub_name, sizeof(stub_name), "__nx_dyn_%.100s__%.100s", obj_ty->dyn_trait, fe->str_val);
                    FnSym *mfn = find_fn(c, stub_name);
                    size_t mfn_idx = (size_t)(mfn - c->sh->sr.fns);
                    if (e->arg_count + 1 != mfn->param_count) {
                        nx_fatal(c->file, e->span, "method 'dyn %s.%s' expects %zu args, got %zu",
                                 obj_ty->dyn_trait, fe->str_val, mfn->param_count - 1, e->arg_count);
                    }
                    size_t new_cnt = e->arg_count + 1;
                    Expr **new_args = (Expr **)nx_alloc(new_cnt * sizeof(Expr *));
                    new_args[0] = fe->lhs;
                    for (size_t i = 0; i < e->arg_count; i++) {
                        Type *exp_p = c->sh->sr.fns[mfn_idx].param_types[i + 1];
                        Type *at = check_expr(c, e->args[i], exp_p);
                        at = coerce_to_expected(c, e->args[i], exp_p, at);
                        expect_type_match(c, exp_p, at, e->args[i]->span, c->sh->sr.fns[mfn_idx].name);
                        new_args[i + 1] = e->args[i];
                    }
                    free(e->args);
                    e->args = new_args;
                    e->arg_count = new_cnt;
                    Expr *id = (Expr *)nx_alloc(sizeof(Expr));
                    id->kind = EXPR_IDENT; id->span = fe->span; id->str_val = nx_strdup(stub_name);
                    e->lhs = id;
                    res = c->sh->sr.fns[mfn_idx].ret_type;
                    check_call_borrows(c, e, res);
                    break;
                }
                Type *base_ty = (obj_ty->kind == TY_PTR && obj_ty->inner->kind == TY_STRUCT) ? obj_ty->inner : obj_ty;
                const char *type_prefix = base_ty->is_str ? "str" : (base_ty->is_simd ? (base_ty->name + 8) : base_ty->name);
                if (base_ty->kind == TY_STRUCT && !base_ty->is_closure && (base_ty->is_str || !find_struct_field(base_ty, fe->str_val))) {
                    char mangled[256];
                    snprintf(mangled, sizeof(mangled), "%.120s__%.120s", type_prefix, fe->str_val);
                    FnSym *mfn = find_fn(c, mangled);
                    if (!mfn) {
                        nx_fatal(c->file, e->span, "struct '%s' has no field or method '%s'",
                                 type_prefix, fe->str_val);
                    }
                    if ((c->in_const_fn || c->in_comptime) && !mfn->is_const) {
                        nx_fatal(c->file, e->span, "cannot call non-const method '%s' in const/comptime context", mfn->name);
                    }
                    size_t mfn_idx = (size_t)(mfn - c->sh->sr.fns);
                    if (mfn->param_count == 0 || e->arg_count + 1 != mfn->param_count) {
                        nx_fatal(c->file, e->span, "method '%s.%s' expects %zu args, got %zu",
                                 type_prefix, fe->str_val,
                                 mfn->param_count > 0 ? mfn->param_count - 1 : 0, e->arg_count);
                    }
                    Expr *recv = fe->lhs;
                    Type *r_exp = mfn->param_types[0];
                    bool is_self_recv = (recv->kind == EXPR_IDENT && strcmp(recv->str_val, "self") == 0);
                    if (r_exp->kind == TY_PTR && obj_ty->kind == TY_STRUCT) {
                        expect_type_match(c, r_exp->inner, obj_ty, recv->span, mfn->name);
                        check_lvalue_mut(c, recv, e->span);
                        Expr *addr = (Expr *)nx_alloc(sizeof(Expr));
                        addr->kind = EXPR_UNARY; addr->span = recv->span;
                        addr->op = TOK_AMP; addr->lhs = recv; addr->type = r_exp;
                        recv = addr;
                    } else if (r_exp->kind == TY_STRUCT && obj_ty->kind == TY_PTR) {
                        expect_type_match(c, r_exp, obj_ty->inner, recv->span, mfn->name);
                        if (c->unsafe_depth == 0 && !is_self_recv && !obj_ty->is_ref) {
                            nx_fatal(c->file, e->span, "calling method through raw pointer requires 'unsafe'");
                        }
                        Expr *deref = (Expr *)nx_alloc(sizeof(Expr));
                        deref->kind = EXPR_UNARY; deref->span = recv->span;
                        deref->op = TOK_STAR; deref->lhs = recv; deref->type = r_exp;
                        recv = deref;
                    } else {
                        if (obj_ty->kind == TY_PTR && !obj_ty->is_ref && c->unsafe_depth == 0 && !is_self_recv) {
                            nx_fatal(c->file, e->span, "calling method through raw pointer requires 'unsafe'");
                        }
                        if (obj_ty->is_ref && r_exp->kind == TY_PTR && !obj_ty->is_mut_ref) {
                            nx_fatal(c->file, e->span, "cannot call mutating method through immutable reference '&'");
                        }
                        if (obj_ty->is_ref && r_exp->kind == TY_PTR && !r_exp->is_ref) {
                            expect_type_match(c, r_exp->inner, obj_ty->inner, recv->span, mfn->name);
                        } else {
                            expect_type_match(c, r_exp, obj_ty, recv->span, mfn->name);
                        }
                    }

                    size_t new_cnt = e->arg_count + 1;
                    Expr **new_args = (Expr **)nx_alloc(new_cnt * sizeof(Expr *));
                    new_args[0] = recv;
                    for (size_t i = 0; i < e->arg_count; i++) {
                        Type *exp_p = c->sh->sr.fns[mfn_idx].param_types[i + 1];
                        Type *at = check_expr(c, e->args[i], exp_p);
                        at = coerce_to_expected(c, e->args[i], exp_p, at);
                        expect_type_match(c, exp_p, at, e->args[i]->span, c->sh->sr.fns[mfn_idx].name);
                        new_args[i + 1] = e->args[i];
                    }
                    free(e->args);
                    e->args = new_args;
                    e->arg_count = new_cnt;

                    Expr *id = (Expr *)nx_alloc(sizeof(Expr));
                    id->kind = EXPR_IDENT; id->span = fe->span; id->str_val = nx_strdup(mangled);
                    e->lhs = id;
                    res = c->sh->sr.fns[mfn_idx].ret_type;
                } else {
                    Type *ct = check_expr_ctx(c, e->lhs, NULL, false);
                    if (c->in_const_fn || c->in_comptime) {
                        nx_fatal(c->file, e->span, "indirect function call is not supported in const/comptime context");
                    }
                    if (ct->kind != TY_FN && !(ct->kind == TY_STRUCT && ct->is_closure)) {
                        char tb[128]; ty_format(ct, tb, sizeof(tb));
                        nx_fatal(c->file, e->span, "cannot call value of type '%s'", tb);
                    }
                    if (e->arg_count != ct->param_count) {
                        nx_fatal(c->file, e->span, "callable expects %zu args, got %zu",
                                 ct->param_count, e->arg_count);
                    }
                    for (size_t i = 0; i < e->arg_count; i++) {
                        Type *at = check_expr(c, e->args[i], ct->param_types[i]);
                        at = coerce_to_expected(c, e->args[i], ct->param_types[i], at);
                        expect_type_match(c, ct->param_types[i], at, e->args[i]->span, "indirect call");
                    }
                    res = ct->inner;
                }
            } else {
                Type *ct = check_expr_ctx(c, e->lhs, NULL, false);
                if (ct->kind != TY_FN && !(ct->kind == TY_STRUCT && ct->is_closure)) {
                    char tb[128]; ty_format(ct, tb, sizeof(tb));
                    nx_fatal(c->file, e->span, "cannot call value of type '%s'", tb);
                }
                if (e->arg_count != ct->param_count) {
                    nx_fatal(c->file, e->span, "callable expects %zu args, got %zu",
                             ct->param_count, e->arg_count);
                }
                for (size_t i = 0; i < e->arg_count; i++) {
                    Type *at = check_expr(c, e->args[i], ct->param_types[i]);
                    at = coerce_to_expected(c, e->args[i], ct->param_types[i], at);
                    expect_type_match(c, ct->param_types[i], at, e->args[i]->span, "indirect call");
                }
                res = ct->inner;
            }
            check_call_borrows(c, e, res);
            break;
        }
        case EXPR_FIELD: {
            Type *obj = check_expr_ctx(c, e->lhs, NULL, false);
            if (obj->kind == TY_PTR && obj->inner->kind == TY_STRUCT) {
                bool is_self = (e->lhs->kind == EXPR_IDENT && strcmp(e->lhs->str_val, "self") == 0);
                if (c->unsafe_depth == 0 && !is_self && !obj->is_ref) {
                    nx_fatal(c->file, e->span, "accessing field through raw pointer requires 'unsafe'");
                }
                obj = obj->inner;
            }
            if (obj->kind == TY_STRUCT && !obj->is_closure) {
                StructField *sf = find_struct_field(obj, e->str_val);
                if (!sf) nx_fatal(c->file, e->span, "struct '%s' has no field '%s'", obj->name, e->str_val);
                if (consume && type_is_owned(sf->type) && obj->has_drop) {
                    nx_fatal(c->file, e->span, "cannot move out of field '%s' of type '%s' which implements 'drop'",
                             e->str_val, obj->name);
                }
                res = sf->type;
            } else if (obj->kind == TY_SLICE) {
                if (strcmp(e->str_val, "len") == 0) res = &g_ty_usize;
                else if (strcmp(e->str_val, "ptr") == 0) res = make_ptr_type(obj->inner);
                else nx_fatal(c->file, e->span, "slice has no field '%s'", e->str_val);
            } else if (obj->kind == TY_ARRAY) {
                if (strcmp(e->str_val, "len") == 0) res = &g_ty_usize;
                else nx_fatal(c->file, e->span, "array has no field '%s'", e->str_val);
            } else {
                char tb[128]; ty_format(obj, tb, sizeof(tb));
                nx_fatal(c->file, e->span, "cannot access field '%s' on type '%s'", e->str_val, tb);
            }
            break;
        }
        case EXPR_INDEX: {
            Type *obj = check_expr_ctx(c, e->lhs, NULL, false);
            Type *idx = check_expr(c, e->rhs, &g_ty_i64);
            if (!ty_is_int(idx)) {
                char tb[128]; ty_format(idx, tb, sizeof(tb));
                nx_fatal(c->file, e->rhs->span, "index must be an integer type, got '%s'", tb);
            }
            if (obj->is_str || (obj->kind == TY_PTR && obj->is_ref && obj->inner && obj->inner->is_str)) {
                Expr *recv = e->lhs;
                if (obj->kind == TY_PTR) {
                    Expr *deref = (Expr *)nx_alloc(sizeof(Expr));
                    deref->kind = EXPR_UNARY; deref->span = recv->span;
                    deref->op = TOK_STAR; deref->lhs = recv; deref->type = obj->inner;
                    recv = deref;
                    obj = obj->inner;
                }
                Expr *idx_e = e->rhs;
                if (!ty_equal(idx, &g_ty_usize)) {
                    Expr *ce = (Expr *)nx_alloc(sizeof(Expr));
                    ce->kind = EXPR_CAST; ce->span = idx_e->span; ce->lhs = idx_e;
                    ce->cast_type = type_to_typenode(&g_ty_usize, idx_e->span);
                    ce->type = &g_ty_usize;
                    idx_e = ce;
                }
                Expr *sa[2] = { recv, idx_e };
                rewrite_expr_to_call(c, e, "str__utf8_at", sa, 2);
                res = obj;
            } else if (obj->is_simd || (obj->kind == TY_PTR && obj->is_ref && obj->inner && obj->inner->is_simd)) {
                Expr *recv = e->lhs;
                if (obj->kind == TY_PTR) {
                    Expr *deref = (Expr *)nx_alloc(sizeof(Expr));
                    deref->kind = EXPR_UNARY; deref->span = recv->span;
                    deref->op = TOK_STAR; deref->lhs = recv; deref->type = obj->inner;
                    recv = deref;
                    obj = obj->inner;
                }
                Expr *fld = (Expr *)nx_alloc(sizeof(Expr));
                fld->kind = EXPR_FIELD;
                fld->span = e->lhs->span;
                fld->lhs = recv;
                fld->str_val = nx_strdup("v");
                fld->type = obj->fields[0].type;
                e->lhs = fld;
                res = obj->inner;
            } else if (obj->kind == TY_ARRAY || obj->kind == TY_SLICE) {
                if (consume && type_is_owned(obj->inner)) {
                    nx_fatal(c->file, e->span, "cannot move owned element out of indexed container");
                }
                res = obj->inner;
            } else if (obj->kind == TY_PTR) {
                if (c->unsafe_depth == 0) {
                    nx_fatal(c->file, e->span, "indexing raw pointer requires an 'unsafe' block");
                }
                if (obj->inner->kind == TY_VOID) {
                    nx_fatal(c->file, e->span, "cannot index ptr<void>");
                }
                res = obj->inner;
            } else {
                char tb[128]; ty_format(obj, tb, sizeof(tb));
                nx_fatal(c->file, e->span, "cannot index type '%s'", tb);
            }
            break;
        }
        case EXPR_SLICE: {
            Type *obj = check_expr_ctx(c, e->lhs, NULL, false);
            Type *lo = check_expr(c, e->rhs, &g_ty_usize);
            Type *hi = check_expr(c, e->end_expr, &g_ty_usize);
            if (!ty_is_int(lo)) nx_fatal(c->file, e->rhs->span, "slice start bound must be integer");
            if (!ty_is_int(hi)) nx_fatal(c->file, e->end_expr->span, "slice end bound must be integer");
            if (obj->is_str || (obj->kind == TY_PTR && obj->is_ref && obj->inner && obj->inner->is_str)) {
                Expr *recv = e->lhs;
                if (obj->kind == TY_PTR) {
                    Expr *deref = (Expr *)nx_alloc(sizeof(Expr));
                    deref->kind = EXPR_UNARY; deref->span = recv->span;
                    deref->op = TOK_STAR; deref->lhs = recv; deref->type = obj->inner;
                    recv = deref;
                    obj = obj->inner;
                }
                Expr *lo_e = e->rhs;
                if (!ty_equal(lo, &g_ty_usize)) {
                    Expr *ce = (Expr *)nx_alloc(sizeof(Expr));
                    ce->kind = EXPR_CAST; ce->span = lo_e->span; ce->lhs = lo_e;
                    ce->cast_type = type_to_typenode(&g_ty_usize, lo_e->span);
                    ce->type = &g_ty_usize;
                    lo_e = ce;
                }
                Expr *hi_e = e->end_expr;
                if (!ty_equal(hi, &g_ty_usize)) {
                    Expr *ce = (Expr *)nx_alloc(sizeof(Expr));
                    ce->kind = EXPR_CAST; ce->span = hi_e->span; ce->lhs = hi_e;
                    ce->cast_type = type_to_typenode(&g_ty_usize, hi_e->span);
                    ce->type = &g_ty_usize;
                    hi_e = ce;
                }
                Expr *sa[3] = { recv, lo_e, hi_e };
                rewrite_expr_to_call(c, e, "str__utf8_slice", sa, 3);
                res = obj;
            } else if (obj->kind == TY_ARRAY || obj->kind == TY_SLICE) {
                res = make_slice_type(obj->inner);
            } else if (obj->kind == TY_PTR) {
                if (c->unsafe_depth == 0) {
                    nx_fatal(c->file, e->span, "slicing raw pointer requires an 'unsafe' block");
                }
                if (obj->inner->kind == TY_VOID) {
                    nx_fatal(c->file, e->span, "cannot slice ptr<void>");
                }
                res = make_slice_type(obj->inner);
            } else {
                char tb[128]; ty_format(obj, tb, sizeof(tb));
                nx_fatal(c->file, e->span, "cannot slice type '%s'", tb);
            }
            break;
        }
        case EXPR_STRUCT_LIT: {
            Type *st = resolve_named_builtin_type(c, e->str_val);
            if (!st) st = find_struct(c, e->str_val);
            if (!st) nx_fatal(c->file, e->span, "unknown struct '%s'", e->str_val);
            compute_struct_layout(c, st);
            bool *seen = st->field_count ? (bool *)nx_alloc(st->field_count * sizeof(bool)) : NULL;
            for (size_t i = 0; i < e->init_count; i++) {
                int fidx = -1;
                for (size_t f = 0; f < st->field_count; f++) {
                    if (strcmp(st->fields[f].name, e->inits[i].name) == 0) { fidx = (int)f; break; }
                }
                if (fidx < 0) {
                    nx_fatal(c->file, e->span, "struct '%s' has no field '%s'", st->name, e->inits[i].name);
                }
                if (seen[fidx]) {
                    nx_fatal(c->file, e->span, "duplicate initializer for field '%s'", e->inits[i].name);
                }
                seen[fidx] = true;
                Type *vt = check_expr(c, e->inits[i].value, st->fields[fidx].type);
                vt = coerce_to_expected(c, e->inits[i].value, st->fields[fidx].type, vt);
                expect_type_match(c, st->fields[fidx].type, vt, e->inits[i].value->span, e->inits[i].name);
            }
            if (e->init_count > 0) {
                for (size_t f = 0; f < st->field_count; f++) {
                    if (!seen[f]) {
                        nx_fatal(c->file, e->span, "missing field '%s' in '%s' literal", st->fields[f].name, st->name);
                    }
                }
            }
            free(seen);
            res = st;
            break;
        }
        case EXPR_MATCH: {
            Type *st = check_expr(c, e->lhs, NULL);
            if (st->kind == TY_STRUCT || st->kind == TY_ARRAY || st->kind == TY_SLICE || st->kind == TY_VOID) {
                char tb[128]; ty_format(st, tb, sizeof(tb));
                nx_fatal(c->file, e->lhs->span, "match expression scrutinee must be scalar/enum, got '%s'", tb);
            }
            if (e->match_arm_count == 0) {
                nx_fatal(c->file, e->span, "match expression must have at least one arm");
            }
            Type *arm_ty = expected;
            bool has_wild = false;
            OwnSnap snap = snap_own(c);
            OwnSnap merged = snap_own(c);
            bool first_arm = true;

            for (size_t i = 0; i < e->match_arm_count; i++) {
                restore_own(c, &snap);
                if (e->match_arms[i].pattern) {
                    Type *pt = check_expr(c, e->match_arms[i].pattern, st);
                    expect_type_match(c, st, pt, e->match_arms[i].pattern->span, "match expression pattern");
                } else {
                    has_wild = true;
                }
                Type *vt = check_expr(c, e->match_arms[i].value, arm_ty);
                if (!arm_ty) arm_ty = vt;
                else {
                    vt = coerce_to_expected(c, e->match_arms[i].value, arm_ty, vt);
                    expect_type_match(c, arm_ty, vt, e->match_arms[i].value->span, "match expression arm");
                }
                if (e->match_arms[i].value->borrow_is_ref) {
                    e->borrow_is_ref = true;
                    e->borrow_is_mut = e->borrow_is_mut || e->match_arms[i].value->borrow_is_mut;
                    if (e->match_arms[i].value->borrow_depth > e->borrow_depth) {
                        e->borrow_depth = e->match_arms[i].value->borrow_depth;
                        e->borrow_root = e->match_arms[i].value->borrow_root;
                    }
                }
                merge_arm_own(c, &merged, &first_arm);
            }
            restore_own(c, &merged);
            free_own_snap(&snap);
            free_own_snap(&merged);
            if (!has_wild) {
                nx_fatal(c->file, e->span, "match expression requires a wildcard '_' default arm");
            }
            res = arm_ty;
            break;
        }
        case EXPR_TRY: {
            FnSym *cfn = cur_fn(c);
            if (!cfn) nx_fatal(c->file, e->span, "'try' can only be used inside a function");
            Type *rt = cfn->is_async ? cfn->async_inner_ret : cfn->ret_type;
            Type *et = check_expr(c, e->lhs, NULL);
            if (et->kind != TY_STRUCT || et->field_count < 2 ||
                (strcmp(et->fields[0].name, "__tag") != 0 && et->fields[0].type->kind != TY_BOOL)) {
                char tb[128]; ty_format(et, tb, sizeof(tb));
                nx_fatal(c->file, e->span, "'try' requires a Result/Option enum or { ok: bool, val, err } struct, got '%s'", tb);
            }
            bool compat = ty_equal(rt, et) ||
                          (rt->kind == TY_STRUCT && rt->field_count >= 3 && et->field_count >= 3 &&
                           ty_equal(rt->fields[0].type, et->fields[0].type) &&
                           ty_equal(rt->fields[2].type, et->fields[2].type));
            if (!compat) {
                char eb[128], rb[128];
                ty_format(et, eb, sizeof(eb));
                ty_format(rt, rb, sizeof(rb));
                nx_fatal(c->file, e->span, "'try' cannot propagate error from '%s' into function returning '%s'", eb, rb);
            }
            mark_early_exit_live_vars(c, 0);
            e->try_ret_type = rt;
            res = et->fields[1].type;
            break;
        }
        case EXPR_IF: {
            Type *ct = check_expr(c, e->lhs, &g_ty_bool);
            expect_type_match(c, &g_ty_bool, ct, e->lhs->span, "if-expression condition");

            OwnSnap snap = snap_own(c);
            Type *tt = check_expr(c, e->rhs, expected);
            if (expected && expected->is_str) {
                tt = coerce_to_expected(c, e->rhs, expected, tt);
            }
            OwnSnap then_s = snap_own(c);
            restore_own(c, &snap);

            Type *et = check_expr(c, e->end_expr, tt);
            et = coerce_to_expected(c, e->end_expr, tt, et);
            expect_type_match(c, tt, et, e->span, "if-expression branches");

            merge_branch_own(c, &then_s, false, false);
            free_own_snap(&snap);
            free_own_snap(&then_s);
            if (e->rhs->borrow_is_ref || e->end_expr->borrow_is_ref) {
                e->borrow_is_ref = true;
                e->borrow_is_mut = e->rhs->borrow_is_mut || e->end_expr->borrow_is_mut;
                if (e->rhs->borrow_depth >= e->end_expr->borrow_depth) {
                    e->borrow_depth = e->rhs->borrow_depth;
                    e->borrow_root = e->rhs->borrow_root;
                } else {
                    e->borrow_depth = e->end_expr->borrow_depth;
                    e->borrow_root = e->end_expr->borrow_root;
                }
            }
            res = tt;
            break;
        }
        case EXPR_SIZEOF: {
            Type *t = resolve_type(c, e->cast_type, true);
            e->int_val = (int64_t)t->size;
            res = &g_ty_usize;
            break;
        }
        case EXPR_COMPTIME: {
            res = check_comptime_expr(c, e, expected);
            break;
        }
        case EXPR_AWAIT: {
            if (!c->in_async_fn) {
                nx_fatal(c->file, e->span, "cannot use 'await' outside an 'async' function");
            }
            if (c->in_const_fn || c->in_comptime) {
                nx_fatal(c->file, e->span, "cannot use 'await' in const/comptime context");
            }
            Type *ft = check_expr_ctx(c, e->lhs, NULL, true);
            if (!ft || !ft->is_future) {
                char tb[128]; ty_format(ft, tb, sizeof(tb));
                nx_fatal(c->file, e->span, "'await' requires a Future<T>, got '%s'", tb);
            }
            res = ft->inner ? ft->inner : &g_ty_void;
            break;
        }
        case EXPR_ARRAY_LIT: {
            if (e->arg_count == 0) {
                if (expected && expected->kind == TY_ARRAY) {
                    res = expected;
                } else {
                    nx_fatal(c->file, e->span, "cannot infer element type of empty array literal");
                }
                break;
            }
            Type *elem_exp = (expected && expected->kind == TY_ARRAY) ? expected->inner : NULL;
            Type *elem_ty = check_expr(c, e->args[0], elem_exp);
            if (elem_exp) {
                elem_ty = coerce_to_expected(c, e->args[0], elem_exp, elem_ty);
                expect_type_match(c, elem_exp, elem_ty, e->args[0]->span, "array literal");
                elem_ty = elem_exp;
            }
            for (size_t i = 1; i < e->arg_count; i++) {
                Type *it = check_expr(c, e->args[i], elem_ty);
                it = coerce_to_expected(c, e->args[i], elem_ty, it);
                expect_type_match(c, elem_ty, it, e->args[i]->span, "array literal");
            }
            res = make_array_type(elem_ty, (int64_t)e->arg_count);
            break;
        }
    }
    e->type = res;
    return res;
}

/* ---------------- Statement Type Checker ---------------- */

static void check_call_borrows(Checker *c, Expr *call_e, const Type *ret_ty) {
    for (size_t i = 0; i < call_e->arg_count; i++) {
        const Expr *ai = call_e->args[i];
        if (!ai->borrow_is_ref || !ai->borrow_root) continue;
        for (size_t j = 0; j < i; j++) {
            const Expr *aj = call_e->args[j];
            if (!aj->borrow_is_ref || !aj->borrow_root) continue;
            if (strcmp(ai->borrow_root, aj->borrow_root) == 0 && (ai->borrow_is_mut || aj->borrow_is_mut)) {
                nx_fatal(c->file, ai->span,
                         "conflicting simultaneous borrows of '%s' in call arguments (previous borrow at line %d)",
                         ai->borrow_root, aj->span.line);
            }
        }
    }
    if (ret_ty && ret_ty->kind == TY_PTR && ret_ty->is_ref) {
        call_e->borrow_is_ref = true;
        call_e->borrow_is_mut = ret_ty->is_mut_ref;
        for (size_t i = 0; i < call_e->arg_count; i++) {
            const Expr *ai = call_e->args[i];
            if (ai->borrow_is_ref && ai->borrow_depth > call_e->borrow_depth) {
                call_e->borrow_depth = ai->borrow_depth;
                call_e->borrow_root = ai->borrow_root;
            }
        }
    }
}

static int extract_lval_depth(Checker *c, Expr *target) {
    Expr *cur = target;
    while (cur && (cur->kind == EXPR_FIELD || cur->kind == EXPR_INDEX)) cur = cur->lhs;
    if (cur && cur->kind == EXPR_UNARY && cur->op == TOK_STAR) {
        return cur->lhs->borrow_is_ref ? cur->lhs->borrow_depth : 0;
    }
    if (cur && cur->kind == EXPR_IDENT) {
        VarSym *v = find_var(c, cur->str_val);
        return v ? v->scope_depth : 0;
    }
    return 0;
}

static void check_lvalue_mut(Checker *c, Expr *target, Span span) {
    Expr *cur = target;
    while (cur->kind == EXPR_FIELD || cur->kind == EXPR_INDEX) {
        if (cur->lhs->type && cur->lhs->type->kind == TY_PTR) {
            bool is_self = (cur->lhs->kind == EXPR_IDENT && strcmp(cur->lhs->str_val, "self") == 0);
            if (cur->lhs->type->is_ref && !cur->lhs->type->is_mut_ref) {
                nx_fatal(c->file, span, "cannot assign field through immutable reference '&'");
            }
            if (!cur->lhs->type->is_ref && !is_self && c->unsafe_depth == 0) {
                nx_fatal(c->file, span, "mutating through raw pointer requires 'unsafe'");
            }
            return;
        }
        cur = cur->lhs;
    }
    if (cur->kind == EXPR_UNARY && cur->op == TOK_STAR) {
        if (cur->lhs->type && cur->lhs->type->is_ref && !cur->lhs->type->is_mut_ref) {
            nx_fatal(c->file, span, "cannot assign through immutable reference '&'");
        }
        return;
    }
    if (cur->kind == EXPR_CALL && cur->lhs && cur->lhs->kind == EXPR_IDENT &&
        strcmp(cur->lhs->str_val, "str__utf8_at") == 0) {
        nx_fatal(c->file, span, "cannot assign to indexed 'str' element (strings are immutable)");
    }
    if (cur->kind != EXPR_IDENT) {
        nx_fatal(c->file, span, "left-hand side of assignment is not assignable");
    }
    VarSym *v = find_var(c, cur->str_val);
    if (v) {
        if (!v->is_mut) {
            nx_fatal(c->file, span, "cannot assign to immutable variable '%s' (declare with 'let mut')", v->name);
        }
        if (!(v->type && v->type->is_ref)) {
            check_var_not_borrowed(c, v->name, span, "mutate");
        }
        return;
    }
    CaptureVar *cv = find_capture(c, cur->str_val);
    if (cv) {
        if (!cv->is_mut) {
            nx_fatal(c->file, span, "cannot assign to immutable captured variable '%s'", cv->name);
        }
        return;
    }
    GlobalSym *gs = find_global(c, cur->str_val);
    if (gs) {
        if (!gs->is_mut) {
            nx_fatal(c->file, span, "cannot assign to immutable global '%s' (declare with 'let mut')", gs->name);
        }
        return;
    }
    nx_fatal(c->file, span, "undefined variable '%s'", cur->str_val);
}

static Stmt *make_auto_drop_defer(Checker *c, const char *drop_fn, const char *var_name,
                                  Type *var_type, const char *guard_var, Span sp) {
    Expr *id = (Expr *)nx_alloc(sizeof(Expr));
    id->kind = EXPR_IDENT; id->span = sp; id->str_val = nx_strdup(var_name); id->type = var_type;

    Expr *addr = (Expr *)nx_alloc(sizeof(Expr));
    addr->kind = EXPR_UNARY; addr->span = sp; addr->op = TOK_AMP; addr->lhs = id;
    addr->type = make_ptr_type(var_type);

    Expr *callee = (Expr *)nx_alloc(sizeof(Expr));
    callee->kind = EXPR_IDENT; callee->span = sp; callee->str_val = nx_strdup(drop_fn);
    FnSym *df = find_fn(c, drop_fn);
    if (df) callee->type = make_fn_type(df->param_types, df->param_count, df->ret_type);
    bool by_ptr = (!df || df->param_count == 0 || df->param_types[0]->kind == TY_PTR);

    Expr *call = (Expr *)nx_alloc(sizeof(Expr));
    call->kind = EXPR_CALL; call->span = sp; call->lhs = callee;
    call->args = (Expr **)nx_alloc(sizeof(Expr *));
    call->args[0] = by_ptr ? addr : id;
    call->arg_count = 1;
    call->type = &g_ty_void;

    Stmt *es = (Stmt *)nx_alloc(sizeof(Stmt));
    es->kind = STMT_EXPR; es->span = sp; es->expr = call;

    Stmt *body = es;
    if (guard_var) {
        Expr *cond = (Expr *)nx_alloc(sizeof(Expr));
        cond->kind = EXPR_IDENT; cond->span = sp; cond->str_val = nx_strdup(guard_var); cond->type = &g_ty_bool;

        Stmt *blk = (Stmt *)nx_alloc(sizeof(Stmt));
        blk->kind = STMT_BLOCK; blk->span = sp;
        blk->stmts = (Stmt **)nx_alloc(sizeof(Stmt *));
        blk->stmts[0] = es; blk->stmt_count = 1;

        Stmt *ifs = (Stmt *)nx_alloc(sizeof(Stmt));
        ifs->kind = STMT_IF; ifs->span = sp;
        ifs->expr = cond; ifs->then_branch = blk;
        body = ifs;
    }

    Stmt *ds = (Stmt *)nx_alloc(sizeof(Stmt));
    ds->kind = STMT_DEFER; ds->span = sp; ds->body = body;
    return ds;
}

static Stmt *make_live_flag_let(const char *flag_name, Span sp) {
    Expr *tr = (Expr *)nx_alloc(sizeof(Expr));
    tr->kind = EXPR_BOOL; tr->span = sp; tr->bool_val = true; tr->type = &g_ty_bool;

    Stmt *ls = (Stmt *)nx_alloc(sizeof(Stmt));
    ls->kind = STMT_LET; ls->span = sp;
    ls->is_mut = true; ls->name = nx_strdup(flag_name);
    ls->expr = tr; ls->resolved_type = &g_ty_bool;
    return ls;
}

static void inject_var_raii_drop(Checker *c, Stmt *blk, size_t *pos, VarSym *v, Span sp) {
    if (!blk || blk->kind != STMT_BLOCK || !v->type ||
        v->type->kind != TY_STRUCT || !v->type->has_drop) return;
    if (!v->is_owned && !v->type->is_str) return;
    char dm[256];
    snprintf(dm, sizeof(dm), "%.180s__drop", v->type->name);
    if (!find_fn(c, dm)) return;

    if (v->type->is_str || (!v->ever_moved && v->reinit_site_count == 0)) {
        Stmt *dd = make_auto_drop_defer(c, dm, v->name, v->type, NULL, sp);
        blk->stmts = (Stmt **)nx_realloc(blk->stmts, (blk->stmt_count + 1) * sizeof(Stmt *));
        memmove(&blk->stmts[*pos + 1], &blk->stmts[*pos], (blk->stmt_count - *pos) * sizeof(Stmt *));
        blk->stmts[*pos] = dd;
        blk->stmt_count++;
        (*pos)++;
    } else if (v->own_state == OWN_MOVED && !v->had_early_exit && v->reinit_site_count == 0) {
        /* Unconditionally moved with no prior exits: zero-overhead elided drop! */
    } else {
        char flg[48];
        snprintf(flg, sizeof(flg), "__nx_live_%zu", c->sh->live_flag_seq++);
        for (size_t m = 0; m < v->move_site_count; m++) {
            v->move_sites[m]->move_guard_var = nx_strdup(flg);
        }
        for (size_t m = 0; m < v->cap_move_site_count; m++) {
            v->cap_move_sites[m]->move_guard_var = nx_strdup(flg);
        }
        for (size_t r = 0; r < v->reinit_site_count; r++) {
            v->reinit_sites[r]->reinit_guard_var = nx_strdup(flg);
        }
        Stmt *llet = make_live_flag_let(flg, sp);
        Stmt *dd = make_auto_drop_defer(c, dm, v->name, v->type, flg, sp);
        blk->stmts = (Stmt **)nx_realloc(blk->stmts, (blk->stmt_count + 2) * sizeof(Stmt *));
        memmove(&blk->stmts[*pos + 2], &blk->stmts[*pos], (blk->stmt_count - *pos) * sizeof(Stmt *));
        blk->stmts[*pos] = llet;
        blk->stmts[*pos + 1] = dd;
        blk->stmt_count += 2;
        (*pos) += 2;
    }
}

static void inject_param_raii_drops(Checker *c, Stmt *body, size_t param_count) {
    if (!body || body->kind != STMT_BLOCK) return;
    if (c->has_cur_fn && strcmp(cur_fn(c)->name, "str__retain") == 0) return;
    size_t pos = 0;
    for (size_t p = 0; p < param_count && p < c->var_count; p++) {
        VarSym *v = &c->vars[p];
        if (strcmp(v->name, "self") == 0 && !(v->type && v->type->is_str)) continue;
        inject_var_raii_drop(c, body, &pos, v, v->span);
    }
}

static void check_stmt(Checker *c, Stmt *s) {
    switch (s->kind) {
        case STMT_BLOCK: {
            typedef struct { size_t stmt_idx; size_t var_idx; } OwnedLetRec;
            OwnedLetRec *owned_lets = NULL;
            size_t owned_cnt = 0;

            push_scope(c);
            for (size_t i = 0; i < s->stmt_count; i++) {
                check_stmt(c, s->stmts[i]);
                if (s->stmts[i]->kind == STMT_LET && s->stmts[i]->resolved_type &&
                    (type_is_owned(s->stmts[i]->resolved_type) || s->stmts[i]->resolved_type->is_str) &&
                    s->stmts[i]->resolved_type->kind == TY_STRUCT &&
                    s->stmts[i]->resolved_type->has_drop) {
                    owned_lets = (OwnedLetRec *)nx_realloc(owned_lets, (owned_cnt + 1) * sizeof(OwnedLetRec));
                    owned_lets[owned_cnt++] = (OwnedLetRec){ i, c->var_count - 1 };
                }
            }

            /* Inject precise RAII drop defers & conditional live-flags */
            size_t inserted = 0;
            for (size_t k = 0; k < owned_cnt; k++) {
                size_t stmt_pos = owned_lets[k].stmt_idx + inserted;
                size_t pos = stmt_pos + 1;
                size_t before = pos;
                inject_var_raii_drop(c, s, &pos, &c->vars[owned_lets[k].var_idx], s->stmts[stmt_pos]->span);
                inserted += (pos - before);
            }
            free(owned_lets);
            pop_scope(c);
            break;
        }
        case STMT_LET: {
            Type *ann = s->type_ann ? resolve_type(c, s->type_ann, true) : NULL;
            if (ann && ann->kind == TY_VOID) nx_fatal(c->file, s->span, "variable '%s' cannot have type void", s->name);
            Type *init_ty = check_expr(c, s->expr, ann);
            if (ann) {
                init_ty = coerce_to_expected(c, s->expr, ann, init_ty);
                expect_type_match(c, ann, init_ty, s->span, s->name);
                s->resolved_type = ann;
            } else {
                if (init_ty->kind == TY_VOID || init_ty->kind == TY_NULL) {
                    nx_fatal(c->file, s->span, "cannot infer type for '%s'; add an explicit type annotation", s->name);
                }
                s->resolved_type = init_ty;
            }
            define_var(c, s->name, s->resolved_type, s->is_mut, s->span);
            if (s->expr->borrow_is_ref) {
                VarSym *nv = &c->vars[c->var_count - 1];
                nv->borrow_is_ref = true;
                nv->borrow_is_mut = s->expr->borrow_is_mut;
                nv->borrow_depth = s->expr->borrow_depth;
                nv->borrow_root = s->expr->borrow_root;
                if (nv->borrow_root) {
                    add_active_borrow(c, nv->borrow_root, nv->name, nv->borrow_is_mut, nv->scope_depth, s->span);
                }
            }
            break;
        }
        case STMT_ASSIGN: {
            bool is_simple_ident = (s->target->kind == EXPR_IDENT);
            VarSym *reinit_lv = (is_simple_ident && s->op == TOK_ASSIGN) ? find_var(c, s->target->str_val) : NULL;
            Type *lhs_ty = NULL;
            if (reinit_lv) {
                s->target->type = reinit_lv->type;
                if (!reinit_lv->is_mut) {
                    nx_fatal(c->file, s->span, "cannot assign to immutable variable '%s' (declare with 'let mut')",
                             reinit_lv->name);
                }
                if (!(reinit_lv->type && reinit_lv->type->is_ref)) {
                    check_var_not_borrowed(c, reinit_lv->name, s->span, "assign to");
                }
                lhs_ty = reinit_lv->type;
            } else {
                lhs_ty = check_expr_ctx(c, s->target, NULL, false);
                check_lvalue_mut(c, s->target, s->span);
            }
            Type *rhs_ty = check_expr(c, s->expr, lhs_ty);
            rhs_ty = coerce_to_expected(c, s->expr, lhs_ty, rhs_ty);
            expect_type_match(c, lhs_ty, rhs_ty, s->span, "assignment");
            if (s->expr->borrow_is_ref && s->expr->borrow_depth > 0) {
                int tgt_depth = reinit_lv ? reinit_lv->scope_depth : extract_lval_depth(c, s->target);
                if (s->expr->borrow_depth > tgt_depth) {
                    nx_fatal(c->file, s->expr->span,
                             "borrowed value '%s' does not live long enough (outlived by target reference)",
                             s->expr->borrow_root ? s->expr->borrow_root : "local");
                }
            }
            if (reinit_lv && reinit_lv->type && reinit_lv->type->is_ref) {
                release_borrows_held_by(c, reinit_lv->name);
                reinit_lv->borrow_is_ref = s->expr->borrow_is_ref;
                reinit_lv->borrow_is_mut = s->expr->borrow_is_mut;
                reinit_lv->borrow_depth = s->expr->borrow_depth;
                reinit_lv->borrow_root = s->expr->borrow_root;
                if (reinit_lv->borrow_is_ref && reinit_lv->borrow_root) {
                    add_active_borrow(c, reinit_lv->borrow_root, reinit_lv->name,
                                      reinit_lv->borrow_is_mut, reinit_lv->scope_depth, s->span);
                }
            }
            if (s->op != TOK_ASSIGN) {
                bool ok_cmpd = ty_is_num(lhs_ty);
                if (!ok_cmpd && lhs_ty && lhs_ty->is_simd) {
                    bool is_flt_vec = (lhs_ty->inner && ty_is_float(lhs_ty->inner));
                    ok_cmpd = (s->op == TOK_PLUSEQ || s->op == TOK_MINUSEQ || s->op == TOK_STAREQ) ||
                              (is_flt_vec && s->op == TOK_SLASHEQ) ||
                              (!is_flt_vec && (s->op == TOK_AMPEQ || s->op == TOK_PIPEEQ ||
                                               s->op == TOK_CARETEQ || s->op == TOK_SHLEQ || s->op == TOK_SHREQ));
                }
                if (!ok_cmpd) {
                    char tb[128]; ty_format(lhs_ty, tb, sizeof(tb));
                    nx_fatal(c->file, s->span, "compound assignment '%s' requires numeric type, got '%s'",
                             tok_kind_name(s->op), tb);
                }
            }
            if (s->op == TOK_ASSIGN && lhs_ty && lhs_ty->kind == TY_STRUCT &&
                lhs_ty->is_str && lhs_ty->has_drop && find_fn(c, "__NxStr__drop")) {
                s->drop_old_fn = nx_strdup("__NxStr__drop");
            }
            if (reinit_lv && reinit_lv->is_owned) {
                if (reinit_lv->own_state != OWN_MOVED && reinit_lv->type->kind == TY_STRUCT && reinit_lv->type->has_drop) {
                    char dm[256];
                    snprintf(dm, sizeof(dm), "%.180s__drop", reinit_lv->type->name);
                    s->drop_old_fn = nx_strdup(dm);
                    reinit_lv->ever_moved = true;
                }
                reinit_lv->reinit_sites = (Stmt **)nx_realloc(reinit_lv->reinit_sites,
                                                              (reinit_lv->reinit_site_count + 1) * sizeof(Stmt *));
                reinit_lv->reinit_sites[reinit_lv->reinit_site_count++] = s;
                reinit_lv->own_state = OWN_ALIVE;
            }
            break;
        }
        case STMT_IF: {
            Type *ct = check_expr(c, s->expr, &g_ty_bool);
            expect_type_match(c, &g_ty_bool, ct, s->expr->span, "if condition");

            OwnSnap snap = snap_own(c);
            check_stmt(c, s->then_branch);
            bool then_exits = stmt_always_exits(s->then_branch);
            OwnSnap then_s = snap_own(c);
            restore_own(c, &snap);

            bool else_exits = false;
            if (s->else_branch) {
                check_stmt(c, s->else_branch);
                else_exits = stmt_always_exits(s->else_branch);
            }
            merge_branch_own(c, &then_s, then_exits, else_exits);
            free_own_snap(&snap);
            free_own_snap(&then_s);
            break;
        }
        case STMT_WHILE: {
            Type *ct = check_expr(c, s->expr, &g_ty_bool);
            expect_type_match(c, &g_ty_bool, ct, s->expr->span, "while condition");

            OwnSnap snap = snap_own(c);
            c->loop_depth++;
            check_stmt(c, s->body);
            c->loop_depth--;

            check_loop_own(c, &snap);
            free_own_snap(&snap);
            break;
        }
        case STMT_FOR_RANGE: {
            Type *st = NULL, *et = NULL;
            if (is_literal_expr(s->expr) && !is_literal_expr(s->target)) {
                et = check_expr(c, s->target, NULL);
                st = check_expr(c, s->expr, et);
            } else {
                st = check_expr(c, s->expr, NULL);
                et = check_expr(c, s->target, st);
            }
            expect_type_match(c, st, et, s->span, "for range bounds");
            if (!ty_is_int(st)) {
                char tb[128]; ty_format(st, tb, sizeof(tb));
                nx_fatal(c->file, s->span, "for range requires integer bounds, got '%s'", tb);
            }
            s->resolved_type = st;
            OwnSnap snap = snap_own(c);

            push_scope(c);
            define_var(c, s->name, st, false, s->span);
            c->loop_depth++;
            check_stmt(c, s->body);
            c->loop_depth--;
            pop_scope(c);

            check_loop_own(c, &snap);
            free_own_snap(&snap);
            break;
        }
        case STMT_MATCH: {
            Type *scrut = check_expr(c, s->expr, NULL);
            if (!ty_is_int(scrut) && scrut->kind != TY_BOOL) {
                char tb[128]; ty_format(scrut, tb, sizeof(tb));
                nx_fatal(c->file, s->expr->span, "match requires integer, enum, or bool expression, got '%s'", tb);
            }
            OwnSnap snap = snap_own(c);
            OwnSnap merged = snap_own(c);
            bool has_fallthrough = false;
            bool first_arm = true;

            for (size_t i = 0; i < s->arm_count; i++) {
                restore_own(c, &snap);
                if (s->arms[i].pattern) {
                    Type *pt = check_expr(c, s->arms[i].pattern, scrut);
                    expect_type_match(c, scrut, pt, s->arms[i].pattern->span, "match arm");
                }
                check_stmt(c, s->arms[i].body);
                if (!stmt_always_exits(s->arms[i].body)) {
                    merge_arm_own(c, &merged, &first_arm);
                    has_fallthrough = true;
                }
            }
            if (has_fallthrough) restore_own(c, &merged);
            free_own_snap(&snap);
            free_own_snap(&merged);
            break;
        }
        case STMT_RETURN: {
            if (c->defer_depth > 0) nx_fatal(c->file, s->span, "cannot 'return' inside a defer statement");
            if (c->in_comptime && !c->has_cur_fn) {
                if (s->expr) {
                    Type *hint = c->comptime_ret ? c->comptime_ret : c->comptime_expected;
                    Type *et = check_expr(c, s->expr, hint);
                    et = coerce_to_expected(c, s->expr, hint, et);
                    if (hint) expect_type_match(c, hint, et, s->expr->span, "comptime return");
                    if (!c->comptime_ret) c->comptime_ret = hint ? hint : et;
                } else {
                    if (c->comptime_expected && c->comptime_expected->kind != TY_VOID) {
                        nx_fatal(c->file, s->span, "comptime block must return a value");
                    }
                    if (!c->comptime_ret) c->comptime_ret = &g_ty_void;
                }
                break;
            }
            FnSym *cfn = cur_fn(c);
            Type *ret = cfn->is_async ? cfn->async_inner_ret : cfn->ret_type;
            if (ret->kind == TY_VOID) {
                if (s->expr) nx_fatal(c->file, s->span, "void function '%s' cannot return a value", cfn->name);
            } else {
                if (!s->expr) nx_fatal(c->file, s->span, "function '%s' must return a value", cfn->name);
                Type *et = check_expr(c, s->expr, ret);
                et = coerce_to_expected(c, s->expr, ret, et);
                expect_type_match(c, ret, et, s->expr->span, "return statement");
                if (s->expr->borrow_is_ref && s->expr->borrow_depth >= 1) {
                    nx_fatal(c->file, s->expr->span,
                             "borrowed value '%s' does not live long enough (cannot escape function via return)",
                             s->expr->borrow_root ? s->expr->borrow_root : "local");
                }
            }
            mark_early_exit_live_vars(c, 0);
            break;
        }
        case STMT_BREAK:
            if (c->defer_depth > 0 || c->loop_depth == 0)
                nx_fatal(c->file, s->span, "'break' is only valid inside a loop");
            mark_early_exit_live_vars(c, 1);
            break;
        case STMT_CONTINUE:
            if (c->defer_depth > 0 || c->loop_depth == 0)
                nx_fatal(c->file, s->span, "'continue' is only valid inside a loop");
            mark_early_exit_live_vars(c, 1);
            break;
        case STMT_DEFER:
            c->defer_depth++;
            check_stmt(c, s->body);
            c->defer_depth--;
            break;
        case STMT_UNSAFE:
            if (c->in_const_fn || c->in_comptime) {
                nx_fatal(c->file, s->span, "cannot use 'unsafe' in const/comptime context");
            }
            c->unsafe_depth++;
            check_stmt(c, s->body);
            c->unsafe_depth--;
            break;
        case STMT_EXPR:
            (void)check_expr(c, s->expr, NULL);
            break;
    }
}

/* ---------------- Module Semantic Driver ---------------- */

static FnSym *register_fn_sig(Checker *c, FnDecl *f, bool is_extern, const char *abi) {
    FnSym *existing = find_fn(c, f->name);
    if (existing) {
        if (is_extern && existing->is_extern) return existing;
        nx_fatal(c->file, f->span, "duplicate function declaration '%s'", f->name);
    }
    Type **ptypes = f->param_count ? (Type **)nx_alloc(f->param_count * sizeof(Type *)) : NULL;
    for (size_t i = 0; i < f->param_count; i++) {
        ptypes[i] = resolve_type(c, f->params[i].type, true);
        if (ptypes[i]->kind == TY_VOID) {
            nx_fatal(c->file, f->params[i].span, "parameter '%s' cannot have type void", f->params[i].name);
        }
        f->params[i].resolved_type = ptypes[i];
    }
    Type *raw_ret = resolve_type(c, f->ret_type, true);
    if (f->is_const && f->is_async) {
        nx_fatal(c->file, f->span, "function '%s' cannot be both 'const' and 'async'", f->name);
    }
    Type *ret = f->is_async ? get_or_make_future_type(c, raw_ret) : raw_ret;
    f->resolved_ret = ret;

    size_t idx = c->sh->sr.fn_count++;
    c->sh->sr.fns = (FnSym *)nx_realloc(c->sh->sr.fns, c->sh->sr.fn_count * sizeof(FnSym));
    c->sh->sr.fns[idx] = (FnSym){
        .name = nx_strdup(f->name),
        .param_types = ptypes,
        .param_count = f->param_count,
        .ret_type = ret,
        .async_inner_ret = f->is_async ? raw_ret : NULL,
        .is_variadic = f->is_variadic,
        .is_extern = is_extern,
        .is_const = f->is_const,
        .is_async = f->is_async,
        .checked = false,
        .extern_abi = abi,
        .decl = f
    };
    return &c->sh->sr.fns[idx];
}

static void check_fn_body(Checker *parent_c, size_t fn_idx) {
    FnSym *fn = &parent_c->sh->sr.fns[fn_idx];
    if (fn->checked || fn->is_extern || fn->is_synth || !fn->decl || !fn->decl->body) return;
    fn->checked = true;
    Stmt *body = fn->decl->body;
    size_t pc = fn->param_count;
    Checker fc = {0};
    fc.file = fn->decl->file ? fn->decl->file : parent_c->file;
    fc.sh = parent_c->sh;
    fc.cur_fn_idx = fn_idx;
    fc.has_cur_fn = true;
    fc.in_const_fn = fn->is_const;
    fc.in_async_fn = fn->is_async;
    fc.async_ret_type = fn->async_inner_ret;
    push_scope(&fc);
    for (size_t p = 0; p < pc; p++) {
        define_var(&fc, fn->decl->params[p].name, fn->param_types[p], false, fn->decl->params[p].span);
    }
    check_stmt(&fc, body);
    inject_param_raii_drops(&fc, body, pc);
    pop_scope(&fc);
    free(fc.vars);
    free(fc.borrows);
    if (parent_c->sh->sr.fns[fn_idx].is_async) {
        lower_async_fn(parent_c, fn_idx);
    }
}

/* ---------------- Native Async/Await State-Machine Lowering ---------------- */

static Expr *as_id(const char *nm, Span sp) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_IDENT; e->span = sp; e->str_val = nx_strdup(nm);
    return e;
}

static Expr *as_fld(Expr *lhs, const char *fnm, Span sp) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_FIELD; e->span = sp; e->lhs = lhs; e->str_val = nx_strdup(fnm);
    return e;
}

static Expr *as_int(int64_t v, Span sp) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_INT; e->span = sp; e->int_val = v;
    return e;
}

static Expr *as_bool(bool b, Span sp) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_BOOL; e->span = sp; e->bool_val = b;
    return e;
}

static Expr *as_null(Span sp) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_NULL; e->span = sp;
    return e;
}

static Expr *as_un(TokKind op, Expr *lhs, Span sp) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_UNARY; e->span = sp; e->op = op; e->lhs = lhs;
    return e;
}

static Expr *as_cast(Expr *lhs, TypeNode *tn, Span sp) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_CAST; e->span = sp; e->lhs = lhs; e->cast_type = tn;
    return e;
}

static Expr *as_call(Expr *lhs, Expr **args, size_t n, Span sp) {
    Expr *e = (Expr *)nx_alloc(sizeof(Expr));
    e->kind = EXPR_CALL; e->span = sp; e->lhs = lhs; e->arg_count = n;
    if (n > 0) {
        e->args = (Expr **)nx_alloc(n * sizeof(Expr *));
        memcpy(e->args, args, n * sizeof(Expr *));
    }
    return e;
}

static Expr *as_zero_expr(const Type *t, Span sp) {
    if (!t || t->kind == TY_VOID) return as_int(0, sp);
    if (t->kind == TY_BOOL) return as_bool(false, sp);
    if (ty_is_float(t)) {
        Expr *e = (Expr *)nx_alloc(sizeof(Expr));
        e->kind = EXPR_FLOAT; e->span = sp; e->float_val = 0.0;
        return e;
    }
    if (t->kind == TY_PTR || t->kind == TY_FN || t->kind == TY_NULL) return as_null(sp);
    if (t->kind == TY_STRUCT) {
        Expr *e = (Expr *)nx_alloc(sizeof(Expr));
        e->kind = EXPR_STRUCT_LIT; e->span = sp; e->str_val = nx_strdup(t->name);
        return e;
    }
    if (t->kind == TY_ARRAY) {
        size_t cnt = t->array_len > 0 ? (size_t)t->array_len : 0;
        Expr **arr = cnt ? (Expr **)nx_alloc(cnt * sizeof(Expr *)) : NULL;
        for (size_t i = 0; i < cnt; i++) arr[i] = as_zero_expr(t->inner, sp);
        Expr *ae = (Expr *)nx_alloc(sizeof(Expr));
        ae->kind = EXPR_ARRAY_LIT; ae->span = sp; ae->args = arr; ae->arg_count = cnt;
        return ae;
    }
    if (t->kind == TY_SLICE) {
        Expr *elem = as_zero_expr(t->inner, sp);
        Expr *ae = (Expr *)nx_alloc(sizeof(Expr));
        ae->kind = EXPR_ARRAY_LIT; ae->span = sp;
        ae->args = (Expr **)nx_alloc(sizeof(Expr *)); ae->args[0] = elem; ae->arg_count = 1;
        Expr *se = (Expr *)nx_alloc(sizeof(Expr));
        se->kind = EXPR_SLICE; se->span = sp; se->lhs = ae; se->rhs = as_int(0, sp); se->end_expr = as_int(0, sp);
        return se;
    }
    return as_int(0, sp);
}

static Stmt *as_st_expr(Expr *e, Span sp) {
    Stmt *s = (Stmt *)nx_alloc(sizeof(Stmt));
    s->kind = STMT_EXPR; s->span = sp; s->expr = e;
    return s;
}

static Stmt *as_st_let(const char *nm, TypeNode *tn, bool is_mut, Expr *init, Span sp) {
    Stmt *s = (Stmt *)nx_alloc(sizeof(Stmt));
    s->kind = STMT_LET; s->span = sp; s->name = nx_strdup(nm); s->type_ann = tn; s->is_mut = is_mut; s->expr = init;
    return s;
}

static Stmt *as_st_assign(Expr *tgt, TokKind op, Expr *rhs, Span sp) {
    Stmt *s = (Stmt *)nx_alloc(sizeof(Stmt));
    s->kind = STMT_ASSIGN; s->span = sp; s->target = tgt; s->op = op; s->expr = rhs;
    return s;
}

static Stmt *as_st_ret(Expr *e, Span sp) {
    Stmt *s = (Stmt *)nx_alloc(sizeof(Stmt));
    s->kind = STMT_RETURN; s->span = sp; s->expr = e;
    return s;
}

static Stmt *as_st_if(Expr *cond, Stmt *tb, Stmt *eb, Span sp) {
    Stmt *s = (Stmt *)nx_alloc(sizeof(Stmt));
    s->kind = STMT_IF; s->span = sp; s->expr = cond; s->then_branch = tb; s->else_branch = eb;
    return s;
}

static Stmt *as_st_blk(Stmt **stmts, size_t n, Span sp) {
    Stmt *s = (Stmt *)nx_alloc(sizeof(Stmt));
    s->kind = STMT_BLOCK; s->span = sp; s->stmt_count = n;
    if (n > 0) {
        s->stmts = (Stmt **)nx_alloc(n * sizeof(Stmt *));
        memcpy(s->stmts, stmts, n * sizeof(Stmt *));
    }
    return s;
}

static void ensure_libc_alloc_externs(Checker *c, Span sp) {
    if (!find_fn(c, "calloc")) {
        FnDecl *fd = (FnDecl *)nx_alloc(sizeof(FnDecl));
        fd->name = nx_strdup("calloc");
        fd->span = sp; fd->file = c->file;
        fd->param_count = 2;
        fd->params = (FieldDecl *)nx_alloc(2 * sizeof(FieldDecl));
        fd->params[0] = (FieldDecl){ nx_strdup("count"), type_to_typenode(&g_ty_usize, sp), sp, &g_ty_usize };
        fd->params[1] = (FieldDecl){ nx_strdup("size"),  type_to_typenode(&g_ty_usize, sp), sp, &g_ty_usize };
        Type *pu8 = make_ptr_type(&g_ty_u8);
        fd->ret_type = type_to_typenode(pu8, sp);
        fd->resolved_ret = pu8;
        register_fn_sig(c, fd, true, "C");
    }
    if (!find_fn(c, "free")) {
        FnDecl *fd = (FnDecl *)nx_alloc(sizeof(FnDecl));
        fd->name = nx_strdup("free");
        fd->span = sp; fd->file = c->file;
        fd->param_count = 1;
        Type *pu8 = make_ptr_type(&g_ty_u8);
        fd->params = (FieldDecl *)nx_alloc(sizeof(FieldDecl));
        fd->params[0] = (FieldDecl){ nx_strdup("ptr"), type_to_typenode(pu8, sp), sp, pu8 };
        fd->ret_type = type_to_typenode(&g_ty_void, sp);
        fd->resolved_ret = &g_ty_void;
        register_fn_sig(c, fd, true, "C");
    }
}

static Expr *as_call_free(Checker *c, Expr *ptr_e, Span sp) {
    FnSym *fs = find_fn(c, "free");
    Type *exp_p = (fs && fs->param_count > 0) ? fs->param_types[0] : make_ptr_type(&g_ty_u8);
    Expr *arg = as_cast(ptr_e, type_to_typenode(exp_p, sp), sp);
    return as_call(as_id("free", sp), &arg, 1, sp);
}

static Type *get_or_make_future_type(Checker *c, Type *inner) {
    if (!inner) inner = &g_ty_void;
    for (size_t i = 0; i < c->sh->sr.struct_count; i++) {
        Type *t = c->sh->sr.structs[i];
        if (t->is_future && ty_equal(t->inner, inner)) return t;
    }
    uint64_t h = fnv1a_ty(inner, 14695981039346656037ULL);
    char fname[64];
    snprintf(fname, sizeof(fname), "__NxFut_%016llx", (unsigned long long)h);
    Type *existing = find_struct(c, fname);
    if (existing) return existing;

    Type *pu8 = make_ptr_type(&g_ty_u8);
    Type *pp[2] = { pu8, pu8 };
    Type *poll_ty = make_fn_type(pp, 2, &g_ty_bool);
    Type *free_ty = make_fn_type(&pu8, 1, &g_ty_void);

    Type *ft = (Type *)nx_alloc(sizeof(Type));
    ft->kind = TY_STRUCT;
    ft->name = nx_strdup(fname);
    ft->inner = inner;
    ft->is_future = true;
    ft->is_owned = true;
    ft->size = 24;
    ft->align = 8;
    ft->field_count = 3;
    ft->fields = (StructField *)nx_alloc(3 * sizeof(StructField));
    ft->fields[0] = (StructField){ nx_strdup("state_ptr"), pu8, 0 };
    ft->fields[1] = (StructField){ nx_strdup("poll_fn"), poll_ty, 8 };
    ft->fields[2] = (StructField){ nx_strdup("free_fn"), free_ty, 16 };
    ft->layout_state = 2;

    c->sh->sr.structs = (Type **)nx_realloc(c->sh->sr.structs, (c->sh->sr.struct_count + 1) * sizeof(Type *));
    c->sh->sr.structs[c->sh->sr.struct_count++] = ft;
    return ft;
}

static Type *get_or_make_str_type(Checker *c) {
    for (size_t i = 0; i < c->sh->sr.struct_count; i++) {
        Type *t = c->sh->sr.structs[i];
        if (t->is_str) return t;
    }
    Type *existing = find_struct(c, "__NxStr");
    if (existing) {
        existing->is_str = true;
        return existing;
    }
    Type *pu8 = make_ptr_type(&g_ty_u8);
    Type *st = (Type *)nx_alloc(sizeof(Type));
    st->kind = TY_STRUCT;
    st->name = nx_strdup("__NxStr");
    st->is_str = true;
    st->is_owned = false;
    st->size = 24;
    st->align = 8;
    st->field_count = 3;
    st->fields = (StructField *)nx_alloc(3 * sizeof(StructField));
    st->fields[0] = (StructField){ nx_strdup("ptr"), pu8, 0 };
    st->fields[1] = (StructField){ nx_strdup("len"), &g_ty_usize, 8 };
    st->fields[2] = (StructField){ nx_strdup("cap"), &g_ty_usize, 16 };
    st->layout_state = 2;

    c->sh->sr.structs = (Type **)nx_realloc(c->sh->sr.structs, (c->sh->sr.struct_count + 1) * sizeof(Type *));
    c->sh->sr.structs[c->sh->sr.struct_count++] = st;
    return st;
}

static Type *get_or_make_simd_type(Checker *c, Type *elem, uint8_t lanes) {
    char vname[64];
    snprintf(vname, sizeof(vname), "__NxVec_%s%ux%u",
             (elem && elem->kind == TY_F32) ? "f" : "i",
             (elem && elem->kind == TY_F32) ? 32U : 64U,
             (unsigned)lanes);
    Type *existing = find_struct(c, vname);
    if (existing) return existing;

    Type *arr_ty = make_array_type(elem, (int64_t)lanes);
    size_t vec_bytes = elem->size * (size_t)lanes;
    Type *st = (Type *)nx_alloc(sizeof(Type));
    st->kind = TY_STRUCT;
    st->name = nx_strdup(vname);
    st->is_simd = true;
    st->simd_lanes = lanes;
    st->inner = elem;
    st->is_owned = false;
    st->size = vec_bytes;
    st->align = vec_bytes;
    st->field_count = 1;
    st->fields = (StructField *)nx_alloc(sizeof(StructField));
    st->fields[0] = (StructField){ nx_strdup("v"), arr_ty, 0 };
    st->layout_state = 2;

    c->sh->sr.structs = (Type **)nx_realloc(c->sh->sr.structs, (c->sh->sr.struct_count + 1) * sizeof(Type *));
    c->sh->sr.structs[c->sh->sr.struct_count++] = st;
    return st;
}

static Type *resolve_named_builtin_type(Checker *c, const char *n) {
    if (!n) return NULL;
    if (strcmp(n, "str") == 0 || strcmp(n, "__NxStr") == 0) {
        return get_or_make_str_type(c);
    }
    if (strcmp(n, "f32x4") == 0 || strcmp(n, "__NxVec_f32x4") == 0) {
        return get_or_make_simd_type(c, &g_ty_f32, 4);
    }
    if (strcmp(n, "f32x8") == 0 || strcmp(n, "__NxVec_f32x8") == 0) {
        return get_or_make_simd_type(c, &g_ty_f32, 8);
    }
    if (strcmp(n, "i64x4") == 0 || strcmp(n, "__NxVec_i64x4") == 0) {
        return get_or_make_simd_type(c, &g_ty_i64, 4);
    }
    return NULL;
}

static void rewrite_expr_to_call(Checker *c, Expr *e, const char *fn_name, Expr **args, size_t arg_count) {
    FnSym *sf = find_fn(c, fn_name);
    if (!sf) nx_fatal(c->file, e->span, "string runtime function '%s' not found", fn_name);
    Span sp = e->span;
    Expr *callee = (Expr *)nx_alloc(sizeof(Expr));
    callee->kind = EXPR_IDENT;
    callee->span = sp;
    callee->str_val = nx_strdup(fn_name);
    callee->type = make_fn_type(sf->param_types, sf->param_count, sf->ret_type);
    memset(e, 0, sizeof(Expr));
    e->kind = EXPR_CALL;
    e->span = sp;
    e->lhs = callee;
    e->arg_count = arg_count;
    e->args = (Expr **)nx_alloc(arg_count * sizeof(Expr *));
    for (size_t i = 0; i < arg_count; i++) e->args[i] = args[i];
    e->type = sf->ret_type;
}

static Type *register_struct_from_fields(Checker *c, const char *nm, FieldDecl *fields, size_t cnt, Span sp) {
    Decl *sd = (Decl *)nx_alloc(sizeof(Decl));
    sd->kind = DECL_STRUCT; sd->span = sp; sd->file = c->file;
    sd->name = nx_strdup(nm); sd->field_count = cnt; sd->fields = fields;

    Type *st = (Type *)nx_alloc(sizeof(Type));
    st->kind = TY_STRUCT; st->name = nx_strdup(nm); st->struct_decl = sd;
    sd->resolved_struct = st;
    c->sh->sr.structs = (Type **)nx_realloc(c->sh->sr.structs, (c->sh->sr.struct_count + 1) * sizeof(Type *));
    c->sh->sr.structs[c->sh->sr.struct_count++] = st;
    compute_struct_layout(c, st);
    return st;
}

static const char *ensure_yield_now_fn(Checker *c, Span sp) {
    FnSym *ex = find_fn(c, "yield_now");
    if (ex) return ex->name;
    ensure_libc_alloc_externs(c, sp);
    Type *fut_void = get_or_make_future_type(c, &g_ty_void);
    Type *pu8 = make_ptr_type(&g_ty_u8);

    FieldDecl *yfs = (FieldDecl *)nx_alloc(sizeof(FieldDecl));
    yfs[0] = (FieldDecl){ nx_strdup("step"), type_to_typenode(&g_ty_i64, sp), sp, &g_ty_i64 };
    Type *yframe = register_struct_from_fields(c, "__NxYieldFrame", yfs, 1, sp);
    Type *pyf = make_ptr_type(yframe);

    Stmt *pst[3];
    pst[0] = as_st_let("__f", type_to_typenode(pyf, sp), false, as_cast(as_id("__raw", sp), type_to_typenode(pyf, sp), sp), sp);
    Expr *cond0 = (Expr *)nx_alloc(sizeof(Expr));
    cond0->kind = EXPR_BINARY; cond0->span = sp; cond0->op = TOK_EQ;
    cond0->lhs = as_fld(as_id("__f", sp), "step", sp); cond0->rhs = as_int(0, sp);
    Stmt *tb0[2] = { as_st_assign(as_fld(as_id("__f", sp), "step", sp), TOK_ASSIGN, as_int(1, sp), sp), as_st_ret(as_bool(false, sp), sp) };
    pst[1] = as_st_if(cond0, as_st_blk(tb0, 2, sp), NULL, sp);
    pst[2] = as_st_ret(as_bool(true, sp), sp);
    Stmt *uns_p = (Stmt *)nx_alloc(sizeof(Stmt));
    uns_p->kind = STMT_UNSAFE; uns_p->span = sp; uns_p->body = as_st_blk(pst, 3, sp);

    FnDecl *pdecl = (FnDecl *)nx_alloc(sizeof(FnDecl));
    pdecl->name = nx_strdup("__nx_yield_poll"); pdecl->span = sp; pdecl->file = c->file;
    pdecl->param_count = 2; pdecl->params = (FieldDecl *)nx_alloc(2 * sizeof(FieldDecl));
    pdecl->params[0] = (FieldDecl){ nx_strdup("__raw"), type_to_typenode(pu8, sp), sp, pu8 };
    pdecl->params[1] = (FieldDecl){ nx_strdup("__out"), type_to_typenode(pu8, sp), sp, pu8 };
    pdecl->ret_type = type_to_typenode(&g_ty_bool, sp);
    pdecl->body = as_st_blk(&uns_p, 1, sp);
    FnSym *psym = register_fn_sig(c, pdecl, false, NULL);
    size_t poll_idx = (size_t)(psym - c->sh->sr.fns);
    check_fn_body(c, poll_idx);

    Expr *cnull = (Expr *)nx_alloc(sizeof(Expr));
    cnull->kind = EXPR_BINARY; cnull->span = sp; cnull->op = TOK_NEQ;
    cnull->lhs = as_id("__raw", sp); cnull->rhs = as_null(sp);
    Stmt *fst = as_st_if(cnull, as_st_expr(as_call_free(c, as_id("__raw", sp), sp), sp), NULL, sp);
    Stmt *uns_f = (Stmt *)nx_alloc(sizeof(Stmt));
    uns_f->kind = STMT_UNSAFE; uns_f->span = sp; uns_f->body = as_st_blk(&fst, 1, sp);
    FnDecl *fdecl = (FnDecl *)nx_alloc(sizeof(FnDecl));
    fdecl->name = nx_strdup("__nx_yield_free"); fdecl->span = sp; fdecl->file = c->file;
    fdecl->param_count = 1; fdecl->params = (FieldDecl *)nx_alloc(sizeof(FieldDecl));
    fdecl->params[0] = (FieldDecl){ nx_strdup("__raw"), type_to_typenode(pu8, sp), sp, pu8 };
    fdecl->ret_type = type_to_typenode(&g_ty_void, sp);
    fdecl->body = as_st_blk(&uns_f, 1, sp);
    FnSym *fsym = register_fn_sig(c, fdecl, false, NULL);
    size_t free_idx = (size_t)(fsym - c->sh->sr.fns);
    check_fn_body(c, free_idx);

    Expr *sz = (Expr *)nx_alloc(sizeof(Expr));
    sz->kind = EXPR_SIZEOF; sz->span = sp; sz->cast_type = type_to_typenode(yframe, sp);
    Expr *cargs[2] = { as_int(1, sp), sz };
    Expr *mem = as_cast(as_call(as_id("calloc", sp), cargs, 2, sp), type_to_typenode(pu8, sp), sp);
    Stmt *yst[2];
    yst[0] = as_st_let("__mem", type_to_typenode(pu8, sp), false, mem, sp);
    FieldInit *finits = (FieldInit *)nx_alloc(3 * sizeof(FieldInit));
    finits[0] = (FieldInit){ nx_strdup("state_ptr"), as_id("__mem", sp) };
    finits[1] = (FieldInit){ nx_strdup("poll_fn"),   as_id("__nx_yield_poll", sp) };
    finits[2] = (FieldInit){ nx_strdup("free_fn"),   as_id("__nx_yield_free", sp) };
    Expr *fval = (Expr *)nx_alloc(sizeof(Expr));
    fval->kind = EXPR_STRUCT_LIT; fval->span = sp; fval->str_val = nx_strdup(fut_void->name);
    fval->inits = finits; fval->init_count = 3;
    yst[1] = as_st_ret(fval, sp);
    Stmt *uns_y = (Stmt *)nx_alloc(sizeof(Stmt));
    uns_y->kind = STMT_UNSAFE; uns_y->span = sp; uns_y->body = as_st_blk(yst, 2, sp);
    FnDecl *ydecl = (FnDecl *)nx_alloc(sizeof(FnDecl));
    ydecl->name = nx_strdup("yield_now"); ydecl->span = sp; ydecl->file = c->file;
    ydecl->ret_type = type_to_typenode(fut_void, sp);
    ydecl->body = as_st_blk(&uns_y, 1, sp);
    FnSym *ysym = register_fn_sig(c, ydecl, false, NULL);
    check_fn_body(c, (size_t)(ysym - c->sh->sr.fns));
    return ysym->name;
}

static const char *ensure_block_on_fn(Checker *c, Type *fut_ty, Span sp) {
    Type *inner = fut_ty->inner ? fut_ty->inner : &g_ty_void;
    uint64_t h = fnv1a_ty(inner, 14695981039346656037ULL);
    char bname[64];
    snprintf(bname, sizeof(bname), "__nx_block_on_%016llx", (unsigned long long)h);
    FnSym *ex = find_fn(c, bname);
    if (ex) return ex->name;

    Type *pu8 = make_ptr_type(&g_ty_u8);
    Stmt *bst[4];
    size_t bi = 0;
    if (inner->kind != TY_VOID) {
        bst[bi++] = as_st_let("__res", type_to_typenode(inner, sp), true, as_zero_expr(inner, sp), sp);
    }
    Stmt *wbody[3];
    size_t wi = 0;
    wbody[wi++] = as_st_let("__pf", NULL, false, as_fld(as_id("fut", sp), "poll_fn", sp), sp);
    Expr *out_arg = (inner->kind != TY_VOID)
        ? as_cast(as_un(TOK_AMP, as_id("__res", sp), sp), type_to_typenode(pu8, sp), sp)
        : as_cast(as_null(sp), type_to_typenode(pu8, sp), sp);
    Expr *pargs[2] = { as_fld(as_id("fut", sp), "state_ptr", sp), out_arg };
    wbody[wi++] = as_st_let("__done", type_to_typenode(&g_ty_bool, sp), false, as_call(as_id("__pf", sp), pargs, 2, sp), sp);

    Stmt *done_b[3];
    size_t di = 0;
    done_b[di++] = as_st_let("__ff", NULL, false, as_fld(as_id("fut", sp), "free_fn", sp), sp);
    Expr *st_nn = (Expr *)nx_alloc(sizeof(Expr));
    st_nn->kind = EXPR_BINARY; st_nn->span = sp; st_nn->op = TOK_NEQ;
    st_nn->lhs = as_fld(as_id("fut", sp), "state_ptr", sp); st_nn->rhs = as_null(sp);
    Expr *farg = as_fld(as_id("fut", sp), "state_ptr", sp);
    done_b[di++] = as_st_if(st_nn, as_st_expr(as_call(as_id("__ff", sp), &farg, 1, sp), sp), NULL, sp);
    done_b[di++] = as_st_ret(inner->kind != TY_VOID ? as_id("__res", sp) : NULL, sp);
    wbody[wi++] = as_st_if(as_id("__done", sp), as_st_blk(done_b, di, sp), NULL, sp);

    Stmt *wlp = (Stmt *)nx_alloc(sizeof(Stmt));
    wlp->kind = STMT_WHILE; wlp->span = sp; wlp->expr = as_bool(true, sp);
    wlp->body = as_st_blk(wbody, wi, sp);
    bst[bi++] = wlp;
    bst[bi++] = as_st_ret(inner->kind != TY_VOID ? as_id("__res", sp) : NULL, sp);

    Stmt *uns_b = (Stmt *)nx_alloc(sizeof(Stmt));
    uns_b->kind = STMT_UNSAFE; uns_b->span = sp; uns_b->body = as_st_blk(bst, bi, sp);

    FnDecl *bd = (FnDecl *)nx_alloc(sizeof(FnDecl));
    bd->name = nx_strdup(bname); bd->span = sp; bd->file = c->file;
    bd->param_count = 1; bd->params = (FieldDecl *)nx_alloc(sizeof(FieldDecl));
    bd->params[0] = (FieldDecl){ nx_strdup("fut"), type_to_typenode(fut_ty, sp), sp, fut_ty };
    bd->ret_type = type_to_typenode(inner, sp);
    bd->body = as_st_blk(&uns_b, 1, sp);
    FnSym *bsym = register_fn_sig(c, bd, false, NULL);
    check_fn_body(c, (size_t)(bsym - c->sh->sr.fns));
    return bsym->name;
}

typedef struct { const char *orig; const char *field; int depth; Type *ty; } AsyncVarRec;
typedef struct { Stmt *stmt; int depth; } AsyncDeferRec;
typedef struct { int break_st; int cont_st; size_t defer_mark; } AsyncLoopRec;
typedef struct { Stmt **stmts; size_t count; size_t cap; } AsyncState;
typedef struct { const char *name; Type *ty; } AsyncSubSlot;
typedef struct { Expr *lhs; Expr *rhs; } AsyncGuardClear;

typedef struct {
    Checker *c;
    FnSym *orig_fn;
    Type *inner_ret;
    Span span;
    char frame_name[256];
    FieldDecl *fields; size_t field_count; size_t field_cap;
    AsyncVarRec *vars; size_t var_count; size_t var_cap;
    AsyncState *states; size_t state_count; size_t state_cap;
    int cur_state;
    bool cur_ended;
    AsyncDeferRec *defers; size_t defer_count; size_t defer_cap; int blk_depth;
    AsyncLoopRec *loops; size_t loop_count; size_t loop_cap;
    AsyncSubSlot *subs; size_t sub_count; size_t sub_cap;
    AsyncGuardClear *pending_clears; size_t pending_count;
    int seq;
} AsyncCtx;

static const char *ax_add_field(AsyncCtx *ax, const char *fnm, Type *ty, Span sp) {
    if (ax->field_count == ax->field_cap) {
        ax->field_cap = ax->field_cap ? ax->field_cap * 2 : 16;
        ax->fields = (FieldDecl *)nx_realloc(ax->fields, ax->field_cap * sizeof(FieldDecl));
    }
    ax->fields[ax->field_count++] = (FieldDecl){ nx_strdup(fnm), type_to_typenode(ty, sp), sp, ty };
    return ax->fields[ax->field_count - 1].name;
}

static const char *ax_push_var(AsyncCtx *ax, const char *orig, const char *field, Type *ty) {
    if (ax->var_count == ax->var_cap) {
        ax->var_cap = ax->var_cap ? ax->var_cap * 2 : 16;
        ax->vars = (AsyncVarRec *)nx_realloc(ax->vars, ax->var_cap * sizeof(AsyncVarRec));
    }
    ax->vars[ax->var_count++] = (AsyncVarRec){ orig, field, ax->blk_depth, ty };
    return field;
}

static const char *ax_find_var(const AsyncCtx *ax, const char *orig) {
    for (size_t i = ax->var_count; i > 0; i--) {
        if (strcmp(ax->vars[i - 1].orig, orig) == 0) return ax->vars[i - 1].field;
    }
    return NULL;
}

static int ax_new_state(AsyncCtx *ax) {
    if (ax->state_count == ax->state_cap) {
        ax->state_cap = ax->state_cap ? ax->state_cap * 2 : 16;
        ax->states = (AsyncState *)nx_realloc(ax->states, ax->state_cap * sizeof(AsyncState));
    }
    int id = (int)ax->state_count++;
    ax->states[id] = (AsyncState){ NULL, 0, 0 };
    return id;
}

static void ax_emit(AsyncCtx *ax, Stmt *s) {
    if (!s || ax->cur_ended) return;
    AsyncState *st = &ax->states[ax->cur_state];
    if (st->count == st->cap) {
        st->cap = st->cap ? st->cap * 2 : 8;
        st->stmts = (Stmt **)nx_realloc(st->stmts, st->cap * sizeof(Stmt *));
    }
    st->stmts[st->count++] = s;
}

static void ax_emit_goto(AsyncCtx *ax, int target) {
    if (ax->cur_ended) return;
    ax_emit(ax, as_st_assign(as_fld(as_id("__f", ax->span), "__state", ax->span), TOK_ASSIGN, as_int(target, ax->span), ax->span));
    Stmt *ct = (Stmt *)nx_alloc(sizeof(Stmt));
    ct->kind = STMT_CONTINUE; ct->span = ax->span;
    ax_emit(ax, ct);
    ax->cur_ended = true;
}

static bool ax_expr_has_await(const Expr *e) {
    if (!e) return false;
    if (e->kind == EXPR_AWAIT) return true;
    if (ax_expr_has_await(e->lhs) || ax_expr_has_await(e->rhs) || ax_expr_has_await(e->end_expr)) return true;
    for (size_t i = 0; i < e->arg_count; i++) if (ax_expr_has_await(e->args[i])) return true;
    for (size_t i = 0; i < e->init_count; i++) if (ax_expr_has_await(e->inits[i].value)) return true;
    for (size_t i = 0; i < e->match_arm_count; i++) {
        if (ax_expr_has_await(e->match_arms[i].value)) return true;
    }
    return false;
}

static bool ax_stmt_needs_sm(const Stmt *s, bool in_sm_loop) {
    if (!s) return false;
    switch (s->kind) {
        case STMT_RETURN: return true;
        case STMT_BREAK:
        case STMT_CONTINUE: return in_sm_loop;
        case STMT_EXPR:
        case STMT_LET:
        case STMT_ASSIGN: return ax_expr_has_await(s->expr) || ax_expr_has_await(s->target);
        case STMT_BLOCK:
            for (size_t i = 0; i < s->stmt_count; i++) if (ax_stmt_needs_sm(s->stmts[i], in_sm_loop)) return true;
            return false;
        case STMT_IF:
            return ax_expr_has_await(s->expr) || ax_stmt_needs_sm(s->then_branch, in_sm_loop) || ax_stmt_needs_sm(s->else_branch, in_sm_loop);
        case STMT_WHILE:
        case STMT_FOR_RANGE:
            return ax_expr_has_await(s->expr) || ax_expr_has_await(s->target) || ax_stmt_needs_sm(s->body, false);
        case STMT_MATCH:
            if (ax_expr_has_await(s->expr)) return true;
            for (size_t i = 0; i < s->arm_count; i++) if (ax_stmt_needs_sm(s->arms[i].body, in_sm_loop)) return true;
            return false;
        case STMT_DEFER:
        case STMT_UNSAFE:
            return ax_stmt_needs_sm(s->body, in_sm_loop);
        default: return false;
    }
}

static Expr *ax_clone_rw_expr(AsyncCtx *ax, const Expr *e, const char **local_sh, size_t lsc) {
    if (!e) return NULL;
    if (e->kind == EXPR_IDENT && e->str_val) {
        bool is_sh = false;
        for (size_t i = 0; i < lsc; i++) if (strcmp(local_sh[i], e->str_val) == 0) { is_sh = true; break; }
        if (!is_sh) {
            const char *fnm = ax_find_var(ax, e->str_val);
            if (fnm) {
                if (e->move_guard_var) {
                    const char *gfn = ax_find_var(ax, e->move_guard_var);
                    if (gfn) {
                        ax->pending_clears = (AsyncGuardClear *)nx_realloc(ax->pending_clears, (ax->pending_count + 1) * sizeof(AsyncGuardClear));
                        ax->pending_clears[ax->pending_count++] = (AsyncGuardClear){ as_fld(as_id("__f", e->span), gfn, e->span), as_int(0, e->span) };
                    }
                }
                return as_fld(as_id("__f", e->span), fnm, e->span);
            }
        }
    }
    Expr *n = (Expr *)nx_alloc(sizeof(Expr));
    *n = *e;
    n->move_guard_var = NULL;
    n->borrow_is_ref = false; n->borrow_is_mut = false; n->borrow_root = NULL; n->borrow_depth = 0;
    if (e->str_val) n->str_val = nx_strdup(e->str_val);
    if (e->member_name) n->member_name = nx_strdup(e->member_name);
    if (e->lambda_callee) n->lambda_callee = nx_strdup(e->lambda_callee);
    n->lhs = ax_clone_rw_expr(ax, e->lhs, local_sh, lsc);
    n->rhs = ax_clone_rw_expr(ax, e->rhs, local_sh, lsc);
    n->end_expr = ax_clone_rw_expr(ax, e->end_expr, local_sh, lsc);
    if (e->arg_count > 0) {
        n->args = (Expr **)nx_alloc(e->arg_count * sizeof(Expr *));
        for (size_t i = 0; i < e->arg_count; i++) n->args[i] = ax_clone_rw_expr(ax, e->args[i], local_sh, lsc);
    }
    if (e->init_count > 0) {
        n->inits = (FieldInit *)nx_alloc(e->init_count * sizeof(FieldInit));
        for (size_t i = 0; i < e->init_count; i++) {
            n->inits[i].name = nx_strdup(e->inits[i].name);
            n->inits[i].value = ax_clone_rw_expr(ax, e->inits[i].value, local_sh, lsc);
        }
    }
    if (e->match_arm_count > 0) {
        n->match_arms = (ExprMatchArm *)nx_alloc(e->match_arm_count * sizeof(ExprMatchArm));
        for (size_t i = 0; i < e->match_arm_count; i++) {
            n->match_arms[i].pattern = ax_clone_rw_expr(ax, e->match_arms[i].pattern, local_sh, lsc);
            n->match_arms[i].value = ax_clone_rw_expr(ax, e->match_arms[i].value, local_sh, lsc);
        }
    }
    n->type = NULL;
    return n;
}

static Stmt *ax_clone_rw_stmt(AsyncCtx *ax, const Stmt *s, const char **local_sh, size_t lsc) {
    if (!s) return NULL;
    Stmt *n = (Stmt *)nx_alloc(sizeof(Stmt));
    *n = *s;
    n->reinit_guard_var = NULL; n->drop_old_fn = NULL; n->resolved_type = NULL;
    if (s->name) n->name = nx_strdup(s->name);
    if (s->type_ann) n->type_ann = type_to_typenode(s->resolved_type, s->span);
    n->target = ax_clone_rw_expr(ax, s->target, local_sh, lsc);
    n->expr = ax_clone_rw_expr(ax, s->expr, local_sh, lsc);
    n->then_branch = ax_clone_rw_stmt(ax, s->then_branch, local_sh, lsc);
    n->else_branch = ax_clone_rw_stmt(ax, s->else_branch, local_sh, lsc);
    if (s->kind == STMT_BLOCK) {
        size_t nlsc = lsc;
        const char **nsh = NULL;
        if (lsc > 0) { nsh = (const char **)nx_alloc(lsc * sizeof(const char *)); memcpy(nsh, local_sh, lsc * sizeof(const char *)); }
        if (s->stmt_count > 0) {
            n->stmts = (Stmt **)nx_alloc(s->stmt_count * sizeof(Stmt *));
            for (size_t i = 0; i < s->stmt_count; i++) {
                n->stmts[i] = ax_clone_rw_stmt(ax, s->stmts[i], nsh, nlsc);
                if (s->stmts[i]->kind == STMT_LET) {
                    nsh = (const char **)nx_realloc(nsh, (nlsc + 1) * sizeof(const char *));
                    nsh[nlsc++] = s->stmts[i]->name;
                }
            }
        }
        free(nsh);
    } else if (s->kind == STMT_FOR_RANGE) {
        size_t nlsc = lsc + 1;
        const char **nsh = (const char **)nx_alloc(nlsc * sizeof(const char *));
        if (lsc > 0) memcpy(nsh, local_sh, lsc * sizeof(const char *));
        nsh[lsc] = s->name;
        n->body = ax_clone_rw_stmt(ax, s->body, nsh, nlsc);
        free(nsh);
    } else {
        n->body = ax_clone_rw_stmt(ax, s->body, local_sh, lsc);
    }
    if (s->arm_count > 0) {
        n->arms = (MatchArm *)nx_alloc(s->arm_count * sizeof(MatchArm));
        for (size_t i = 0; i < s->arm_count; i++) {
            n->arms[i].pattern = ax_clone_rw_expr(ax, s->arms[i].pattern, local_sh, lsc);
            n->arms[i].body = ax_clone_rw_stmt(ax, s->arms[i].body, local_sh, lsc);
        }
    }
    return n;
}

static void ax_flush_pending(AsyncCtx *ax, Span sp) {
    for (size_t i = 0; i < ax->pending_count; i++) {
        ax_emit(ax, as_st_assign(ax->pending_clears[i].lhs, TOK_ASSIGN, ax->pending_clears[i].rhs, sp));
    }
    free(ax->pending_clears);
    ax->pending_clears = NULL;
    ax->pending_count = 0;
}

static Expr *ax_hoist_temp(AsyncCtx *ax, Expr *rhs, Type *ty, Span sp) {
    char tnm[48];
    snprintf(tnm, sizeof(tnm), "__tmp_%d", ax->seq++);
    const char *fnm = ax_add_field(ax, tnm, ty ? ty : &g_ty_i64, sp);
    ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), fnm, sp), TOK_ASSIGN, rhs, sp));
    return as_fld(as_id("__f", sp), fnm, sp);
}

static Expr *ax_lower_expr(AsyncCtx *ax, const Expr *e) {
    if (!e) return NULL;
    if (!ax_expr_has_await(e)) return ax_clone_rw_expr(ax, e, NULL, 0);
    Span sp = e->span;

    if (e->kind == EXPR_AWAIT) {
        size_t save_pc = ax->pending_count;
        Expr *fut_e = ax_lower_expr(ax, e->lhs);
        size_t new_clears = ax->pending_count - save_pc;
        AsyncGuardClear *init_clears = NULL;
        if (new_clears > 0) {
            init_clears = (AsyncGuardClear *)nx_alloc(new_clears * sizeof(AsyncGuardClear));
            memcpy(init_clears, ax->pending_clears + save_pc, new_clears * sizeof(AsyncGuardClear));
            ax->pending_count = save_pc;
        }
        ax_flush_pending(ax, sp);

        int id = ax->seq++;
        char sub_nm[48], aw_nm[48];
        snprintf(sub_nm, sizeof(sub_nm), "__sub_%d", id);
        snprintf(aw_nm, sizeof(aw_nm), "__aw_%d", id);
        Type *fut_ty = e->lhs->type;
        Type *res_ty = e->type ? e->type : &g_ty_void;
        const char *sub_f = ax_add_field(ax, sub_nm, fut_ty, sp);
        ax->subs = (AsyncSubSlot *)nx_realloc(ax->subs, (ax->sub_count + 1) * sizeof(AsyncSubSlot));
        ax->subs[ax->sub_count++] = (AsyncSubSlot){ sub_f, fut_ty };
        const char *aw_f = (res_ty->kind != TY_VOID) ? ax_add_field(ax, aw_nm, res_ty, sp) : NULL;

        int wait_st = ax_new_state(ax);
        int next_st = ax_new_state(ax);
        ax_emit_goto(ax, wait_st);
        ax->cur_state = wait_st; ax->cur_ended = false;

        Expr *is_uninit = (Expr *)nx_alloc(sizeof(Expr));
        is_uninit->kind = EXPR_BINARY; is_uninit->span = sp; is_uninit->op = TOK_EQ;
        is_uninit->lhs = as_fld(as_fld(as_id("__f", sp), sub_f, sp), "state_ptr", sp);
        is_uninit->rhs = as_null(sp);
        Stmt **init_s = (Stmt **)nx_alloc((new_clears + 1) * sizeof(Stmt *));
        for (size_t k = 0; k < new_clears; k++) {
            init_s[k] = as_st_assign(init_clears[k].lhs, TOK_ASSIGN, init_clears[k].rhs, sp);
        }
        init_s[new_clears] = as_st_assign(as_fld(as_id("__f", sp), sub_f, sp), TOK_ASSIGN, fut_e, sp);
        free(init_clears);
        ax_emit(ax, as_st_if(is_uninit, as_st_blk(init_s, new_clears + 1, sp), NULL, sp));
        free(init_s);

        Type *pu8 = make_ptr_type(&g_ty_u8);
        ax_emit(ax, as_st_let("__pf", NULL, false, as_fld(as_fld(as_id("__f", sp), sub_f, sp), "poll_fn", sp), sp));
        Expr *out_arg = NULL;
        if (res_ty->kind != TY_VOID) {
            ax_emit(ax, as_st_let("__res", type_to_typenode(res_ty, sp), true, as_zero_expr(res_ty, sp), sp));
            out_arg = as_cast(as_un(TOK_AMP, as_id("__res", sp), sp), type_to_typenode(pu8, sp), sp);
        } else {
            out_arg = as_cast(as_null(sp), type_to_typenode(pu8, sp), sp);
        }
        Expr *pargs[2] = { as_fld(as_fld(as_id("__f", sp), sub_f, sp), "state_ptr", sp), out_arg };
        ax_emit(ax, as_st_let("__done", type_to_typenode(&g_ty_bool, sp), false, as_call(as_id("__pf", sp), pargs, 2, sp), sp));
        ax_emit(ax, as_st_if(as_un(TOK_BANG, as_id("__done", sp), sp), as_st_ret(as_bool(false, sp), sp), NULL, sp));

        ax_emit(ax, as_st_let("__ff", NULL, false, as_fld(as_fld(as_id("__f", sp), sub_f, sp), "free_fn", sp), sp));
        Expr *farg = as_fld(as_fld(as_id("__f", sp), sub_f, sp), "state_ptr", sp);
        ax_emit(ax, as_st_expr(as_call(as_id("__ff", sp), &farg, 1, sp), sp));
        ax_emit(ax, as_st_assign(as_fld(as_fld(as_id("__f", sp), sub_f, sp), "state_ptr", sp), TOK_ASSIGN, as_null(sp), sp));
        if (aw_f) ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), aw_f, sp), TOK_ASSIGN, as_id("__res", sp), sp));
        ax_emit_goto(ax, next_st);
        ax->cur_state = next_st; ax->cur_ended = false;
        return aw_f ? as_fld(as_id("__f", sp), aw_f, sp) : as_int(0, sp);
    }

    if (e->kind == EXPR_IF) {
        Expr *cond = ax_lower_expr(ax, e->lhs);
        ax_flush_pending(ax, sp);
        char tnm[48]; snprintf(tnm, sizeof(tnm), "__if_%d", ax->seq++);
        const char *res_f = (e->type && e->type->kind != TY_VOID) ? ax_add_field(ax, tnm, e->type, sp) : NULL;
        int then_st = ax_new_state(ax), else_st = ax_new_state(ax), join_st = ax_new_state(ax);
        Stmt *ts_go[2] = { as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(then_st, sp), sp), NULL };
        Stmt *es_go[2] = { as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(else_st, sp), sp), NULL };
        ts_go[1] = (Stmt *)nx_alloc(sizeof(Stmt)); ts_go[1]->kind = STMT_CONTINUE; ts_go[1]->span = sp;
        es_go[1] = (Stmt *)nx_alloc(sizeof(Stmt)); es_go[1]->kind = STMT_CONTINUE; es_go[1]->span = sp;
        ax_emit(ax, as_st_if(cond, as_st_blk(ts_go, 2, sp), as_st_blk(es_go, 2, sp), sp));
        ax->cur_ended = true;

        ax->cur_state = then_st; ax->cur_ended = false;
        Expr *tv = ax_lower_expr(ax, e->rhs); ax_flush_pending(ax, sp);
        if (res_f) ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), res_f, sp), TOK_ASSIGN, tv, sp));
        ax_emit_goto(ax, join_st);

        ax->cur_state = else_st; ax->cur_ended = false;
        Expr *ev = ax_lower_expr(ax, e->end_expr); ax_flush_pending(ax, sp);
        if (res_f) ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), res_f, sp), TOK_ASSIGN, ev, sp));
        ax_emit_goto(ax, join_st);

        ax->cur_state = join_st; ax->cur_ended = false;
        return res_f ? as_fld(as_id("__f", sp), res_f, sp) : as_int(0, sp);
    }

    if (e->kind == EXPR_BINARY && (e->op == TOK_AND || e->op == TOK_OR) && ax_expr_has_await(e->rhs)) {
        Expr *lv = ax_lower_expr(ax, e->lhs); ax_flush_pending(ax, sp);
        char bnm[48]; snprintf(bnm, sizeof(bnm), "__sc_%d", ax->seq++);
        const char *sc_f = ax_add_field(ax, bnm, &g_ty_bool, sp);
        ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), sc_f, sp), TOK_ASSIGN, lv, sp));
        int rhs_st = ax_new_state(ax), join_st = ax_new_state(ax);
        Stmt *rhs_go[2] = { as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(rhs_st, sp), sp), NULL };
        Stmt *jn_go[2] = { as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(join_st, sp), sp), NULL };
        rhs_go[1] = (Stmt *)nx_alloc(sizeof(Stmt)); rhs_go[1]->kind = STMT_CONTINUE; rhs_go[1]->span = sp;
        jn_go[1] = (Stmt *)nx_alloc(sizeof(Stmt)); jn_go[1]->kind = STMT_CONTINUE; jn_go[1]->span = sp;
        Expr *cnd = as_fld(as_id("__f", sp), sc_f, sp);
        if (e->op == TOK_OR) cnd = as_un(TOK_BANG, cnd, sp);
        ax_emit(ax, as_st_if(cnd, as_st_blk(rhs_go, 2, sp), as_st_blk(jn_go, 2, sp), sp));
        ax->cur_ended = true;
        ax->cur_state = rhs_st; ax->cur_ended = false;
        Expr *rv = ax_lower_expr(ax, e->rhs); ax_flush_pending(ax, sp);
        ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), sc_f, sp), TOK_ASSIGN, rv, sp));
        ax_emit_goto(ax, join_st);
        ax->cur_state = join_st; ax->cur_ended = false;
        return as_fld(as_id("__f", sp), sc_f, sp);
    }

    Expr *n = (Expr *)nx_alloc(sizeof(Expr));
    *n = *e;
    n->move_guard_var = NULL; n->borrow_root = NULL; n->borrow_is_ref = false; n->borrow_is_mut = false;
    if (e->str_val) n->str_val = nx_strdup(e->str_val);
    if (e->member_name) n->member_name = nx_strdup(e->member_name);
    if (e->lambda_callee) n->lambda_callee = nx_strdup(e->lambda_callee);
    n->type = NULL;

    bool rhs_has = ax_expr_has_await(e->rhs) || ax_expr_has_await(e->end_expr);
    if (e->lhs) {
        n->lhs = ax_lower_expr(ax, e->lhs);
        if (rhs_has && !ax_expr_has_await(e->lhs) && e->lhs->type && e->lhs->type->kind != TY_VOID && e->kind != EXPR_CALL) {
            ax_flush_pending(ax, sp);
            n->lhs = ax_hoist_temp(ax, n->lhs, e->lhs->type, sp);
        }
    }
    if (e->rhs) {
        n->rhs = ax_lower_expr(ax, e->rhs);
        if (ax_expr_has_await(e->end_expr) && !ax_expr_has_await(e->rhs) && e->rhs->type) {
            ax_flush_pending(ax, sp);
            n->rhs = ax_hoist_temp(ax, n->rhs, e->rhs->type, sp);
        }
    }
    if (e->end_expr) n->end_expr = ax_lower_expr(ax, e->end_expr);
    if (e->arg_count > 0) {
        size_t last_aw = 0; bool any_aw = false;
        for (size_t i = 0; i < e->arg_count; i++) if (ax_expr_has_await(e->args[i])) { last_aw = i; any_aw = true; }
        n->args = (Expr **)nx_alloc(e->arg_count * sizeof(Expr *));
        for (size_t i = 0; i < e->arg_count; i++) {
            n->args[i] = ax_lower_expr(ax, e->args[i]);
            if (any_aw && i < last_aw && !ax_expr_has_await(e->args[i]) && e->args[i]->type) {
                ax_flush_pending(ax, sp);
                n->args[i] = ax_hoist_temp(ax, n->args[i], e->args[i]->type, sp);
            }
        }
    }
    if (e->init_count > 0) {
        size_t last_aw = 0; bool any_aw = false;
        for (size_t i = 0; i < e->init_count; i++) if (ax_expr_has_await(e->inits[i].value)) { last_aw = i; any_aw = true; }
        n->inits = (FieldInit *)nx_alloc(e->init_count * sizeof(FieldInit));
        for (size_t i = 0; i < e->init_count; i++) {
            n->inits[i].name = nx_strdup(e->inits[i].name);
            n->inits[i].value = ax_lower_expr(ax, e->inits[i].value);
            if (any_aw && i < last_aw && !ax_expr_has_await(e->inits[i].value) && e->inits[i].value->type) {
                ax_flush_pending(ax, sp);
                n->inits[i].value = ax_hoist_temp(ax, n->inits[i].value, e->inits[i].value->type, sp);
            }
        }
    }
    return n;
}

static void ax_lower_stmt(AsyncCtx *ax, const Stmt *s);

static void ax_emit_defers_down(AsyncCtx *ax, size_t target_cnt, Span sp) {
    for (size_t i = ax->defer_count; i > target_cnt; i--) {
        ax_lower_stmt(ax, ax->defers[i - 1].stmt);
        ax_flush_pending(ax, sp);
    }
}

static void ax_lower_stmt(AsyncCtx *ax, const Stmt *s) {
    if (!s || ax->cur_ended) return;
    Span sp = s->span;
    switch (s->kind) {
        case STMT_BLOCK: {
            size_t vmark = ax->var_count;
            size_t dmark = ax->defer_count;
            ax->blk_depth++;
            for (size_t i = 0; i < s->stmt_count && !ax->cur_ended; i++) {
                ax_lower_stmt(ax, s->stmts[i]);
            }
            if (!ax->cur_ended) ax_emit_defers_down(ax, dmark, sp);
            ax->defer_count = dmark;
            ax->var_count = vmark;
            ax->blk_depth--;
            return;
        }
        case STMT_LET: {
            Expr *init = ax_lower_expr(ax, s->expr);
            ax_flush_pending(ax, sp);
            char fnm[96];
            snprintf(fnm, sizeof(fnm), "__lv_%d_%.64s", ax->seq++, s->name);
            Type *vt = s->resolved_type ? s->resolved_type : &g_ty_i64;
            const char *f = ax_add_field(ax, fnm, vt, sp);
            ax_push_var(ax, s->name, f, vt);
            ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), f, sp), TOK_ASSIGN, init, sp));
            return;
        }
        case STMT_ASSIGN: {
            Expr *rhs = ax_lower_expr(ax, s->expr);
            Expr *tgt = ax_lower_expr(ax, s->target);
            ax_flush_pending(ax, sp);
            ax_emit(ax, as_st_assign(tgt, s->op, rhs, sp));
            if (s->reinit_guard_var) {
                const char *gf = ax_find_var(ax, s->reinit_guard_var);
                if (gf) ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), gf, sp), TOK_ASSIGN, as_int(1, sp), sp));
            }
            return;
        }
        case STMT_EXPR: {
            Expr *ex = ax_lower_expr(ax, s->expr);
            ax_flush_pending(ax, sp);
            if (!(s->expr && s->expr->kind == EXPR_AWAIT)) {
                ax_emit(ax, as_st_expr(ex, sp));
            }
            return;
        }
        case STMT_DEFER: {
            if (ax->defer_count == ax->defer_cap) {
                ax->defer_cap = ax->defer_cap ? ax->defer_cap * 2 : 8;
                ax->defers = (AsyncDeferRec *)nx_realloc(ax->defers, ax->defer_cap * sizeof(AsyncDeferRec));
            }
            ax->defers[ax->defer_count++] = (AsyncDeferRec){ s->body, ax->blk_depth };
            return;
        }
        case STMT_UNSAFE: {
            ax_lower_stmt(ax, s->body);
            return;
        }
        case STMT_RETURN: {
            Expr *rv = s->expr ? ax_lower_expr(ax, s->expr) : NULL;
            ax_flush_pending(ax, sp);
            if (rv && ax->inner_ret && ax->inner_ret->kind != TY_VOID) {
                Type *prt = make_ptr_type(ax->inner_ret);
                Expr *nout = (Expr *)nx_alloc(sizeof(Expr));
                nout->kind = EXPR_BINARY; nout->span = sp; nout->op = TOK_NEQ;
                nout->lhs = as_id("__out", sp); nout->rhs = as_null(sp);
                Expr *deref = as_un(TOK_STAR, as_cast(as_id("__out", sp), type_to_typenode(prt, sp), sp), sp);
                ax_emit(ax, as_st_if(nout, as_st_assign(deref, TOK_ASSIGN, rv, sp), NULL, sp));
            }
            ax_emit_defers_down(ax, 0, sp);
            ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(-1, sp), sp));
            ax_emit(ax, as_st_ret(as_bool(true, sp), sp));
            ax->cur_ended = true;
            return;
        }
        case STMT_BREAK:
        case STMT_CONTINUE: {
            if (ax->loop_count > 0) {
                AsyncLoopRec lc = ax->loops[ax->loop_count - 1];
                ax_emit_defers_down(ax, lc.defer_mark, sp);
                ax_emit_goto(ax, s->kind == STMT_BREAK ? lc.break_st : lc.cont_st);
            }
            return;
        }
        case STMT_IF: {
            if (!ax_stmt_needs_sm(s, ax->loop_count > 0)) {
                ax_emit(ax, ax_clone_rw_stmt(ax, s, NULL, 0));
                ax_flush_pending(ax, sp);
                return;
            }
            Expr *cond = ax_lower_expr(ax, s->expr);
            ax_flush_pending(ax, sp);
            int then_st = ax_new_state(ax);
            int else_st = ax_new_state(ax);
            int join_st = s->else_branch ? ax_new_state(ax) : else_st;
            Stmt *ts_go[2] = { as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(then_st, sp), sp), NULL };
            Stmt *es_go[2] = { as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(else_st, sp), sp), NULL };
            ts_go[1] = (Stmt *)nx_alloc(sizeof(Stmt)); ts_go[1]->kind = STMT_CONTINUE; ts_go[1]->span = sp;
            es_go[1] = (Stmt *)nx_alloc(sizeof(Stmt)); es_go[1]->kind = STMT_CONTINUE; es_go[1]->span = sp;
            ax_emit(ax, as_st_if(cond, as_st_blk(ts_go, 2, sp), as_st_blk(es_go, 2, sp), sp));
            ax->cur_ended = true;

            ax->cur_state = then_st; ax->cur_ended = false;
            ax_lower_stmt(ax, s->then_branch);
            if (!ax->cur_ended) ax_emit_goto(ax, join_st);

            if (s->else_branch) {
                ax->cur_state = else_st; ax->cur_ended = false;
                ax_lower_stmt(ax, s->else_branch);
                if (!ax->cur_ended) ax_emit_goto(ax, join_st);
            }
            ax->cur_state = join_st; ax->cur_ended = false;
            return;
        }
        case STMT_WHILE: {
            if (!ax_stmt_needs_sm(s, false)) {
                ax_emit(ax, ax_clone_rw_stmt(ax, s, NULL, 0));
                ax_flush_pending(ax, sp);
                return;
            }
            int cond_st = ax_new_state(ax), body_st = ax_new_state(ax), exit_st = ax_new_state(ax);
            ax_emit_goto(ax, cond_st);
            ax->cur_state = cond_st; ax->cur_ended = false;
            Expr *cond = ax_lower_expr(ax, s->expr); ax_flush_pending(ax, sp);
            Stmt *bg[2] = { as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(body_st, sp), sp), NULL };
            Stmt *eg[2] = { as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(exit_st, sp), sp), NULL };
            bg[1] = (Stmt *)nx_alloc(sizeof(Stmt)); bg[1]->kind = STMT_CONTINUE; bg[1]->span = sp;
            eg[1] = (Stmt *)nx_alloc(sizeof(Stmt)); eg[1]->kind = STMT_CONTINUE; eg[1]->span = sp;
            ax_emit(ax, as_st_if(cond, as_st_blk(bg, 2, sp), as_st_blk(eg, 2, sp), sp));
            ax->cur_ended = true;

            if (ax->loop_count == ax->loop_cap) {
                ax->loop_cap = ax->loop_cap ? ax->loop_cap * 2 : 4;
                ax->loops = (AsyncLoopRec *)nx_realloc(ax->loops, ax->loop_cap * sizeof(AsyncLoopRec));
            }
            ax->loops[ax->loop_count++] = (AsyncLoopRec){ exit_st, cond_st, ax->defer_count };
            ax->cur_state = body_st; ax->cur_ended = false;
            ax_lower_stmt(ax, s->body);
            if (!ax->cur_ended) ax_emit_goto(ax, cond_st);
            ax->loop_count--;
            ax->cur_state = exit_st; ax->cur_ended = false;
            return;
        }
        case STMT_FOR_RANGE: {
            if (!ax_stmt_needs_sm(s, false)) {
                ax_emit(ax, ax_clone_rw_stmt(ax, s, NULL, 0));
                ax_flush_pending(ax, sp);
                return;
            }
            Expr *lo = ax_lower_expr(ax, s->expr);
            Expr *hi = ax_lower_expr(ax, s->target);
            ax_flush_pending(ax, sp);
            Type *it = s->resolved_type ? s->resolved_type : &g_ty_i64;
            int id = ax->seq++;
            char ivn[64], limn[48];
            snprintf(ivn, sizeof(ivn), "__lv_%d_%.40s", id, s->name);
            snprintf(limn, sizeof(limn), "__lim_%d", id);
            const char *iv_f = ax_add_field(ax, ivn, it, sp);
            const char *lim_f = ax_add_field(ax, limn, it, sp);
            ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), iv_f, sp), TOK_ASSIGN, lo, sp));
            ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), lim_f, sp), TOK_ASSIGN, hi, sp));

            size_t vmark = ax->var_count;
            ax->blk_depth++;
            ax_push_var(ax, s->name, iv_f, it);

            int cond_st = ax_new_state(ax), body_st = ax_new_state(ax), step_st = ax_new_state(ax), exit_st = ax_new_state(ax);
            ax_emit_goto(ax, cond_st);
            ax->cur_state = cond_st; ax->cur_ended = false;
            Expr *lt = (Expr *)nx_alloc(sizeof(Expr));
            lt->kind = EXPR_BINARY; lt->span = sp; lt->op = TOK_LT;
            lt->lhs = as_fld(as_id("__f", sp), iv_f, sp); lt->rhs = as_fld(as_id("__f", sp), lim_f, sp);
            Stmt *bg[2] = { as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(body_st, sp), sp), NULL };
            Stmt *eg[2] = { as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(exit_st, sp), sp), NULL };
            bg[1] = (Stmt *)nx_alloc(sizeof(Stmt)); bg[1]->kind = STMT_CONTINUE; bg[1]->span = sp;
            eg[1] = (Stmt *)nx_alloc(sizeof(Stmt)); eg[1]->kind = STMT_CONTINUE; eg[1]->span = sp;
            ax_emit(ax, as_st_if(lt, as_st_blk(bg, 2, sp), as_st_blk(eg, 2, sp), sp));
            ax->cur_ended = true;

            if (ax->loop_count == ax->loop_cap) {
                ax->loop_cap = ax->loop_cap ? ax->loop_cap * 2 : 4;
                ax->loops = (AsyncLoopRec *)nx_realloc(ax->loops, ax->loop_cap * sizeof(AsyncLoopRec));
            }
            ax->loops[ax->loop_count++] = (AsyncLoopRec){ exit_st, step_st, ax->defer_count };
            ax->cur_state = body_st; ax->cur_ended = false;
            ax_lower_stmt(ax, s->body);
            if (!ax->cur_ended) ax_emit_goto(ax, step_st);

            ax->cur_state = step_st; ax->cur_ended = false;
            ax_emit(ax, as_st_assign(as_fld(as_id("__f", sp), iv_f, sp), TOK_PLUSEQ, as_int(1, sp), sp));
            ax_emit_goto(ax, cond_st);

            ax->loop_count--;
            ax->var_count = vmark;
            ax->blk_depth--;
            ax->cur_state = exit_st; ax->cur_ended = false;
            return;
        }
        case STMT_MATCH: {
            if (!ax_stmt_needs_sm(s, ax->loop_count > 0)) {
                ax_emit(ax, ax_clone_rw_stmt(ax, s, NULL, 0));
                ax_flush_pending(ax, sp);
                return;
            }
            Expr *sc = ax_lower_expr(ax, s->expr); ax_flush_pending(ax, sp);
            int join_st = ax_new_state(ax);
            Stmt *ms = (Stmt *)nx_alloc(sizeof(Stmt));
            ms->kind = STMT_MATCH; ms->span = sp; ms->expr = sc; ms->arm_count = s->arm_count;
            ms->arms = s->arm_count ? (MatchArm *)nx_alloc(s->arm_count * sizeof(MatchArm)) : NULL;
            int *arm_sts = s->arm_count ? (int *)nx_alloc(s->arm_count * sizeof(int)) : NULL;
            for (size_t i = 0; i < s->arm_count; i++) {
                arm_sts[i] = ax_new_state(ax);
                ms->arms[i].pattern = ax_clone_rw_expr(ax, s->arms[i].pattern, NULL, 0);
                Stmt *ag[2] = { as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(arm_sts[i], sp), sp), NULL };
                ag[1] = (Stmt *)nx_alloc(sizeof(Stmt)); ag[1]->kind = STMT_CONTINUE; ag[1]->span = sp;
                ms->arms[i].body = as_st_blk(ag, 2, sp);
            }
            ax_emit(ax, ms);
            ax->cur_ended = true;
            for (size_t i = 0; i < s->arm_count; i++) {
                ax->cur_state = arm_sts[i]; ax->cur_ended = false;
                ax_lower_stmt(ax, s->arms[i].body);
                if (!ax->cur_ended) ax_emit_goto(ax, join_st);
            }
            free(arm_sts);
            ax->cur_state = join_st; ax->cur_ended = false;
            return;
        }
    }
}

static void lower_async_fn(Checker *c, size_t fn_idx) {
    FnSym *fn = &c->sh->sr.fns[fn_idx];
    if (!fn->is_async || !fn->decl || !fn->decl->body) return;
    Span sp = fn->decl->span;
    ensure_libc_alloc_externs(c, sp);
    fn = &c->sh->sr.fns[fn_idx];
    FnDecl *decl = fn->decl;

    AsyncCtx ax = {0};
    ax.c = c;
    ax.orig_fn = fn;
    ax.inner_ret = fn->async_inner_ret ? fn->async_inner_ret : &g_ty_void;
    ax.span = sp;
    size_t aseq = c->sh->async_seq++;
    snprintf(ax.frame_name, sizeof(ax.frame_name), "__NxFrame_%zu_%.180s", aseq, fn->name);

    ax_add_field(&ax, "__state", &g_ty_i64, sp);
    ax.blk_depth = 1;
    for (size_t p = 0; p < fn->param_count; p++) {
        const char *f = ax_add_field(&ax, decl->params[p].name, fn->param_types[p], decl->params[p].span);
        ax_push_var(&ax, decl->params[p].name, f, fn->param_types[p]);
    }
    ax.cur_state = ax_new_state(&ax);
    ax_lower_stmt(&ax, decl->body);
    if (!ax.cur_ended) {
        ax_emit(&ax, as_st_assign(as_fld(as_id("__f", sp), "__state", sp), TOK_ASSIGN, as_int(-1, sp), sp));
        ax_emit(&ax, as_st_ret(as_bool(true, sp), sp));
    }

    Type *frame_ty = register_struct_from_fields(c, ax.frame_name, ax.fields, ax.field_count, sp);
    Type *pframe_ty = make_ptr_type(frame_ty);
    Type *pu8 = make_ptr_type(&g_ty_u8);
    Type *fut_ty = fn->ret_type;

    char poll_nm[256], free_nm[256];
    snprintf(poll_nm, sizeof(poll_nm), "__nx_poll_%zu_%.180s", aseq, fn->name);
    snprintf(free_nm, sizeof(free_nm), "__nx_free_%zu_%.180s", aseq, fn->name);

    Stmt *match_s = (Stmt *)nx_alloc(sizeof(Stmt));
    match_s->kind = STMT_MATCH; match_s->span = sp;
    match_s->expr = as_id("__st", sp);
    match_s->arm_count = ax.state_count + 1;
    match_s->arms = (MatchArm *)nx_alloc(match_s->arm_count * sizeof(MatchArm));
    for (size_t si = 0; si < ax.state_count; si++) {
        match_s->arms[si].pattern = as_int((int64_t)si, sp);
        match_s->arms[si].body = as_st_blk(ax.states[si].stmts, ax.states[si].count, sp);
        free(ax.states[si].stmts);
    }
    Stmt *wild_ret = as_st_ret(as_bool(true, sp), sp);
    match_s->arms[ax.state_count].pattern = NULL;
    match_s->arms[ax.state_count].body = as_st_blk(&wild_ret, 1, sp);

    Stmt *wbody[2] = { as_st_let("__st", NULL, false, as_fld(as_id("__f", sp), "__state", sp), sp), match_s };
    Stmt *wlp = (Stmt *)nx_alloc(sizeof(Stmt));
    wlp->kind = STMT_WHILE; wlp->span = sp; wlp->expr = as_bool(true, sp); wlp->body = as_st_blk(wbody, 2, sp);

    Stmt *pb[3] = {
        as_st_let("__f", type_to_typenode(pframe_ty, sp), false, as_cast(as_id("__raw", sp), type_to_typenode(pframe_ty, sp), sp), sp),
        wlp,
        as_st_ret(as_bool(true, sp), sp)
    };
    Stmt *uns_poll = (Stmt *)nx_alloc(sizeof(Stmt));
    uns_poll->kind = STMT_UNSAFE; uns_poll->span = sp; uns_poll->body = as_st_blk(pb, 3, sp);

    FnDecl *pdecl = (FnDecl *)nx_alloc(sizeof(FnDecl));
    pdecl->name = nx_strdup(poll_nm); pdecl->span = sp; pdecl->file = decl->file;
    pdecl->param_count = 2; pdecl->params = (FieldDecl *)nx_alloc(2 * sizeof(FieldDecl));
    pdecl->params[0] = (FieldDecl){ nx_strdup("__raw"), type_to_typenode(pu8, sp), sp, pu8 };
    pdecl->params[1] = (FieldDecl){ nx_strdup("__out"), type_to_typenode(pu8, sp), sp, pu8 };
    pdecl->ret_type = type_to_typenode(&g_ty_bool, sp);
    pdecl->body = as_st_blk(&uns_poll, 1, sp);
    FnSym *psym = register_fn_sig(c, pdecl, false, NULL);
    size_t poll_idx = (size_t)(psym - c->sh->sr.fns);

    Stmt **fb = (Stmt **)nx_alloc((ax.sub_count + 3) * sizeof(Stmt *));
    size_t fi = 0;
    fb[fi++] = as_st_let("__f", type_to_typenode(pframe_ty, sp), false, as_cast(as_id("__raw", sp), type_to_typenode(pframe_ty, sp), sp), sp);
    for (size_t k = 0; k < ax.sub_count; k++) {
        Expr *sn = (Expr *)nx_alloc(sizeof(Expr));
        sn->kind = EXPR_BINARY; sn->span = sp; sn->op = TOK_NEQ;
        sn->lhs = as_fld(as_fld(as_id("__f", sp), ax.subs[k].name, sp), "state_ptr", sp); sn->rhs = as_null(sp);
        Stmt *cs[3];
        cs[0] = as_st_let("__sff", NULL, false, as_fld(as_fld(as_id("__f", sp), ax.subs[k].name, sp), "free_fn", sp), sp);
        Expr *sarg = as_fld(as_fld(as_id("__f", sp), ax.subs[k].name, sp), "state_ptr", sp);
        cs[1] = as_st_expr(as_call(as_id("__sff", sp), &sarg, 1, sp), sp);
        cs[2] = as_st_assign(as_fld(as_fld(as_id("__f", sp), ax.subs[k].name, sp), "state_ptr", sp), TOK_ASSIGN, as_null(sp), sp);
        fb[fi++] = as_st_if(sn, as_st_blk(cs, 3, sp), NULL, sp);
    }
    fb[fi++] = as_st_expr(as_call_free(c, as_id("__raw", sp), sp), sp);
    Expr *rn = (Expr *)nx_alloc(sizeof(Expr));
    rn->kind = EXPR_BINARY; rn->span = sp; rn->op = TOK_NEQ;
    rn->lhs = as_id("__raw", sp); rn->rhs = as_null(sp);
    Stmt *fg = as_st_if(rn, as_st_blk(fb, fi, sp), NULL, sp);
    free(fb);
    Stmt *uns_free = (Stmt *)nx_alloc(sizeof(Stmt));
    uns_free->kind = STMT_UNSAFE; uns_free->span = sp; uns_free->body = as_st_blk(&fg, 1, sp);
    FnDecl *fdecl = (FnDecl *)nx_alloc(sizeof(FnDecl));
    fdecl->name = nx_strdup(free_nm); fdecl->span = sp; fdecl->file = decl->file;
    fdecl->param_count = 1; fdecl->params = (FieldDecl *)nx_alloc(sizeof(FieldDecl));
    fdecl->params[0] = (FieldDecl){ nx_strdup("__raw"), type_to_typenode(pu8, sp), sp, pu8 };
    fdecl->ret_type = type_to_typenode(&g_ty_void, sp);
    fdecl->body = as_st_blk(&uns_free, 1, sp);
    FnSym *fsym = register_fn_sig(c, fdecl, false, NULL);
    size_t free_idx = (size_t)(fsym - c->sh->sr.fns);

    Stmt **wb = (Stmt **)nx_alloc((decl->param_count + 4) * sizeof(Stmt *));
    size_t wi = 0;
    Expr *sz = (Expr *)nx_alloc(sizeof(Expr));
    sz->kind = EXPR_SIZEOF; sz->span = sp; sz->cast_type = type_to_typenode(frame_ty, sp);
    Expr *cargs[2] = { as_int(1, sp), sz };
    wb[wi++] = as_st_let("__mem", type_to_typenode(pu8, sp), false, as_cast(as_call(as_id("calloc", sp), cargs, 2, sp), type_to_typenode(pu8, sp), sp), sp);
    wb[wi++] = as_st_let("__f", type_to_typenode(pframe_ty, sp), false, as_cast(as_id("__mem", sp), type_to_typenode(pframe_ty, sp), sp), sp);
    for (size_t p = 0; p < decl->param_count; p++) {
        wb[wi++] = as_st_assign(as_fld(as_id("__f", sp), decl->params[p].name, sp), TOK_ASSIGN, as_id(decl->params[p].name, sp), sp);
    }
    FieldInit *ret_inits = (FieldInit *)nx_alloc(3 * sizeof(FieldInit));
    ret_inits[0] = (FieldInit){ nx_strdup("state_ptr"), as_id("__mem", sp) };
    ret_inits[1] = (FieldInit){ nx_strdup("poll_fn"),   as_id(poll_nm, sp) };
    ret_inits[2] = (FieldInit){ nx_strdup("free_fn"),   as_id(free_nm, sp) };
    Expr *fret = (Expr *)nx_alloc(sizeof(Expr));
    fret->kind = EXPR_STRUCT_LIT; fret->span = sp; fret->str_val = nx_strdup(fut_ty->name);
    fret->inits = ret_inits; fret->init_count = 3;
    wb[wi++] = as_st_ret(fret, sp);
    Stmt *uns_wrap = (Stmt *)nx_alloc(sizeof(Stmt));
    uns_wrap->kind = STMT_UNSAFE; uns_wrap->span = sp; uns_wrap->body = as_st_blk(wb, wi, sp);
    free(wb);

    decl->body = as_st_blk(&uns_wrap, 1, sp);
    decl->is_async = false;
    c->sh->sr.fns[fn_idx].is_async = false;
    c->sh->sr.fns[fn_idx].checked = false;

    free(ax.vars); free(ax.states); free(ax.defers); free(ax.loops); free(ax.subs);

    check_fn_body(c, poll_idx);
    check_fn_body(c, free_idx);
    check_fn_body(c, fn_idx);
}

/* ---------------- Compile-Time Function Evaluator (CTFE) ---------------- */

typedef enum { CV_VOID, CV_INT, CV_FLOAT, CV_BOOL, CV_STRUCT } CtKind;
typedef enum { CF_NONE = 0, CF_RETURN, CF_BREAK, CF_CONTINUE } CtFlow;

typedef struct CtVal CtVal;
struct CtVal {
    CtKind kind;
    Type *type;
    int64_t iv;
    double fv;
    bool bv;
    char **fnames;
    CtVal *fields;
    size_t field_count;
};

typedef struct {
    const char *name;
    CtVal val;
    int depth;
} CtVar;

typedef struct {
    CtVar *vars;
    size_t count;
    size_t cap;
    int scope_depth;
} CtFrame;

typedef struct {
    int64_t steps_left;
    int depth;
} CtCtx;

static int64_t ct_trunc_int(int64_t v, const Type *t) {
    if (!t) return v;
    switch (t->kind) {
        case TY_I8:  return (int64_t)(int8_t)v;
        case TY_U8:  return (int64_t)(uint8_t)v;
        case TY_I16: return (int64_t)(int16_t)v;
        case TY_U16: return (int64_t)(uint16_t)v;
        case TY_I32: return (int64_t)(int32_t)v;
        case TY_U32: return (int64_t)(uint32_t)v;
        default:     return v;
    }
}

static CtVal ct_clone(CtVal v) {
    if (v.kind != CV_STRUCT || v.field_count == 0) return v;
    CtVal out = v;
    out.fnames = (char **)nx_alloc(v.field_count * sizeof(char *));
    out.fields = (CtVal *)nx_alloc(v.field_count * sizeof(CtVal));
    for (size_t i = 0; i < v.field_count; i++) {
        out.fnames[i] = nx_strdup(v.fnames[i]);
        out.fields[i] = ct_clone(v.fields[i]);
    }
    return out;
}

static void ct_free(CtVal v) {
    if (v.kind != CV_STRUCT) return;
    for (size_t i = 0; i < v.field_count; i++) {
        free(v.fnames[i]);
        ct_free(v.fields[i]);
    }
    free(v.fnames);
    free(v.fields);
}

static void ct_push_var(CtFrame *fr, const char *name, CtVal v) {
    if (fr->count == fr->cap) {
        fr->cap = fr->cap ? fr->cap * 2 : 16;
        fr->vars = (CtVar *)nx_realloc(fr->vars, fr->cap * sizeof(CtVar));
    }
    fr->vars[fr->count++] = (CtVar){ name, v, fr->scope_depth };
}

static CtVal *ct_find_var(CtFrame *fr, const char *name) {
    if (!fr || !name) return NULL;
    for (size_t i = fr->count; i > 0; i--) {
        if (strcmp(fr->vars[i - 1].name, name) == 0) return &fr->vars[i - 1].val;
    }
    return NULL;
}

static void ct_pop_scope(CtFrame *fr) {
    while (fr->count > 0 && fr->vars[fr->count - 1].depth == fr->scope_depth) {
        ct_free(fr->vars[--fr->count].val);
    }
    fr->scope_depth--;
}

static void ct_free_frame(CtFrame *fr) {
    for (size_t i = 0; i < fr->count; i++) ct_free(fr->vars[i].val);
    free(fr->vars);
}

static CtVal ct_eval_expr(Checker *c, CtCtx *ctx, CtFrame *fr, const Expr *e);
static CtFlow ct_exec_stmt(Checker *c, CtCtx *ctx, CtFrame *fr, const Stmt *s, CtVal *out_ret, bool *has_val);

static CtVal *ct_resolve_lval(Checker *c, CtFrame *fr, const Expr *target) {
    if (!target) return NULL;
    if (target->kind == EXPR_IDENT) {
        return ct_find_var(fr, target->str_val);
    }
    if (target->kind == EXPR_FIELD) {
        CtVal *base = ct_resolve_lval(c, fr, target->lhs);
        if (!base || base->kind != CV_STRUCT) return NULL;
        for (size_t i = 0; i < base->field_count; i++) {
            if (strcmp(base->fnames[i], target->str_val) == 0) return &base->fields[i];
        }
    }
    (void)c;
    return NULL;
}

static void ct_apply_assign(Checker *c, CtVal *dst, TokKind op, CtVal rhs, Span sp) {
    if (op == TOK_ASSIGN) {
        Type *dt = dst->type;
        ct_free(*dst);
        *dst = rhs;
        if (dst->kind == CV_INT) dst->iv = ct_trunc_int(dst->iv, dt ? dt : dst->type);
        return;
    }
    if (dst->kind == CV_FLOAT) {
        double a = dst->fv, b = rhs.fv;
        if (op == TOK_PLUSEQ) dst->fv = a + b;
        else if (op == TOK_MINUSEQ) dst->fv = a - b;
        else if (op == TOK_STAREQ) dst->fv = a * b;
        else if (op == TOK_SLASHEQ) {
            if (b == 0.0) nx_fatal(c->file, sp, "division by zero in comptime evaluation");
            dst->fv = a / b;
        }
        return;
    }
    int64_t a = dst->iv, b = rhs.iv, res = a;
    bool unsig = dst->type && ty_is_unsigned(dst->type);
    switch (op) {
        case TOK_PLUSEQ:    res = a + b; break;
        case TOK_MINUSEQ:   res = a - b; break;
        case TOK_STAREQ:    res = a * b; break;
        case TOK_SLASHEQ:
            if (b == 0 || (!unsig && a == INT64_MIN && b == -1)) nx_fatal(c->file, sp, "division by zero in comptime evaluation");
            res = unsig ? (int64_t)((uint64_t)a / (uint64_t)b) : (a / b); break;
        case TOK_PERCENTEQ:
            if (b == 0 || (!unsig && a == INT64_MIN && b == -1)) nx_fatal(c->file, sp, "modulo by zero in comptime evaluation");
            res = unsig ? (int64_t)((uint64_t)a % (uint64_t)b) : (a % b); break;
        case TOK_AMPEQ:     res = a & b; break;
        case TOK_PIPEEQ:    res = a | b; break;
        case TOK_CARETEQ:   res = a ^ b; break;
        case TOK_SHLEQ:     res = (b >= 0 && b < 64) ? (a << b) : 0; break;
        case TOK_SHREQ:     res = (b >= 0 && b < 64) ? (unsig ? (int64_t)((uint64_t)a >> b) : (a >> b)) : 0; break;
        default: break;
    }
    dst->iv = ct_trunc_int(res, dst->type);
}

static CtVal ct_eval_call(Checker *c, CtCtx *ctx, CtFrame *fr, const Expr *e) {
    if (--ctx->steps_left <= 0) nx_fatal(c->file, e->span, "comptime evaluation exceeded step limit");
    if (ctx->depth >= 128) nx_fatal(c->file, e->span, "comptime call recursion depth exceeded (max 128)");
    if (e->lhs->kind != EXPR_IDENT) nx_fatal(c->file, e->span, "non-direct call unsupported in comptime context");
    FnSym *fn = find_fn(c, e->lhs->str_val);
    if (!fn || !fn->is_const || fn->is_extern || !fn->decl || !fn->decl->body) {
        nx_fatal(c->file, e->span, "cannot call non-const function '%s' in const/comptime context", e->lhs->str_val);
    }
    size_t fn_idx = (size_t)(fn - c->sh->sr.fns);
    if (!c->sh->sr.fns[fn_idx].checked) {
        check_fn_body(c, fn_idx);
        fn = &c->sh->sr.fns[fn_idx];
    }
    CtVal *argv = e->arg_count ? (CtVal *)nx_alloc(e->arg_count * sizeof(CtVal)) : NULL;
    for (size_t i = 0; i < e->arg_count; i++) {
        argv[i] = ct_eval_expr(c, ctx, fr, e->args[i]);
    }
    CtFrame sub = {0};
    sub.scope_depth = 1;
    for (size_t i = 0; i < fn->param_count && i < e->arg_count; i++) {
        ct_push_var(&sub, fn->decl->params[i].name, argv[i]);
    }
    free(argv);
    ctx->depth++;
    CtVal ret = { CV_VOID, fn->ret_type, 0, 0.0, false, NULL, NULL, 0 };
    bool has_v = false;
    ct_exec_stmt(c, ctx, &sub, fn->decl->body, &ret, &has_v);
    ctx->depth--;
    ct_free_frame(&sub);
    if (ret.kind == CV_INT) ret.iv = ct_trunc_int(ret.iv, fn->ret_type);
    return ret;
}

static CtVal ct_eval_expr(Checker *c, CtCtx *ctx, CtFrame *fr, const Expr *e) {
    if (!e) return (CtVal){ CV_VOID, &g_ty_void, 0, 0.0, false, NULL, NULL, 0 };
    if (--ctx->steps_left <= 0) nx_fatal(c->file, e->span, "comptime evaluation exceeded step limit");
    switch (e->kind) {
        case EXPR_INT:
            return (CtVal){ CV_INT, e->type ? e->type : &g_ty_i64, ct_trunc_int(e->int_val, e->type), 0.0, false, NULL, NULL, 0 };
        case EXPR_FLOAT:
            return (CtVal){ CV_FLOAT, e->type ? e->type : &g_ty_f64, 0, e->float_val, false, NULL, NULL, 0 };
        case EXPR_BOOL:
            return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, e->bool_val, NULL, NULL, 0 };
        case EXPR_SIZEOF:
            return (CtVal){ CV_INT, &g_ty_usize, e->int_val, 0.0, false, NULL, NULL, 0 };
        case EXPR_IDENT: {
            CtVal *lv = ct_find_var(fr, e->str_val);
            if (lv) return ct_clone(*lv);
            ConstSym *cs = find_or_eval_const(c, e->str_val);
            if (cs) {
                if (ty_is_float(cs->type)) return (CtVal){ CV_FLOAT, cs->type, 0, cs->fv, false, NULL, NULL, 0 };
                if (cs->type->kind == TY_BOOL) return (CtVal){ CV_BOOL, cs->type, 0, 0.0, cs->bv, NULL, NULL, 0 };
                return (CtVal){ CV_INT, cs->type, ct_trunc_int(cs->iv, cs->type), 0.0, false, NULL, NULL, 0 };
            }
            nx_fatal(c->file, e->span, "cannot read non-const identifier '%s' in comptime evaluation", e->str_val);
            break;
        }
        case EXPR_UNARY: {
            CtVal v = ct_eval_expr(c, ctx, fr, e->lhs);
            if (e->op == TOK_MINUS) {
                if (v.kind == CV_FLOAT) v.fv = -v.fv;
                else v.iv = ct_trunc_int(-v.iv, e->type);
            } else if (e->op == TOK_BANG) {
                v.bv = !v.bv;
            } else if (e->op == TOK_TILDE) {
                v.iv = ct_trunc_int(~v.iv, e->type);
            } else {
                nx_fatal(c->file, e->span, "unsupported unary operator in comptime evaluation");
            }
            return v;
        }
        case EXPR_CAST: {
            CtVal v = ct_eval_expr(c, ctx, fr, e->lhs);
            Type *dt = e->type;
            if (!dt) return v;
            if (ty_is_float(dt)) {
                double d = (v.kind == CV_FLOAT) ? v.fv : (v.kind == CV_BOOL ? (v.bv ? 1.0 : 0.0) : (double)v.iv);
                return (CtVal){ CV_FLOAT, dt, 0, d, false, NULL, NULL, 0 };
            }
            if (ty_is_int(dt)) {
                int64_t r = (v.kind == CV_FLOAT) ? (int64_t)v.fv : (v.kind == CV_BOOL ? (v.bv ? 1 : 0) : v.iv);
                return (CtVal){ CV_INT, dt, ct_trunc_int(r, dt), 0.0, false, NULL, NULL, 0 };
            }
            if (dt->kind == TY_BOOL) {
                bool b = (v.kind == CV_BOOL) ? v.bv : (v.iv != 0);
                return (CtVal){ CV_BOOL, dt, 0, 0.0, b, NULL, NULL, 0 };
            }
            nx_fatal(c->file, e->span, "unsupported cast in comptime evaluation");
            break;
        }
        case EXPR_BINARY: {
            if (e->op == TOK_AND) {
                CtVal l = ct_eval_expr(c, ctx, fr, e->lhs);
                if (!l.bv) return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, false, NULL, NULL, 0 };
                CtVal r = ct_eval_expr(c, ctx, fr, e->rhs);
                return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, r.bv, NULL, NULL, 0 };
            }
            if (e->op == TOK_OR) {
                CtVal l = ct_eval_expr(c, ctx, fr, e->lhs);
                if (l.bv) return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, true, NULL, NULL, 0 };
                CtVal r = ct_eval_expr(c, ctx, fr, e->rhs);
                return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, r.bv, NULL, NULL, 0 };
            }
            CtVal l = ct_eval_expr(c, ctx, fr, e->lhs);
            CtVal r = ct_eval_expr(c, ctx, fr, e->rhs);
            if (l.kind == CV_FLOAT || r.kind == CV_FLOAT) {
                double a = (l.kind == CV_FLOAT) ? l.fv : (double)l.iv;
                double b = (r.kind == CV_FLOAT) ? r.fv : (double)r.iv;
                switch (e->op) {
                    case TOK_PLUS:  return (CtVal){ CV_FLOAT, e->type, 0, a + b, false, NULL, NULL, 0 };
                    case TOK_MINUS: return (CtVal){ CV_FLOAT, e->type, 0, a - b, false, NULL, NULL, 0 };
                    case TOK_STAR:  return (CtVal){ CV_FLOAT, e->type, 0, a * b, false, NULL, NULL, 0 };
                    case TOK_SLASH:
                        if (b == 0.0) nx_fatal(c->file, e->span, "division by zero in comptime evaluation");
                        return (CtVal){ CV_FLOAT, e->type, 0, a / b, false, NULL, NULL, 0 };
                    case TOK_EQ:    return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, a == b, NULL, NULL, 0 };
                    case TOK_NEQ:   return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, a != b, NULL, NULL, 0 };
                    case TOK_LT:    return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, a <  b, NULL, NULL, 0 };
                    case TOK_LTE:   return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, a <= b, NULL, NULL, 0 };
                    case TOK_GT:    return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, a >  b, NULL, NULL, 0 };
                    case TOK_GTE:   return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, a >= b, NULL, NULL, 0 };
                    default: nx_fatal(c->file, e->span, "unsupported float op in comptime"); break;
                }
            }
            if (l.kind == CV_BOOL && r.kind == CV_BOOL) {
                if (e->op == TOK_EQ)  return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, l.bv == r.bv, NULL, NULL, 0 };
                if (e->op == TOK_NEQ) return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, l.bv != r.bv, NULL, NULL, 0 };
            }
            int64_t a = l.iv, b = r.iv;
            bool unsig = (e->lhs->type && ty_is_unsigned(e->lhs->type)) || (e->type && ty_is_unsigned(e->type));
            switch (e->op) {
                case TOK_PLUS:    return (CtVal){ CV_INT, e->type, ct_trunc_int(a + b, e->type), 0.0, false, NULL, NULL, 0 };
                case TOK_MINUS:   return (CtVal){ CV_INT, e->type, ct_trunc_int(a - b, e->type), 0.0, false, NULL, NULL, 0 };
                case TOK_STAR:    return (CtVal){ CV_INT, e->type, ct_trunc_int(a * b, e->type), 0.0, false, NULL, NULL, 0 };
                case TOK_SLASH:
                    if (b == 0 || (!unsig && a == INT64_MIN && b == -1)) nx_fatal(c->file, e->span, "division by zero in comptime evaluation");
                    return (CtVal){ CV_INT, e->type, ct_trunc_int(unsig ? (int64_t)((uint64_t)a / (uint64_t)b) : (a / b), e->type), 0.0, false, NULL, NULL, 0 };
                case TOK_PERCENT:
                    if (b == 0 || (!unsig && a == INT64_MIN && b == -1)) nx_fatal(c->file, e->span, "modulo by zero in comptime evaluation");
                    return (CtVal){ CV_INT, e->type, ct_trunc_int(unsig ? (int64_t)((uint64_t)a % (uint64_t)b) : (a % b), e->type), 0.0, false, NULL, NULL, 0 };
                case TOK_AMP:     return (CtVal){ CV_INT, e->type, ct_trunc_int(a & b, e->type), 0.0, false, NULL, NULL, 0 };
                case TOK_PIPE:    return (CtVal){ CV_INT, e->type, ct_trunc_int(a | b, e->type), 0.0, false, NULL, NULL, 0 };
                case TOK_CARET:   return (CtVal){ CV_INT, e->type, ct_trunc_int(a ^ b, e->type), 0.0, false, NULL, NULL, 0 };
                case TOK_SHL:     return (CtVal){ CV_INT, e->type, ct_trunc_int((b >= 0 && b < 64) ? (a << b) : 0, e->type), 0.0, false, NULL, NULL, 0 };
                case TOK_SHR:     return (CtVal){ CV_INT, e->type, ct_trunc_int((b >= 0 && b < 64) ? (unsig ? (int64_t)((uint64_t)a >> b) : (a >> b)) : 0, e->type), 0.0, false, NULL, NULL, 0 };
                case TOK_EQ:      return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, a == b, NULL, NULL, 0 };
                case TOK_NEQ:     return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, a != b, NULL, NULL, 0 };
                case TOK_LT:      return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, unsig ? ((uint64_t)a <  (uint64_t)b) : (a <  b), NULL, NULL, 0 };
                case TOK_LTE:     return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, unsig ? ((uint64_t)a <= (uint64_t)b) : (a <= b), NULL, NULL, 0 };
                case TOK_GT:      return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, unsig ? ((uint64_t)a >  (uint64_t)b) : (a >  b), NULL, NULL, 0 };
                case TOK_GTE:     return (CtVal){ CV_BOOL, &g_ty_bool, 0, 0.0, unsig ? ((uint64_t)a >= (uint64_t)b) : (a >= b), NULL, NULL, 0 };
                default: nx_fatal(c->file, e->span, "unsupported operator in comptime evaluation"); break;
            }
            break;
        }
        case EXPR_IF: {
            CtVal cond = ct_eval_expr(c, ctx, fr, e->lhs);
            return cond.bv ? ct_eval_expr(c, ctx, fr, e->rhs) : ct_eval_expr(c, ctx, fr, e->end_expr);
        }
        case EXPR_MATCH: {
            CtVal sc = ct_eval_expr(c, ctx, fr, e->lhs);
            for (size_t i = 0; i < e->match_arm_count; i++) {
                if (!e->match_arms[i].pattern) return ct_eval_expr(c, ctx, fr, e->match_arms[i].value);
                CtVal pat = ct_eval_expr(c, ctx, fr, e->match_arms[i].pattern);
                bool eq = (sc.kind == CV_BOOL) ? (sc.bv == pat.bv) : (sc.iv == pat.iv);
                if (eq) return ct_eval_expr(c, ctx, fr, e->match_arms[i].value);
            }
            nx_fatal(c->file, e->span, "non-exhaustive match in comptime evaluation");
            break;
        }
        case EXPR_STRUCT_LIT: {
            CtVal sv = { CV_STRUCT, e->type, 0, 0.0, false, NULL, NULL, e->init_count };
            if (e->init_count > 0) {
                sv.fnames = (char **)nx_alloc(e->init_count * sizeof(char *));
                sv.fields = (CtVal *)nx_alloc(e->init_count * sizeof(CtVal));
                for (size_t i = 0; i < e->init_count; i++) {
                    sv.fnames[i] = nx_strdup(e->inits[i].name);
                    sv.fields[i] = ct_eval_expr(c, ctx, fr, e->inits[i].value);
                }
            }
            return sv;
        }
        case EXPR_FIELD: {
            CtVal base = ct_eval_expr(c, ctx, fr, e->lhs);
            if (base.kind != CV_STRUCT) nx_fatal(c->file, e->span, "invalid field access in comptime");
            CtVal res = { CV_VOID, e->type, 0, 0.0, false, NULL, NULL, 0 };
            bool found = false;
            for (size_t i = 0; i < base.field_count; i++) {
                if (strcmp(base.fnames[i], e->str_val) == 0) {
                    res = ct_clone(base.fields[i]);
                    found = true;
                    break;
                }
            }
            ct_free(base);
            if (!found) nx_fatal(c->file, e->span, "missing field '%s' in comptime struct", e->str_val);
            return res;
        }
        case EXPR_CALL:
            return ct_eval_call(c, ctx, fr, e);
        case EXPR_COMPTIME: {
            if (e->kind == EXPR_COMPTIME && e->lhs) return ct_eval_expr(c, ctx, fr, e->lhs);
            break;
        }
        default:
            nx_fatal(c->file, e->span, "expression cannot be evaluated at compile time");
    }
    return (CtVal){ CV_VOID, &g_ty_void, 0, 0.0, false, NULL, NULL, 0 };
}

static CtFlow ct_exec_stmt(Checker *c, CtCtx *ctx, CtFrame *fr, const Stmt *s, CtVal *out_ret, bool *has_val) {
    if (!s) return CF_NONE;
    if (--ctx->steps_left <= 0) nx_fatal(c->file, s->span, "comptime evaluation exceeded step limit");
    switch (s->kind) {
        case STMT_BLOCK: {
            fr->scope_depth++;
            CtFlow f = CF_NONE;
            for (size_t i = 0; i < s->stmt_count; i++) {
                f = ct_exec_stmt(c, ctx, fr, s->stmts[i], out_ret, has_val);
                if (f != CF_NONE) break;
            }
            ct_pop_scope(fr);
            return f;
        }
        case STMT_LET: {
            CtVal v = ct_eval_expr(c, ctx, fr, s->expr);
            if (s->resolved_type && v.kind == CV_INT) v.iv = ct_trunc_int(v.iv, s->resolved_type);
            if (s->resolved_type) v.type = s->resolved_type;
            ct_push_var(fr, s->name, v);
            return CF_NONE;
        }
        case STMT_ASSIGN: {
            CtVal *dst = ct_resolve_lval(c, fr, s->target);
            if (!dst) nx_fatal(c->file, s->span, "cannot assign non-local target in comptime evaluation");
            CtVal rhs = ct_eval_expr(c, ctx, fr, s->expr);
            ct_apply_assign(c, dst, s->op, rhs, s->span);
            return CF_NONE;
        }
        case STMT_IF: {
            CtVal cond = ct_eval_expr(c, ctx, fr, s->expr);
            if (cond.bv) return ct_exec_stmt(c, ctx, fr, s->then_branch, out_ret, has_val);
            if (s->else_branch) return ct_exec_stmt(c, ctx, fr, s->else_branch, out_ret, has_val);
            return CF_NONE;
        }
        case STMT_WHILE: {
            while (ct_eval_expr(c, ctx, fr, s->expr).bv) {
                CtFlow f = ct_exec_stmt(c, ctx, fr, s->body, out_ret, has_val);
                if (f == CF_RETURN) return CF_RETURN;
                if (f == CF_BREAK) break;
            }
            return CF_NONE;
        }
        case STMT_FOR_RANGE: {
            CtVal stv = ct_eval_expr(c, ctx, fr, s->expr);
            CtVal env = ct_eval_expr(c, ctx, fr, s->target);
            int64_t cur = stv.iv, lim = env.iv;
            while (cur < lim) {
                fr->scope_depth++;
                ct_push_var(fr, s->name, (CtVal){ CV_INT, s->resolved_type ? s->resolved_type : stv.type, cur, 0.0, false, NULL, NULL, 0 });
                CtFlow f = ct_exec_stmt(c, ctx, fr, s->body, out_ret, has_val);
                ct_pop_scope(fr);
                if (f == CF_RETURN) return CF_RETURN;
                if (f == CF_BREAK) break;
                cur++;
            }
            return CF_NONE;
        }
        case STMT_MATCH: {
            CtVal sc = ct_eval_expr(c, ctx, fr, s->expr);
            for (size_t i = 0; i < s->arm_count; i++) {
                if (!s->arms[i].pattern) return ct_exec_stmt(c, ctx, fr, s->arms[i].body, out_ret, has_val);
                CtVal pat = ct_eval_expr(c, ctx, fr, s->arms[i].pattern);
                bool eq = (sc.kind == CV_BOOL) ? (sc.bv == pat.bv) : (sc.iv == pat.iv);
                if (eq) return ct_exec_stmt(c, ctx, fr, s->arms[i].body, out_ret, has_val);
            }
            return CF_NONE;
        }
        case STMT_RETURN: {
            if (s->expr) {
                ct_free(*out_ret);
                *out_ret = ct_eval_expr(c, ctx, fr, s->expr);
                *has_val = true;
            }
            return CF_RETURN;
        }
        case STMT_BREAK: return CF_BREAK;
        case STMT_CONTINUE: return CF_CONTINUE;
        case STMT_EXPR: {
            CtVal v = ct_eval_expr(c, ctx, fr, s->expr);
            ct_free(*out_ret);
            *out_ret = v;
            *has_val = true;
            return CF_NONE;
        }
        default:
            nx_fatal(c->file, s->span, "statement unsupported in comptime evaluation");
            return CF_NONE;
    }
}

static void ct_collapse_expr(Expr *e, CtVal v, Type *ty) {
    Span sp = e->span;
    if (v.kind == CV_INT) {
        e->kind = EXPR_INT;
        e->int_val = ct_trunc_int(v.iv, ty ? ty : v.type);
        e->type = ty ? ty : (v.type ? v.type : &g_ty_i64);
        e->comptime_body = NULL; e->lhs = NULL;
    } else if (v.kind == CV_FLOAT) {
        e->kind = EXPR_FLOAT;
        e->float_val = v.fv;
        e->type = ty ? ty : (v.type ? v.type : &g_ty_f64);
        e->comptime_body = NULL; e->lhs = NULL;
    } else if (v.kind == CV_BOOL) {
        e->kind = EXPR_BOOL;
        e->bool_val = v.bv;
        e->type = &g_ty_bool;
        e->comptime_body = NULL; e->lhs = NULL;
    } else if (v.kind == CV_STRUCT) {
        Type *st = ty ? ty : v.type;
        e->kind = EXPR_STRUCT_LIT;
        e->span = sp;
        e->type = st;
        e->str_val = st ? nx_strdup(st->name) : NULL;
        e->init_count = v.field_count;
        e->inits = v.field_count ? (FieldInit *)nx_alloc(v.field_count * sizeof(FieldInit)) : NULL;
        for (size_t i = 0; i < v.field_count; i++) {
            Expr *fe = (Expr *)nx_alloc(sizeof(Expr));
            fe->span = sp;
            ct_collapse_expr(fe, ct_clone(v.fields[i]), v.fields[i].type);
            e->inits[i] = (FieldInit){ nx_strdup(v.fnames[i]), fe };
        }
        e->comptime_body = NULL; e->lhs = NULL;
    } else {
        e->kind = EXPR_COMPTIME;
        e->type = &g_ty_void;
    }
}

static int64_t ctfe_eval_array_len(Checker *c, Expr *e) {
    Checker cc = {0};
    cc.file = c->file; cc.sh = c->sh; cc.in_comptime = true;
    cc.comptime_expected = &g_ty_usize;
    push_scope(&cc);
    Type *t = check_expr(&cc, e, &g_ty_usize);
    if (!ty_is_int(t)) {
        char tb[128]; ty_format(t, tb, sizeof(tb));
        nx_fatal(c->file, e->span, "array length must have integer type, got '%s'", tb);
    }
    CtCtx ctx = { 200000, 0 };
    CtFrame fr = {0};
    CtVal v = ct_eval_expr(&cc, &ctx, &fr, e);
    ct_free_frame(&fr);
    pop_scope(&cc);
    free(cc.vars); free(cc.borrows);
    int64_t iv = v.iv;
    ct_free(v);
    return iv;
}

static Type *check_comptime_expr(Checker *c, Expr *e, Type *expected) {
    Checker cc = {0};
    cc.file = c->file; cc.sh = c->sh; cc.in_comptime = true;
    cc.comptime_expected = expected;
    push_scope(&cc);

    Type *res_ty = &g_ty_void;
    if (e->comptime_body) {
        Stmt *blk = e->comptime_body;
        cc.scope_depth++;
        for (size_t i = 0; i < blk->stmt_count; i++) {
            Stmt *st = blk->stmts[i];
            if (i + 1 == blk->stmt_count && st->kind == STMT_EXPR && !cc.comptime_ret) {
                Type *lt = check_expr(&cc, st->expr, expected);
                if (expected) {
                    lt = coerce_to_expected(&cc, st->expr, expected, lt);
                    expect_type_match(&cc, expected, lt, st->expr->span, "comptime block");
                    lt = expected;
                }
                res_ty = lt;
            } else {
                check_stmt(&cc, st);
            }
        }
        pop_scope(&cc);
        if (cc.comptime_ret) res_ty = cc.comptime_ret;
    } else if (e->lhs) {
        res_ty = check_expr(&cc, e->lhs, expected);
        if (expected) {
            res_ty = coerce_to_expected(&cc, e->lhs, expected, res_ty);
            expect_type_match(&cc, expected, res_ty, e->lhs->span, "comptime expression");
            res_ty = expected;
        }
    }

    CtCtx ctx = { 200000, 0 };
    CtFrame fr = {0};
    fr.scope_depth = 1;
    CtVal val = { CV_VOID, res_ty, 0, 0.0, false, NULL, NULL, 0 };
    if (e->comptime_body) {
        bool hv = false;
        ct_exec_stmt(&cc, &ctx, &fr, e->comptime_body, &val, &hv);
    } else if (e->lhs) {
        val = ct_eval_expr(&cc, &ctx, &fr, e->lhs);
    }
    ct_collapse_expr(e, val, res_ty);
    ct_free(val);
    ct_free_frame(&fr);
    pop_scope(&cc);
    free(cc.vars); free(cc.borrows);
    return res_ty;
}

static ConstSym *find_or_eval_const(Checker *c, const char *name) {
    ConstSym *existing = find_const(c, name);
    if (existing) return existing;
    if (!c || !c->sh || !c->sh->mod || !name) return NULL;
    Decl *d = NULL;
    for (size_t i = 0; i < c->sh->mod->count; i++) {
        Decl *cand = c->sh->mod->decls[i];
        if (cand->kind == DECL_CONST && cand->name && strcmp(cand->name, name) == 0) {
            d = cand;
            break;
        }
    }
    if (!d) return NULL;
    for (size_t i = 0; i < c->sh->eval_const_count; i++) {
        if (strcmp(c->sh->eval_consts[i], name) == 0) {
            nx_fatal(c->file, d->span, "circular constant dependency involving '%s'", name);
        }
    }
    c->sh->eval_consts = (const char **)nx_realloc(c->sh->eval_consts, (c->sh->eval_const_count + 1) * sizeof(const char *));
    c->sh->eval_consts[c->sh->eval_const_count++] = name;

    Checker cc = {0};
    cc.file = d->file ? d->file : c->file;
    cc.sh = c->sh;
    cc.in_comptime = true;
    push_scope(&cc);
    Type *ann = d->const_type ? resolve_type(&cc, d->const_type, true) : NULL;
    Type *et = check_expr(&cc, d->const_expr, ann);
    if (ann) expect_type_match(&cc, ann, et, d->span, d->name);
    Type *ct = ann ? ann : et;
    if (!ty_is_num(ct) && ct->kind != TY_BOOL) {
        nx_fatal(cc.file, d->span, "const '%s' must have numeric or bool type", d->name);
    }
    CtCtx ctx = { 200000, 0 };
    CtFrame fr = {0};
    CtVal val = ct_eval_expr(&cc, &ctx, &fr, d->const_expr);
    ct_collapse_expr(d->const_expr, val, ct);
    int64_t iv = val.iv; double fv = val.fv; bool bv = val.bv;
    ct_free(val);
    ct_free_frame(&fr);
    pop_scope(&cc);
    free(cc.vars); free(cc.borrows);
    c->sh->eval_const_count--;

    c->sh->consts = (ConstSym *)nx_realloc(c->sh->consts, (c->sh->const_count + 1) * sizeof(ConstSym));
    size_t idx = c->sh->const_count++;
    c->sh->consts[idx] = (ConstSym){ nx_strdup(d->name), ct, iv, fv, bv };
    return &c->sh->consts[idx];
}

static void eval_const_node(Checker *c, Expr *e, int64_t *iv, double *fv, bool *bv) {
    CtCtx ctx = { 200000, 0 };
    CtFrame fr = {0};
    CtVal val = ct_eval_expr(c, &ctx, &fr, e);
    *iv = val.iv;
    *fv = val.fv;
    *bv = val.bv;
    ct_free(val);
    ct_free_frame(&fr);
}

static void synthesize_composite_drops(Checker *c) {
    for (size_t i = 0; i < c->sh->sr.struct_count; i++) {
        Type *st = c->sh->sr.structs[i];
        if (st->is_closure) continue;
        char dm[256];
        snprintf(dm, sizeof(dm), "%.180s__drop", st->name);
        if (find_fn(c, dm)) {
            st->has_drop = true;
            if (!st->is_str) st->is_owned = true;
        }
    }

    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t i = 0; i < c->sh->sr.struct_count; i++) {
            Type *st = c->sh->sr.structs[i];
            if (st->is_closure || st->is_owned || st->is_str) continue;
            for (size_t f = 0; f < st->field_count; f++) {
                Type *ft = st->fields[f].type;
                if (type_is_owned(ft) || (ft && ft->kind == TY_STRUCT && ft->is_str)) {
                    st->is_owned = true;
                    changed = true;
                    break;
                }
            }
        }
    }

    /* Auto-synthesize Struct__drop for owned composite structs lacking explicit drop() */
    for (size_t i = 0; i < c->sh->sr.struct_count; i++) {
        Type *st = c->sh->sr.structs[i];
        if (st->is_closure || !st->is_owned || st->has_drop) continue;
        Span sp = st->struct_decl ? st->struct_decl->span : (Span){1, 1};
        char dm[256];
        snprintf(dm, sizeof(dm), "%.180s__drop", st->name);

        FnDecl *fd = (FnDecl *)nx_alloc(sizeof(FnDecl));
        fd->name = nx_strdup(dm);
        fd->span = sp;
        fd->file = c->file;
        fd->param_count = 1;
        Type *pself = make_ptr_type(st);
        fd->params = (FieldDecl *)nx_alloc(sizeof(FieldDecl));
        fd->params[0] = (FieldDecl){ nx_strdup("self"), type_to_typenode(pself, sp), sp, pself };
        fd->ret_type = type_to_typenode(&g_ty_void, sp);
        fd->resolved_ret = &g_ty_void;

        Stmt *blk = (Stmt *)nx_alloc(sizeof(Stmt));
        blk->kind = STMT_BLOCK; blk->span = sp;
        for (size_t f = st->field_count; f > 0; f--) {
            Type *ft = st->fields[f - 1].type;
            if (ft->kind != TY_STRUCT || !ft->has_drop) continue;
            char fdm[256];
            snprintf(fdm, sizeof(fdm), "%.180s__drop", ft->name);
            FnSym *fdf = find_fn(c, fdm);
            if (!fdf) continue;

            Expr *sid = (Expr *)nx_alloc(sizeof(Expr));
            sid->kind = EXPR_IDENT; sid->span = sp; sid->str_val = nx_strdup("self"); sid->type = pself;

            Expr *fld = (Expr *)nx_alloc(sizeof(Expr));
            fld->kind = EXPR_FIELD; fld->span = sp; fld->lhs = sid;
            fld->str_val = nx_strdup(st->fields[f - 1].name); fld->type = ft;

            Expr *addr = (Expr *)nx_alloc(sizeof(Expr));
            addr->kind = EXPR_UNARY; addr->span = sp; addr->op = TOK_AMP; addr->lhs = fld;
            addr->type = make_ptr_type(ft);

            Expr *cal = (Expr *)nx_alloc(sizeof(Expr));
            cal->kind = EXPR_IDENT; cal->span = sp; cal->str_val = nx_strdup(fdm);
            cal->type = make_fn_type(fdf->param_types, fdf->param_count, fdf->ret_type);

            Expr *call = (Expr *)nx_alloc(sizeof(Expr));
            call->kind = EXPR_CALL; call->span = sp; call->lhs = cal;
            call->args = (Expr **)nx_alloc(sizeof(Expr *));
            call->args[0] = addr; call->arg_count = 1; call->type = &g_ty_void;

            Stmt *es = (Stmt *)nx_alloc(sizeof(Stmt));
            es->kind = STMT_EXPR; es->span = sp; es->expr = call;
            blk->stmts = (Stmt **)nx_realloc(blk->stmts, (blk->stmt_count + 1) * sizeof(Stmt *));
            blk->stmts[blk->stmt_count++] = es;
        }
        fd->body = blk;

        Type **pts = (Type **)nx_alloc(sizeof(Type *));
        pts[0] = pself;
        c->sh->sr.fns = (FnSym *)nx_realloc(c->sh->sr.fns, (c->sh->sr.fn_count + 1) * sizeof(FnSym));
        c->sh->sr.fns[c->sh->sr.fn_count++] = (FnSym){
            .name = nx_strdup(dm), .param_types = pts, .param_count = 1,
            .ret_type = &g_ty_void, .is_variadic = false, .is_extern = false,
            .extern_abi = NULL, .decl = fd
        };
        st->has_drop = true;
    }
}

SemaResult nx_sema_check(Module *mod) {
    SemaShared sh = {0};
    sh.mod = mod;
    sh.sr.filename = mod->filename;

    Checker c = {0};
    c.file = mod->filename;
    c.sh = &sh;

    /* Pass 1a: Register all struct names */
    for (size_t i = 0; i < mod->count; i++) {
        Decl *d = mod->decls[i];
        if (d->kind != DECL_STRUCT) continue;
        if (find_struct(&c, d->name)) {
            nx_fatal(c.file, d->span, "duplicate struct '%s'", d->name);
        }
        Type *st = (Type *)nx_alloc(sizeof(Type));
        st->kind = TY_STRUCT;
        st->name = nx_strdup(d->name);
        if (strcmp(d->name, "__NxStr") == 0) st->is_str = true;
        st->struct_decl = d;
        d->resolved_struct = st;
        sh.sr.structs = (Type **)nx_realloc(sh.sr.structs, (sh.sr.struct_count + 1) * sizeof(Type *));
        sh.sr.structs[sh.sr.struct_count++] = st;
    }

    /* Pass 1a.5: Register enum types BEFORE struct layouts so enums work as struct fields */
    for (size_t i = 0; i < mod->count; i++) {
        Decl *d = mod->decls[i];
        if (d->kind != DECL_ENUM) continue;
        c.file = d->file ? d->file : mod->filename;
        if (has_enum(&c, d->name) || find_struct(&c, d->name)) {
            nx_fatal(c.file, d->span, "duplicate type '%s'", d->name);
        }
        sh.enums = (char **)nx_realloc(sh.enums, (sh.enum_count + 1) * sizeof(char *));
        sh.enums[sh.enum_count++] = nx_strdup(d->name);
        int64_t next_val = 0;
        for (size_t v = 0; v < d->variant_count; v++) {
            int64_t val = d->variants[v].has_value ? d->variants[v].value : next_val;
            next_val = val + 1;
            char mangled[256];
            snprintf(mangled, sizeof(mangled), "%.120s__%.120s", d->name, d->variants[v].name);
            sh.consts = (ConstSym *)nx_realloc(sh.consts, (sh.const_count + 1) * sizeof(ConstSym));
            sh.consts[sh.const_count++] = (ConstSym){ nx_strdup(mangled), &g_ty_i32, val, 0.0, false };
        }
    }

    /* Pass 1b: Register all extern & NEXUS function signatures BEFORE const/comptime eval */
    for (size_t i = 0; i < mod->count; i++) {
        Decl *d = mod->decls[i];
        c.file = d->file ? d->file : mod->filename;
        if (d->kind == DECL_EXTERN) {
            for (size_t j = 0; j < d->extern_count; j++) {
                (void)register_fn_sig(&c, &d->extern_fns[j], true, d->name);
            }
        } else if (d->kind == DECL_FN) {
            (void)register_fn_sig(&c, &d->fn, false, NULL);
        } else if (d->kind == DECL_IMPL) {
            if (!find_struct(&c, d->name)) {
                nx_fatal(c.file, d->span, "impl block for unknown struct '%s'", d->name);
            }
            for (size_t m = 0; m < d->method_count; m++) {
                FnDecl *mf = &d->methods[m];
                char mangled[256];
                snprintf(mangled, sizeof(mangled), "%.120s__%.120s", d->name, mf->name);
                free(mf->name);
                mf->name = nx_strdup(mangled);
                (void)register_fn_sig(&c, mf, false, NULL);
            }
        }
    }

    /* Pass 1b.5: Evaluate compile-time top-level constants (supports const fn & comptime) */
    for (size_t i = 0; i < mod->count; i++) {
        Decl *d = mod->decls[i];
        if (d->kind != DECL_CONST) continue;
        c.file = d->file ? d->file : mod->filename;
        (void)find_or_eval_const(&c, d->name);
    }

    /* Pass 1b.6: Resolve struct layouts (exact C ABI size, alignment, offsets) */
    for (size_t i = 0; i < sh.sr.struct_count; i++) {
        Decl *sd = sh.sr.structs[i]->struct_decl;
        c.file = (sd && sd->file) ? sd->file : mod->filename;
        if (sd) compute_struct_layout(&c, sh.sr.structs[i]);
    }

    /* Pass 1c: Register top-level global variables (let / let mut) */
    for (size_t i = 0; i < mod->count; i++) {
        Decl *d = mod->decls[i];
        if (d->kind != DECL_GLOBAL) continue;
        c.file = d->file ? d->file : mod->filename;
        if (find_global(&c, d->name) || find_const(&c, d->name)) {
            nx_fatal(c.file, d->span, "duplicate global '%s'", d->name);
        }
        c.in_comptime = true;
        Type *ann = d->const_type ? resolve_type(&c, d->const_type, true) : NULL;
        Type *et = check_expr(&c, d->const_expr, ann);
        c.in_comptime = false;
        if (ann) expect_type_match(&c, ann, et, d->span, d->name);
        Type *gt = ann ? ann : et;
        int64_t iv = 0; double fv = 0.0; bool bv = false; bool is_null = false;
        if (d->const_expr->kind == EXPR_NULL) {
            if (gt->kind != TY_PTR && gt->kind != TY_FN) {
                nx_fatal(c.file, d->span, "null global '%s' requires explicit ptr<T> type annotation", d->name);
            }
            is_null = true;
        } else {
            if (!ty_is_num(gt) && gt->kind != TY_BOOL) {
                nx_fatal(c.file, d->span, "global '%s' must have numeric, bool, or ptr<T> type", d->name);
            }
            eval_const_node(&c, d->const_expr, &iv, &fv, &bv);
        }
        sh.sr.globals = (GlobalSym *)nx_realloc(sh.sr.globals, (sh.sr.global_count + 1) * sizeof(GlobalSym));
        sh.sr.globals[sh.sr.global_count++] = (GlobalSym){ nx_strdup(d->name), gt, d->is_mut, iv, fv, bv, is_null };
    }

    /* Synthesize ownership & automatic composite RAII drops */
    synthesize_composite_drops(&c);

    /* Pass 1d: Verify trait implementations (impl Trait for Struct) */
    for (size_t i = 0; i < mod->count; i++) {
        Decl *d = mod->decls[i];
        if (d->kind != DECL_IMPL || !d->trait_name) continue;
        c.file = d->file ? d->file : mod->filename;
        Decl *tr = NULL;
        for (size_t j = 0; j < mod->count; j++) {
            if (mod->decls[j]->kind == DECL_TRAIT && strcmp(mod->decls[j]->name, d->trait_name) == 0) {
                tr = mod->decls[j];
                break;
            }
        }
        if (!tr) nx_fatal(c.file, d->span, "unknown trait '%s'", d->trait_name);
        Type *target_st = find_struct(&c, d->name);

        for (size_t m = 0; m < tr->method_count; m++) {
            const FnDecl *req = &tr->methods[m];
            char mangled[256];
            snprintf(mangled, sizeof(mangled), "%.120s__%.120s", d->name, req->name);
            FnSym *impl_fn = find_fn(&c, mangled);
            if (!impl_fn) {
                nx_fatal(c.file, d->span, "struct '%s' does not implement required method '%s' of trait '%s'",
                         d->name, req->name, d->trait_name);
            }
            if (impl_fn->param_count != req->param_count) {
                nx_fatal(c.file, impl_fn->decl->span,
                         "method '%s.%s' has %zu params, but trait '%s' requires %zu",
                         d->name, req->name, impl_fn->param_count, d->trait_name, req->param_count);
            }
            for (size_t p = 0; p < req->param_count; p++) {
                TypeNode *ptn = req->params[p].type;
                Type *req_ty = NULL;
                if (ptn->kind == TYPE_NAMED && strcmp(ptn->name, "Self") == 0) req_ty = target_st;
                else if ((ptn->kind == TYPE_PTR || ptn->kind == TYPE_REF) && ptn->inner &&
                         ptn->inner->kind == TYPE_NAMED && strcmp(ptn->inner->name, "Self") == 0) {
                    req_ty = (ptn->kind == TYPE_REF) ? make_ref_type(target_st, ptn->is_mut) : make_ptr_type(target_st);
                }
                else req_ty = resolve_type(&c, ptn, true);
                if (!ty_equal(impl_fn->param_types[p], req_ty)) {
                    char eb[128], ab[128];
                    ty_format(req_ty, eb, sizeof(eb));
                    ty_format(impl_fn->param_types[p], ab, sizeof(ab));
                    nx_fatal(c.file, impl_fn->decl->span,
                             "trait '%s' method '%s' param %zu mismatch: expected '%s', got '%s'",
                             d->trait_name, req->name, p, eb, ab);
                }
            }
            TypeNode *rtn = req->ret_type;
            Type *req_ret = NULL;
            if (!rtn) req_ret = &g_ty_void;
            else if (rtn->kind == TYPE_NAMED && strcmp(rtn->name, "Self") == 0) req_ret = target_st;
            else if ((rtn->kind == TYPE_PTR || rtn->kind == TYPE_REF) && rtn->inner &&
                     rtn->inner->kind == TYPE_NAMED && strcmp(rtn->inner->name, "Self") == 0) {
                req_ret = (rtn->kind == TYPE_REF) ? make_ref_type(target_st, rtn->is_mut) : make_ptr_type(target_st);
            }
            else req_ret = resolve_type(&c, rtn, true);
            if (req->is_async) req_ret = get_or_make_future_type(&c, req_ret);
            if (!ty_equal(impl_fn->ret_type, req_ret)) {
                char eb[128], ab[128];
                ty_format(req_ret, eb, sizeof(eb));
                ty_format(impl_fn->ret_type, ab, sizeof(ab));
                nx_fatal(c.file, impl_fn->decl->span,
                         "trait '%s' method '%s' return type mismatch: expected '%s', got '%s'",
                         d->trait_name, req->name, eb, ab);
            }
        }
        sh.trait_impls = (TraitImplEntry *)nx_realloc(
            sh.trait_impls, (sh.trait_impl_count + 1) * sizeof(TraitImplEntry));
        sh.trait_impls[sh.trait_impl_count++] = (TraitImplEntry){
            nx_strdup(d->name), nx_strdup(d->trait_name)
        };
    }

    /* Pass 1e: Verify trait bounds on explicit generic instantiations */
    for (size_t i = 0; i < mod->bound_check_count; i++) {
        GenericBoundCheck *bc = &mod->bound_checks[i];
        Type *ct = resolve_type(&c, bc->concrete_type, true);
        if (!has_trait_impl(&c, ct, bc->trait_name)) {
            char tb[128]; ty_format(ct, tb, sizeof(tb));
            nx_fatal(c.file, bc->span, "type '%s' does not implement required trait '%s'",
                     tb, bc->trait_name);
        }
    }

    /* Pass 2: Type-check all initial function bodies (note: sh.sr.fn_count may grow dynamically via lambdas/generics!) */
    size_t init_fn_cnt = sh.sr.fn_count;
    for (size_t i = 0; i < init_fn_cnt; i++) {
        check_fn_body(&c, i);
    }

    free(sh.enums);
    free(sh.consts);
    free(sh.trait_impls);
    free(sh.dyn_variants);
    free(sh.eval_consts);
    free(c.vars);
    return sh.sr;
}

void nx_dump_sema(const SemaResult *sr) {
    char tb[128];
    printf("[Sema OK] %s (%zu structs, %zu functions)\n", sr->filename, sr->struct_count, sr->fn_count);
    for (size_t i = 0; i < sr->struct_count; i++) {
        const Type *st = sr->structs[i];
        printf("  struct %-12s size=%zu align=%zu\n", st->name, st->size, st->align);
        for (size_t f = 0; f < st->field_count; f++) {
            ty_format(st->fields[f].type, tb, sizeof(tb));
            printf("    +%-3zu %-10s : %s (size=%zu)\n",
                   st->fields[f].offset, st->fields[f].name, tb, st->fields[f].type->size);
        }
    }
    for (size_t i = 0; i < sr->fn_count; i++) {
        const FnSym *fn = &sr->fns[i];
        printf("  %sfn %s(", fn->is_extern ? "extern " : "", fn->name);
        for (size_t p = 0; p < fn->param_count; p++) {
            if (p > 0) printf(", ");
            ty_format(fn->param_types[p], tb, sizeof(tb));
            printf("%s", tb);
        }
        if (fn->is_variadic) printf("%s...", fn->param_count ? ", " : "");
        ty_format(fn->ret_type, tb, sizeof(tb));
        printf(") -> %s\n", tb);
    }
}
