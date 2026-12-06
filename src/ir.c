#include "ir.h"
#include <limits.h>

static int64_t fold_trunc_int(int64_t v, const Type *t) {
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

typedef struct {
    char *name;
    int slot_reg;
    Type *type;
    int scope_depth;
} LocalSlot;

typedef struct {
    Stmt *stmt;
    int scope_depth;
} DeferEntry;

typedef struct {
    int break_bb;
    int cont_bb;
    int scope_depth;
} LoopCtx;

typedef struct {
    IrModule *im;
    IrFunc *fn;
    int cur_bb;
    LocalSlot *locals;
    size_t local_count;
    size_t local_cap;
    int scope_depth;
    DeferEntry *defers;
    size_t defer_count;
    size_t defer_cap;
    LoopCtx loops[64];
    int loop_depth;
    CaptureVar *captures;
    size_t capture_count;
    Type *closure_env_type;
    int env_ptr_reg;
    bool in_str_retain;
    int cur_line;
} Builder;

static int new_reg(Builder *b, Type *t) {
    IrFunc *fn = b->fn;
    if (fn->reg_count == fn->reg_cap) {
        fn->reg_cap = fn->reg_cap ? fn->reg_cap * 2 : 64;
        fn->reg_types = (Type **)nx_realloc(fn->reg_types, (size_t)fn->reg_cap * sizeof(Type *));
    }
    int id = fn->reg_count++;
    fn->reg_types[id] = t;
    return id;
}

static int new_block(Builder *b) {
    IrFunc *fn = b->fn;
    if (fn->block_count == fn->block_cap) {
        fn->block_cap = fn->block_cap ? fn->block_cap * 2 : 16;
        fn->blocks = (IrBlock *)nx_realloc(fn->blocks, fn->block_cap * sizeof(IrBlock));
    }
    int id = (int)fn->block_count++;
    IrBlock *blk = &fn->blocks[id];
    memset(blk, 0, sizeof(*blk));
    blk->id = id;
    return id;
}

static bool is_term(IrOp op) {
    return op == IR_BR || op == IR_CONDBR || op == IR_RET;
}

static bool bb_terminated(Builder *b) {
    IrBlock *blk = &b->fn->blocks[b->cur_bb];
    return blk->count > 0 && is_term(blk->insts[blk->count - 1].op);
}

static void emit(Builder *b, IrInst ins) {
    IrBlock *blk = &b->fn->blocks[b->cur_bb];
    if (blk->count > 0 && is_term(blk->insts[blk->count - 1].op)) return;
    if (ins.line <= 0) ins.line = b->cur_line;
    if (blk->count == blk->cap) {
        blk->cap = blk->cap ? blk->cap * 2 : 16;
        blk->insts = (IrInst *)nx_realloc(blk->insts, blk->cap * sizeof(IrInst));
    }
    blk->insts[blk->count++] = ins;
}

static int intern_string(IrModule *im, const char *s) {
    for (size_t i = 0; i < im->string_count; i++) {
        if (strcmp(im->strings[i], s) == 0) return (int)i;
    }
    int id = (int)im->string_count++;
    im->strings = (char **)nx_realloc(im->strings, im->string_count * sizeof(char *));
    im->strings[id] = nx_strdup(s);
    return id;
}

static void push_scope(Builder *b) { b->scope_depth++; }

static void pop_scope(Builder *b) {
    while (b->local_count > 0 && b->locals[b->local_count - 1].scope_depth == b->scope_depth) {
        b->local_count--;
    }
    b->scope_depth--;
}

static void add_local(Builder *b, const char *name, int slot_reg, Type *t) {
    if (b->local_count == b->local_cap) {
        b->local_cap = b->local_cap ? b->local_cap * 2 : 32;
        b->locals = (LocalSlot *)nx_realloc(b->locals, b->local_cap * sizeof(LocalSlot));
    }
    b->locals[b->local_count++] = (LocalSlot){ nx_strdup(name), slot_reg, t, b->scope_depth };
}

static LocalSlot *find_local(Builder *b, const char *name) {
    for (size_t i = b->local_count; i > 0; i--) {
        if (strcmp(b->locals[i - 1].name, name) == 0) return &b->locals[i - 1];
    }
    return NULL;
}

static int emit_alloca(Builder *b, Type *elem_ty) {
    /* Place allocas cleanly in entry block bb0 for SSA/LLVM friendliness */
    int r = new_reg(b, ty_ptr_of(elem_ty));
    IrInst ins = {0};
    ins.op = IR_ALLOCA;
    ins.dst = r;
    ins.type = elem_ty;
    ins.src1 = -1;
    ins.src2 = -1;
    IrBlock *entry = &b->fn->blocks[0];
    if (entry->count == entry->cap) {
        entry->cap = entry->cap ? entry->cap * 2 : 16;
        entry->insts = (IrInst *)nx_realloc(entry->insts, entry->cap * sizeof(IrInst));
    }
    /* Insert before first non-alloca instruction in entry block */
    size_t pos = 0;
    while (pos < entry->count && entry->insts[pos].op == IR_ALLOCA) pos++;
    if (pos < entry->count) {
        memmove(&entry->insts[pos + 1], &entry->insts[pos], (entry->count - pos) * sizeof(IrInst));
    }
    entry->insts[pos] = ins;
    entry->count++;
    return r;
}

static int emit_load(Builder *b, int ptr_reg, Type *val_ty) {
    int r = new_reg(b, val_ty);
    IrInst ins = {0};
    ins.op = IR_LOAD;
    ins.dst = r;
    ins.type = val_ty;
    ins.src1 = ptr_reg;
    ins.src2 = -1;
    emit(b, ins);
    return r;
}

static void emit_zero(Builder *b, int ptr_reg, Type *val_ty) {
    IrInst ins = {0};
    ins.op = IR_ZERO;
    ins.dst = -1;
    ins.type = val_ty;
    ins.src1 = ptr_reg;
    ins.src2 = -1;
    emit(b, ins);
}

static void emit_store(Builder *b, int ptr_reg, int val_reg, Type *val_ty) {
    IrInst ins = {0};
    ins.op = IR_STORE;
    ins.dst = -1;
    ins.type = val_ty;
    ins.src1 = ptr_reg;
    ins.src2 = val_reg;
    emit(b, ins);
}

static int emit_field_ptr(Builder *b, int base_ptr, int64_t field_idx, Type *field_ty) {
    int r = new_reg(b, ty_ptr_of(field_ty));
    IrInst ins = {0};
    ins.op = IR_FIELD_PTR;
    ins.dst = r;
    ins.type = ty_ptr_of(field_ty);
    ins.src1 = base_ptr;
    ins.src2 = -1;
    ins.imm_int = field_idx;
    emit(b, ins);
    return r;
}

static int emit_index_ptr(Builder *b, int base_ptr, int idx_reg, Type *elem_ty) {
    int r = new_reg(b, ty_ptr_of(elem_ty));
    IrInst ins = {0};
    ins.op = IR_INDEX_PTR;
    ins.dst = r;
    ins.type = ty_ptr_of(elem_ty);
    ins.src1 = base_ptr;
    ins.src2 = idx_reg;
    emit(b, ins);
    return r;
}

static void emit_br(Builder *b, int target_bb) {
    IrInst ins = {0};
    ins.op = IR_BR;
    ins.dst = -1;
    ins.src1 = -1;
    ins.src2 = -1;
    ins.true_bb = target_bb;
    emit(b, ins);
}

static void emit_condbr(Builder *b, int cond_reg, int true_bb, int false_bb) {
    IrInst ins = {0};
    ins.op = IR_CONDBR;
    ins.dst = -1;
    ins.src1 = cond_reg;
    ins.src2 = -1;
    ins.true_bb = true_bb;
    ins.false_bb = false_bb;
    emit(b, ins);
}

static int find_field_idx(const Type *st, const char *name) {
    for (size_t i = 0; i < st->field_count; i++) {
        if (strcmp(st->fields[i].name, name) == 0) return (int)i;
    }
    return 0;
}

static IrOp tok_to_binop(TokKind k) {
    switch (k) {
        case TOK_PLUS:      case TOK_PLUSEQ:    return IR_ADD;
        case TOK_MINUS:     case TOK_MINUSEQ:   return IR_SUB;
        case TOK_STAR:      case TOK_STAREQ:    return IR_MUL;
        case TOK_SLASH:     case TOK_SLASHEQ:   return IR_DIV;
        case TOK_PERCENT:   case TOK_PERCENTEQ: return IR_MOD;
        case TOK_AMP:       case TOK_AMPEQ:     return IR_BIT_AND;
        case TOK_PIPE:      case TOK_PIPEEQ:    return IR_BIT_OR;
        case TOK_CARET:     case TOK_CARETEQ:   return IR_BIT_XOR;
        case TOK_SHL:       case TOK_SHLEQ:     return IR_SHL;
        case TOK_SHR:       case TOK_SHREQ:     return IR_SHR;
        case TOK_EQ:        return IR_EQ;
        case TOK_NEQ:     return IR_NEQ;
        case TOK_LT:      return IR_LT;
        case TOK_LTE:     return IR_LTE;
        case TOK_GT:      return IR_GT;
        case TOK_GTE:     return IR_GTE;
        default:          return IR_ADD;
    }
}

/* ---------------- Lowering Expressions & Lvalues ---------------- */

static int lower_expr(Builder *b, Expr *e);
static int lower_addr(Builder *b, Expr *e);
static void lower_stmt(Builder *b, Stmt *s);
static void emit_defers_down_to(Builder *b, int min_depth);

static const GlobalSym *find_ir_global(const IrModule *im, const char *name) {
    for (size_t i = 0; i < im->global_count; i++) {
        if (strcmp(im->globals[i].name, name) == 0) return &im->globals[i];
    }
    return NULL;
}

static const IrFunc *find_ir_fn(const IrModule *im, const char *name) {
    for (size_t i = 0; i < im->func_count; i++) {
        if (strcmp(im->funcs[i].name, name) == 0) return &im->funcs[i];
    }
    return NULL;
}

static int find_cap_idx(const Builder *b, const char *name) {
    for (size_t i = 0; i < b->capture_count; i++) {
        if (strcmp(b->captures[i].name, name) == 0) return (int)i;
    }
    return -1;
}

static int emit_cast(Builder *b, int src_reg, Type *dst_ty) {
    int r = new_reg(b, dst_ty);
    IrInst ins = {0};
    ins.op = IR_CAST;
    ins.dst = r;
    ins.type = dst_ty;
    ins.src1 = src_reg;
    ins.src2 = -1;
    emit(b, ins);
    return r;
}

static int emit_str_retain(Builder *b, int val_reg, Type *ty) {
    if (!ty || !ty->is_str || b->in_str_retain) return val_reg;
    const IrFunc *rf = find_ir_fn(b->im, "str__retain");
    if (!rf) return val_reg;
    int r = new_reg(b, ty);
    int *args = (int *)nx_alloc(sizeof(int));
    args[0] = val_reg;
    IrInst ins = {0};
    ins.op = IR_CALL;
    ins.dst = r;
    ins.type = ty;
    ins.src1 = -1;
    ins.src2 = -1;
    ins.callee = nx_strdup("str__retain");
    ins.call_args = args;
    ins.arg_count = 1;
    emit(b, ins);
    return r;
}

static void emit_str_drop_val(Builder *b, int val_reg, Type *ty) {
    if (!ty || !ty->is_str) return;
    const IrFunc *df = find_ir_fn(b->im, "__NxStr__drop");
    if (!df) return;
    int slot = emit_alloca(b, ty);
    emit_store(b, slot, val_reg, ty);
    int *args = (int *)nx_alloc(sizeof(int));
    args[0] = slot;
    IrInst ins = {0};
    ins.op = IR_CALL;
    ins.dst = -1;
    ins.type = ty_void();
    ins.src1 = -1;
    ins.src2 = -1;
    ins.callee = nx_strdup("__NxStr__drop");
    ins.call_args = args;
    ins.arg_count = 1;
    emit(b, ins);
}

static int lower_addr(Builder *b, Expr *e) {
    if (e->kind == EXPR_IDENT) {
        LocalSlot *ls = find_local(b, e->str_val);
        if (ls) return ls->slot_reg;
        int ci = find_cap_idx(b, e->str_val);
        if (ci >= 0 && b->env_ptr_reg >= 0) {
            return emit_field_ptr(b, b->env_ptr_reg, ci, b->captures[ci].type);
        }
        const GlobalSym *gs = find_ir_global(b->im, e->str_val);
        if (gs) {
            int r = new_reg(b, ty_ptr_of(gs->type));
            IrInst ins = {0};
            ins.op = IR_GLOBAL_ADDR; ins.dst = r; ins.type = ty_ptr_of(gs->type);
            ins.src1 = -1; ins.src2 = -1; ins.callee = nx_strdup(gs->name);
            emit(b, ins);
            return r;
        }
        return -1;
    }
    if (e->kind == EXPR_UNARY && e->op == TOK_STAR) {
        return lower_expr(b, e->lhs);
    }
    if (e->kind == EXPR_FIELD) {
        Type *lt = e->lhs->type;
        int base_ptr = -1;
        Type *st = lt;
        if (lt->kind == TY_PTR) {
            base_ptr = lower_expr(b, e->lhs);
            st = lt->inner;
        } else {
            base_ptr = lower_addr(b, e->lhs);
        }
        int fidx = 0;
        if (st->kind == TY_STRUCT) fidx = find_field_idx(st, e->str_val);
        else if (st->kind == TY_SLICE) fidx = (strcmp(e->str_val, "ptr") == 0) ? 0 : 1;
        return emit_field_ptr(b, base_ptr, fidx, e->type);
    }
    if (e->kind == EXPR_INDEX) {
        Type *lt = e->lhs->type;
        int base_ptr = -1;
        int len_reg = -1;
        if (lt->kind == TY_PTR) {
            base_ptr = lower_expr(b, e->lhs);
        } else if (lt->kind == TY_SLICE) {
            int sl_ptr = lower_addr(b, e->lhs);
            int p_field = emit_field_ptr(b, sl_ptr, 0, ty_ptr_of(lt->inner));
            base_ptr = emit_load(b, p_field, ty_ptr_of(lt->inner));
            int l_field = emit_field_ptr(b, sl_ptr, 1, ty_usize());
            len_reg = emit_load(b, l_field, ty_usize());
        } else {
            base_ptr = lower_addr(b, e->lhs);
            len_reg = new_reg(b, ty_usize());
            IrInst li = {0};
            li.op = IR_CONST_INT; li.dst = len_reg; li.type = ty_usize();
            li.src1 = -1; li.src2 = -1; li.imm_int = lt->array_len;
            emit(b, li);
        }
        int idx_reg = lower_expr(b, e->rhs);
        if (len_reg >= 0) {
            int idx_u = idx_reg;
            if (!ty_equal(e->rhs->type, ty_usize())) {
                idx_u = new_reg(b, ty_usize());
                IrInst ci = {0};
                ci.op = IR_CAST; ci.dst = idx_u; ci.type = ty_usize();
                ci.src1 = idx_reg; ci.src2 = -1;
                emit(b, ci);
            }
            IrInst bc = {0};
            bc.op = IR_BOUNDS_CHECK; bc.dst = -1; bc.type = ty_usize();
            bc.src1 = idx_u; bc.src2 = len_reg; bc.imm_int = e->span.line;
            emit(b, bc);
        }
        return emit_index_ptr(b, base_ptr, idx_reg, e->type);
    }
    /* Fallback: spill rvalue into temporary stack slot */
    int val = lower_expr(b, e);
    int tmp = emit_alloca(b, e->type);
    emit_store(b, tmp, val, e->type);
    return tmp;
}

static int lower_short_circuit(Builder *b, Expr *e) {
    bool is_and = (e->op == TOK_AND);
    int slot = emit_alloca(b, ty_bool());
    int lreg = lower_expr(b, e->lhs);
    emit_store(b, slot, lreg, ty_bool());

    int rhs_bb = new_block(b);
    int merge_bb = new_block(b);
    if (is_and) emit_condbr(b, lreg, rhs_bb, merge_bb);
    else emit_condbr(b, lreg, merge_bb, rhs_bb);

    b->cur_bb = rhs_bb;
    int rreg = lower_expr(b, e->rhs);
    emit_store(b, slot, rreg, ty_bool());
    emit_br(b, merge_bb);

    b->cur_bb = merge_bb;
    return emit_load(b, slot, ty_bool());
}

static int lower_expr(Builder *b, Expr *e) {
    if (!e) return -1;
    if (e->span.line > 0) b->cur_line = e->span.line;
    switch (e->kind) {
        case EXPR_INT: {
            int r = new_reg(b, e->type);
            IrInst ins = {0};
            ins.op = IR_CONST_INT; ins.dst = r; ins.type = e->type;
            ins.src1 = -1; ins.src2 = -1; ins.imm_int = e->int_val;
            emit(b, ins);
            return r;
        }
        case EXPR_FLOAT: {
            int r = new_reg(b, e->type);
            IrInst ins = {0};
            ins.op = IR_CONST_FLOAT; ins.dst = r; ins.type = e->type;
            ins.src1 = -1; ins.src2 = -1; ins.imm_float = e->float_val;
            emit(b, ins);
            return r;
        }
        case EXPR_BOOL: {
            int r = new_reg(b, e->type);
            IrInst ins = {0};
            ins.op = IR_CONST_BOOL; ins.dst = r; ins.type = e->type;
            ins.src1 = -1; ins.src2 = -1; ins.imm_bool = e->bool_val;
            emit(b, ins);
            return r;
        }
        case EXPR_NULL: {
            int r = new_reg(b, e->type);
            IrInst ins = {0};
            ins.op = IR_CONST_NULL; ins.dst = r; ins.type = e->type;
            ins.src1 = -1; ins.src2 = -1;
            emit(b, ins);
            return r;
        }
        case EXPR_STR: {
            int sid = intern_string(b->im, e->str_val);
            int r = new_reg(b, e->type);
            IrInst ins = {0};
            ins.op = IR_CONST_STR; ins.dst = r; ins.type = e->type;
            ins.src1 = -1; ins.src2 = -1; ins.imm_int = sid;
            emit(b, ins);
            return r;
        }
        case EXPR_IDENT: {
            LocalSlot *ls = find_local(b, e->str_val);
            if (ls) {
                int val = emit_load(b, ls->slot_reg, e->type);
                if (e->move_guard_var) {
                    LocalSlot *gls = find_local(b, e->move_guard_var);
                    if (gls) {
                        int fr = new_reg(b, ty_bool());
                        IrInst fci = {0};
                        fci.op = IR_CONST_BOOL; fci.dst = fr; fci.type = ty_bool();
                        fci.src1 = -1; fci.src2 = -1; fci.imm_bool = false;
                        emit(b, fci);
                        emit_store(b, gls->slot_reg, fr, ty_bool());
                    }
                }
                return emit_str_retain(b, val, e->type);
            }
            int ci = find_cap_idx(b, e->str_val);
            if (ci >= 0 && b->env_ptr_reg >= 0) {
                int cp = emit_field_ptr(b, b->env_ptr_reg, ci, b->captures[ci].type);
                return emit_str_retain(b, emit_load(b, cp, e->type), e->type);
            }
            const GlobalSym *gs = find_ir_global(b->im, e->str_val);
            if (gs) {
                int gp = new_reg(b, ty_ptr_of(gs->type));
                IrInst gi = {0};
                gi.op = IR_GLOBAL_ADDR; gi.dst = gp; gi.type = ty_ptr_of(gs->type);
                gi.src1 = -1; gi.src2 = -1; gi.callee = nx_strdup(gs->name);
                emit(b, gi);
                return emit_str_retain(b, emit_load(b, gp, e->type), e->type);
            }
            int r = new_reg(b, e->type);
            IrInst ins = {0};
            ins.op = IR_FN_ADDR; ins.dst = r; ins.type = e->type;
            ins.src1 = -1; ins.src2 = -1;
            ins.callee = nx_strdup(e->str_val);
            emit(b, ins);
            return r;
        }
        case EXPR_UNARY: {
            if (e->op == TOK_AMP) return lower_addr(b, e->lhs);
            if (e->op == TOK_STAR) {
                int ptr = lower_expr(b, e->lhs);
                return emit_str_retain(b, emit_load(b, ptr, e->type), e->type);
            }
            if (e->op == TOK_TILDE) {
                int op_r = lower_expr(b, e->lhs);
                int ones = new_reg(b, e->type);
                IrInst ci = {0};
                ci.op = IR_CONST_INT; ci.dst = ones; ci.type = e->type;
                ci.imm_int = fold_trunc_int(-1, e->type);
                emit(b, ci);
                int r = new_reg(b, e->type);
                IrInst ins = {0};
                ins.op = IR_BIT_XOR; ins.dst = r; ins.type = e->type; ins.src1 = op_r; ins.src2 = ones;
                emit(b, ins);
                return r;
            }
            int op_r = lower_expr(b, e->lhs);
            int r = new_reg(b, e->type);
            IrInst ins = {0};
            ins.op = (e->op == TOK_MINUS) ? IR_NEG : IR_NOT;
            ins.dst = r; ins.type = e->type; ins.src1 = op_r; ins.src2 = -1;
            emit(b, ins);
            return r;
        }
        case EXPR_BINARY: {
            if (e->op == TOK_AND || e->op == TOK_OR) return lower_short_circuit(b, e);
            int lr = lower_expr(b, e->lhs);
            int rr = lower_expr(b, e->rhs);
            int r = new_reg(b, e->type);
            IrInst ins = {0};
            ins.op = tok_to_binop(e->op);
            ins.dst = r; ins.type = e->type; ins.src1 = lr; ins.src2 = rr;
            emit(b, ins);
            return r;
        }
        case EXPR_CAST: {
            int sr = lower_expr(b, e->lhs);
            if (ty_equal(e->lhs->type, e->type)) return sr;
            int r = new_reg(b, e->type);
            IrInst ins = {0};
            ins.op = IR_CAST; ins.dst = r; ins.type = e->type; ins.src1 = sr; ins.src2 = -1;
            emit(b, ins);
            return r;
        }
        case EXPR_CALL: {
            if (e->lhs->type && e->lhs->type->is_closure) {
                Type *ct = e->lhs->type;
                int c_ptr = lower_addr(b, e->lhs);
                int f0 = emit_field_ptr(b, c_ptr, 0, ty_ptr_of(ty_u8()));
                int raw_fn = emit_load(b, f0, ty_ptr_of(ty_u8()));

                size_t fpc = ct->param_count + 1;
                Type **fparams = (Type **)nx_alloc(fpc * sizeof(Type *));
                fparams[0] = ty_ptr_of(ty_u8());
                for (size_t i = 0; i < ct->param_count; i++) fparams[i + 1] = ct->param_types[i];
                Type *fty = ty_fn_of(fparams, fpc, ct->inner);
                free(fparams);

                int fn_reg = emit_cast(b, raw_fn, fty);
                int env_raw = emit_field_ptr(b, c_ptr, 1, ct->fields[1].type);
                int env_u8 = emit_cast(b, env_raw, ty_ptr_of(ty_u8()));

                int *arg_regs = (int *)nx_alloc((1 + e->arg_count) * sizeof(int));
                arg_regs[0] = env_u8;
                for (size_t i = 0; i < e->arg_count; i++) arg_regs[i + 1] = lower_expr(b, e->args[i]);

                int r = (e->type->kind == TY_VOID) ? -1 : new_reg(b, e->type);
                IrInst ins = {0};
                ins.op = IR_CALL_INDIRECT;
                ins.dst = r; ins.type = e->type;
                ins.src1 = fn_reg; ins.src2 = -1;
                ins.call_args = arg_regs;
                ins.arg_count = 1 + e->arg_count;
                emit(b, ins);
                return r;
            }
            bool is_direct = (e->lhs->kind == EXPR_IDENT &&
                              !find_local(b, e->lhs->str_val) &&
                              find_cap_idx(b, e->lhs->str_val) < 0 &&
                              !find_ir_global(b->im, e->lhs->str_val));
            int fn_reg = is_direct ? -1 : lower_expr(b, e->lhs);
            int *arg_regs = e->arg_count ? (int *)nx_alloc(e->arg_count * sizeof(int)) : NULL;
            for (size_t i = 0; i < e->arg_count; i++) arg_regs[i] = lower_expr(b, e->args[i]);
            int r = (e->type->kind == TY_VOID) ? -1 : new_reg(b, e->type);
            IrInst ins = {0};
            ins.op = is_direct ? IR_CALL : IR_CALL_INDIRECT;
            ins.dst = r; ins.type = e->type;
            ins.src1 = fn_reg; ins.src2 = -1;
            ins.callee = is_direct ? nx_strdup(e->lhs->str_val) : NULL;
            ins.call_args = arg_regs;
            ins.arg_count = e->arg_count;
            emit(b, ins);
            return r;
        }
        case EXPR_FIELD: {
            if (e->lhs->type->kind == TY_ARRAY && strcmp(e->str_val, "len") == 0) {
                int r = new_reg(b, ty_usize());
                IrInst ins = {0};
                ins.op = IR_CONST_INT; ins.dst = r; ins.type = ty_usize();
                ins.src1 = -1; ins.src2 = -1; ins.imm_int = e->lhs->type->array_len;
                emit(b, ins);
                return r;
            }
            int ptr = lower_addr(b, e);
            return emit_str_retain(b, emit_load(b, ptr, e->type), e->type);
        }
        case EXPR_INDEX: {
            int ptr = lower_addr(b, e);
            return emit_str_retain(b, emit_load(b, ptr, e->type), e->type);
        }
        case EXPR_SLICE: {
            Type *lt = e->lhs->type;
            int lo_r = lower_expr(b, e->rhs);
            if (!ty_equal(e->rhs->type, ty_usize())) {
                int cr = new_reg(b, ty_usize());
                IrInst ci = {0};
                ci.op = IR_CAST; ci.dst = cr; ci.type = ty_usize();
                ci.src1 = lo_r; ci.src2 = -1;
                emit(b, ci);
                lo_r = cr;
            }
            int hi_r = lower_expr(b, e->end_expr);
            if (!ty_equal(e->end_expr->type, ty_usize())) {
                int cr = new_reg(b, ty_usize());
                IrInst ci = {0};
                ci.op = IR_CAST; ci.dst = cr; ci.type = ty_usize();
                ci.src1 = hi_r; ci.src2 = -1;
                emit(b, ci);
                hi_r = cr;
            }
            int base_ptr = -1;
            if (lt->kind == TY_PTR) {
                base_ptr = lower_expr(b, e->lhs);
            } else if (lt->kind == TY_SLICE) {
                int sl_addr = lower_addr(b, e->lhs);
                int pf = emit_field_ptr(b, sl_addr, 0, ty_ptr_of(lt->inner));
                base_ptr = emit_load(b, pf, ty_ptr_of(lt->inner));
            } else {
                base_ptr = lower_addr(b, e->lhs);
            }
            int elem_ptr = emit_index_ptr(b, base_ptr, lo_r, lt->inner);
            int len_r = new_reg(b, ty_usize());
            IrInst sub = {0};
            sub.op = IR_SUB; sub.dst = len_r; sub.type = ty_usize();
            sub.src1 = hi_r; sub.src2 = lo_r;
            emit(b, sub);

            int slot = emit_alloca(b, e->type);
            int p0 = emit_field_ptr(b, slot, 0, ty_ptr_of(lt->inner));
            emit_store(b, p0, elem_ptr, ty_ptr_of(lt->inner));
            int p1 = emit_field_ptr(b, slot, 1, ty_usize());
            emit_store(b, p1, len_r, ty_usize());
            return emit_load(b, slot, e->type);
        }
        case EXPR_STRUCT_LIT: {
            int slot = emit_alloca(b, e->type);
            if (e->init_count == 0) emit_zero(b, slot, e->type);
            for (size_t i = 0; i < e->init_count; i++) {
                int fidx = find_field_idx(e->type, e->inits[i].name);
                Type *ft = e->type->fields[fidx].type;
                int val = lower_expr(b, e->inits[i].value);
                int fptr = emit_field_ptr(b, slot, fidx, ft);
                emit_store(b, fptr, val, ft);
            }
            return emit_load(b, slot, e->type);
        }
        case EXPR_MATCH: {
            int slot = emit_alloca(b, e->type);
            int scrut = lower_expr(b, e->lhs);
            int merge_bb = new_block(b);
            Expr *wild_val = NULL;
            for (size_t i = 0; i < e->match_arm_count; i++) {
                if (!e->match_arms[i].pattern) { wild_val = e->match_arms[i].value; continue; }
                int pat = lower_expr(b, e->match_arms[i].pattern);
                int cmp = new_reg(b, ty_bool());
                IrInst ci = {0};
                ci.op = IR_EQ; ci.dst = cmp; ci.type = ty_bool(); ci.src1 = scrut; ci.src2 = pat;
                emit(b, ci);
                int arm_bb = new_block(b);
                int next_bb = new_block(b);
                emit_condbr(b, cmp, arm_bb, next_bb);
                b->cur_bb = arm_bb;
                int av = lower_expr(b, e->match_arms[i].value);
                if (!bb_terminated(b)) { emit_store(b, slot, av, e->type); emit_br(b, merge_bb); }
                b->cur_bb = next_bb;
            }
            if (wild_val) {
                int wv = lower_expr(b, wild_val);
                if (!bb_terminated(b)) { emit_store(b, slot, wv, e->type); emit_br(b, merge_bb); }
            } else {
                emit_br(b, merge_bb);
            }
            b->cur_bb = merge_bb;
            return emit_load(b, slot, e->type);
        }
        case EXPR_TRY: {
            Type *et = e->lhs->type;
            int tmp_slot = emit_alloca(b, et);
            int ev = lower_expr(b, e->lhs);
            emit_store(b, tmp_slot, ev, et);
            int f0_ptr = emit_field_ptr(b, tmp_slot, 0, et->fields[0].type);
            int f0_val = emit_load(b, f0_ptr, et->fields[0].type);
            int is_ok_reg = -1;
            if (et->fields[0].type->kind == TY_BOOL) {
                is_ok_reg = f0_val;
            } else {
                int zero = new_reg(b, et->fields[0].type);
                IrInst zi = {0};
                zi.op = IR_CONST_INT; zi.dst = zero; zi.type = et->fields[0].type; zi.imm_int = 0;
                emit(b, zi);
                is_ok_reg = new_reg(b, ty_bool());
                IrInst ci = {0};
                ci.op = IR_EQ; ci.dst = is_ok_reg; ci.type = ty_bool(); ci.src1 = f0_val; ci.src2 = zero;
                emit(b, ci);
            }
            int ok_bb = new_block(b);
            int err_bb = new_block(b);
            emit_condbr(b, is_ok_reg, ok_bb, err_bb);

            b->cur_bb = err_bb;
            Type *ret_ty = e->try_ret_type;
            int ret_reg = -1;
            if (ty_equal(ret_ty, et)) {
                ret_reg = emit_load(b, tmp_slot, et);
            } else {
                int rslot = emit_alloca(b, ret_ty);
                IrInst zr = {0}; zr.op = IR_ZERO; zr.dst = -1; zr.src1 = rslot; zr.src2 = -1; zr.type = ret_ty;
                emit(b, zr);
                int rt0 = emit_field_ptr(b, rslot, 0, ret_ty->fields[0].type);
                emit_store(b, rt0, f0_val, ret_ty->fields[0].type);
                if (et->field_count >= 3 && ret_ty->field_count >= 3) {
                    int ef2 = emit_field_ptr(b, tmp_slot, 2, et->fields[2].type);
                    int ev2 = emit_load(b, ef2, et->fields[2].type);
                    int rf2 = emit_field_ptr(b, rslot, 2, ret_ty->fields[2].type);
                    emit_store(b, rf2, ev2, ret_ty->fields[2].type);
                }
                ret_reg = emit_load(b, rslot, ret_ty);
            }
            emit_defers_down_to(b, 0);
            IrInst ri = {0}; ri.op = IR_RET; ri.dst = -1; ri.src1 = ret_reg; ri.src2 = -1; ri.type = ret_ty;
            emit(b, ri);

            b->cur_bb = ok_bb;
            int f1_ptr = emit_field_ptr(b, tmp_slot, 1, et->fields[1].type);
            return emit_load(b, f1_ptr, et->fields[1].type);
        }
        case EXPR_IF: {
            int slot = emit_alloca(b, e->type);
            int cond = lower_expr(b, e->lhs);
            int then_bb = new_block(b);
            int else_bb = new_block(b);
            int merge_bb = new_block(b);
            emit_condbr(b, cond, then_bb, else_bb);

            b->cur_bb = then_bb;
            int tv = lower_expr(b, e->rhs);
            if (!bb_terminated(b)) { emit_store(b, slot, tv, e->type); emit_br(b, merge_bb); }

            b->cur_bb = else_bb;
            int ev = lower_expr(b, e->end_expr);
            if (!bb_terminated(b)) { emit_store(b, slot, ev, e->type); emit_br(b, merge_bb); }

            b->cur_bb = merge_bb;
            return emit_load(b, slot, e->type);
        }
        case EXPR_SIZEOF: {
            int r = new_reg(b, e->type);
            IrInst ins = {0};
            ins.op = IR_CONST_INT; ins.dst = r; ins.type = e->type;
            ins.src1 = -1; ins.src2 = -1; ins.imm_int = e->int_val;
            emit(b, ins);
            return r;
        }
        case EXPR_COMPTIME:
        case EXPR_AWAIT:
            return -1;
        case EXPR_ARRAY_LIT: {
            int slot = emit_alloca(b, e->type);
            if (e->arg_count == 0) emit_zero(b, slot, e->type);
            for (size_t i = 0; i < e->arg_count; i++) {
                int val = lower_expr(b, e->args[i]);
                int idx_r = new_reg(b, ty_usize());
                IrInst c = {0};
                c.op = IR_CONST_INT; c.dst = idx_r; c.type = ty_usize();
                c.src1 = -1; c.src2 = -1; c.imm_int = (int64_t)i;
                emit(b, c);
                int eptr = emit_index_ptr(b, slot, idx_r, e->type->inner);
                emit_store(b, eptr, val, e->type->inner);
            }
            return emit_load(b, slot, e->type);
        }
        case EXPR_LAMBDA: {
            int slot = emit_alloca(b, e->type);
            emit_zero(b, slot, e->type);

            size_t pc = e->type->param_count + 1;
            Type **fparams = (Type **)nx_alloc(pc * sizeof(Type *));
            fparams[0] = ty_ptr_of(ty_u8());
            for (size_t i = 0; i < e->type->param_count; i++) fparams[i + 1] = e->type->param_types[i];
            Type *fty = ty_fn_of(fparams, pc, e->type->inner);
            free(fparams);

            int fn_reg = new_reg(b, fty);
            IrInst fi = {0};
            fi.op = IR_FN_ADDR; fi.dst = fn_reg; fi.type = fty;
            fi.src1 = -1; fi.src2 = -1;
            fi.callee = nx_strdup(e->lambda_callee);
            emit(b, fi);

            int fn_u8 = emit_cast(b, fn_reg, ty_ptr_of(ty_u8()));
            int f0 = emit_field_ptr(b, slot, 0, ty_ptr_of(ty_u8()));
            emit_store(b, f0, fn_u8, ty_ptr_of(ty_u8()));

            if (e->capture_count > 0 && e->closure_env_type) {
                Type *env_arr_ty = e->type->fields[1].type;
                int env_raw = emit_field_ptr(b, slot, 1, env_arr_ty);
                int env_typed = emit_cast(b, env_raw, ty_ptr_of(e->closure_env_type));
                for (size_t k = 0; k < e->capture_count; k++) {
                    Type *ct = e->captures[k].type;
                    int val = -1;
                    LocalSlot *ls = find_local(b, e->captures[k].name);
                    if (ls) {
                        val = emit_load(b, ls->slot_reg, ct);
                    } else {
                        int ci = find_cap_idx(b, e->captures[k].name);
                        if (ci >= 0 && b->env_ptr_reg >= 0) {
                            int cp = emit_field_ptr(b, b->env_ptr_reg, ci, b->captures[ci].type);
                            val = emit_load(b, cp, ct);
                        } else {
                            nx_fatal("ir", e->span, "internal error: unresolved capture '%s'", e->captures[k].name);
                        }
                    }
                    int dst_p = emit_field_ptr(b, env_typed, (int)k, ct);
                    emit_store(b, dst_p, val, ct);
                    if (e->captures[k].move_guard_var) {
                        LocalSlot *gls = find_local(b, e->captures[k].move_guard_var);
                        if (gls) {
                            int fr = new_reg(b, ty_bool());
                            IrInst fci = {0};
                            fci.op = IR_CONST_BOOL; fci.dst = fr; fci.type = ty_bool();
                            fci.src1 = -1; fci.src2 = -1; fci.imm_bool = false;
                            emit(b, fci);
                            emit_store(b, gls->slot_reg, fr, ty_bool());
                        }
                    }
                }
            }
            return emit_load(b, slot, e->type);
        }
        case EXPR_FN_TO_CLOSURE: {
            int fn_val = lower_expr(b, e->lhs);
            int slot = emit_alloca(b, e->type);
            emit_zero(b, slot, e->type);

            size_t pc = e->type->param_count + 1;
            Type **wparams = (Type **)nx_alloc(pc * sizeof(Type *));
            wparams[0] = ty_ptr_of(ty_u8());
            for (size_t i = 0; i < e->type->param_count; i++) wparams[i + 1] = e->type->param_types[i];
            Type *wty = ty_fn_of(wparams, pc, e->type->inner);
            free(wparams);

            int wreg = new_reg(b, wty);
            IrInst wi = {0};
            wi.op = IR_FN_ADDR; wi.dst = wreg; wi.type = wty;
            wi.src1 = -1; wi.src2 = -1;
            wi.callee = nx_strdup(e->lambda_callee);
            emit(b, wi);
            int wu8 = emit_cast(b, wreg, ty_ptr_of(ty_u8()));
            int f0 = emit_field_ptr(b, slot, 0, ty_ptr_of(ty_u8()));
            emit_store(b, f0, wu8, ty_ptr_of(ty_u8()));

            Type *env_arr_ty = e->type->fields[1].type;
            int env_raw = emit_field_ptr(b, slot, 1, env_arr_ty);
            int env_pu = emit_cast(b, env_raw, ty_ptr_of(ty_usize()));
            int fn_u = emit_cast(b, fn_val, ty_usize());
            emit_store(b, env_pu, fn_u, ty_usize());
            return emit_load(b, slot, e->type);
        }
        default:
            break;
    }
    return -1;
}

/* ---------------- Lowering Statements & Deterministic Defer ---------------- */

static void emit_defers_down_to(Builder *b, int min_depth) {
    for (size_t i = b->defer_count; i > 0; i--) {
        if (b->defers[i - 1].scope_depth < min_depth) break;
        lower_stmt(b, b->defers[i - 1].stmt);
    }
}

static void pop_defers_at(Builder *b, int depth) {
    while (b->defer_count > 0 && b->defers[b->defer_count - 1].scope_depth == depth) {
        b->defer_count--;
    }
}

static void lower_stmt(Builder *b, Stmt *s) {
    if (bb_terminated(b)) return;
    if (s && s->span.line > 0) b->cur_line = s->span.line;
    switch (s->kind) {
        case STMT_BLOCK:
            push_scope(b);
            for (size_t i = 0; i < s->stmt_count; i++) {
                if (bb_terminated(b)) break;
                lower_stmt(b, s->stmts[i]);
            }
            if (!bb_terminated(b)) emit_defers_down_to(b, b->scope_depth);
            pop_defers_at(b, b->scope_depth);
            pop_scope(b);
            break;
        case STMT_LET: {
            int val = lower_expr(b, s->expr);
            int slot = emit_alloca(b, s->resolved_type);
            emit_store(b, slot, val, s->resolved_type);
            add_local(b, s->name, slot, s->resolved_type);
            break;
        }
        case STMT_ASSIGN: {
            int ptr = lower_addr(b, s->target);
            int rhs = lower_expr(b, s->expr);
            if (s->op == TOK_ASSIGN) {
                if (s->drop_old_fn) {
                    int merge_dd = -1;
                    if (s->reinit_guard_var) {
                        LocalSlot *gls = find_local(b, s->reinit_guard_var);
                        if (gls) {
                            int gv = emit_load(b, gls->slot_reg, ty_bool());
                            int do_dd = new_block(b);
                            merge_dd = new_block(b);
                            emit_condbr(b, gv, do_dd, merge_dd);
                            b->cur_bb = do_dd;
                        }
                    }
                    const IrFunc *df = find_ir_fn(b->im, s->drop_old_fn);
                    bool by_ptr = (!df || df->param_count == 0 || df->param_types[0]->kind == TY_PTR);
                    int *dargs = (int *)nx_alloc(sizeof(int));
                    dargs[0] = by_ptr ? ptr : emit_load(b, ptr, s->target->type);
                    IrInst dc = {0};
                    dc.op = IR_CALL; dc.dst = -1; dc.type = ty_void();
                    dc.src1 = -1; dc.src2 = -1;
                    dc.callee = nx_strdup(s->drop_old_fn);
                    dc.call_args = dargs; dc.arg_count = 1;
                    emit(b, dc);
                    if (merge_dd >= 0) {
                        emit_br(b, merge_dd);
                        b->cur_bb = merge_dd;
                    }
                }
                emit_store(b, ptr, rhs, s->target->type);
                if (s->reinit_guard_var) {
                    LocalSlot *gls = find_local(b, s->reinit_guard_var);
                    if (gls) {
                        int tr = new_reg(b, ty_bool());
                        IrInst tci = {0};
                        tci.op = IR_CONST_BOOL; tci.dst = tr; tci.type = ty_bool();
                        tci.src1 = -1; tci.src2 = -1; tci.imm_bool = true;
                        emit(b, tci);
                        emit_store(b, gls->slot_reg, tr, ty_bool());
                    }
                }
            } else {
                int cur = emit_load(b, ptr, s->target->type);
                int res = new_reg(b, s->target->type);
                IrInst ins = {0};
                ins.op = tok_to_binop(s->op);
                ins.dst = res; ins.type = s->target->type; ins.src1 = cur; ins.src2 = rhs;
                emit(b, ins);
                emit_store(b, ptr, res, s->target->type);
            }
            break;
        }
        case STMT_IF: {
            int cond = lower_expr(b, s->expr);
            int then_bb = new_block(b);
            int else_bb = s->else_branch ? new_block(b) : -1;
            int merge_bb = new_block(b);
            emit_condbr(b, cond, then_bb, else_bb >= 0 ? else_bb : merge_bb);

            b->cur_bb = then_bb;
            lower_stmt(b, s->then_branch);
            if (!bb_terminated(b)) emit_br(b, merge_bb);

            if (else_bb >= 0) {
                b->cur_bb = else_bb;
                lower_stmt(b, s->else_branch);
                if (!bb_terminated(b)) emit_br(b, merge_bb);
            }
            b->cur_bb = merge_bb;
            break;
        }
        case STMT_WHILE: {
            int cond_bb = new_block(b);
            int body_bb = new_block(b);
            int exit_bb = new_block(b);
            emit_br(b, cond_bb);

            b->cur_bb = cond_bb;
            int cond = lower_expr(b, s->expr);
            emit_condbr(b, cond, body_bb, exit_bb);

            b->loops[b->loop_depth++] = (LoopCtx){ exit_bb, cond_bb, b->scope_depth + 1 };
            b->cur_bb = body_bb;
            lower_stmt(b, s->body);
            if (!bb_terminated(b)) emit_br(b, cond_bb);
            b->loop_depth--;

            b->cur_bb = exit_bb;
            break;
        }
        case STMT_FOR_RANGE: {
            push_scope(b);
            int start_r = lower_expr(b, s->expr);
            int end_r = lower_expr(b, s->target);
            int idx_slot = emit_alloca(b, s->resolved_type);
            int end_slot = emit_alloca(b, s->resolved_type);
            emit_store(b, idx_slot, start_r, s->resolved_type);
            emit_store(b, end_slot, end_r, s->resolved_type);
            add_local(b, s->name, idx_slot, s->resolved_type);

            int cond_bb = new_block(b);
            int body_bb = new_block(b);
            int step_bb = new_block(b);
            int exit_bb = new_block(b);
            emit_br(b, cond_bb);

            b->cur_bb = cond_bb;
            int cur_v = emit_load(b, idx_slot, s->resolved_type);
            int end_v = emit_load(b, end_slot, s->resolved_type);
            int cmp_r = new_reg(b, ty_bool());
            IrInst cmp = {0};
            cmp.op = IR_LT; cmp.dst = cmp_r; cmp.type = ty_bool();
            cmp.src1 = cur_v; cmp.src2 = end_v;
            emit(b, cmp);
            emit_condbr(b, cmp_r, body_bb, exit_bb);

            b->loops[b->loop_depth++] = (LoopCtx){ exit_bb, step_bb, b->scope_depth + 1 };
            b->cur_bb = body_bb;
            lower_stmt(b, s->body);
            if (!bb_terminated(b)) emit_br(b, step_bb);
            b->loop_depth--;

            b->cur_bb = step_bb;
            int cur_s = emit_load(b, idx_slot, s->resolved_type);
            int one_r = new_reg(b, s->resolved_type);
            IrInst one = {0};
            one.op = IR_CONST_INT; one.dst = one_r; one.type = s->resolved_type;
            one.src1 = -1; one.src2 = -1; one.imm_int = 1;
            emit(b, one);
            int next_r = new_reg(b, s->resolved_type);
            IrInst add = {0};
            add.op = IR_ADD; add.dst = next_r; add.type = s->resolved_type;
            add.src1 = cur_s; add.src2 = one_r;
            emit(b, add);
            emit_store(b, idx_slot, next_r, s->resolved_type);
            emit_br(b, cond_bb);

            b->cur_bb = exit_bb;
            pop_scope(b);
            break;
        }
        case STMT_MATCH: {
            int scrut_r = lower_expr(b, s->expr);
            int merge_bb = new_block(b);
            for (size_t i = 0; i < s->arm_count; i++) {
                if (bb_terminated(b)) break;
                if (!s->arms[i].pattern) {
                    lower_stmt(b, s->arms[i].body);
                    if (!bb_terminated(b)) emit_br(b, merge_bb);
                    break;
                }
                int pat_r = lower_expr(b, s->arms[i].pattern);
                int cmp_r = new_reg(b, ty_bool());
                IrInst eq = {0};
                eq.op = IR_EQ; eq.dst = cmp_r; eq.type = ty_bool();
                eq.src1 = scrut_r; eq.src2 = pat_r;
                emit(b, eq);

                int arm_bb = new_block(b);
                int next_bb = new_block(b);
                emit_condbr(b, cmp_r, arm_bb, next_bb);

                b->cur_bb = arm_bb;
                lower_stmt(b, s->arms[i].body);
                if (!bb_terminated(b)) emit_br(b, merge_bb);

                b->cur_bb = next_bb;
            }
            if (!bb_terminated(b)) emit_br(b, merge_bb);
            b->cur_bb = merge_bb;
            break;
        }
        case STMT_RETURN: {
            int rval = s->expr ? lower_expr(b, s->expr) : -1;
            emit_defers_down_to(b, 0);
            IrInst ins = {0};
            ins.op = IR_RET; ins.dst = -1; ins.type = b->fn->ret_type;
            ins.src1 = rval; ins.src2 = -1;
            emit(b, ins);
            break;
        }
        case STMT_BREAK: {
            LoopCtx lc = b->loops[b->loop_depth - 1];
            emit_defers_down_to(b, lc.scope_depth);
            emit_br(b, lc.break_bb);
            break;
        }
        case STMT_CONTINUE: {
            LoopCtx lc = b->loops[b->loop_depth - 1];
            emit_defers_down_to(b, lc.scope_depth);
            emit_br(b, lc.cont_bb);
            break;
        }
        case STMT_DEFER:
            if (b->defer_count == b->defer_cap) {
                b->defer_cap = b->defer_cap ? b->defer_cap * 2 : 16;
                b->defers = (DeferEntry *)nx_realloc(b->defers, b->defer_cap * sizeof(DeferEntry));
            }
            b->defers[b->defer_count++] = (DeferEntry){ s->body, b->scope_depth };
            break;
        case STMT_UNSAFE:
            lower_stmt(b, s->body);
            break;
        case STMT_EXPR: {
            int val = lower_expr(b, s->expr);
            if (s->expr && s->expr->type && s->expr->type->is_str && val >= 0) {
                emit_str_drop_val(b, val, s->expr->type);
            }
            break;
        }
    }
}

IrModule nx_ir_lower(const Module *mod, const SemaResult *sr) {
    (void)mod;
    IrModule im = {0};
    im.filename = sr->filename;
    im.structs = sr->structs;
    im.struct_count = sr->struct_count;
    im.globals = sr->globals;
    im.global_count = sr->global_count;
    im.func_count = sr->fn_count;
    im.funcs = sr->fn_count ? (IrFunc *)nx_alloc(sr->fn_count * sizeof(IrFunc)) : NULL;

    for (size_t i = 0; i < sr->fn_count; i++) {
        const FnSym *fs = &sr->fns[i];
        IrFunc *fn = &im.funcs[i];
        fn->name = nx_strdup(fs->name);
        fn->ret_type = fs->ret_type;
        fn->param_count = fs->param_count;
        fn->is_extern = fs->is_extern;
        fn->is_variadic = fs->is_variadic;
        fn->extern_abi = fs->extern_abi;

        if (fs->param_count > 0) {
            fn->param_names = (char **)nx_alloc(fs->param_count * sizeof(char *));
            fn->param_types = (Type **)nx_alloc(fs->param_count * sizeof(Type *));
            fn->param_regs  = (int *)nx_alloc(fs->param_count * sizeof(int));
            for (size_t p = 0; p < fs->param_count; p++) {
                fn->param_names[p] = nx_strdup(fs->decl->params[p].name);
                fn->param_types[p] = fs->param_types[p];
            }
        }
        if (fs->is_extern || !fs->decl->body) continue;

        Builder b = {0};
        b.im = &im;
        b.fn = fn;
        b.cur_bb = new_block(&b);
        b.captures = fs->decl->captures;
        b.capture_count = fs->decl->capture_count;
        b.closure_env_type = fs->decl->closure_env_type;
        b.env_ptr_reg = -1;
        b.in_str_retain = (strcmp(fn->name, "str__retain") == 0);
        push_scope(&b);

        for (size_t p = 0; p < fs->param_count; p++) {
            int preg = new_reg(&b, fs->param_types[p]);
            fn->param_regs[p] = preg;
            int slot = emit_alloca(&b, fs->param_types[p]);
            emit_store(&b, slot, preg, fs->param_types[p]);
            add_local(&b, fs->decl->params[p].name, slot, fs->param_types[p]);
            if (p == 0 && b.closure_env_type) {
                b.env_ptr_reg = emit_cast(&b, preg, ty_ptr_of(b.closure_env_type));
            }
        }

        lower_stmt(&b, fs->decl->body);
        if (!bb_terminated(&b)) {
            emit_defers_down_to(&b, 0);
            IrInst ret = {0};
            ret.op = IR_RET; ret.dst = -1; ret.type = fn->ret_type;
            ret.src1 = -1; ret.src2 = -1;
            emit(&b, ret);
        }
        pop_scope(&b);
        free(b.locals);
        free(b.defers);
    }
    return im;
}

/* ---------------- IR Optimizer (Constant Fold + Branch Fold + Reachability + DCE) ---------------- */

typedef enum { CK_NONE = 0, CK_INT, CK_FLOAT, CK_BOOL } ConstKind;
typedef struct { ConstKind kind; int64_t iv; double fv; bool bv; } ConstVal;

static bool is_pure_op(IrOp op) {
    switch (op) {
        case IR_CONST_INT: case IR_CONST_FLOAT: case IR_CONST_BOOL: case IR_CONST_NULL:
        case IR_CONST_STR: case IR_FN_ADDR: case IR_GLOBAL_ADDR: case IR_FIELD_PTR: case IR_INDEX_PTR:
        case IR_ADD: case IR_SUB: case IR_MUL: case IR_BIT_AND: case IR_BIT_OR:
        case IR_BIT_XOR: case IR_SHL: case IR_SHR: case IR_NEG: case IR_NOT: case IR_COPY:
        case IR_EQ: case IR_NEQ: case IR_LT: case IR_LTE: case IR_GT: case IR_GTE:
        case IR_CAST:
            return true;
        default:
            return false;
    }
}

static bool fold_function(IrFunc *fn) {
    bool changed = false;
    ConstVal *cv = fn->reg_count ? (ConstVal *)nx_alloc((size_t)fn->reg_count * sizeof(ConstVal)) : NULL;
    int *defs = fn->reg_count ? (int *)nx_alloc((size_t)fn->reg_count * sizeof(int)) : NULL;

    for (size_t p = 0; p < fn->param_count; p++) {
        int pr = fn->param_regs[p];
        if (pr >= 0 && pr < fn->reg_count) defs[pr]++;
    }
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        const IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            const IrInst *in = &blk->insts[ii];
            if (!in->dead && in->dst >= 0 && in->dst < fn->reg_count) defs[in->dst]++;
        }
    }

    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (in->dead) continue;

            if (in->op == IR_CONST_INT && in->dst >= 0) {
                if (defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_INT, fold_trunc_int(in->imm_int, in->type), 0.0, false };
                continue;
            }
            if (in->op == IR_CONST_FLOAT && in->dst >= 0) {
                if (defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_FLOAT, 0, in->imm_float, false };
                continue;
            }
            if (in->op == IR_CONST_BOOL && in->dst >= 0) {
                if (defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_BOOL, 0, 0.0, in->imm_bool };
                continue;
            }

            /* Branch folding */
            if (in->op == IR_CONDBR && in->src1 >= 0 && defs[in->src1] == 1 && cv[in->src1].kind == CK_BOOL) {
                int target = cv[in->src1].bv ? in->true_bb : in->false_bb;
                in->op = IR_BR;
                in->src1 = -1;
                in->true_bb = target;
                in->false_bb = -1;
                changed = true;
                continue;
            }

            /* Unary folding */
            if (in->op == IR_NEG && in->src1 >= 0 && defs[in->src1] == 1) {
                if (cv[in->src1].kind == CK_INT) {
                    in->op = IR_CONST_INT;
                    in->imm_int = fold_trunc_int(-cv[in->src1].iv, in->type);
                    in->src1 = -1;
                    if (in->dst >= 0 && defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_INT, in->imm_int, 0.0, false };
                    changed = true; continue;
                }
                if (cv[in->src1].kind == CK_FLOAT) {
                    in->op = IR_CONST_FLOAT; in->imm_float = -cv[in->src1].fv; in->src1 = -1;
                    if (in->dst >= 0 && defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_FLOAT, 0, in->imm_float, false };
                    changed = true; continue;
                }
            }
            if (in->op == IR_NOT && in->src1 >= 0 && defs[in->src1] == 1 && cv[in->src1].kind == CK_BOOL) {
                in->op = IR_CONST_BOOL; in->imm_bool = !cv[in->src1].bv; in->src1 = -1;
                if (in->dst >= 0 && defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_BOOL, 0, 0.0, in->imm_bool };
                changed = true; continue;
            }
            if (in->op == IR_COPY && in->dst >= 0 && in->src1 >= 0 && defs[in->src1] == 1 && cv[in->src1].kind != CK_NONE) {
                if (defs[in->dst] == 1) cv[in->dst] = cv[in->src1];
                if (cv[in->src1].kind == CK_INT) {
                    in->op = IR_CONST_INT; in->imm_int = cv[in->src1].iv; in->src1 = -1; changed = true; continue;
                } else if (cv[in->src1].kind == CK_FLOAT) {
                    in->op = IR_CONST_FLOAT; in->imm_float = cv[in->src1].fv; in->src1 = -1; changed = true; continue;
                } else if (cv[in->src1].kind == CK_BOOL) {
                    in->op = IR_CONST_BOOL; in->imm_bool = cv[in->src1].bv; in->src1 = -1; changed = true; continue;
                }
            }

            /* Constant cast folding */
            if (in->op == IR_CAST && in->src1 >= 0 && defs[in->src1] == 1 && cv[in->src1].kind != CK_NONE) {
                if (cv[in->src1].kind == CK_INT && ty_is_float(in->type)) {
                    in->op = IR_CONST_FLOAT; in->imm_float = (double)cv[in->src1].iv; in->src1 = -1;
                    if (in->dst >= 0 && defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_FLOAT, 0, in->imm_float, false };
                    changed = true; continue;
                }
                if (cv[in->src1].kind == CK_FLOAT && ty_is_int(in->type)) {
                    in->op = IR_CONST_INT;
                    in->imm_int = fold_trunc_int((int64_t)cv[in->src1].fv, in->type);
                    in->src1 = -1;
                    if (in->dst >= 0 && defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_INT, in->imm_int, 0.0, false };
                    changed = true; continue;
                }
                if (cv[in->src1].kind == CK_INT && ty_is_int(in->type)) {
                    in->op = IR_CONST_INT;
                    in->imm_int = fold_trunc_int(cv[in->src1].iv, in->type);
                    in->src1 = -1;
                    if (in->dst >= 0 && defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_INT, in->imm_int, 0.0, false };
                    changed = true; continue;
                }
            }

            /* Binary constant folding */
            if (in->src1 >= 0 && in->src2 >= 0 && defs[in->src1] == 1 && defs[in->src2] == 1) {
                ConstVal a = cv[in->src1], b = cv[in->src2];
                if (a.kind == CK_INT && b.kind == CK_INT) {
                    bool ok = true;
                    int64_t ir = 0; bool br = false; bool is_cmp = false;
                    bool op_unsig = ty_is_unsigned(in->type) ||
                                    (fn->reg_types[in->src1] && ty_is_unsigned(fn->reg_types[in->src1]));
                    switch (in->op) {
                        case IR_ADD: ir = a.iv + b.iv; break;
                        case IR_SUB: ir = a.iv - b.iv; break;
                        case IR_MUL: ir = a.iv * b.iv; break;
                        case IR_DIV:
                            if (b.iv == 0 || (!op_unsig && a.iv == INT64_MIN && b.iv == -1)) ok = false;
                            else ir = op_unsig ? (int64_t)((uint64_t)a.iv / (uint64_t)b.iv) : (a.iv / b.iv);
                            break;
                        case IR_MOD:
                            if (b.iv == 0 || (!op_unsig && a.iv == INT64_MIN && b.iv == -1)) ok = false;
                            else ir = op_unsig ? (int64_t)((uint64_t)a.iv % (uint64_t)b.iv) : (a.iv % b.iv);
                            break;
                        case IR_BIT_AND: ir = a.iv & b.iv; break;
                        case IR_BIT_OR:  ir = a.iv | b.iv; break;
                        case IR_BIT_XOR: ir = a.iv ^ b.iv; break;
                        case IR_SHL: ir = (b.iv >= 0 && b.iv < 64) ? (a.iv << b.iv) : 0; break;
                        case IR_SHR: ir = (b.iv >= 0 && b.iv < 64) ?
                                          (op_unsig ? (int64_t)((uint64_t)a.iv >> b.iv) : (a.iv >> b.iv)) : 0; break;
                        case IR_EQ:  br = (a.iv == b.iv); is_cmp = true; break;
                        case IR_NEQ: br = (a.iv != b.iv); is_cmp = true; break;
                        case IR_LT:  br = op_unsig ? ((uint64_t)a.iv <  (uint64_t)b.iv) : (a.iv <  b.iv); is_cmp = true; break;
                        case IR_LTE: br = op_unsig ? ((uint64_t)a.iv <= (uint64_t)b.iv) : (a.iv <= b.iv); is_cmp = true; break;
                        case IR_GT:  br = op_unsig ? ((uint64_t)a.iv >  (uint64_t)b.iv) : (a.iv >  b.iv); is_cmp = true; break;
                        case IR_GTE: br = op_unsig ? ((uint64_t)a.iv >= (uint64_t)b.iv) : (a.iv >= b.iv); is_cmp = true; break;
                        default: ok = false; break;
                    }
                    if (ok) {
                        in->src1 = -1; in->src2 = -1;
                        if (is_cmp) {
                            in->op = IR_CONST_BOOL; in->imm_bool = br;
                            if (in->dst >= 0 && defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_BOOL, 0, 0.0, br };
                        } else {
                            ir = fold_trunc_int(ir, in->type);
                            in->op = IR_CONST_INT; in->imm_int = ir;
                            if (in->dst >= 0 && defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_INT, ir, 0.0, false };
                        }
                        changed = true;
                    }
                } else if (a.kind == CK_FLOAT && b.kind == CK_FLOAT) {
                    bool ok = true;
                    double fr = 0.0; bool br = false; bool is_cmp = false;
                    switch (in->op) {
                        case IR_ADD: fr = a.fv + b.fv; break;
                        case IR_SUB: fr = a.fv - b.fv; break;
                        case IR_MUL: fr = a.fv * b.fv; break;
                        case IR_DIV: if (b.fv == 0.0) ok = false; else fr = a.fv / b.fv; break;
                        case IR_EQ:  br = (a.fv == b.fv); is_cmp = true; break;
                        case IR_NEQ: br = (a.fv != b.fv); is_cmp = true; break;
                        case IR_LT:  br = (a.fv <  b.fv); is_cmp = true; break;
                        case IR_LTE: br = (a.fv <= b.fv); is_cmp = true; break;
                        case IR_GT:  br = (a.fv >  b.fv); is_cmp = true; break;
                        case IR_GTE: br = (a.fv >= b.fv); is_cmp = true; break;
                        default: ok = false; break;
                    }
                    if (ok) {
                        in->src1 = -1; in->src2 = -1;
                        if (is_cmp) {
                            in->op = IR_CONST_BOOL; in->imm_bool = br;
                            if (in->dst >= 0 && defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_BOOL, 0, 0.0, br };
                        } else {
                            in->op = IR_CONST_FLOAT; in->imm_float = fr;
                            if (in->dst >= 0 && defs[in->dst] == 1) cv[in->dst] = (ConstVal){ CK_FLOAT, 0, fr, false };
                        }
                        changed = true;
                    }
                }
            }
        }
    }

    free(defs);
    free(cv);
    return changed;
}

