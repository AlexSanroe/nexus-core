#include "ir.h"

typedef enum { OCK_NONE = 0, OCK_INT, OCK_BOOL } OptConstKind;
typedef struct { OptConstKind kind; int64_t iv; bool bv; } OptConst;

typedef struct {
    IrOp op;
    const Type *type;
    int src1;
    int src2;
    int64_t imm_int;
    int dst;
} CseEntry;

static bool opt_is_agg(const Type *t) {
    return t && (t->kind == TY_STRUCT || t->kind == TY_SLICE || t->kind == TY_ARRAY);
}

static bool opt_is_pure(IrOp op) {
    switch (op) {
        case IR_CONST_INT: case IR_CONST_FLOAT: case IR_CONST_BOOL: case IR_CONST_NULL:
        case IR_CONST_STR: case IR_FN_ADDR: case IR_GLOBAL_ADDR:
        case IR_FIELD_PTR: case IR_INDEX_PTR:
        case IR_ADD: case IR_SUB: case IR_MUL:
        case IR_BIT_AND: case IR_BIT_OR: case IR_BIT_XOR:
        case IR_SHL: case IR_SHR:
        case IR_NEG: case IR_NOT: case IR_COPY:
        case IR_EQ: case IR_NEQ: case IR_LT: case IR_LTE: case IR_GT: case IR_GTE:
        case IR_CAST:
            return true;
        default:
            return false;
    }
}

static bool opt_is_licm_safe(IrOp op) {
    switch (op) {
        case IR_CONST_INT: case IR_CONST_FLOAT: case IR_CONST_BOOL: case IR_CONST_NULL:
        case IR_CONST_STR: case IR_FN_ADDR: case IR_GLOBAL_ADDR:
        case IR_FIELD_PTR: case IR_INDEX_PTR:
        case IR_ADD: case IR_SUB: case IR_MUL:
        case IR_BIT_AND: case IR_BIT_OR: case IR_BIT_XOR:
        case IR_SHL: case IR_SHR:
        case IR_NEG: case IR_NOT: case IR_COPY:
        case IR_EQ: case IR_NEQ: case IR_LT: case IR_LTE: case IR_GT: case IR_GTE:
        case IR_CAST:
            return true;
        default:
            return false;
    }
}

static bool opt_is_cse_eligible(IrOp op) {
    switch (op) {
        case IR_FIELD_PTR: case IR_INDEX_PTR:
        case IR_ADD: case IR_SUB: case IR_MUL:
        case IR_BIT_AND: case IR_BIT_OR: case IR_BIT_XOR:
        case IR_SHL: case IR_SHR:
        case IR_NEG: case IR_NOT:
        case IR_EQ: case IR_NEQ: case IR_LT: case IR_LTE: case IR_GT: case IR_GTE:
        case IR_CAST:
            return true;
        default:
            return false;
    }
}

static bool opt_is_commutative(IrOp op) {
    switch (op) {
        case IR_ADD: case IR_MUL:
        case IR_BIT_AND: case IR_BIT_OR: case IR_BIT_XOR:
        case IR_EQ: case IR_NEQ:
            return true;
        default:
            return false;
    }
}

static int opt_resolve_alias(const int *alias, int r) {
    int guard = 0;
    while (r >= 0 && alias[r] != r && guard++ < 64) {
        r = alias[r];
    }
    return r;
}

static int opt_type_bits(const Type *t) {
    if (!t) return 64;
    switch (t->kind) {
        case TY_I8:  case TY_U8:  return 8;
        case TY_I16: case TY_U16: return 16;
        case TY_I32: case TY_U32: return 32;
        default:                  return 64;
    }
}

static int opt_pow2_shift(int64_t v, int max_bits) {
    if (v <= 0) return -1;
    uint64_t u = (uint64_t)v;
    if ((u & (u - 1ULL)) != 0ULL) return -1;
    int sh = 0;
    while ((u >> sh) > 1ULL) sh++;
    return (sh >= 1 && sh < max_bits) ? sh : -1;
}

static int opt_alloc_reg(IrFunc *fn, Type *t) {
    if (fn->reg_count == fn->reg_cap) {
        fn->reg_cap = fn->reg_cap ? fn->reg_cap * 2 : 64;
        fn->reg_types = (Type **)nx_realloc(fn->reg_types, (size_t)fn->reg_cap * sizeof(Type *));
    }
    int id = fn->reg_count++;
    fn->reg_types[id] = t;
    return id;
}

static int opt_append_block(IrFunc *fn) {
    if (fn->block_count == fn->block_cap) {
        fn->block_cap = fn->block_cap ? fn->block_cap * 2 : 16;
        fn->blocks = (IrBlock *)nx_realloc(fn->blocks, fn->block_cap * sizeof(IrBlock));
    }
    int id = (int)fn->block_count++;
    memset(&fn->blocks[id], 0, sizeof(IrBlock));
    fn->blocks[id].id = id;
    return id;
}

static void opt_blk_push(IrBlock *blk, IrInst ins) {
    if (blk->count == blk->cap) {
        blk->cap = blk->cap ? blk->cap * 2 : 16;
        blk->insts = (IrInst *)nx_realloc(blk->insts, blk->cap * sizeof(IrInst));
    }
    blk->insts[blk->count++] = ins;
}

static void opt_blk_insert_before_term(IrBlock *blk, IrInst ins) {
    size_t term_idx = blk->count;
    for (size_t i = blk->count; i > 0; i--) {
        if (!blk->insts[i - 1].dead) {
            IrOp op = blk->insts[i - 1].op;
            if (op == IR_BR || op == IR_CONDBR || op == IR_RET) term_idx = i - 1;
            break;
        }
    }
    if (blk->count == blk->cap) {
        blk->cap = blk->cap ? blk->cap * 2 : 16;
        blk->insts = (IrInst *)nx_realloc(blk->insts, blk->cap * sizeof(IrInst));
    }
    if (term_idx < blk->count) {
        memmove(&blk->insts[term_idx + 1], &blk->insts[term_idx],
                (blk->count - term_idx) * sizeof(IrInst));
    }
    blk->insts[term_idx] = ins;
    blk->count++;
}

static void opt_blk_redirect(IrBlock *blk, int old_bb, int new_bb) {
    for (size_t i = blk->count; i > 0; i--) {
        IrInst *in = &blk->insts[i - 1];
        if (in->dead) continue;
        if (in->op == IR_BR) {
            if (in->true_bb == old_bb) in->true_bb = new_bb;
        } else if (in->op == IR_CONDBR) {
            if (in->true_bb == old_bb) in->true_bb = new_bb;
            if (in->false_bb == old_bb) in->false_bb = new_bb;
        }
        break;
    }
}

static int opt_blk_succs(const IrBlock *blk, int out[2]) {
    for (size_t i = blk->count; i > 0; i--) {
        const IrInst *in = &blk->insts[i - 1];
        if (in->dead) continue;
        if (in->op == IR_BR && in->true_bb >= 0) { out[0] = in->true_bb; return 1; }
        if (in->op == IR_CONDBR) {
            int n = 0;
            if (in->true_bb >= 0) out[n++] = in->true_bb;
            if (in->false_bb >= 0 && in->false_bb != in->true_bb) out[n++] = in->false_bb;
            return n;
        }
        return 0;
    }
    return 0;
}

static bool rewrite_uses_with_aliases(IrFunc *fn, const int *alias) {
    bool changed = false;
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead) continue;
            if (in->src1 >= 0) {
                int nr = opt_resolve_alias(alias, in->src1);
                if (nr != in->src1) { in->src1 = nr; changed = true; }
            }
            if (in->src2 >= 0) {
                int nr = opt_resolve_alias(alias, in->src2);
                if (nr != in->src2) { in->src2 = nr; changed = true; }
            }
            if (in->op == IR_CALL || in->op == IR_CALL_INDIRECT) {
                for (size_t a = 0; a < in->arg_count; a++) {
                    if (in->call_args[a] >= 0) {
                        int nr = opt_resolve_alias(alias, in->call_args[a]);
                        if (nr != in->call_args[a]) { in->call_args[a] = nr; changed = true; }
                    }
                }
            }
        }
    }
    return changed;
}

/* ---------------- Dominator Tree & CFG Utilities ---------------- */

typedef struct {
    size_t nblk;
    int *idom;
    int *rpo_num;
    int *rpo_list;
    size_t rpo_cnt;
    int **preds;
    int *pred_cnt;
    int *pred_cap;
} OptCfg;

static void opt_cfg_dfs(const IrFunc *fn, int b, bool *vis, int *post, size_t *pcnt) {
    if (b < 0 || (size_t)b >= fn->block_count || vis[b] || fn->blocks[b].dead) return;
    vis[b] = true;
    int succs[2], sc = opt_blk_succs(&fn->blocks[b], succs);
    for (int k = 0; k < sc; k++) opt_cfg_dfs(fn, succs[k], vis, post, pcnt);
    post[(*pcnt)++] = b;
}

static bool opt_dominates(const int *idom, int a, int b) {
    int guard = 0;
    while (b >= 0 && guard++ < 4096) {
        if (b == a) return true;
        if (idom[b] == b) break;
        b = idom[b];
    }
    return false;
}

static int opt_intersect(const int *idom, const int *rpo_num, int b1, int b2) {
    int f1 = b1, f2 = b2;
    int guard = 0;
    while (f1 != f2 && guard++ < 4096) {
        while (rpo_num[f1] > rpo_num[f2]) {
            if (idom[f1] < 0 || idom[f1] == f1) return 0;
            f1 = idom[f1];
        }
        while (rpo_num[f2] > rpo_num[f1]) {
            if (idom[f2] < 0 || idom[f2] == f2) return 0;
            f2 = idom[f2];
        }
    }
    return f1;
}

