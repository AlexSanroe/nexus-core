#ifndef NEXUS_IR_H
#define NEXUS_IR_H

#include "sema.h"

typedef enum {
    IR_CONST_INT,
    IR_CONST_FLOAT,
    IR_CONST_BOOL,
    IR_CONST_NULL,
    IR_CONST_STR,
    IR_FN_ADDR,
    IR_GLOBAL_ADDR,

    IR_ALLOCA,
    IR_LOAD,
    IR_STORE,
    IR_ZERO,
    IR_FIELD_PTR,
    IR_INDEX_PTR,
    IR_BOUNDS_CHECK,

    IR_ADD, IR_SUB, IR_MUL, IR_DIV, IR_MOD,
    IR_BIT_AND, IR_BIT_OR, IR_BIT_XOR, IR_SHL, IR_SHR,
    IR_NEG, IR_NOT, IR_COPY,
    IR_EQ, IR_NEQ, IR_LT, IR_LTE, IR_GT, IR_GTE,

    IR_CAST,
    IR_CALL,
    IR_CALL_INDIRECT,

    IR_BR,
    IR_CONDBR,
    IR_RET
} IrOp;

typedef struct {
    IrOp op;
    int dst;
    Type *type;
    int src1;
    int src2;
    int64_t imm_int;
    double imm_float;
    bool imm_bool;
    char *callee;
    int *call_args;
    size_t arg_count;
    int true_bb;
    int false_bb;
    int line;
    bool dead;
} IrInst;

typedef struct {
    int id;
    IrInst *insts;
    size_t count;
    size_t cap;
    bool dead;
} IrBlock;

typedef struct {
    char *name;
    Type *ret_type;
    char **param_names;
    Type **param_types;
    int *param_regs;
    size_t param_count;
    bool is_extern;
    bool is_variadic;
    const char *extern_abi;
    IrBlock *blocks;
    size_t block_count;
    size_t block_cap;
    Type **reg_types;
    int reg_count;
    int reg_cap;
} IrFunc;

typedef struct {
    const char *filename;
    Type **structs;
    size_t struct_count;
    char **strings;
    size_t string_count;
    GlobalSym *globals;
    size_t global_count;
    IrFunc *funcs;
    size_t func_count;
} IrModule;

IrModule nx_ir_lower(const Module *mod, const SemaResult *sr);
void nx_ir_optimize(IrModule *im);
void nx_ir_optimize_advanced(IrModule *im);
void nx_ir_prune_dead_functions(IrModule *im);
int nx_ir_verify(const IrModule *im);
void nx_ir_dump(const IrModule *im);

typedef struct {
    int *phys_reg;
    int used_count;
} NxRegAlloc;

void nx_ir_regalloc_linear_scan(const IrFunc *fn, int max_phys_regs, NxRegAlloc *out);
void nx_ir_regalloc_free(NxRegAlloc *ra);

#endif