static bool prune_unreachable_blocks(IrFunc *fn) {
    if (fn->block_count == 0) return false;
    bool *reach = (bool *)nx_alloc(fn->block_count * sizeof(bool));
    int *stack = (int *)nx_alloc(fn->block_count * sizeof(int));
    size_t sp = 0;
    reach[0] = true;
    stack[sp++] = 0;

    while (sp > 0) {
        int id = stack[--sp];
        IrBlock *blk = &fn->blocks[id];
        IrInst *last = NULL;
        for (size_t i = blk->count; i > 0; i--) {
            if (!blk->insts[i - 1].dead) { last = &blk->insts[i - 1]; break; }
        }
        if (!last) continue;
        if (last->op == IR_BR) {
            if (last->true_bb >= 0 && !reach[last->true_bb]) {
                reach[last->true_bb] = true; stack[sp++] = last->true_bb;
            }
        } else if (last->op == IR_CONDBR) {
            if (last->true_bb >= 0 && !reach[last->true_bb]) {
                reach[last->true_bb] = true; stack[sp++] = last->true_bb;
            }
            if (last->false_bb >= 0 && !reach[last->false_bb]) {
                reach[last->false_bb] = true; stack[sp++] = last->false_bb;
            }
        }
    }

    bool changed = false;
    for (size_t i = 0; i < fn->block_count; i++) {
        if (!reach[i] && !fn->blocks[i].dead) {
            fn->blocks[i].dead = true;
            changed = true;
        }
    }
    free(reach);
    free(stack);
    return changed;
}