static void opt_cfg_build(const IrFunc *fn, OptCfg *cfg) {
    size_t n = fn->block_count;
    memset(cfg, 0, sizeof(*cfg));
    cfg->nblk = n;
    cfg->idom = (int *)nx_alloc(n * sizeof(int));
    cfg->rpo_num = (int *)nx_alloc(n * sizeof(int));
    cfg->rpo_list = (int *)nx_alloc(n * sizeof(int));
    cfg->preds = (int **)nx_alloc(n * sizeof(int *));
    cfg->pred_cnt = (int *)nx_alloc(n * sizeof(int));
    cfg->pred_cap = (int *)nx_alloc(n * sizeof(int));
    for (size_t i = 0; i < n; i++) { cfg->idom[i] = -1; cfg->rpo_num[i] = -1; }

    bool *vis = (bool *)nx_alloc(n * sizeof(bool));
    int *post = (int *)nx_alloc(n * sizeof(int));
    size_t pcnt = 0;
    opt_cfg_dfs(fn, 0, vis, post, &pcnt);
    cfg->rpo_cnt = pcnt;
    for (size_t i = 0; i < pcnt; i++) {
        int b = post[pcnt - 1 - i];
        cfg->rpo_list[i] = b;
        cfg->rpo_num[b] = (int)i;
    }
    free(vis);
    free(post);

    for (size_t i = 0; i < pcnt; i++) {
        int b = cfg->rpo_list[i];
        int succs[2], sc = opt_blk_succs(&fn->blocks[b], succs);
        for (int k = 0; k < sc; k++) {
            int s = succs[k];
            if (cfg->rpo_num[s] < 0) continue;
            bool dup = false;
            for (int p = 0; p < cfg->pred_cnt[s]; p++) if (cfg->preds[s][p] == b) { dup = true; break; }
            if (dup) continue;
            if (cfg->pred_cnt[s] == cfg->pred_cap[s]) {
                cfg->pred_cap[s] = cfg->pred_cap[s] ? cfg->pred_cap[s] * 2 : 4;
                cfg->preds[s] = (int *)nx_realloc(cfg->preds[s], (size_t)cfg->pred_cap[s] * sizeof(int));
            }
            cfg->preds[s][cfg->pred_cnt[s]++] = b;
        }
    }

    cfg->idom[0] = 0;
    bool ch = true;
    while (ch) {
        ch = false;
        for (size_t i = 1; i < pcnt; i++) {
            int b = cfg->rpo_list[i];
            int new_idom = -1;
            for (int p = 0; p < cfg->pred_cnt[b]; p++) {
                int pr = cfg->preds[b][p];
                if (cfg->idom[pr] >= 0) {
                    new_idom = (new_idom < 0) ? pr : opt_intersect(cfg->idom, cfg->rpo_num, pr, new_idom);
                }
            }
            if (new_idom >= 0 && cfg->idom[b] != new_idom) {
                cfg->idom[b] = new_idom;
                ch = true;
            }
        }
    }
}

static void opt_cfg_free(OptCfg *cfg) {
    for (size_t i = 0; i < cfg->nblk; i++) free(cfg->preds[i]);
    free(cfg->preds);
    free(cfg->pred_cnt);
    free(cfg->pred_cap);
    free(cfg->idom);
    free(cfg->rpo_num);
    free(cfg->rpo_list);
}

/* ---------------- Pass 1: SSA Mem2Reg Construction & Out-of-SSA Lowering ---------------- */

typedef struct {
    int var_idx;
    int bb;
    int dst_reg;
    int *arg_preds;
    int *arg_vals;
    int arg_cnt;
    bool dead;
} SsaPhi;

static int ssa_make_zero_const(IrFunc *fn, Type *t) {
    int r = opt_alloc_reg(fn, t);
    IrInst ci = {0};
    ci.dst = r; ci.type = t; ci.src1 = -1; ci.src2 = -1;
    if (t && ty_is_float(t)) ci.op = IR_CONST_FLOAT;
    else if (t && t->kind == TY_BOOL) ci.op = IR_CONST_BOOL;
    else if (t && (t->kind == TY_PTR || t->kind == TY_FN || t->kind == TY_NULL)) ci.op = IR_CONST_NULL;
    else ci.op = IR_CONST_INT;
    opt_blk_insert_before_term(&fn->blocks[0], ci);
    return r;
}

typedef struct {
    int nvars;
    int *var_alloca;
    Type **var_elem_ty;
    int *alloca_to_var;
    int **def_stack;
    int *def_len;
    int *def_cap;
    SsaPhi *phis;
    int phi_cnt;
    int phi_cap;
    int **bb_phis;
    int *bb_phi_cnt;
    int *alias;
    int alias_cap;
    int alloca_cnt_lim;
    const OptCfg *cfg;
    int **dom_children;
    int *dom_ch_cnt;
    IrFunc *fn;
} SsaRenameCtx;

static void ssa_push_def(SsaRenameCtx *ctx, int v, int reg) {
    if (ctx->def_len[v] == ctx->def_cap[v]) {
        ctx->def_cap[v] = ctx->def_cap[v] ? ctx->def_cap[v] * 2 : 16;
        ctx->def_stack[v] = (int *)nx_realloc(ctx->def_stack[v], (size_t)ctx->def_cap[v] * sizeof(int));
    }
    ctx->def_stack[v][ctx->def_len[v]++] = reg;
}

static bool pass_dce_and_prune(IrFunc *fn);

static int ssa_resolve_alias_safe(const SsaRenameCtx *ctx, int r) {
    int guard = 0;
    while (r >= 0 && r < ctx->alias_cap && ctx->alias[r] != r && guard++ < 64) {
        r = ctx->alias[r];
    }
    return r;
}

static void ssa_set_alias_safe(SsaRenameCtx *ctx, int dst, int val) {
    if (dst < 0) return;
    if (dst >= ctx->alias_cap) {
        int ncap = dst + 64;
        ctx->alias = (int *)nx_realloc(ctx->alias, (size_t)ncap * sizeof(int));
        for (int i = ctx->alias_cap; i < ncap; i++) ctx->alias[i] = i;
        ctx->alias_cap = ncap;
    }
    ctx->alias[dst] = val;
}

static void ssa_rename_dfs(SsaRenameCtx *ctx, int b) {
    int *pushed = (int *)nx_alloc((size_t)ctx->nvars * sizeof(int));

    for (int pi = 0; pi < ctx->bb_phi_cnt[b]; pi++) {
        int pid = ctx->bb_phis[b][pi];
        int v = ctx->phis[pid].var_idx;
        ssa_push_def(ctx, v, ctx->phis[pid].dst_reg);
        pushed[v]++;
    }

    IrBlock *blk = &ctx->fn->blocks[b];
    for (size_t ii = 0; ii < blk->count; ii++) {
        IrInst *in = &blk->insts[ii];
        if (in->dead) continue;
        if (in->op == IR_LOAD && in->src1 >= 0 && in->src1 < (int)ctx->alloca_cnt_lim) {
            int v = ctx->alloca_to_var[in->src1];
            if (v >= 0 && in->dst >= 0) {
                int val = (ctx->def_len[v] > 0) ? ctx->def_stack[v][ctx->def_len[v] - 1]
                                                : ssa_make_zero_const(ctx->fn, ctx->var_elem_ty[v]);
                if (ctx->def_len[v] == 0) { ssa_push_def(ctx, v, val); pushed[v]++; }
                ssa_set_alias_safe(ctx, in->dst, val);
                in->dead = true;
            }
        } else if (in->op == IR_STORE && in->src1 >= 0 && in->src1 < (int)ctx->alloca_cnt_lim) {
            int v = ctx->alloca_to_var[in->src1];
            if (v >= 0 && in->src2 >= 0) {
                int r = ssa_resolve_alias_safe(ctx, in->src2);
                ssa_push_def(ctx, v, r);
                pushed[v]++;
                in->dead = true;
            }
        } else if (in->op == IR_ZERO && in->src1 >= 0 && in->src1 < (int)ctx->alloca_cnt_lim) {
            int v = ctx->alloca_to_var[in->src1];
            if (v >= 0) {
                int z = ssa_make_zero_const(ctx->fn, ctx->var_elem_ty[v]);
                ssa_push_def(ctx, v, z);
                pushed[v]++;
                in->dead = true;
            }
        }
    }

    int succs[2], sc = opt_blk_succs(blk, succs);
    for (int k = 0; k < sc; k++) {
        int s = succs[k];
        if (ctx->cfg->rpo_num[s] < 0) continue;
        for (int pi = 0; pi < ctx->bb_phi_cnt[s]; pi++) {
            SsaPhi *phi = &ctx->phis[ctx->bb_phis[s][pi]];
            int v = phi->var_idx;
            int val = (ctx->def_len[v] > 0) ? ctx->def_stack[v][ctx->def_len[v] - 1]
                                            : ssa_make_zero_const(ctx->fn, ctx->var_elem_ty[v]);
            for (int a = 0; a < phi->arg_cnt; a++) {
                if (phi->arg_preds[a] == b) { phi->arg_vals[a] = val; break; }
            }
        }
    }

    for (int c = 0; c < ctx->dom_ch_cnt[b]; c++) {
        ssa_rename_dfs(ctx, ctx->dom_children[b][c]);
    }

    for (int v = 0; v < ctx->nvars; v++) ctx->def_len[v] -= pushed[v];
    free(pushed);
}

