#include "ir.h"

static bool ir_has_func(const IrModule *im, const char *name) {
    if (!name) return false;
    for (size_t i = 0; i < im->func_count; i++) {
        if (strcmp(im->funcs[i].name, name) == 0) return true;
    }
    return false;
}

static bool ir_has_global(const IrModule *im, const char *name) {
    if (!name) return false;
    for (size_t i = 0; i < im->global_count; i++) {
        if (strcmp(im->globals[i].name, name) == 0) return true;
    }
    return false;
}

static bool ir_is_term_op(IrOp op) {
    return op == IR_BR || op == IR_CONDBR || op == IR_RET;
}

static void ir_verr(const char *file, const char *fn, int bb, size_t *errs, const char *fmt, ...) {
    (*errs)++;
    fprintf(stderr, "%s: ir-verify error in @%s bb%d: ", file ? file : "<ir>", fn ? fn : "?", bb);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
}

int nx_ir_verify(const IrModule *im) {
    if (!im) return 1;
    size_t errs = 0;

    for (size_t fi = 0; fi < im->func_count; fi++) {
        const IrFunc *fn = &im->funcs[fi];
        if (fn->is_extern || fn->block_count == 0) continue;

        if (fn->reg_count < 0) {
            ir_verr(im->filename, fn->name, 0, &errs, "negative reg_count (%d)", fn->reg_count);
            continue;
        }

        for (size_t p = 0; p < fn->param_count; p++) {
            int pr = fn->param_regs[p];
            if (pr < 0 || pr >= fn->reg_count) {
                ir_verr(im->filename, fn->name, 0, &errs, "param %zu reg %%%d out of range [0..%d)", p, pr, fn->reg_count);
            }
        }

        for (size_t bi = 0; bi < fn->block_count; bi++) {
            const IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;

            bool terminated = false;
            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (in->dead) continue;

                if (terminated) {
                    ir_verr(im->filename, fn->name, blk->id, &errs, "instruction after terminator at index %zu", ii);
                    break;
                }

                if (in->dst >= fn->reg_count) {
                    ir_verr(im->filename, fn->name, blk->id, &errs, "dst reg %%%d >= reg_count %d", in->dst, fn->reg_count);
                }
                if (in->src1 >= fn->reg_count) {
                    ir_verr(im->filename, fn->name, blk->id, &errs, "src1 reg %%%d >= reg_count %d", in->src1, fn->reg_count);
                }
                if (in->src2 >= fn->reg_count) {
                    ir_verr(im->filename, fn->name, blk->id, &errs, "src2 reg %%%d >= reg_count %d", in->src2, fn->reg_count);
                }

                switch (in->op) {
                    case IR_CONST_STR:
                        if (in->imm_int < 0 || (size_t)in->imm_int >= im->string_count) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "string pool index %lld out of bounds (%zu)",
                                    (long long)in->imm_int, im->string_count);
                        }
                        break;
                    case IR_FN_ADDR:
                        if (!ir_has_func(im, in->callee)) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "fn_addr references unknown function '%s'",
                                    in->callee ? in->callee : "<null>");
                        }
                        break;
                    case IR_GLOBAL_ADDR:
                        if (!ir_has_global(im, in->callee)) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "global_addr references unknown global '%s'",
                                    in->callee ? in->callee : "<null>");
                        }
                        break;
                    case IR_ALLOCA:
                        if (in->dst < 0 || !in->type) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "invalid alloca dst or type");
                        }
                        break;
                    case IR_LOAD:
                    case IR_NEG:
                    case IR_NOT:
                    case IR_COPY:
                    case IR_CAST:
                        if (in->dst < 0 || in->src1 < 0) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "unary/load op missing dst or src1");
                        }
                        break;
                    case IR_STORE:
                    case IR_BOUNDS_CHECK:
                        if (in->src1 < 0 || in->src2 < 0) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "store/bounds_check missing src1 or src2");
                        }
                        break;
                    case IR_ZERO:
                        if (in->src1 < 0 && in->dst < 0) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "zero op missing target pointer reg");
                        }
                        break;
                    case IR_FIELD_PTR: {
                        if (in->dst < 0 || in->src1 < 0) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "field_ptr missing dst or src1");
                        } else if (fn->reg_types[in->src1] && fn->reg_types[in->src1]->kind == TY_PTR && fn->reg_types[in->src1]->inner) {
                            const Type *bt = fn->reg_types[in->src1]->inner;
                            if (bt->kind == TY_STRUCT && (in->imm_int < 0 || (size_t)in->imm_int >= bt->field_count)) {
                                ir_verr(im->filename, fn->name, blk->id, &errs,
                                        "field_ptr index %lld out of range for struct %s (%zu fields)",
                                        (long long)in->imm_int, bt->name, bt->field_count);
                            } else if (bt->kind == TY_SLICE && (in->imm_int < 0 || in->imm_int > 1)) {
                                ir_verr(im->filename, fn->name, blk->id, &errs, "field_ptr index %lld out of range for slice",
                                        (long long)in->imm_int);
                            }
                        }
                        break;
                    }
                    case IR_INDEX_PTR:
                    case IR_ADD: case IR_SUB: case IR_MUL: case IR_DIV: case IR_MOD:
                    case IR_BIT_AND: case IR_BIT_OR: case IR_BIT_XOR: case IR_SHL: case IR_SHR:
                    case IR_EQ: case IR_NEQ: case IR_LT: case IR_LTE: case IR_GT: case IR_GTE:
                        if (in->dst < 0 || in->src1 < 0 || in->src2 < 0) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "binary/index op missing operand");
                        }
                        break;
                    case IR_CALL:
                        if (!ir_has_func(im, in->callee)) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "call to unknown function '%s'",
                                    in->callee ? in->callee : "<null>");
                        }
                        for (size_t a = 0; a < in->arg_count; a++) {
                            if (in->call_args[a] < 0 || in->call_args[a] >= fn->reg_count) {
                                ir_verr(im->filename, fn->name, blk->id, &errs, "call arg %zu reg %%%d out of range",
                                        a, in->call_args[a]);
                            }
                        }
                        break;
                    case IR_CALL_INDIRECT:
                        if (in->src1 < 0) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "call_indirect missing callee reg");
                        }
                        for (size_t a = 0; a < in->arg_count; a++) {
                            if (in->call_args[a] < 0 || in->call_args[a] >= fn->reg_count) {
                                ir_verr(im->filename, fn->name, blk->id, &errs, "call_indirect arg %zu reg %%%d out of range",
                                        a, in->call_args[a]);
                            }
                        }
                        break;
                    case IR_BR:
                        if (in->true_bb < 0 || (size_t)in->true_bb >= fn->block_count || fn->blocks[in->true_bb].dead) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "br targets invalid/dead bb%d", in->true_bb);
                        }
                        break;
                    case IR_CONDBR:
                        if (in->src1 < 0) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "condbr missing condition reg");
                        }
                        if (in->true_bb < 0 || (size_t)in->true_bb >= fn->block_count || fn->blocks[in->true_bb].dead) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "condbr true target bb%d invalid/dead", in->true_bb);
                        }
                        if (in->false_bb < 0 || (size_t)in->false_bb >= fn->block_count || fn->blocks[in->false_bb].dead) {
                            ir_verr(im->filename, fn->name, blk->id, &errs, "condbr false target bb%d invalid/dead", in->false_bb);
                        }
                        break;
                    case IR_RET:
                    case IR_CONST_INT:
                    case IR_CONST_FLOAT:
                    case IR_CONST_BOOL:
                    case IR_CONST_NULL:
                        break;
                }

                if (ir_is_term_op(in->op)) terminated = true;
            }

            if (!terminated) {
                ir_verr(im->filename, fn->name, blk->id, &errs, "live block does not end with a terminator");
            }
        }
    }

    return errs == 0 ? 0 : 1;
}