static bool dce_function(IrFunc *fn) {
    if (fn->reg_count == 0) return false;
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

    bool changed = false;
    for (size_t bi = 0; bi < fn->block_count; bi++) {
        IrBlock *blk = &fn->blocks[bi];
        if (blk->dead) continue;
        for (size_t ii = 0; ii < blk->count; ii++) {
            IrInst *in = &blk->insts[ii];
            if (!in->dead && in->dst >= 0 && uses[in->dst] == 0 && is_pure_op(in->op)) {
                in->dead = true;
                changed = true;
            }
        }
    }
    free(uses);
    return changed;
}

void nx_ir_optimize(IrModule *im) {
    for (size_t i = 0; i < im->func_count; i++) {
        IrFunc *fn = &im->funcs[i];
        if (fn->is_extern || fn->block_count == 0) continue;
        for (int pass = 0; pass < 16; pass++) {
            bool c1 = fold_function(fn);
            bool c2 = prune_unreachable_blocks(fn);
            bool c3 = dce_function(fn);
            if (!c1 && !c2 && !c3) break;
        }
    }
}

/* ---------------- IR Pretty Printer ---------------- */

static const char *ir_op_name(IrOp op) {
    switch (op) {
        case IR_CONST_INT:   return "const.i";
        case IR_CONST_FLOAT: return "const.f";
        case IR_CONST_BOOL:  return "const.b";
        case IR_CONST_NULL:  return "const.null";
        case IR_CONST_STR:   return "const.str";
        case IR_FN_ADDR:     return "fn_addr";
        case IR_GLOBAL_ADDR: return "global_addr";
        case IR_ALLOCA:      return "alloca";
        case IR_LOAD:        return "load";
        case IR_STORE:       return "store";
        case IR_ZERO:        return "zero";
        case IR_FIELD_PTR:   return "field_ptr";
        case IR_INDEX_PTR:   return "index_ptr";
        case IR_BOUNDS_CHECK: return "bounds_chk";
        case IR_ADD:         return "add";
        case IR_SUB:         return "sub";
        case IR_MUL:         return "mul";
        case IR_DIV:         return "div";
        case IR_MOD:         return "mod";
        case IR_BIT_AND:     return "and";
        case IR_BIT_OR:      return "or";
        case IR_BIT_XOR:     return "xor";
        case IR_SHL:         return "shl";
        case IR_SHR:         return "shr";
        case IR_NEG:         return "neg";
        case IR_NOT:         return "not";
        case IR_COPY:        return "copy";
        case IR_EQ:          return "cmp.eq";
        case IR_NEQ:         return "cmp.ne";
        case IR_LT:          return "cmp.lt";
        case IR_LTE:         return "cmp.le";
        case IR_GT:          return "cmp.gt";
        case IR_GTE:         return "cmp.ge";
        case IR_CAST:        return "cast";
        case IR_CALL:        return "call";
        case IR_CALL_INDIRECT: return "call_ind";
        case IR_BR:          return "br";
        case IR_CONDBR:      return "condbr";
        case IR_RET:         return "ret";
    }
    return "?";
}