static bool pass_ssa_mem2reg(IrFunc *fn) {
    if (fn->reg_count <= 0 || fn->block_count == 0) return false;
    (void)pass_dce_and_prune(fn);
    int rc = fn->reg_count;

    bool *is_alloca = (bool *)nx_alloc((size_t)rc * sizeof(bool));
    bool *escaped   = (bool *)nx_alloc((size_t)rc * sizeof(bool));
    Type **elem_ty  = (Type **)nx_alloc((size_t)rc * sizeof(Type *));
    int *alloca_cnt = (int *)nx_alloc((size_t)rc * sizeof(int));

    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead) continue;
            if (in->op == IR_ALLOCA && in->dst >= 0) {
                is_alloca[in->dst] = true;
                elem_ty[in->dst] = in->type;
                alloca_cnt[in->dst]++;
                if (opt_is_agg(in->type)) escaped[in->dst] = true;
            }
        }
    }

    int *load_cnt = (int *)nx_alloc((size_t)rc * sizeof(int));
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead) continue;
            if (in->op == IR_LOAD || in->op == IR_STORE || in->op == IR_ZERO) {
                if (in->op == IR_LOAD && in->src1 >= 0 && in->src1 < rc && is_alloca[in->src1]) {
                    if (in->dst >= 0 && elem_ty[in->src1] && !ty_equal(fn->reg_types[in->dst], elem_ty[in->src1])) {
                        escaped[in->src1] = true;
                    }
                    load_cnt[in->src1]++;
                }
                if (in->op == IR_STORE && in->src1 >= 0 && in->src1 < rc && is_alloca[in->src1]) {
                    if (in->src2 >= 0 && elem_ty[in->src1] && !ty_equal(fn->reg_types[in->src2], elem_ty[in->src1])) {
                        escaped[in->src1] = true;
                    }
                }
                if (in->src2 >= 0 && in->src2 < rc && is_alloca[in->src2]) escaped[in->src2] = true;
            } else {
                if (in->src1 >= 0 && in->src1 < rc && is_alloca[in->src1]) escaped[in->src1] = true;
                if (in->src2 >= 0 && in->src2 < rc && is_alloca[in->src2]) escaped[in->src2] = true;
            }
            if (in->op == IR_CALL || in->op == IR_CALL_INDIRECT) {
                for (size_t a = 0; a < in->arg_count; a++) {
                    int ar = in->call_args[a];
                    if (ar >= 0 && ar < rc && is_alloca[ar]) escaped[ar] = true;
                }
            }
        }
    }

    int *alloca_to_var = (int *)nx_alloc((size_t)rc * sizeof(int));
    for (int r = 0; r < rc; r++) alloca_to_var[r] = -1;
    int nvars = 0;
    for (int r = 0; r < rc; r++) {
        if (is_alloca[r] && !escaped[r] && alloca_cnt[r] == 1 && elem_ty[r]) {
            alloca_to_var[r] = nvars++;
        }
    }
    if (nvars == 0) {
        free(load_cnt); free(alloca_to_var); free(is_alloca); free(escaped); free(elem_ty); free(alloca_cnt);
        return false;
    }

    int *var_alloca = (int *)nx_alloc((size_t)nvars * sizeof(int));
    Type **var_elem_ty = (Type **)nx_alloc((size_t)nvars * sizeof(Type *));
    for (int r = 0; r < rc; r++) {
        if (alloca_to_var[r] >= 0) {
            var_alloca[alloca_to_var[r]] = r;
            var_elem_ty[alloca_to_var[r]] = elem_ty[r];
        }
    }
    free(load_cnt); free(is_alloca); free(escaped); free(elem_ty); free(alloca_cnt);

    OptCfg cfg;
    opt_cfg_build(fn, &cfg);
    size_t nblk = cfg.nblk;

    /* Compute dominance frontier sets per block */
    int **df = (int **)nx_alloc(nblk * sizeof(int *));
    int *df_cnt = (int *)nx_alloc(nblk * sizeof(int));
    int *df_cap = (int *)nx_alloc(nblk * sizeof(int));
    for (size_t i = 0; i < cfg.rpo_cnt; i++) {
        int b = cfg.rpo_list[i];
        if (cfg.pred_cnt[b] < 2) continue;
        for (int p = 0; p < cfg.pred_cnt[b]; p++) {
            int runner = cfg.preds[b][p];
            int guard = 0;
            while (runner >= 0 && runner != cfg.idom[b] && guard++ < 4096) {
                bool dup = false;
                for (int k = 0; k < df_cnt[runner]; k++) if (df[runner][k] == b) { dup = true; break; }
                if (!dup) {
                    if (df_cnt[runner] == df_cap[runner]) {
                        df_cap[runner] = df_cap[runner] ? df_cap[runner] * 2 : 4;
                        df[runner] = (int *)nx_realloc(df[runner], (size_t)df_cap[runner] * sizeof(int));
                    }
                    df[runner][df_cnt[runner]++] = b;
                }
                if (cfg.idom[runner] == runner) break;
                runner = cfg.idom[runner];
            }
        }
    }

    SsaRenameCtx ctx = {0};
    ctx.nvars = nvars;
    ctx.var_alloca = var_alloca;
    ctx.var_elem_ty = var_elem_ty;
    ctx.alloca_to_var = alloca_to_var;
    ctx.def_stack = (int **)nx_alloc((size_t)nvars * sizeof(int *));
    ctx.def_len = (int *)nx_alloc((size_t)nvars * sizeof(int));
    ctx.def_cap = (int *)nx_alloc((size_t)nvars * sizeof(int));
    ctx.bb_phis = (int **)nx_alloc(nblk * sizeof(int *));
    ctx.bb_phi_cnt = (int *)nx_alloc(nblk * sizeof(int));
    ctx.cfg = &cfg;
    ctx.fn = fn;

    /* Place PHIs at iterated dominance frontier of STORE/ZERO defining blocks */
    bool *has_phi = (bool *)nx_alloc(nblk * sizeof(bool));
    bool *in_wl = (bool *)nx_alloc(nblk * sizeof(bool));
    int *wl = (int *)nx_alloc(nblk * sizeof(int));
    for (int v = 0; v < nvars; v++) {
        memset(has_phi, 0, nblk * sizeof(bool));
        memset(in_wl, 0, nblk * sizeof(bool));
        int wl_n = 0;
        for (size_t i = 0; i < cfg.rpo_cnt; i++) {
            int b = cfg.rpo_list[i];
            const IrBlock *blk = &fn->blocks[b];
            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (!in->dead && (in->op == IR_STORE || in->op == IR_ZERO) &&
                    in->src1 == var_alloca[v]) {
                    if (!in_wl[b]) { in_wl[b] = true; wl[wl_n++] = b; }
                    break;
                }
            }
        }
        int wi = 0;
        while (wi < wl_n) {
            int b = wl[wi++];
            for (int k = 0; k < df_cnt[b]; k++) {
                int y = df[b][k];
                if (has_phi[y] || cfg.pred_cnt[y] == 0) continue;
                has_phi[y] = true;
                if (ctx.phi_cnt == ctx.phi_cap) {
                    ctx.phi_cap = ctx.phi_cap ? ctx.phi_cap * 2 : 32;
                    ctx.phis = (SsaPhi *)nx_realloc(ctx.phis, (size_t)ctx.phi_cap * sizeof(SsaPhi));
                }
                int pid = ctx.phi_cnt++;
                int pc = cfg.pred_cnt[y];
                SsaPhi p = {0};
                p.var_idx = v;
                p.bb = y;
                p.dst_reg = opt_alloc_reg(fn, var_elem_ty[v]);
                p.arg_cnt = pc;
                p.arg_preds = (int *)nx_alloc((size_t)pc * sizeof(int));
                p.arg_vals = (int *)nx_alloc((size_t)pc * sizeof(int));
                for (int pi = 0; pi < pc; pi++) {
                    p.arg_preds[pi] = cfg.preds[y][pi];
                    p.arg_vals[pi] = -1;
                }
                ctx.phis[pid] = p;
                ctx.bb_phis[y] = (int *)nx_realloc(ctx.bb_phis[y], (size_t)(ctx.bb_phi_cnt[y] + 1) * sizeof(int));
                ctx.bb_phis[y][ctx.bb_phi_cnt[y]++] = pid;
                if (!in_wl[y]) { in_wl[y] = true; wl[wl_n++] = y; }
            }
        }
    }
    free(has_phi); free(in_wl); free(wl);
    for (size_t i = 0; i < nblk; i++) free(df[i]);
    free(df); free(df_cnt); free(df_cap);

    ctx.alloca_cnt_lim = rc;
    ctx.alias_cap = fn->reg_count + 64;
    ctx.alias = (int *)nx_alloc((size_t)ctx.alias_cap * sizeof(int));
    for (int r = 0; r < ctx.alias_cap; r++) ctx.alias[r] = r;

    ctx.dom_children = (int **)nx_alloc(nblk * sizeof(int *));
    ctx.dom_ch_cnt = (int *)nx_alloc(nblk * sizeof(int));
    for (size_t i = 1; i < cfg.rpo_cnt; i++) {
        int b = cfg.rpo_list[i];
        int idm = cfg.idom[b];
        if (idm >= 0 && idm != b) {
            ctx.dom_children[idm] = (int *)nx_realloc(ctx.dom_children[idm], (size_t)(ctx.dom_ch_cnt[idm] + 1) * sizeof(int));
            ctx.dom_children[idm][ctx.dom_ch_cnt[idm]++] = b;
        }
    }

    ssa_rename_dfs(&ctx, 0);

    /* Eliminate trivial PHIs cleanly */
    bool phi_ch = true;
    while (phi_ch) {
        phi_ch = false;
        for (int p = 0; p < ctx.phi_cnt; p++) {
            SsaPhi *ph = &ctx.phis[p];
            if (ph->dead) continue;
            int uniq = -1;
            bool triv = true;
            for (int a = 0; a < ph->arg_cnt; a++) {
                int v = ssa_resolve_alias_safe(&ctx, ph->arg_vals[a]);
                if (v == ph->dst_reg || v < 0) continue;
                if (uniq < 0) uniq = v;
                else if (uniq != v) { triv = false; break; }
            }
            if (triv && uniq >= 0) {
                ssa_set_alias_safe(&ctx, ph->dst_reg, uniq);
                ph->dead = true;
                phi_ch = true;
            }
        }
    }

    if (fn->reg_count > ctx.alias_cap) {
        ssa_set_alias_safe(&ctx, fn->reg_count - 1, fn->reg_count - 1);
    }
    /* Resolve any aliases inside PHI args + function instructions before out-of-SSA copies */
    rewrite_uses_with_aliases(fn, ctx.alias);

    /* Mark original promotable IR_ALLOCA instructions dead */
    for (size_t bi = 0; bi < nblk; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (!in->dead && in->op == IR_ALLOCA && in->dst >= 0 &&
                in->dst < rc && alloca_to_var[in->dst] >= 0) {
                in->dead = true;
            }
        }
    }

    /* Out-of-SSA destruction: insert edge IR_COPY sequentialized with cycle-breaking temps */
    for (size_t bi = 0; bi < nblk; bi++) {
        int s = (int)bi;
        if (fn->blocks[s].dead || ctx.bb_phi_cnt[s] == 0) continue;
        bool has_live = false;
        for (int pi = 0; pi < ctx.bb_phi_cnt[s]; pi++) {
            if (!ctx.phis[ctx.bb_phis[s][pi]].dead) { has_live = true; break; }
        }
        if (!has_live) continue;

        for (int p_i = 0; p_i < cfg.pred_cnt[s]; p_i++) {
            int pred = cfg.preds[s][p_i];
            int succs[2], sc = opt_blk_succs(&fn->blocks[pred], succs);
            int copy_cnt = 0;
            int *dsts = (int *)nx_alloc((size_t)ctx.bb_phi_cnt[s] * sizeof(int));
            int *srcs = (int *)nx_alloc((size_t)ctx.bb_phi_cnt[s] * sizeof(int));
            Type **tys = (Type **)nx_alloc((size_t)ctx.bb_phi_cnt[s] * sizeof(Type *));

            for (int pi = 0; pi < ctx.bb_phi_cnt[s]; pi++) {
                SsaPhi *ph = &ctx.phis[ctx.bb_phis[s][pi]];
                if (ph->dead) continue;
                int sv = -1;
                for (int a = 0; a < ph->arg_cnt; a++) {
                    if (ph->arg_preds[a] == pred) { sv = ssa_resolve_alias_safe(&ctx, ph->arg_vals[a]); break; }
                }
                if (sv >= 0 && sv != ph->dst_reg) {
                    dsts[copy_cnt] = ph->dst_reg;
                    srcs[copy_cnt] = sv;
                    tys[copy_cnt] = ctx.var_elem_ty[ph->var_idx];
                    copy_cnt++;
                }
            }

            if (copy_cnt > 0) {
                int target_bb = pred;
                if (sc > 1) {
                    target_bb = opt_append_block(fn);
                    IrInst br = {0};
                    br.op = IR_BR; br.dst = -1; br.src1 = -1; br.src2 = -1; br.true_bb = s;
                    opt_blk_push(&fn->blocks[target_bb], br);
                    opt_blk_redirect(&fn->blocks[pred], s, target_bb);
                }

                /* Sequentialize parallel copy (a<-b, b<-a cycles broken via temp reg) */
                bool *done = (bool *)nx_alloc((size_t)copy_cnt * sizeof(bool));
                int rem = copy_cnt;
                while (rem > 0) {
                    int ready = -1;
                    for (int k = 0; k < copy_cnt; k++) {
                        if (done[k]) continue;
                        bool used_as_src = false;
                        for (int m = 0; m < copy_cnt; m++) {
                            if (!done[m] && srcs[m] == dsts[k]) { used_as_src = true; break; }
                        }
                        if (!used_as_src) { ready = k; break; }
                    }
                    if (ready >= 0) {
                        IrInst cp = {0};
                        cp.op = IR_COPY; cp.dst = dsts[ready]; cp.src1 = srcs[ready];
                        cp.src2 = -1; cp.type = tys[ready];
                        opt_blk_insert_before_term(&fn->blocks[target_bb], cp);
                        done[ready] = true;
                        rem--;
                    } else {
                        int cyc = -1;
                        for (int k = 0; k < copy_cnt; k++) if (!done[k]) { cyc = k; break; }
                        int tmp = opt_alloc_reg(fn, tys[cyc]);
                        IrInst sv_cp = {0};
                        sv_cp.op = IR_COPY; sv_cp.dst = tmp; sv_cp.src1 = srcs[cyc];
                        sv_cp.src2 = -1; sv_cp.type = tys[cyc];
                        opt_blk_insert_before_term(&fn->blocks[target_bb], sv_cp);
                        srcs[cyc] = tmp;
                    }
                }
                free(done);
            }
            free(dsts); free(srcs); free(tys);
        }
    }

    for (int v = 0; v < nvars; v++) free(ctx.def_stack[v]);
    free(ctx.def_stack); free(ctx.def_len); free(ctx.def_cap);
    for (int p = 0; p < ctx.phi_cnt; p++) { free(ctx.phis[p].arg_preds); free(ctx.phis[p].arg_vals); }
    free(ctx.phis);
    for (size_t i = 0; i < nblk; i++) { free(ctx.bb_phis[i]); free(ctx.dom_children[i]); }
    free(ctx.bb_phis); free(ctx.bb_phi_cnt); free(ctx.dom_children); free(ctx.dom_ch_cnt);
    free(ctx.alias);
    opt_cfg_free(&cfg);
    free(var_alloca); free(var_elem_ty); free(alloca_to_var);
    return true;
}

/* ---------------- Pass 2: Global Copy Propagation ---------------- */

static bool pass_copy_prop(IrFunc *fn) {
    if (fn->reg_count <= 0) return false;
    int rc = fn->reg_count;
    int *defs = (int *)nx_alloc((size_t)rc * sizeof(int));
    bool *is_param = (bool *)nx_alloc((size_t)rc * sizeof(bool));
    int *alias = (int *)nx_alloc((size_t)rc * sizeof(int));
    for (int r = 0; r < rc; r++) alias[r] = r;
    for (size_t p = 0; p < fn->param_count; p++) {
        if (fn->param_regs[p] >= 0 && fn->param_regs[p] < rc) is_param[fn->param_regs[p]] = true;
    }
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        const IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            const IrInst *in = &blk->insts[ii];
            if (!in->dead && in->dst >= 0 && in->dst < rc) defs[in->dst]++;
        }
    }

    bool changed = false;
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead || in->op != IR_COPY || in->dst < 0 || in->src1 < 0) continue;
            if (defs[in->dst] == 1 && (is_param[in->src1] ? defs[in->src1] == 0 : defs[in->src1] == 1) &&
                ty_equal(fn->reg_types[in->dst], fn->reg_types[in->src1])) {
                int root = opt_resolve_alias(alias, in->src1);
                if (root != in->dst) {
                    alias[in->dst] = root;
                    in->dead = true;
                    changed = true;
                }
            }
        }
    }
    if (changed) rewrite_uses_with_aliases(fn, alias);
    free(defs); free(is_param); free(alias);
    return changed;
}

/* ---------------- Pass 3: Loop-Invariant Code Motion (LICM) ---------------- */

static bool pass_licm(IrFunc *fn) {
    if (fn->block_count < 2 || fn->reg_count <= 0) return false;
    int rc = fn->reg_count;
    int *defs = (int *)nx_alloc((size_t)rc * sizeof(int));
    int *def_blk = (int *)nx_alloc((size_t)rc * sizeof(int));
    bool *is_param = (bool *)nx_alloc((size_t)rc * sizeof(bool));
    for (int r = 0; r < rc; r++) def_blk[r] = -1;
    for (size_t p = 0; p < fn->param_count; p++) {
        if (fn->param_regs[p] >= 0 && fn->param_regs[p] < rc) is_param[fn->param_regs[p]] = true;
    }
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        const IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            const IrInst *in = &blk->insts[ii];
            if (!in->dead && in->dst >= 0 && in->dst < rc) {
                defs[in->dst]++;
                def_blk[in->dst] = (int)bi;
            }
        }
    }

    OptCfg cfg;
    opt_cfg_build(fn, &cfg);
    bool changed = false;

    for (size_t i = 0; i < cfg.rpo_cnt; i++) {
        int hdr = cfg.rpo_list[i];
        if (hdr == 0) continue;

        /* Find backedges pred -> hdr where hdr dominates pred */
        int *tails = NULL;
        int tail_cnt = 0;
        for (int p = 0; p < cfg.pred_cnt[hdr]; p++) {
            int pr = cfg.preds[hdr][p];
            if (opt_dominates(cfg.idom, hdr, pr)) {
                tails = (int *)nx_realloc(tails, (size_t)(tail_cnt + 1) * sizeof(int));
                tails[tail_cnt++] = pr;
            }
        }
        if (tail_cnt == 0) { free(tails); continue; }

        /* Collect natural loop blocks */
        bool *in_loop = (bool *)nx_alloc(fn->block_count * sizeof(bool));
        int *wk = (int *)nx_alloc(fn->block_count * sizeof(int));
        int wkn = 0;
        in_loop[hdr] = true;
        for (int t = 0; t < tail_cnt; t++) {
            if (!in_loop[tails[t]]) { in_loop[tails[t]] = true; wk[wkn++] = tails[t]; }
        }
        for (int wi = 0; wi < wkn; wi++) {
            int cur = wk[wi];
            for (int p = 0; p < cfg.pred_cnt[cur]; p++) {
                int pr = cfg.preds[cur][p];
                if (!in_loop[pr] && cfg.rpo_num[pr] >= 0) {
                    in_loop[pr] = true;
                    wk[wkn++] = pr;
                }
            }
        }
        free(tails);
        free(wk);

        /* Collect outside entries into hdr; resolve or lazily create preheader PH */
        int out_preds = 0, single_out = -1;
        for (int p = 0; p < cfg.pred_cnt[hdr]; p++) {
            if (!in_loop[cfg.preds[hdr][p]]) {
                out_preds++;
                single_out = cfg.preds[hdr][p];
            }
        }
        if (out_preds == 0) { free(in_loop); continue; }

        int preheader = -1;
        bool preheader_created = false;
        if (out_preds == 1) {
            int succs[2], sc = opt_blk_succs(&fn->blocks[single_out], succs);
            if (sc == 1) preheader = single_out;
        }

        /* Hoist invariant instructions inside natural loop into preheader */
        bool loop_ch = true;
        while (loop_ch) {
            loop_ch = false;
            for (size_t bi = 0; bi < cfg.nblk; bi++) {
                if (!in_loop[bi] || fn->blocks[bi].dead) continue;
                IrBlock *blk = &fn->blocks[bi];
                for (size_t ii = 0; ii < blk->count; ii++) {
                    IrInst *in = &blk->insts[ii];
                    if (in->dead || in->dst < 0 || in->dst >= rc) continue;
                    if (defs[in->dst] != 1 || !opt_is_licm_safe(in->op)) continue;

                    bool ok = true;
                    if (in->src1 >= 0 && in->src1 < rc) {
                        if (is_param[in->src1]) {
                            if (defs[in->src1] != 0) ok = false;
                        } else {
                            int d1 = def_blk[in->src1];
                            if (defs[in->src1] != 1 || d1 < 0 || ((size_t)d1 < cfg.nblk && in_loop[d1])) ok = false;
                        }
                    }
                    if (ok && in->src2 >= 0 && in->src2 < rc) {
                        if (is_param[in->src2]) {
                            if (defs[in->src2] != 0) ok = false;
                        } else {
                            int d2 = def_blk[in->src2];
                            if (defs[in->src2] != 1 || d2 < 0 || ((size_t)d2 < cfg.nblk && in_loop[d2])) ok = false;
                        }
                    }
                    if (ok) {
                        if (preheader < 0) {
                            preheader = opt_append_block(fn);
                            preheader_created = true;
                            IrInst br = {0};
                            br.op = IR_BR; br.dst = -1; br.src1 = -1; br.src2 = -1; br.true_bb = hdr;
                            opt_blk_push(&fn->blocks[preheader], br);
                            for (int p = 0; p < cfg.pred_cnt[hdr]; p++) {
                                int pr = cfg.preds[hdr][p];
                                if (!in_loop[pr]) opt_blk_redirect(&fn->blocks[pr], hdr, preheader);
                            }
                        }
                        IrInst hoisted = *in;
                        in->dead = true;
                        opt_blk_insert_before_term(&fn->blocks[preheader], hoisted);
                        def_blk[hoisted.dst] = preheader;
                        loop_ch = true;
                        changed = true;
                    }
                }
            }
        }
        free(in_loop);
        if (preheader_created) break; /* Rebuild CFG on next outer pass if preheader was added */
    }

    opt_cfg_free(&cfg);
    free(defs); free(def_blk); free(is_param);
    return changed;
}

/* ---------------- Pass 4: Devirtualization & Small-Function Inlining ---------------- */