static void print_escaped(const char *s) {
    putchar('"');
    for (size_t i = 0; s[i]; i++) {
        if (s[i] == '\n') printf("\\n");
        else if (s[i] == '\r') printf("\\r");
        else if (s[i] == '\t') printf("\\t");
        else if (s[i] == '"') printf("\\\"");
        else if (s[i] == '\\') printf("\\\\");
        else putchar(s[i]);
    }
    putchar('"');
}

void nx_ir_dump(const IrModule *im) {
    char tb[128];
    printf("; NX-IR Module: %s\n", im->filename);

    for (size_t i = 0; i < im->string_count; i++) {
        printf("@str%zu = ", i);
        print_escaped(im->strings[i]);
        putchar('\n');
    }
    if (im->string_count > 0) putchar('\n');

    for (size_t i = 0; i < im->func_count; i++) {
        const IrFunc *fn = &im->funcs[i];
        ty_format(fn->ret_type, tb, sizeof(tb));
        printf("%sfn @%s(", fn->is_extern ? "extern " : "", fn->name);
        for (size_t p = 0; p < fn->param_count; p++) {
            char pt[128];
            ty_format(fn->param_types[p], pt, sizeof(pt));
            if (p > 0) printf(", ");
            if (!fn->is_extern) printf("%%%d: %s", fn->param_regs[p], pt);
            else printf("%s", pt);
        }
        if (fn->is_variadic) printf("%s...", fn->param_count ? ", " : "");
        if (fn->is_extern) { printf(") -> %s\n", tb); continue; }
        printf(") -> %s {\n", tb);

        for (size_t bi = 0; bi < fn->block_count; bi++) {
            const IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            printf("  bb%d:\n", blk->id);
            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (in->dead) continue;
                printf("    ");
                if (in->dst >= 0) printf("%%%d = ", in->dst);
                printf("%s", ir_op_name(in->op));
                ty_format(in->type, tb, sizeof(tb));

                switch (in->op) {
                    case IR_CONST_INT:   printf(" %s %lld\n", tb, (long long)in->imm_int); break;
                    case IR_CONST_FLOAT: printf(" %s %.15g\n", tb, in->imm_float); break;
                    case IR_CONST_BOOL:  printf(" %s\n", in->imm_bool ? "true" : "false"); break;
                    case IR_CONST_NULL:  printf(" %s\n", tb); break;
                    case IR_CONST_STR:   printf(" @str%lld\n", (long long)in->imm_int); break;
                    case IR_FN_ADDR:     printf(" @%s -> %s\n", in->callee, tb); break;
                    case IR_GLOBAL_ADDR: printf(" @%s -> %s\n", in->callee, tb); break;
                    case IR_ALLOCA:      printf(" %s (size=%zu, align=%zu)\n", tb, in->type->size, in->type->align); break;
                    case IR_LOAD:        printf(" %s, %%%d\n", tb, in->src1); break;
                    case IR_STORE:       printf(" %s %%%d -> %%%d\n", tb, in->src2, in->src1); break;
                    case IR_ZERO:        printf(" %s -> %%%d\n", tb, in->src1); break;
                    case IR_FIELD_PTR:   printf(" %%%d, #%lld -> %s\n", in->src1, (long long)in->imm_int, tb); break;
                    case IR_INDEX_PTR:   printf(" %%%d[%%%d] -> %s\n", in->src1, in->src2, tb); break;
                    case IR_BOUNDS_CHECK: printf(" %%%d < %%%d (line %lld)\n", in->src1, in->src2, (long long)in->imm_int); break;
                    case IR_NEG: case IR_NOT: case IR_COPY:
                        printf(" %s %%%d\n", tb, in->src1); break;
                    case IR_CAST:
                        printf(" %%%d to %s\n", in->src1, tb); break;
                    case IR_CALL:
                        printf(" @%s(", in->callee);
                        for (size_t a = 0; a < in->arg_count; a++) {
                            if (a > 0) printf(", ");
                            printf("%%%d", in->call_args[a]);
                        }
                        printf(") -> %s\n", tb);
                        break;
                    case IR_CALL_INDIRECT:
                        printf(" %%%d(", in->src1);
                        for (size_t a = 0; a < in->arg_count; a++) {
                            if (a > 0) printf(", ");
                            printf("%%%d", in->call_args[a]);
                        }
                        printf(") -> %s\n", tb);
                        break;
                    case IR_BR:
                        printf(" bb%d\n", in->true_bb); break;
                    case IR_CONDBR:
                        printf(" %%%d ? bb%d : bb%d\n", in->src1, in->true_bb, in->false_bb); break;
                    case IR_RET:
                        if (in->src1 >= 0) printf(" %s %%%d\n", tb, in->src1);
                        else printf(" void\n");
                        break;
                    default:
                        printf(" %s %%%d, %%%d\n", tb, in->src1, in->src2); break;
                }
            }
        }
        printf("}\n\n");
    }
}