static int opt_find_func_idx(const IrModule *im, const char *name) {
    if (!name) return -1;
    for (size_t i = 0; i < im->func_count; i++) {
        if (strcmp(im->funcs[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static bool pass_devirt_func(const IrModule *im, IrFunc *fn) {
    if (fn->reg_count <= 0) return false;
    int rc = fn->reg_count;
    int *defs = (int *)nx_alloc((size_t)rc * sizeof(int));
    const char **fn_addr = (const char **)nx_alloc((size_t)rc * sizeof(char *));
    bool *is_dyn_alloca = (bool *)nx_alloc((size_t)rc * sizeof(bool));
    const char **vtbl_for_alloca = (const char **)nx_alloc((size_t)rc * sizeof(char *));
    const char **vtbl_for_fieldptr = (const char **)nx_alloc((size_t)rc * sizeof(char *));
    const char **vtbl_for_struct_reg = (const char **)nx_alloc((size_t)rc * sizeof(char *));

    for (size_t bi = 0; bi < fn->block_count; bi++) {
        const IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            const IrInst *in = &blk->insts[ii];
            if (in->dead || in->dst < 0 || in->dst >= rc) continue;
            defs[in->dst]++;
            if (in->op == IR_FN_ADDR && in->callee) fn_addr[in->dst] = in->callee;
            else if (in->op == IR_ALLOCA && in->type && in->type->is_dyn) is_dyn_alloca[in->dst] = true;
        }
    }

    /* Track constant vtable pointer stores through single-defdyn fat-pointer structs */
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        const IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            const IrInst *in = &blk->insts[ii];
            if (in->dead) continue;
            if (in->op == IR_CAST && in->dst >= 0 && in->src1 >= 0 && defs[in->dst] == 1 &&
                defs[in->src1] == 1 && fn_addr[in->src1]) {
                fn_addr[in->dst] = fn_addr[in->src1];
            } else if (in->op == IR_FIELD_PTR && in->dst >= 0 && in->src1 >= 0 &&
                       in->imm_int == 1 && defs[in->dst] == 1 && is_dyn_alloca[in->src1]) {
                vtbl_for_fieldptr[in->dst] = "__dyn_slot1";
            } else if (in->op == IR_STORE && in->src1 >= 0 && in->src2 >= 0) {
                if (vtbl_for_fieldptr[in->src1] && defs[in->src2] == 1 && fn_addr[in->src2]) {
                    /* Match the owner alloca from the same block's FIELD_PTR */
                    for (size_t k = ii; k > 0; k--) {
                        const IrInst *fp = &blk->insts[k - 1];
                        if (!fp->dead && fp->op == IR_FIELD_PTR && fp->dst == in->src1 && fp->src1 >= 0) {
                            int slot = fp->src1;
                            if (!vtbl_for_alloca[slot]) vtbl_for_alloca[slot] = fn_addr[in->src2];
                            else if (strcmp(vtbl_for_alloca[slot], fn_addr[in->src2]) != 0) vtbl_for_alloca[slot] = "__ambig";
                            break;
                        }
                    }
                }
            } else if (in->op == IR_LOAD && in->dst >= 0 && in->src1 >= 0 && defs[in->dst] == 1) {
                if (vtbl_for_alloca[in->src1] && strcmp(vtbl_for_alloca[in->src1], "__ambig") != 0) {
                    vtbl_for_struct_reg[in->dst] = vtbl_for_alloca[in->src1];
                } else if (vtbl_for_fieldptr[in->src1]) {
                    for (size_t k = ii; k > 0; k--) {
                        const IrInst *fp = &blk->insts[k - 1];
                        if (!fp->dead && fp->op == IR_FIELD_PTR && fp->dst == in->src1 &&
                            fp->src1 >= 0 && vtbl_for_alloca[fp->src1] &&
                            strcmp(vtbl_for_alloca[fp->src1], "__ambig") != 0) {
                            fn_addr[in->dst] = vtbl_for_alloca[fp->src1];
                            break;
                        }
                    }
                }
            }
        }
    }

    bool changed = false;
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead) continue;
            if (in->op == IR_CALL_INDIRECT && in->src1 >= 0 && defs[in->src1] == 1 && fn_addr[in->src1]) {
                if (opt_find_func_idx(im, fn_addr[in->src1]) >= 0) {
                    in->op = IR_CALL;
                    in->callee = nx_strdup(fn_addr[in->src1]);
                    in->src1 = -1;
                    changed = true;
                }
            }
        }
    }

    free(defs); free(fn_addr); free(is_dyn_alloca);
    free(vtbl_for_alloca); free(vtbl_for_fieldptr); free(vtbl_for_struct_reg);
    (void)vtbl_for_struct_reg;
    return changed;
}

static size_t opt_func_live_count(const IrFunc *fn, size_t *out_blocks) {
    size_t ni = 0, nb = 0;
    for (size_t b = 0; b < fn->block_count; b++) {
        if (fn->blocks[b].dead) continue;
        nb++;
        for (size_t i = 0; i < fn->blocks[b].count; i++) {
            if (!fn->blocks[b].insts[i].dead) ni++;
        }
    }
    if (out_blocks) *out_blocks = nb;
    return ni;
}

static bool opt_func_self_recursive(const IrFunc *fn) {
    for (size_t b = 0; b < fn->block_count; b++) {
        if (fn->blocks[b].dead) continue;
        for (size_t i = 0; i < fn->blocks[b].count; i++) {
            const IrInst *in = &fn->blocks[b].insts[i];
            if (!in->dead && (in->op == IR_CALL || in->op == IR_FN_ADDR) &&
                in->callee && strcmp(in->callee, fn->name) == 0) {
                return true;
            }
        }
    }
    return false;
}

static bool pass_inline_module(IrModule *im) {
    bool changed = false;
    int total_inlines = 0;

    for (size_t fi = 0; fi < im->func_count && total_inlines < 80; fi++) {
        IrFunc *caller = &im->funcs[fi];
        if (caller->is_extern || caller->block_count == 0) continue;

        bool caller_changed = true;
        while (caller_changed && total_inlines < 80) {
            caller_changed = false;
            size_t caller_insts = opt_func_live_count(caller, NULL);
            if (caller_insts > 1600 || caller->reg_count > 4096) break;

            for (size_t bi = 0; bi < caller->block_count && !caller_changed; bi++) {
                IrBlock *blk = &caller->blocks[bi];
                if (blk->dead) continue;
                for (size_t ii = 0; ii < blk->count; ii++) {
                    IrInst *cin = &blk->insts[ii];
                    if (cin->dead || cin->op != IR_CALL || !cin->callee) continue;
                    int ci = opt_find_func_idx(im, cin->callee);
                    if (ci < 0 || (size_t)ci == fi) continue;
                    const IrFunc *callee = &im->funcs[ci];
                    if (callee->is_extern || callee->is_variadic || callee->block_count == 0) continue;
                    if (strcmp(callee->name, "main") == 0) continue;
                    if (cin->arg_count != callee->param_count) continue;
                    size_t cb_cnt = 0;
                    size_t ci_cnt = opt_func_live_count(callee, &cb_cnt);
                    if (ci_cnt > 48 || cb_cnt > 6 || opt_func_self_recursive(callee)) continue;

                    /* Snapshot call site & inline callee into caller */
                    int call_dst = cin->dst;
                    Type *call_ret_ty = cin->type;
                    int *call_args = cin->arg_count ? (int *)nx_alloc(cin->arg_count * sizeof(int)) : NULL;
                    if (cin->arg_count) memcpy(call_args, cin->call_args, cin->arg_count * sizeof(int));
                    size_t call_argc = cin->arg_count;

                    int *rmap = callee->reg_count ? (int *)nx_alloc((size_t)callee->reg_count * sizeof(int)) : NULL;
                    for (int r = 0; r < callee->reg_count; r++) rmap[r] = -1;
                    for (size_t p = 0; p < callee->param_count && p < call_argc; p++) {
                        int pr = callee->param_regs[p];
                        if (pr >= 0 && pr < callee->reg_count) {
                            rmap[pr] = opt_alloc_reg(caller, callee->reg_types[pr]);
                        }
                    }
                    for (int r = 0; r < callee->reg_count; r++) {
                        if (rmap[r] < 0) rmap[r] = opt_alloc_reg(caller, callee->reg_types[r]);
                    }

                    int ret_bb = opt_append_block(caller);
                    int bb_base = (int)caller->block_count;
                    for (size_t k = 0; k < callee->block_count; k++) {
                        (void)opt_append_block(caller);
                    }
                    /* Refresh blk pointer after block_count growth */
                    blk = &caller->blocks[bi];
                    for (size_t t = ii + 1; t < blk->count; t++) {
                        opt_blk_push(&caller->blocks[ret_bb], blk->insts[t]);
                    }
                    blk->count = ii;
                    for (size_t p = 0; p < callee->param_count && p < call_argc; p++) {
                        int pr = callee->param_regs[p];
                        if (pr >= 0 && rmap[pr] != call_args[p]) {
                            IrInst pcp = {0};
                            pcp.op = IR_COPY; pcp.dst = rmap[pr]; pcp.src1 = call_args[p];
                            pcp.src2 = -1; pcp.type = callee->reg_types[pr];
                            opt_blk_push(blk, pcp);
                        }
                    }
                    IrInst j_entry = {0};
                    j_entry.op = IR_BR; j_entry.dst = -1; j_entry.src1 = -1; j_entry.src2 = -1;
                    j_entry.true_bb = bb_base;
                    opt_blk_push(blk, j_entry);

                    for (size_t kb = 0; kb < callee->block_count; kb++) {
                        const IrBlock *src_blk = &callee->blocks[kb];
                        IrBlock *dst_blk = &caller->blocks[bb_base + (int)kb];
                        dst_blk->dead = src_blk->dead;
                        if (src_blk->dead) continue;
                        for (size_t ki = 0; ki < src_blk->count; ki++) {
                            IrInst ni = src_blk->insts[ki];
                            if (ni.dead) continue;
                            if (ni.dst >= 0) ni.dst = rmap[ni.dst];
                            if (ni.src1 >= 0) ni.src1 = rmap[ni.src1];
                            if (ni.src2 >= 0) ni.src2 = rmap[ni.src2];
                            if (ni.callee) ni.callee = nx_strdup(ni.callee);
                            if (ni.arg_count > 0 && ni.call_args) {
                                int *na = (int *)nx_alloc(ni.arg_count * sizeof(int));
                                for (size_t a = 0; a < ni.arg_count; a++) {
                                    na[a] = (ni.call_args[a] >= 0) ? rmap[ni.call_args[a]] : -1;
                                }
                                ni.call_args = na;
                            }
                            if (ni.op == IR_ALLOCA) {
                                /* Hoist callee allocas cleanly to caller entry bb0 */
                                opt_blk_insert_before_term(&caller->blocks[0], ni);
                                continue;
                            }
                            if (ni.op == IR_RET) {
                                if (call_dst >= 0) {
                                    if (ni.src1 >= 0) {
                                        IrInst rcp = {0};
                                        rcp.op = IR_COPY; rcp.dst = call_dst; rcp.src1 = ni.src1;
                                        rcp.src2 = -1; rcp.type = call_ret_ty; rcp.line = ni.line;
                                        opt_blk_push(dst_blk, rcp);
                                    } else {
                                        int zreg = ssa_make_zero_const(caller, call_ret_ty);
                                        IrInst rcp = {0};
                                        rcp.op = IR_COPY; rcp.dst = call_dst; rcp.src1 = zreg;
                                        rcp.src2 = -1; rcp.type = call_ret_ty; rcp.line = ni.line;
                                        opt_blk_push(dst_blk, rcp);
                                    }
                                }
                                IrInst rb = {0};
                                rb.op = IR_BR; rb.dst = -1; rb.src1 = -1; rb.src2 = -1;
                                rb.true_bb = ret_bb; rb.line = ni.line;
                                opt_blk_push(dst_blk, rb);
                                continue;
                            }
                            if (ni.op == IR_BR) {
                                if (ni.true_bb >= 0) ni.true_bb += bb_base;
                            } else if (ni.op == IR_CONDBR) {
                                if (ni.true_bb >= 0) ni.true_bb += bb_base;
                                if (ni.false_bb >= 0) ni.false_bb += bb_base;
                            }
                            opt_blk_push(dst_blk, ni);
                        }
                    }

                    free(rmap);
                    free(call_args);
                    caller_changed = true;
                    changed = true;
                    total_inlines++;
                    break;
                }
            }
        }
    }
    return changed;
}

/* ---------------- Original Intra-Block & Peephole Passes ---------------- */

static bool pass_strength_reduce(IrFunc *fn) {
    if (fn->reg_count <= 0) return false;
    int orig_regs = fn->reg_count;
    OptConst *cv = (OptConst *)nx_alloc((size_t)orig_regs * sizeof(OptConst));
    int *defs = (int *)nx_alloc((size_t)orig_regs * sizeof(int));

    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead || in->dst < 0 || in->dst >= orig_regs) continue;
            defs[in->dst]++;
            if (in->op == IR_CONST_INT) cv[in->dst] = (OptConst){ OCK_INT, in->imm_int, false };
        }
    }

    bool changed = false;
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead || blk->count == 0) continue;

        bool block_has_sr = false;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead || !in->type || !ty_is_int(in->type)) continue;
            if (in->op == IR_MUL && in->src1 >= 0 && in->src2 >= 0 && in->src1 < orig_regs && in->src2 < orig_regs) {
                int mb = opt_type_bits(in->type);
                if ((defs[in->src2] == 1 && cv[in->src2].kind == OCK_INT && opt_pow2_shift(cv[in->src2].iv, mb) >= 2) ||
                    (defs[in->src1] == 1 && cv[in->src1].kind == OCK_INT && opt_pow2_shift(cv[in->src1].iv, mb) >= 2)) {
                    block_has_sr = true; break;
                }
            } else if ((in->op == IR_DIV || in->op == IR_MOD) && ty_is_unsigned(in->type) &&
                       in->src2 >= 0 && in->src2 < orig_regs && defs[in->src2] == 1 && cv[in->src2].kind == OCK_INT &&
                       opt_pow2_shift(cv[in->src2].iv, opt_type_bits(in->type)) >= 1) {
                block_has_sr = true; break;
            }
        }
        if (!block_has_sr) continue;

        size_t ncap = blk->count + 16;
        IrInst *ninsts = (IrInst *)nx_alloc(ncap * sizeof(IrInst));
        size_t ncnt = 0;

        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst in = blk->insts[ii];
            if (ncnt + 4 >= ncap) {
                ncap *= 2;
                ninsts = (IrInst *)nx_realloc(ninsts, ncap * sizeof(IrInst));
            }
            if (!in.dead && in.type && ty_is_int(in.type)) {
                int mb = opt_type_bits(in.type);
                if (in.op == IR_MUL && in.src1 >= 0 && in.src2 >= 0 && in.src1 < orig_regs && in.src2 < orig_regs) {
                    int sh = -1;
                    int base_reg = -1;
                    if (defs[in.src2] == 1 && cv[in.src2].kind == OCK_INT) {
                        sh = opt_pow2_shift(cv[in.src2].iv, mb);
                        base_reg = in.src1;
                    } else if (defs[in.src1] == 1 && cv[in.src1].kind == OCK_INT) {
                        sh = opt_pow2_shift(cv[in.src1].iv, mb);
                        base_reg = in.src2;
                    }
                    if (sh >= 2) {
                        int sh_reg = opt_alloc_reg(fn, in.type);
                        IrInst ci = {0};
                        ci.op = IR_CONST_INT; ci.dst = sh_reg; ci.type = in.type;
                        ci.src1 = -1; ci.src2 = -1; ci.imm_int = (int64_t)sh;
                        ninsts[ncnt++] = ci;
                        in.op = IR_SHL;
                        in.src1 = base_reg;
                        in.src2 = sh_reg;
                        changed = true;
                    }
                } else if (in.op == IR_DIV && ty_is_unsigned(in.type) &&
                           in.src2 >= 0 && in.src2 < orig_regs && defs[in.src2] == 1 && cv[in.src2].kind == OCK_INT) {
                    int sh = opt_pow2_shift(cv[in.src2].iv, mb);
                    if (sh >= 1) {
                        int sh_reg = opt_alloc_reg(fn, in.type);
                        IrInst ci = {0};
                        ci.op = IR_CONST_INT; ci.dst = sh_reg; ci.type = in.type;
                        ci.src1 = -1; ci.src2 = -1; ci.imm_int = (int64_t)sh;
                        ninsts[ncnt++] = ci;
                        in.op = IR_SHR;
                        in.src2 = sh_reg;
                        changed = true;
                    }
                } else if (in.op == IR_MOD && ty_is_unsigned(in.type) &&
                           in.src2 >= 0 && in.src2 < orig_regs && defs[in.src2] == 1 && cv[in.src2].kind == OCK_INT) {
                    int sh = opt_pow2_shift(cv[in.src2].iv, mb);
                    if (sh >= 1) {
                        int mask_reg = opt_alloc_reg(fn, in.type);
                        IrInst ci = {0};
                        ci.op = IR_CONST_INT; ci.dst = mask_reg; ci.type = in.type;
                        ci.src1 = -1; ci.src2 = -1; ci.imm_int = cv[in.src2].iv - 1;
                        ninsts[ncnt++] = ci;
                        in.op = IR_BIT_AND;
                        in.src2 = mask_reg;
                        changed = true;
                    }
                }
            }
            ninsts[ncnt++] = in;
        }
        free(blk->insts);
        blk->insts = ninsts;
        blk->count = ncnt;
        blk->cap = ncap;
    }

    free(cv);
    free(defs);
    return changed;
}

static bool pass_algebraic_and_cse(IrFunc *fn) {
    if (fn->reg_count <= 0) return false;
    int rc = fn->reg_count;
    OptConst *cv = (OptConst *)nx_alloc((size_t)rc * sizeof(OptConst));
    int *defs = (int *)nx_alloc((size_t)rc * sizeof(int));
    int *alias = (int *)nx_alloc((size_t)rc * sizeof(int));
    for (int r = 0; r < rc; r++) alias[r] = r;

    for (size_t p = 0; p < fn->param_count; p++) {
        int pr = fn->param_regs[p];
        if (pr >= 0 && pr < rc) defs[pr]++;
    }
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead || in->dst < 0) continue;
            defs[in->dst]++;
            if (in->op == IR_CONST_INT) cv[in->dst] = (OptConst){ OCK_INT, in->imm_int, false };
            else if (in->op == IR_CONST_BOOL) cv[in->dst] = (OptConst){ OCK_BOOL, 0, in->imm_bool };
        }
    }

    bool changed = false;
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;

        CseEntry *cse = blk->count ? (CseEntry *)nx_alloc(blk->count * sizeof(CseEntry)) : NULL;
        size_t cse_cnt = 0;

        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead) continue;

            if (in->src1 >= 0) {
                int nr = opt_resolve_alias(alias, in->src1);
                if (nr != in->src1) { in->src1 = nr; changed = true; }
            }
            if (in->src2 >= 0) {
                int nr = opt_resolve_alias(alias, in->src2);
                if (nr != in->src2) { in->src2 = nr; changed = true; }
            }
            if (in->op == IR_CALL || in->op == IR_CALL_INDIRECT) {
                for (size_t a = 0; a < in->arg_count; a++) {
                    if (in->call_args[a] >= 0) {
                        int nr = opt_resolve_alias(alias, in->call_args[a]);
                        if (nr != in->call_args[a]) { in->call_args[a] = nr; changed = true; }
                    }
                }
            }

            if (in->op == IR_BOUNDS_CHECK && in->src1 >= 0 && in->src2 >= 0 &&
                defs[in->src1] == 1 && defs[in->src2] == 1 &&
                cv[in->src1].kind == OCK_INT && cv[in->src2].kind == OCK_INT) {
                if ((uint64_t)cv[in->src1].iv < (uint64_t)cv[in->src2].iv) {
                    in->dead = true;
                    changed = true;
                }
                continue;
            }

            if (in->op == IR_CONDBR && in->true_bb == in->false_bb) {
                in->op = IR_BR;
                in->src1 = -1;
                in->false_bb = -1;
                changed = true;
                continue;
            }

            if (in->op == IR_CAST && in->dst >= 0 && in->src1 >= 0 && defs[in->dst] == 1 &&
                defs[in->src1] <= 1 && ty_equal(fn->reg_types[in->dst], fn->reg_types[in->src1])) {
                alias[in->dst] = in->src1;
                in->dead = true;
                changed = true;
                continue;
            }

            if (in->dst >= 0 && defs[in->dst] == 1 && in->src1 >= 0 && in->src2 >= 0 &&
                in->type && ty_is_int(in->type)) {
                bool lconst = (defs[in->src1] == 1 && cv[in->src1].kind == OCK_INT);
                bool rconst = (defs[in->src2] == 1 && cv[in->src2].kind == OCK_INT);
                int64_t lv = lconst ? cv[in->src1].iv : 0;
                int64_t rv = rconst ? cv[in->src2].iv : 0;

                if (in->op == IR_ADD && rconst && rv == 0 && defs[in->src1] <= 1) { alias[in->dst] = in->src1; in->dead = true; changed = true; continue; }
                if (in->op == IR_ADD && lconst && lv == 0 && defs[in->src2] <= 1) { alias[in->dst] = in->src2; in->dead = true; changed = true; continue; }
                if (in->op == IR_SUB && rconst && rv == 0 && defs[in->src1] <= 1) { alias[in->dst] = in->src1; in->dead = true; changed = true; continue; }
                if (in->op == IR_SUB && in->src1 == in->src2) {
                    in->op = IR_CONST_INT; in->src1 = -1; in->src2 = -1; in->imm_int = 0;
                    cv[in->dst] = (OptConst){ OCK_INT, 0, false };
                    changed = true; continue;
                }
                if (in->op == IR_MUL && rconst && rv == 1 && defs[in->src1] <= 1) { alias[in->dst] = in->src1; in->dead = true; changed = true; continue; }
                if (in->op == IR_MUL && lconst && lv == 1 && defs[in->src2] <= 1) { alias[in->dst] = in->src2; in->dead = true; changed = true; continue; }
                if (in->op == IR_MUL && ((rconst && rv == 0) || (lconst && lv == 0))) {
                    in->op = IR_CONST_INT; in->src1 = -1; in->src2 = -1; in->imm_int = 0;
                    cv[in->dst] = (OptConst){ OCK_INT, 0, false };
                    changed = true; continue;
                }
                if (in->op == IR_DIV && rconst && rv == 1 && defs[in->src1] <= 1) { alias[in->dst] = in->src1; in->dead = true; changed = true; continue; }
                if (in->op == IR_BIT_AND && in->src1 == in->src2 && defs[in->src1] <= 1) { alias[in->dst] = in->src1; in->dead = true; changed = true; continue; }
                if (in->op == IR_BIT_AND && ((rconst && rv == 0) || (lconst && lv == 0))) {
                    in->op = IR_CONST_INT; in->src1 = -1; in->src2 = -1; in->imm_int = 0;
                    cv[in->dst] = (OptConst){ OCK_INT, 0, false };
                    changed = true; continue;
                }
                if (in->op == IR_BIT_OR && in->src1 == in->src2 && defs[in->src1] <= 1) { alias[in->dst] = in->src1; in->dead = true; changed = true; continue; }
                if (in->op == IR_BIT_OR && rconst && rv == 0 && defs[in->src1] <= 1) { alias[in->dst] = in->src1; in->dead = true; changed = true; continue; }
                if (in->op == IR_BIT_OR && lconst && lv == 0 && defs[in->src2] <= 1) { alias[in->dst] = in->src2; in->dead = true; changed = true; continue; }
                if (in->op == IR_BIT_XOR && rconst && rv == 0 && defs[in->src1] <= 1) { alias[in->dst] = in->src1; in->dead = true; changed = true; continue; }
                if (in->op == IR_BIT_XOR && lconst && lv == 0 && defs[in->src2] <= 1) { alias[in->dst] = in->src2; in->dead = true; changed = true; continue; }
                if (in->op == IR_BIT_XOR && in->src1 == in->src2) {
                    in->op = IR_CONST_INT; in->src1 = -1; in->src2 = -1; in->imm_int = 0;
                    cv[in->dst] = (OptConst){ OCK_INT, 0, false };
                    changed = true; continue;
                }
                if ((in->op == IR_SHL || in->op == IR_SHR) && rconst && rv == 0 && defs[in->src1] <= 1) {
                    alias[in->dst] = in->src1; in->dead = true; changed = true; continue;
                }
            }

            if (in->dst >= 0 && defs[in->dst] == 1 && opt_is_cse_eligible(in->op) &&
                (in->src1 < 0 || defs[in->src1] <= 1) && (in->src2 < 0 || defs[in->src2] <= 1)) {
                int s1 = in->src1, s2 = in->src2;
                if (opt_is_commutative(in->op) && s2 < s1) { int t = s1; s1 = s2; s2 = t; }
                int64_t imm = (in->op == IR_FIELD_PTR) ? in->imm_int : 0;
                int hit = -1;
                for (size_t k = 0; k < cse_cnt; k++) {
                    if (cse[k].op == in->op && cse[k].src1 == s1 && cse[k].src2 == s2 &&
                        cse[k].imm_int == imm && ty_equal(cse[k].type, in->type)) {
                        hit = cse[k].dst;
                        break;
                    }
                }
                if (hit >= 0) {
                    alias[in->dst] = hit;
                    in->dead = true;
                    changed = true;
                } else {
                    cse[cse_cnt++] = (CseEntry){ in->op, in->type, s1, s2, imm, in->dst };
                }
            }
        }
        free(cse);
    }

    if (changed) rewrite_uses_with_aliases(fn, alias);
    free(cv);
    free(defs);
    free(alias);
    return changed;
}

static bool pass_mem_forward_and_dse(IrFunc *fn) {
    if (fn->reg_count <= 0) return false;
    int rc = fn->reg_count;

    bool *is_alloca = (bool *)nx_alloc((size_t)rc * sizeof(bool));
    bool *escaped   = (bool *)nx_alloc((size_t)rc * sizeof(bool));
    int  *alias     = (int *)nx_alloc((size_t)rc * sizeof(int));
    int  *defs      = (int *)nx_alloc((size_t)rc * sizeof(int));
    for (int r = 0; r < rc; r++) alias[r] = r;
    for (size_t p = 0; p < fn->param_count; p++) {
        int pr = fn->param_regs[p];
        if (pr >= 0 && pr < rc) defs[pr]++;
    }

    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead) continue;
            if (in->dst >= 0 && in->dst < rc) defs[in->dst]++;
            if (in->op == IR_ALLOCA && in->dst >= 0) is_alloca[in->dst] = true;
        }
    }

    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead) continue;
            if (in->op == IR_LOAD || in->op == IR_STORE || in->op == IR_ZERO) {
                if (in->src2 >= 0 && in->src2 < rc && is_alloca[in->src2]) escaped[in->src2] = true;
            } else {
                if (in->src1 >= 0 && in->src1 < rc && is_alloca[in->src1]) escaped[in->src1] = true;
                if (in->src2 >= 0 && in->src2 < rc && is_alloca[in->src2]) escaped[in->src2] = true;
            }
            if (in->op == IR_CALL || in->op == IR_CALL_INDIRECT) {
                for (size_t a = 0; a < in->arg_count; a++) {
                    int ar = in->call_args[a];
                    if (ar >= 0 && ar < rc && is_alloca[ar]) escaped[ar] = true;
                }
            }
        }
    }

    int *known_val = (int *)nx_alloc((size_t)rc * sizeof(int));
    int *last_store = (int *)nx_alloc((size_t)rc * sizeof(int));
    bool changed = false;

    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (int r = 0; r < rc; r++) { known_val[r] = -1; last_store[r] = -1; }

        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead) continue;

            if (in->src1 >= 0) {
                int nr = opt_resolve_alias(alias, in->src1);
                if (nr != in->src1) { in->src1 = nr; changed = true; }
            }
            if (in->src2 >= 0) {
                int nr = opt_resolve_alias(alias, in->src2);
                if (nr != in->src2) { in->src2 = nr; changed = true; }
            }
            if (in->op == IR_CALL || in->op == IR_CALL_INDIRECT) {
                for (size_t a = 0; a < in->arg_count; a++) {
                    if (in->call_args[a] >= 0) {
                        int nr = opt_resolve_alias(alias, in->call_args[a]);
                        if (nr != in->call_args[a]) { in->call_args[a] = nr; changed = true; }
                    }
                }
            }

            if (in->op == IR_STORE && in->src1 >= 0 && is_alloca[in->src1] && !escaped[in->src1]) {
                int slot = in->src1;
                if (last_store[slot] >= 0) {
                    blk->insts[last_store[slot]].dead = true;
                    changed = true;
                }
                known_val[slot] = in->src2;
                last_store[slot] = (int)ii;
            } else if (in->op == IR_ZERO && in->src1 >= 0 && is_alloca[in->src1] && !escaped[in->src1]) {
                int slot = in->src1;
                if (last_store[slot] >= 0) {
                    blk->insts[last_store[slot]].dead = true;
                    changed = true;
                }
                known_val[slot] = -1;
                last_store[slot] = -1;
            } else if (in->op == IR_LOAD && in->dst >= 0 && in->src1 >= 0 &&
                       is_alloca[in->src1] && !escaped[in->src1]) {
                int slot = in->src1;
                if (known_val[slot] >= 0 && known_val[slot] < rc && defs[in->dst] == 1 &&
                    defs[known_val[slot]] <= 1 &&
                    ty_equal(fn->reg_types[in->dst], fn->reg_types[known_val[slot]])) {
                    alias[in->dst] = known_val[slot];
                    in->dead = true;
                    changed = true;
                } else {
                    last_store[slot] = -1;
                    known_val[slot] = in->dst;
                }
            }
        }
    }

    if (changed) rewrite_uses_with_aliases(fn, alias);

    int *load_cnt = (int *)nx_alloc((size_t)rc * sizeof(int));
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (!in->dead && in->op == IR_LOAD && in->src1 >= 0 && is_alloca[in->src1]) {
                load_cnt[in->src1]++;
            }
        }
    }
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead) continue;
            if (in->op == IR_ALLOCA && in->dst >= 0 && !escaped[in->dst] && load_cnt[in->dst] == 0) {
                in->dead = true; changed = true;
            } else if ((in->op == IR_STORE || in->op == IR_ZERO) && in->src1 >= 0 &&
                       is_alloca[in->src1] && !escaped[in->src1] && load_cnt[in->src1] == 0) {
                in->dead = true; changed = true;
            }
        }
    }

    free(load_cnt); free(known_val); free(last_store);
    free(is_alloca); free(escaped); free(alias); free(defs);
    return changed;
}

static int find_trampoline_target(const IrFunc *fn, int bb_id) {
    if (bb_id <= 0 || (size_t)bb_id >= fn->block_count) return -1;
    const IrBlock *blk = &fn->blocks[bb_id];
    if (blk->dead) return -1;
    int live_cnt = 0;
    int target = -1;
    for (size_t i = 0; i < blk->count; i++) {
        if (blk->insts[i].dead) continue;
        live_cnt++;
        if (live_cnt > 1) return -1;
        if (blk->insts[i].op == IR_BR) target = blk->insts[i].true_bb;
        else return -1;
    }
    return (live_cnt == 1 && target != bb_id) ? target : -1;
}

static bool pass_jump_thread(IrFunc *fn) {
    bool changed = false;
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead) continue;
            if (in->op == IR_BR) {
                int nt = find_trampoline_target(fn, in->true_bb);
                if (nt >= 0 && nt != in->true_bb) { in->true_bb = nt; changed = true; }
            } else if (in->op == IR_CONDBR) {
                int nt = find_trampoline_target(fn, in->true_bb);
                if (nt >= 0 && nt != in->true_bb) { in->true_bb = nt; changed = true; }
                int nf = find_trampoline_target(fn, in->false_bb);
                if (nf >= 0 && nf != in->false_bb) { in->false_bb = nf; changed = true; }
            }
        }
    }
    return changed;
}

static bool pass_dce_and_prune(IrFunc *fn) {
    if (fn->block_count == 0) return false;
    bool changed = false;

    bool *reach = (bool *)nx_alloc(fn->block_count * sizeof(bool));
    int *stack = (int *)nx_alloc(fn->block_count * sizeof(int));
    size_t sp = 0;
    reach[0] = true;
    stack[sp++] = 0;

    while (sp > 0) {
        int id = stack[--sp];
        IrBlock *blk = &fn->blocks[id];
        for (size_t i = blk->count; i > 0; i--) {
            IrInst *in = &blk->insts[i - 1];
            if (in->dead) continue;
            if (in->op == IR_BR) {
                if (in->true_bb >= 0 && !reach[in->true_bb]) { reach[in->true_bb] = true; stack[sp++] = in->true_bb; }
            } else if (in->op == IR_CONDBR) {
                if (in->true_bb >= 0 && !reach[in->true_bb]) { reach[in->true_bb] = true; stack[sp++] = in->true_bb; }
                if (in->false_bb >= 0 && !reach[in->false_bb]) { reach[in->false_bb] = true; stack[sp++] = in->false_bb; }
            }
            break;
        }
    }
    for (size_t i = 0; i < fn->block_count; i++) {
        if (!reach[i] && !fn->blocks[i].dead) { fn->blocks[i].dead = true; changed = true; }
    }
    free(reach);
    free(stack);

    if (fn->reg_count > 0) {
        int *uses = (int *)nx_alloc((size_t)fn->reg_count * sizeof(int));
        for (size_t bi = 0; bi < fn->block_count; bi++) {
            IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            for (size_t ii = 0; ii < blk->count; ii++) {
                IrInst *in = &blk->insts[ii];
                if (in->dead) continue;
                if (in->src1 >= 0) uses[in->src1]++;
                if (in->src2 >= 0) uses[in->src2]++;
                if (in->op == IR_CALL || in->op == IR_CALL_INDIRECT) {
                    for (size_t a = 0; a < in->arg_count; a++) {
                        if (in->call_args[a] >= 0) uses[in->call_args[a]]++;
                    }
                }
            }
        }
        for (size_t bi = 0; bi < fn->block_count; bi++) {
            IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            for (size_t ii = 0; ii < blk->count; ii++) {
                IrInst *in = &blk->insts[ii];
                if (!in->dead && in->dst >= 0 && uses[in->dst] == 0 && opt_is_pure(in->op)) {
                    in->dead = true;
                    changed = true;
                }
            }
        }
        free(uses);
    }
    return changed;
}

void nx_ir_optimize_advanced(IrModule *im) {
    if (!im) return;
    /* Phase 1: SSA mem2reg, devirtualization, inlining, copy prop, LICM & algebraic cleanup */
    for (int outer = 0; outer < 3; outer++) {
        bool any = false;
        for (size_t i = 0; i < im->func_count; i++) {
            IrFunc *fn = &im->funcs[i];
            if (fn->is_extern || fn->block_count == 0) continue;
            if (pass_ssa_mem2reg(fn)) any = true;
            if (pass_devirt_func(im, fn)) any = true;
            for (int iter = 0; iter < 8; iter++) {
                bool c0 = pass_copy_prop(fn);
                bool c1 = pass_mem_forward_and_dse(fn);
                bool c2 = pass_algebraic_and_cse(fn);
                bool c3 = pass_strength_reduce(fn);
                bool c4 = pass_jump_thread(fn);
                bool c5 = pass_dce_and_prune(fn);
                if (!c0 && !c1 && !c2 && !c3 && !c4 && !c5) break;
                any = true;
            }
        }
        nx_ir_optimize(im);
        for (size_t i = 0; i < im->func_count; i++) {
            IrFunc *fn = &im->funcs[i];
            if (fn->is_extern || fn->block_count == 0) continue;
            if (pass_licm(fn)) any = true;
        }
        if (pass_inline_module(im)) any = true;
        if (!any) break;
    }

    for (size_t i = 0; i < im->func_count; i++) {
        IrFunc *fn = &im->funcs[i];
        if (fn->is_extern || fn->block_count == 0) continue;
        (void)pass_ssa_mem2reg(fn);
        (void)pass_devirt_func(im, fn);
        for (int iter = 0; iter < 8; iter++) {
            bool c0 = pass_copy_prop(fn);
            bool c1 = pass_mem_forward_and_dse(fn);
            bool c2 = pass_algebraic_and_cse(fn);
            bool c3 = pass_strength_reduce(fn);
            bool c4 = pass_jump_thread(fn);
            bool c5 = pass_dce_and_prune(fn);
            if (!c0 && !c1 && !c2 && !c3 && !c4 && !c5) break;
        }
    }
    nx_ir_optimize(im);
}

void nx_ir_prune_dead_functions(IrModule *im) {
    if (!im || im->func_count == 0) return;
    int main_idx = opt_find_func_idx(im, "main");
    if (main_idx < 0) return;

    bool *live = (bool *)nx_alloc(im->func_count * sizeof(bool));
    int *work = (int *)nx_alloc(im->func_count * sizeof(int));
    size_t wp = 0;

    live[main_idx] = true;
    work[wp++] = main_idx;

    while (wp > 0) {
        int fi = work[--wp];
        const IrFunc *fn = &im->funcs[fi];
        if (fn->is_extern || fn->block_count == 0) continue;
        for (size_t bi = 0; bi < fn->block_count; bi++) {
            const IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (in->dead) continue;
                if ((in->op == IR_CALL || in->op == IR_FN_ADDR) && in->callee) {
                    int ti = opt_find_func_idx(im, in->callee);
                    if (ti >= 0 && !live[ti]) {
                        live[ti] = true;
                        work[wp++] = ti;
                    }
                }
            }
        }
    }

    size_t write_idx = 0;
    for (size_t i = 0; i < im->func_count; i++) {
        if (live[i]) {
            if (write_idx != i) im->funcs[write_idx] = im->funcs[i];
            write_idx++;
        }
    }
    im->func_count = write_idx;

    free(live);
    free(work);
}

/* ---------------- Target-Independent Linear-Scan Register Allocator ---------------- */

typedef struct {
    int vreg;
    int start;
    int end;
} LiveInterval;

void nx_ir_regalloc_linear_scan(const IrFunc *fn, int max_phys_regs, NxRegAlloc *out) {
    out->used_count = 0;
    if (!fn || fn->reg_count <= 0 || max_phys_regs <= 0) {
        out->phys_reg = fn && fn->reg_count > 0 ? (int *)nx_alloc((size_t)fn->reg_count * sizeof(int)) : NULL;
        if (out->phys_reg) for (int r = 0; r < fn->reg_count; r++) out->phys_reg[r] = -1;
        return;
    }

    int rc = fn->reg_count;
    out->phys_reg = (int *)nx_alloc((size_t)rc * sizeof(int));
    for (int r = 0; r < rc; r++) out->phys_reg[r] = -1;

    int *start = (int *)nx_alloc((size_t)rc * sizeof(int));
    int *end   = (int *)nx_alloc((size_t)rc * sizeof(int));
    bool *eligible = (bool *)nx_alloc((size_t)rc * sizeof(bool));
    for (int r = 0; r < rc; r++) {
        start[r] = 0x3FFFFFFF;
        end[r] = -1;
        const Type *rt = fn->reg_types ? fn->reg_types[r] : NULL;
        eligible[r] = (rt && rt->kind != TY_VOID && !ty_is_float(rt) && !opt_is_agg(rt));
    }

    OptCfg cfg;
    opt_cfg_build(fn, &cfg);
    int *bb_start = fn->block_count ? (int *)nx_alloc(fn->block_count * sizeof(int)) : NULL;
    int *bb_end   = fn->block_count ? (int *)nx_alloc(fn->block_count * sizeof(int)) : NULL;
    int pos = 1;
    for (size_t p = 0; p < fn->param_count; p++) {
        int pr = fn->param_regs[p];
        if (pr >= 0 && pr < rc) {
            if (0 < start[pr]) start[pr] = 0;
            if (0 > end[pr]) end[pr] = 0;
        }
    }

    for (size_t ri = 0; ri < cfg.rpo_cnt; ri++) {
        int bi = cfg.rpo_list[ri];
        const IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        bb_start[bi] = pos;
        for (size_t ii = 0; ii < blk->count; ii++) {
            const IrInst *in = &blk->insts[ii];
            if (in->dead) continue;
            if (in->src1 >= 0 && in->src1 < rc) {
                if (pos < start[in->src1]) start[in->src1] = pos;
                if (pos > end[in->src1])   end[in->src1] = pos;
            }
            if (in->src2 >= 0 && in->src2 < rc) {
                if (pos < start[in->src2]) start[in->src2] = pos;
                if (pos > end[in->src2])   end[in->src2] = pos;
            }
            if (in->op == IR_CALL || in->op == IR_CALL_INDIRECT) {
                for (size_t a = 0; a < in->arg_count; a++) {
                    int ar = in->call_args[a];
                    if (ar >= 0 && ar < rc) {
                        if (pos < start[ar]) start[ar] = pos;
                        if (pos > end[ar])   end[ar] = pos;
                    }
                }
            }
            if (in->dst >= 0 && in->dst < rc) {
                if (pos < start[in->dst]) start[in->dst] = pos;
                if (pos > end[in->dst])   end[in->dst] = pos;
            }
            pos++;
        }
        bb_end[bi] = pos - 1;
    }

    /* Extend live ranges across any loop backedges in RPO order */
    for (size_t ri = 0; ri < cfg.rpo_cnt; ri++) {
        int bi = cfg.rpo_list[ri];
        const IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        int succs[2], sc = opt_blk_succs(blk, succs);
        for (int k = 0; k < sc; k++) {
            int s = succs[k];
            if (s >= 0 && cfg.rpo_num[s] >= 0 && cfg.rpo_num[s] <= cfg.rpo_num[bi] &&
                bb_end[bi] >= bb_start[s]) {
                int l_start = bb_start[s];
                int l_end   = bb_end[bi];
                for (int r = 0; r < rc; r++) {
                    if (eligible[r] && start[r] < l_end && end[r] >= l_start && end[r] < l_end) {
                        end[r] = l_end;
                    }
                }
            }
        }
    }
    opt_cfg_free(&cfg);

    LiveInterval *ivs = (LiveInterval *)nx_alloc((size_t)rc * sizeof(LiveInterval));
    int iv_cnt = 0;
    for (int r = 0; r < rc; r++) {
        if (eligible[r] && end[r] >= start[r]) {
            ivs[iv_cnt++] = (LiveInterval){ r, start[r], end[r] };
        }
    }

    /* Sort intervals by increasing start point (insertion sort; small N per fn) */
    for (int i = 1; i < iv_cnt; i++) {
        LiveInterval key = ivs[i];
        int j = i - 1;
        while (j >= 0 && (ivs[j].start > key.start || (ivs[j].start == key.start && ivs[j].end > key.end))) {
            ivs[j + 1] = ivs[j];
            j--;
        }
        ivs[j + 1] = key;
    }

    int active_vreg[32];
    int active_end[32];
    int active_phys[32];
    int active_cnt = 0;
    bool phys_free[32];
    int cap = max_phys_regs > 32 ? 32 : max_phys_regs;
    for (int k = 0; k < cap; k++) phys_free[k] = true;

    for (int i = 0; i < iv_cnt; i++) {
        LiveInterval cur = ivs[i];
        /* Expire old intervals */
        int w = 0;
        for (int a = 0; a < active_cnt; a++) {
            if (active_end[a] < cur.start) {
                phys_free[active_phys[a]] = true;
            } else {
                active_vreg[w] = active_vreg[a];
                active_end[w]  = active_end[a];
                active_phys[w] = active_phys[a];
                w++;
            }
        }
        active_cnt = w;

        int picked = -1;
        for (int k = 0; k < cap; k++) {
            if (phys_free[k]) { picked = k; break; }
        }
        if (picked >= 0) {
            phys_free[picked] = false;
            out->phys_reg[cur.vreg] = picked;
            if (picked + 1 > out->used_count) out->used_count = picked + 1;
            active_vreg[active_cnt] = cur.vreg;
            active_end[active_cnt]  = cur.end;
            active_phys[active_cnt] = picked;
            active_cnt++;
        } else {
            /* Spill interval ending furthest in the future */
            int fur_idx = 0;
            for (int a = 1; a < active_cnt; a++) {
                if (active_end[a] > active_end[fur_idx]) fur_idx = a;
            }
            if (active_end[fur_idx] > cur.end) {
                int pr = active_phys[fur_idx];
                out->phys_reg[active_vreg[fur_idx]] = -1;
                out->phys_reg[cur.vreg] = pr;
                active_vreg[fur_idx] = cur.vreg;
                active_end[fur_idx]  = cur.end;
            }
        }
    }

    free(ivs);
    free(bb_start);
    free(bb_end);
    free(eligible);
    free(start);
    free(end);
}

void nx_ir_regalloc_free(NxRegAlloc *ra) {
    if (!ra) return;
    free(ra->phys_reg);
    ra->phys_reg = NULL;
    ra->used_count = 0;
}
