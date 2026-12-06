/*
 * NEXUS v7.2.0 -- Target #7: Direct Clean-Room Linux ARM64 / AArch64 ELF64 Backend
 * AAPCS64 ABI + Raw Linux AArch64 Syscalls (SVC #0) -- Zero gcc, Zero ld, Zero libc.
 */
#include "codegen.h"

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} A64Buf;

static void ab_reserve(A64Buf *b, size_t extra) {
    while (b->len + extra > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 1024;
        b->data = (uint8_t *)nx_realloc(b->data, b->cap);
    }
}
static void ab_u8(A64Buf *b, uint8_t v) { ab_reserve(b, 1); b->data[b->len++] = v; }
static void ab_u32(A64Buf *b, uint32_t v) {
    ab_u8(b, (uint8_t)(v & 0xFF)); ab_u8(b, (uint8_t)((v >> 8) & 0xFF));
    ab_u8(b, (uint8_t)((v >> 16) & 0xFF)); ab_u8(b, (uint8_t)((v >> 24) & 0xFF));
}
static void ab_u64(A64Buf *b, uint64_t v) { ab_u32(b, (uint32_t)(v & 0xFFFFFFFFULL)); ab_u32(b, (uint32_t)(v >> 32)); }
static void ab_bytes(A64Buf *b, const void *p, size_t n) {
    if (!n) return;
    ab_reserve(b, n);
    memcpy(b->data + b->len, p, n);
    b->len += n;
}
static void ab_zeros(A64Buf *b, size_t n) {
    if (!n) return;
    ab_reserve(b, n);
    memset(b->data + b->len, 0, n);
    b->len += n;
}
static void ab_align(A64Buf *b, size_t a) {
    size_t rem = b->len % a;
    if (rem) ab_zeros(b, a - rem);
}
static void apatch_u32(A64Buf *b, size_t off, uint32_t v) {
    b->data[off + 0] = (uint8_t)(v & 0xFF);
    b->data[off + 1] = (uint8_t)((v >> 8) & 0xFF);
    b->data[off + 2] = (uint8_t)((v >> 16) & 0xFF);
    b->data[off + 3] = (uint8_t)((v >> 24) & 0xFF);
}
static size_t a64_align_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }
static bool a64_is_agg(const Type *t) {
    return t && (t->kind == TY_STRUCT || t->kind == TY_SLICE || t->kind == TY_ARRAY);
}

/* ARM64 Register Helpers: x0-x7 args, x8 sret/syscall, x9-x15 scratch, x29 FP, x30 LR, 31 SP/XZR */
static void a64_mov_imm64(A64Buf *b, uint32_t rd, uint64_t imm) {
    ab_u32(b, 0xD2800000U | (((uint32_t)(imm & 0xFFFFU)) << 5) | rd); /* MOVZ xd, #imm0 */
    for (uint32_t hw = 1; hw < 4; hw++) {
        uint32_t part = (uint32_t)((imm >> (hw * 16)) & 0xFFFFU);
        if (part != 0) ab_u32(b, 0xF2800000U | (hw << 21) | (part << 5) | rd); /* MOVK */
    }
}
static void a64_sub_sp_imm(A64Buf *b, uint64_t sz) {
    if (sz == 0) return;
    if (sz < 4096) {
        ab_u32(b, 0xD10003FFU | ((uint32_t)sz << 10)); /* SUB sp, sp, #sz */
    } else {
        a64_mov_imm64(b, 15, sz);
        ab_u32(b, 0xCB2F63FFU); /* SUB sp, sp, x15, UXTX #0 */
    }
}
static void a64_fp_addr(A64Buf *b, uint32_t rd, uint32_t neg_off) {
    if (neg_off < 4096) {
        ab_u32(b, 0xD1000000U | (neg_off << 10) | (29U << 5) | rd); /* SUB xd, x29, #neg_off */
    } else {
        a64_mov_imm64(b, rd, neg_off);
        ab_u32(b, 0xCB000000U | (rd << 16) | (29U << 5) | rd); /* SUB xd, x29, xd */
    }
}
static void a64_ld_slot(A64Buf *b, uint32_t rd, uint32_t neg_off) {
    a64_fp_addr(b, 15, neg_off);
    ab_u32(b, 0xF9400000U | (15U << 5) | rd); /* LDR xd, [x15] */
}
static void a64_st_slot(A64Buf *b, uint32_t neg_off, uint32_t rs) {
    a64_fp_addr(b, 15, neg_off);
    ab_u32(b, 0xF9000000U | (15U << 5) | rs); /* STR xs, [x15] */
}
static const uint32_t A64_CALLEE_REGS[7] = { 19, 20, 21, 22, 23, 24, 25 };
static void a64_mov_r64(A64Buf *b, uint32_t rd, uint32_t rs) {
    if (rd != rs) ab_u32(b, 0xAA0003E0U | (rs << 16) | rd);
}
static void a64_ld_vreg(A64Buf *b, uint32_t rd, int vreg, const NxRegAlloc *ra, const uint32_t *reg_off) {
    if (vreg >= 0 && ra->phys_reg[vreg] >= 0) a64_mov_r64(b, rd, A64_CALLEE_REGS[ra->phys_reg[vreg]]);
    else a64_ld_slot(b, rd, reg_off[vreg]);
}
static void a64_st_vreg(A64Buf *b, int vreg, uint32_t rs, const NxRegAlloc *ra, const uint32_t *reg_off) {
    if (vreg >= 0 && ra->phys_reg[vreg] >= 0) a64_mov_r64(b, A64_CALLEE_REGS[ra->phys_reg[vreg]], rs);
    else a64_st_slot(b, reg_off[vreg], rs);
}
static void a64_emit_epilogue(A64Buf *b, const NxRegAlloc *ra, const uint32_t *save_off) {
    for (int k = ra->used_count - 1; k >= 0; k--) a64_ld_slot(b, A64_CALLEE_REGS[k], save_off[k]);
    ab_u32(b, 0x910003BFU); /* MOV sp, x29 */
    ab_u32(b, 0xA8C17BFDU); /* LDP x29, x30, [sp], #16 */
    ab_u32(b, 0xD65F03C0U); /* RET */
}
static void a64_narrow(A64Buf *b, uint32_t rd, const Type *t) {
    if (!t) return;
    switch (t->kind) {
        case TY_BOOL:
            ab_u32(b, 0xF100001FU | (rd << 5));            /* CMP xd, #0 */
            ab_u32(b, 0x9A9F07E0U | (0U << 12) | rd);      /* CSET xd, NE (inv(1)=0) */
            break;
        case TY_I8:  ab_u32(b, 0x93401C00U | (rd << 5) | rd); break; /* SXTB xd, wd */
        case TY_U8:  ab_u32(b, 0x53001C00U | (rd << 5) | rd); break; /* UXTB wd, wd */
        case TY_I16: ab_u32(b, 0x93403C00U | (rd << 5) | rd); break; /* SXTH xd, wd */
        case TY_U16: ab_u32(b, 0x53003C00U | (rd << 5) | rd); break; /* UXTH wd, wd */
        case TY_I32: ab_u32(b, 0x93407C00U | (rd << 5) | rd); break; /* SXTW xd, wd */
        case TY_U32: ab_u32(b, 0x2A0003E0U | (rd << 16) | rd); break; /* MOV wd, wd (zero-ext) */
        default: break;
    }
}
static void a64_load_typed(A64Buf *b, uint32_t rd, uint32_t raddr, const Type *t) {
    switch (t->kind) {
        case TY_I8:  ab_u32(b, 0x39800000U | (raddr << 5) | rd); break; /* LDRSB xd, [rn] */
        case TY_U8:
        case TY_BOOL: ab_u32(b, 0x39400000U | (raddr << 5) | rd); break; /* LDRB wd, [rn] */
        case TY_I16: ab_u32(b, 0x79800000U | (raddr << 5) | rd); break; /* LDRSH xd, [rn] */
        case TY_U16: ab_u32(b, 0x79400000U | (raddr << 5) | rd); break; /* LDRH wd, [rn] */
        case TY_I32: ab_u32(b, 0xB9800000U | (raddr << 5) | rd); break; /* LDRSW xd, [rn] */
        case TY_U32:
        case TY_F32: ab_u32(b, 0xB9400000U | (raddr << 5) | rd); break; /* LDR wd, [rn] */
        default:     ab_u32(b, 0xF9400000U | (raddr << 5) | rd); break; /* LDR xd, [rn] */
    }
}
static void a64_store_typed(A64Buf *b, uint32_t raddr, uint32_t rval, const Type *t) {
    size_t sz = t ? t->size : 8;
    if (sz == 1)      ab_u32(b, 0x39000000U | (raddr << 5) | rval); /* STRB */
    else if (sz == 2) ab_u32(b, 0x79000000U | (raddr << 5) | rval); /* STRH */
    else if (sz == 4) ab_u32(b, 0xB9000000U | (raddr << 5) | rval); /* STR w */
    else              ab_u32(b, 0xF9000000U | (raddr << 5) | rval); /* STR x */
}
/* Byte copy [x12] -> [x13], length n (uses x14, x15) */
static void a64_memcpy_x12_x13(A64Buf *b, size_t n) {
    if (!n) return;
    a64_mov_imm64(b, 14, n);
    /* loop (5 insts = 20B): LDRB w15,[x12],#1; STRB w15,[x13],#1; SUBS x14,x14,#1; B.NE -12 */
    ab_u32(b, 0x3840158FU); /* LDRB w15, [x12], #1 */
    ab_u32(b, 0x380015AFU); /* STRB w15, [x13], #1 */
    ab_u32(b, 0xF10005CEU); /* SUBS x14, x14, #1 */
    ab_u32(b, 0x54FFFFA1U); /* B.NE -3 insts */
}
static void a64_memzero_x13(A64Buf *b, size_t n) {
    if (!n) return;
    a64_mov_imm64(b, 14, n);
    ab_u32(b, 0x380015BFU); /* STRB wzr, [x13], #1 */
    ab_u32(b, 0xF10005CEU); /* SUBS x14, x14, #1 */
    ab_u32(b, 0x54FFFFC1U); /* B.NE -2 insts */
}

static void a64_emit_simd_neg(A64Buf *b, const Type *t, uint32_t src_off, uint32_t dst_off) {
    a64_fp_addr(b, 12, src_off);
    a64_fp_addr(b, 14, dst_off);
    size_t chunks = (t->size == 32) ? 2 : 1;
    bool is_flt = (t->inner && ty_is_float(t->inner));
    for (size_t c = 0; c < chunks; c++) {
        uint32_t imm = (uint32_t)(c << 10);
        ab_u32(b, 0x3DC00000U | imm | (12U << 5) | 0U); /* LDR q0, [x12, #c*16] */
        ab_u32(b, is_flt ? 0x6EA0F800U : 0x6EE0B800U); /* FNEG.4S / NEG.2D */
        ab_u32(b, 0x3D800000U | imm | (14U << 5) | 0U); /* STR q0, [x14, #c*16] */
    }
}

static void a64_emit_simd_binop(A64Buf *b, IrOp op, const Type *t, uint32_t s1_off, uint32_t s2_off, uint32_t dst_off) {
    a64_fp_addr(b, 12, s1_off);
    a64_fp_addr(b, 13, s2_off);
    size_t chunks = (t->size == 32) ? 2 : 1;
    bool is_flt = (t->inner && ty_is_float(t->inner));
    if (op == IR_EQ || op == IR_NEQ) {
        ab_u32(b, 0x3DC00000U | (12U << 5) | 0U);
        ab_u32(b, 0x3DC00000U | (13U << 5) | 1U);
        ab_u32(b, is_flt ? 0x4E21E400U : 0x6EE18C00U); /* FCMEQ.4S / CMEQ.2D v0, v0, v1 */
        if (chunks == 2) {
            ab_u32(b, 0x3DC00400U | (12U << 5) | 2U);
            ab_u32(b, 0x3DC00400U | (13U << 5) | 3U);
            ab_u32(b, is_flt ? 0x4E23E442U : 0x6EE38C42U); /* FCMEQ/CMEQ v2, v2, v3 */
            ab_u32(b, 0x4E221C00U); /* AND v0.16B, v0.16B, v2.16B */
        }
        ab_u32(b, 0x4E083C09U); /* UMOV x9, v0.D[0] */
        ab_u32(b, 0x4E183C0AU); /* UMOV x10, v0.D[1] */
        ab_u32(b, 0x8A0A0129U); /* AND x9, x9, x10 */
        ab_u32(b, 0xB100053FU); /* CMN x9, #1 */
        ab_u32(b, (op == IR_EQ) ? 0x9A9F17E9U : 0x9A9F07E9U);
        a64_st_slot(b, dst_off, 9);
        return;
    }
    a64_fp_addr(b, 14, dst_off);
    if (!is_flt && (op == IR_MUL || op == IR_SHL || op == IR_SHR)) {
        for (size_t lane = 0; lane < t->simd_lanes; lane++) {
            uint32_t imm = (uint32_t)(lane << 10);
            ab_u32(b, 0xF9400000U | imm | (12U << 5) | 9U);
            ab_u32(b, 0xF9400000U | imm | (13U << 5) | 10U);
            if (op == IR_MUL) ab_u32(b, 0x9B0A7D29U);
            else if (op == IR_SHL) ab_u32(b, 0x9ACA2129U);
            else ab_u32(b, 0x9ACA2929U);
            ab_u32(b, 0xF9000000U | imm | (14U << 5) | 9U);
        }
        return;
    }
    uint32_t opc = is_flt
        ? ((op == IR_ADD) ? 0x4E21D400U : (op == IR_SUB) ? 0x4EA1D400U : (op == IR_MUL) ? 0x6E21DC00U : 0x6E21FC00U)
        : ((op == IR_ADD) ? 0x4EE18400U : (op == IR_SUB) ? 0x6EE18400U :
           (op == IR_BIT_AND) ? 0x4E211C00U : (op == IR_BIT_OR) ? 0x4EA11C00U : 0x6E211C00U);
    for (size_t c = 0; c < chunks; c++) {
        uint32_t imm = (uint32_t)(c << 10);
        ab_u32(b, 0x3DC00000U | imm | (12U << 5) | 0U);
        ab_u32(b, 0x3DC00000U | imm | (13U << 5) | 1U);
        ab_u32(b, opc);
        ab_u32(b, 0x3D800000U | imm | (14U << 5) | 0U);
    }
}

typedef enum { A64_REL_BL_FN, A64_REL_ADRP_FN, A64_REL_ADRP_STR, A64_REL_ADRP_GLOB } A64RelKind;
typedef struct { size_t patch_off; A64RelKind kind; size_t index; uint32_t rd; } A64Reloc;
typedef struct { size_t patch_off; int target_bb; bool is_cbnz; uint32_t rt; } A64BbFix;

static void a64_add_reloc(A64Reloc **r, size_t *cnt, size_t *cap, size_t off, A64RelKind k, size_t idx, uint32_t rd) {
    if (*cnt == *cap) { *cap = *cap ? *cap * 2 : 64; *r = (A64Reloc *)nx_realloc(*r, *cap * sizeof(A64Reloc)); }
    (*r)[(*cnt)++] = (A64Reloc){ off, k, idx, rd };
}

static int arm64_linux_syscall(const char *name) {
    if (strcmp(name, "sys_read") == 0)  return 63;
    if (strcmp(name, "sys_write") == 0) return 64;
    if (strcmp(name, "sys_close") == 0) return 57;
    if (strcmp(name, "sys_brk") == 0)   return 214;
    if (strcmp(name, "sys_exit") == 0)  return 93;
    return -1;
}

static int arm64_darwin_syscall(const char *name) {
    if (strcmp(name, "sys_read") == 0)  return 3;
    if (strcmp(name, "sys_write") == 0) return 4;
    if (strcmp(name, "sys_open") == 0)  return 5;
    if (strcmp(name, "sys_close") == 0) return 6;
    if (strcmp(name, "sys_brk") == 0)   return 197;
    if (strcmp(name, "sys_exit") == 0)  return 1;
    return -1;
}

int nx_codegen_a64_sysv(const IrModule *im, bool is_darwin, NxMachRawImg *out) {
    memset(out, 0, sizeof(*out));
    size_t *def_idxs = NULL;
    size_t def_cnt = 0;
    int main_idx = -1;
    const IrFunc *main_ir = NULL;

    for (size_t i = 0; i < im->func_count; i++) {
        if (!im->funcs[i].is_extern) {
            if (strcmp(im->funcs[i].name, "main") == 0) {
                main_idx = (int)def_cnt;
                main_ir = &im->funcs[i];
            }
            def_idxs = (size_t *)nx_realloc(def_idxs, (def_cnt + 1) * sizeof(size_t));
            def_idxs[def_cnt++] = i;
        }
    }
    if (main_idx < 0) {
        fprintf(stderr, "nexusc %s: no 'main' function found for ARM64 executable\n",
                is_darwin ? "macho-arm64" : "arm64");
        free(def_idxs);
        return 1;
    }

    A64Buf rodata = {0}, data = {0}, code = {0};
    size_t *str_offs = im->string_count ? (size_t *)nx_alloc(im->string_count * sizeof(size_t)) : NULL;
    for (size_t i = 0; i < im->string_count; i++) {
        str_offs[i] = rodata.len;
        ab_bytes(&rodata, im->strings[i], strlen(im->strings[i]) + 1);
    }
    size_t *glob_offs = im->global_count ? (size_t *)nx_alloc(im->global_count * sizeof(size_t)) : NULL;
    for (size_t i = 0; i < im->global_count; i++) {
        ab_align(&data, 8);
        glob_offs[i] = data.len;
        const GlobalSym *g = &im->globals[i];
        uint64_t raw = 0;
        if (g->is_null) raw = 0;
        else if (g->type->kind == TY_BOOL) raw = g->bv ? 1 : 0;
        else if (g->type->kind == TY_F32) { float fv = (float)g->fv; memcpy(&raw, &fv, 4); }
        else if (g->type->kind == TY_F64) { double dv = g->fv; memcpy(&raw, &dv, 8); }
        else raw = (uint64_t)g->iv;
        ab_u64(&data, raw);
    }
    if (data.len == 0) ab_zeros(&data, 16);

    A64Reloc *rels = NULL;
    size_t rel_cnt = 0, rel_cap = 0;
    size_t *fn_offs = (size_t *)nx_alloc(def_cnt * sizeof(size_t));
    NxDbgFunc *dbg_funcs = (NxDbgFunc *)nx_alloc((def_cnt + 1) * sizeof(NxDbgFunc));
    NxDbgLineVec dbg_lines = {0};
    dbg_funcs[0] = (NxDbgFunc){ "_start", 0ULL, 0ULL };

    /* _start (Linux/Darwin AArch64): BL main; [MOV x0,#0 if void]; MOV x8/x16, #exit; SVC #0/#0x80 */
    a64_add_reloc(&rels, &rel_cnt, &rel_cap, code.len, A64_REL_BL_FN, (size_t)main_idx, 0);
    ab_u32(&code, 0x94000000U); /* BL main */
    if (!main_ir->ret_type || main_ir->ret_type->kind == TY_VOID) a64_mov_imm64(&code, 0, 0);
    a64_mov_imm64(&code, is_darwin ? 16U : 8U, is_darwin ? 1U : 93U); /* SYS_exit */
    ab_u32(&code, is_darwin ? 0xD4001001U : 0xD4000001U);  /* SVC #0x80 / #0 */
    dbg_funcs[0].code_size = (uint64_t)code.len;
    ab_align(&code, 16);

    for (size_t df = 0; df < def_cnt; df++) {
        const IrFunc *fn = &im->funcs[def_idxs[df]];
        ab_align(&code, 16);
        fn_offs[df] = code.len;
        dbg_funcs[df + 1] = (NxDbgFunc){ fn->name, (uint64_t)code.len, 0ULL };
        bool has_sret = a64_is_agg(fn->ret_type);

        uint32_t sc = 0, sret_off = 0;
        if (has_sret) { sc += 8; sret_off = sc; }

        NxRegAlloc ra;
        nx_ir_regalloc_linear_scan(fn, 7, &ra);
        uint32_t save_off[7] = {0};

        uint32_t *reg_off = fn->reg_count ? (uint32_t *)nx_alloc((size_t)fn->reg_count * sizeof(uint32_t)) : NULL;
        uint32_t *alloca_off = fn->reg_count ? (uint32_t *)nx_alloc((size_t)fn->reg_count * sizeof(uint32_t)) : NULL;
        for (int r = 0; r < fn->reg_count; r++) {
            if (ra.phys_reg[r] >= 0) continue;
            const Type *rt = fn->reg_types[r];
            size_t sz = (rt && a64_is_agg(rt)) ? a64_align_up(rt->size ? rt->size : 8, 8) : 8;
            sc += (uint32_t)sz;
            reg_off[r] = sc;
        }
        for (int k = 0; k < ra.used_count; k++) { sc += 8; save_off[k] = sc; }
        size_t max_stk_args = 0, max_acopy = 0;
        for (size_t bi = 0; bi < fn->block_count; bi++) {
            const IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (in->dead) continue;
                if (in->op == IR_ALLOCA) {
                    sc += (uint32_t)a64_align_up(in->type && in->type->size ? in->type->size : 8, 8);
                    alloca_off[in->dst] = sc;
                } else if (in->op == IR_CALL || in->op == IR_CALL_INDIRECT) {
                    if (in->arg_count > max_stk_args) max_stk_args = in->arg_count;
                    size_t cb = (a64_is_agg(in->type) && in->dst < 0) ? a64_align_up(in->type->size, 8) : 0;
                    for (size_t a = 0; a < in->arg_count; a++) {
                        if (a64_is_agg(fn->reg_types[in->call_args[a]])) cb += a64_align_up(fn->reg_types[in->call_args[a]]->size, 8);
                    }
                    if (cb > max_acopy) max_acopy = cb;
                }
            }
        }
        uint32_t acopy_base = 0;
        if (max_acopy > 0) { sc += (uint32_t)a64_align_up(max_acopy, 8); acopy_base = sc; }
        size_t frame_sz = a64_align_up((size_t)sc + max_stk_args * 8 + 16, 16);

        /* Prologue: STP x29, x30, [sp, #-16]!; MOV x29, sp; SUB sp, sp, #frame_sz */
        ab_u32(&code, 0xA9BF7BFDU);
        ab_u32(&code, 0x910003FDU);
        a64_sub_sp_imm(&code, frame_sz);
        for (int k = 0; k < ra.used_count; k++) a64_st_slot(&code, save_off[k], A64_CALLEE_REGS[k]);

        if (has_sret) a64_st_slot(&code, sret_off, 8); /* x8 holds indirect return addr */
        size_t islot = 0, fslot = 0, stk_in = 0;
        for (size_t p = 0; p < fn->param_count; p++) {
            const Type *pt = fn->param_types[p];
            int preg = fn->param_regs[p];
            if (a64_is_agg(pt)) {
                if (islot < 8) {
                    uint32_t sr = (uint32_t)(islot++);
                    ab_u32(&code, 0xAA0003E0U | (sr << 16) | 12U); /* MOV x12, xsr */
                } else {
                    uint32_t off = (uint32_t)(16 + (stk_in++) * 8);
                    a64_mov_imm64(&code, 15, off);
                    ab_u32(&code, 0x8B0F03AFU); /* ADD x15, x29, x15 */
                    ab_u32(&code, 0xF94001ECU); /* LDR x12, [x15] */
                }
                a64_fp_addr(&code, 13, reg_off[preg]);
                a64_memcpy_x12_x13(&code, pt->size);
            } else if (ty_is_float(pt)) {
                if (fslot < 8) {
                    uint32_t fr = (uint32_t)(fslot++);
                    if (pt->kind == TY_F32) ab_u32(&code, 0x1E260000U | (fr << 5) | 9U);
                    else                    ab_u32(&code, 0x9E660000U | (fr << 5) | 9U);
                    a64_st_slot(&code, reg_off[preg], 9);
                } else {
                    uint32_t off = (uint32_t)(16 + (stk_in++) * 8);
                    a64_mov_imm64(&code, 15, off);
                    ab_u32(&code, 0x8B0F03AFU);
                    ab_u32(&code, 0xF94001E9U);
                    a64_st_slot(&code, reg_off[preg], 9);
                }
            } else {
                if (islot < 8) {
                    a64_st_vreg(&code, preg, (uint32_t)(islot++), &ra, reg_off);
                } else {
                    uint32_t off = (uint32_t)(16 + (stk_in++) * 8);
                    a64_mov_imm64(&code, 15, off);
                    ab_u32(&code, 0x8B0F03AFU);
                    ab_u32(&code, 0xF94001E9U);
                    a64_st_vreg(&code, preg, 9, &ra, reg_off);
                }
            }
        }

        int max_bb = 0;
        for (size_t bi = 0; bi < fn->block_count; bi++) if (fn->blocks[bi].id > max_bb) max_bb = fn->blocks[bi].id;
        size_t *bb_offs = (size_t *)nx_alloc((size_t)(max_bb + 1) * sizeof(size_t));
        A64BbFix *bfix = NULL; size_t bfix_cnt = 0, bfix_cap = 0;

        for (size_t bi = 0; bi < fn->block_count; bi++) {
            const IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            bb_offs[blk->id] = code.len;

            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (in->dead) continue;
                nx_dbg_push_line(&dbg_lines, (uint64_t)code.len, in->line);

                switch (in->op) {
                    case IR_CONST_INT:
                        a64_mov_imm64(&code, 9, (uint64_t)in->imm_int);
                        a64_narrow(&code, 9, in->type);
                        a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        break;
                    case IR_CONST_FLOAT: {
                        uint64_t bits = 0;
                        if (in->type->kind == TY_F32) { float f = (float)in->imm_float; memcpy(&bits, &f, 4); }
                        else { double d = in->imm_float; memcpy(&bits, &d, 8); }
                        a64_mov_imm64(&code, 9, bits);
                        a64_st_slot(&code, reg_off[in->dst], 9);
                        break;
                    }
                    case IR_CONST_BOOL:
                        if (in->dst >= 0 && ra.phys_reg[in->dst] >= 0) {
                            a64_mov_imm64(&code, A64_CALLEE_REGS[ra.phys_reg[in->dst]], in->imm_bool ? 1ULL : 0ULL);
                        } else {
                            a64_mov_imm64(&code, 9, in->imm_bool ? 1ULL : 0ULL);
                            a64_st_slot(&code, reg_off[in->dst], 9);
                        }
                        break;
                    case IR_CONST_NULL:
                        if (in->dst >= 0 && ra.phys_reg[in->dst] >= 0) {
                            a64_mov_imm64(&code, A64_CALLEE_REGS[ra.phys_reg[in->dst]], 0ULL);
                        } else {
                            a64_mov_imm64(&code, 9, 0ULL);
                            a64_st_slot(&code, reg_off[in->dst], 9);
                        }
                        break;
                    case IR_CONST_STR:
                        a64_add_reloc(&rels, &rel_cnt, &rel_cap, code.len, A64_REL_ADRP_STR, (size_t)in->imm_int, 9);
                        ab_u32(&code, 0x90000009U); /* ADRP x9, ... */
                        ab_u32(&code, 0x91000129U); /* ADD x9, x9, #off */
                        a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        break;
                    case IR_GLOBAL_ADDR: {
                        size_t gi = 0;
                        for (size_t k = 0; k < im->global_count; k++) if (strcmp(im->globals[k].name, in->callee) == 0) { gi = k; break; }
                        a64_add_reloc(&rels, &rel_cnt, &rel_cap, code.len, A64_REL_ADRP_GLOB, gi, 9);
                        ab_u32(&code, 0x90000009U);
                        ab_u32(&code, 0x91000129U);
                        a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        break;
                    }
                    case IR_FN_ADDR: {
                        size_t di = 0;
                        for (size_t k = 0; k < def_cnt; k++) if (strcmp(im->funcs[def_idxs[k]].name, in->callee) == 0) { di = k; break; }
                        a64_add_reloc(&rels, &rel_cnt, &rel_cap, code.len, A64_REL_ADRP_FN, di, 9);
                        ab_u32(&code, 0x90000009U);
                        ab_u32(&code, 0x91000129U);
                        a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        break;
                    }
                    case IR_ALLOCA:
                        a64_fp_addr(&code, 9, alloca_off[in->dst]);
                        a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        break;
                    case IR_COPY:
                        if (in->dst >= 0 && in->src1 >= 0 && in->dst != in->src1) {
                            if (in->type && a64_is_agg(in->type)) {
                                a64_fp_addr(&code, 12, reg_off[in->src1]);
                                a64_fp_addr(&code, 13, reg_off[in->dst]);
                                a64_memcpy_x12_x13(&code, in->type->size);
                            } else {
                                int ps = ra.phys_reg[in->src1], pd = ra.phys_reg[in->dst];
                                if (ps >= 0 && pd >= 0) a64_mov_r64(&code, A64_CALLEE_REGS[pd], A64_CALLEE_REGS[ps]);
                                else if (ps >= 0) a64_st_slot(&code, reg_off[in->dst], A64_CALLEE_REGS[ps]);
                                else if (pd >= 0) a64_ld_slot(&code, A64_CALLEE_REGS[pd], reg_off[in->src1]);
                                else { a64_ld_slot(&code, 9, reg_off[in->src1]); a64_st_slot(&code, reg_off[in->dst], 9); }
                            }
                        }
                        break;
                    case IR_LOAD:
                        if (a64_is_agg(in->type)) {
                            a64_ld_vreg(&code, 12, in->src1, &ra, reg_off);
                            a64_fp_addr(&code, 13, reg_off[in->dst]);
                            a64_memcpy_x12_x13(&code, in->type->size);
                        } else {
                            a64_ld_vreg(&code, 10, in->src1, &ra, reg_off);
                            a64_load_typed(&code, 9, 10, in->type);
                            a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        }
                        break;
                    case IR_STORE:
                        if (a64_is_agg(in->type)) {
                            a64_fp_addr(&code, 12, reg_off[in->src2]);
                            a64_ld_vreg(&code, 13, in->src1, &ra, reg_off);
                            a64_memcpy_x12_x13(&code, in->type->size);
                        } else {
                            a64_ld_vreg(&code, 10, in->src1, &ra, reg_off);
                            a64_ld_vreg(&code, 9, in->src2, &ra, reg_off);
                            a64_store_typed(&code, 10, 9, in->type);
                        }
                        break;
                    case IR_ZERO:
                        a64_ld_vreg(&code, 13, in->src1, &ra, reg_off);
                        a64_memzero_x13(&code, in->type->size ? in->type->size : 8);
                        break;
                    case IR_FIELD_PTR: {
                        const Type *bt = fn->reg_types[in->src1]->inner;
                        size_t foff = (bt->kind == TY_STRUCT) ? bt->fields[in->imm_int].offset : (size_t)(in->imm_int == 0 ? 0 : 8);
                        a64_ld_vreg(&code, 9, in->src1, &ra, reg_off);
                        if (foff > 0) {
                            a64_mov_imm64(&code, 10, foff);
                            ab_u32(&code, 0x8B0A0129U); /* ADD x9, x9, x10 */
                        }
                        a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        break;
                    }
                    case IR_INDEX_PTR: {
                        size_t esz = in->type->inner->size ? in->type->inner->size : 1;
                        a64_ld_vreg(&code, 9, in->src2, &ra, reg_off);
                        if (esz > 1) {
                            a64_mov_imm64(&code, 10, esz);
                            ab_u32(&code, 0x9B0A7D29U); /* MUL x9, x9, x10 */
                        }
                        a64_ld_vreg(&code, 10, in->src1, &ra, reg_off);
                        ab_u32(&code, 0x8B0A0129U); /* ADD x9, x9, x10 */
                        a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        break;
                    }
                    case IR_BOUNDS_CHECK:
                        a64_ld_vreg(&code, 9, in->src1, &ra, reg_off);
                        a64_ld_vreg(&code, 10, in->src2, &ra, reg_off);
                        ab_u32(&code, 0xEB0A013FU); /* CMP x9, x10 */
                        ab_u32(&code, 0x54000083U); /* B.LO +4 insts */
                        a64_mov_imm64(&code, 0, 101);
                        a64_mov_imm64(&code, is_darwin ? 16U : 8U, is_darwin ? 1U : 93U);
                        ab_u32(&code, is_darwin ? 0xD4001001U : 0xD4000001U); /* SVC */
                        break;
                    case IR_NEG:
                        if (in->type && in->type->is_simd) {
                            a64_emit_simd_neg(&code, in->type, reg_off[in->src1], reg_off[in->dst]);
                            break;
                        }
                        a64_ld_vreg(&code, 9, in->src1, &ra, reg_off);
                        if (ty_is_float(in->type)) {
                            bool f64 = (in->type->kind == TY_F64);
                            ab_u32(&code, (f64 ? 0x9E670000U : 0x1E270000U) | (9U << 5) | 0U);
                            ab_u32(&code, (f64 ? 0x1E614000U : 0x1E214000U));
                            ab_u32(&code, (f64 ? 0x9E660000U : 0x1E260000U) | 9U);
                        } else {
                            ab_u32(&code, 0xCB0903E9U); /* NEG x9, x9 */
                            a64_narrow(&code, 9, in->type);
                        }
                        a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        break;
                    case IR_NOT:
                        a64_ld_vreg(&code, 9, in->src1, &ra, reg_off);
                        ab_u32(&code, 0xF100013FU); /* CMP x9, #0 */
                        ab_u32(&code, 0x9A9F17E9U); /* CSET x9, EQ */
                        a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        break;
                    case IR_CAST: {
                        const Type *st = fn->reg_types[in->src1], *dt = in->type;
                        bool sf = ty_is_float(st), df = ty_is_float(dt);
                        a64_ld_vreg(&code, 9, in->src1, &ra, reg_off);
                        if (sf && df) {
                            if (st->kind == TY_F32 && dt->kind == TY_F64) {
                                ab_u32(&code, 0x1E270120U); /* FMOV s0, w9 */
                                ab_u32(&code, 0x1E22C000U); /* FCVT d0, s0 */
                                ab_u32(&code, 0x9E660009U); /* FMOV x9, d0 */
                            } else if (st->kind == TY_F64 && dt->kind == TY_F32) {
                                ab_u32(&code, 0x9E670120U); /* FMOV d0, x9 */
                                ab_u32(&code, 0x1E624000U); /* FCVT s0, d0 */
                                ab_u32(&code, 0x1E260009U); /* FMOV w9, s0 */
                            }
                        } else if (!sf && df) {
                            if (dt->kind == TY_F32) {
                                ab_u32(&code, 0x9E220120U); /* SCVTF s0, x9 */
                                ab_u32(&code, 0x1E260009U);
                            } else {
                                ab_u32(&code, 0x9E620120U); /* SCVTF d0, x9 */
                                ab_u32(&code, 0x9E660009U);
                            }
                        } else if (sf && !df) {
                            if (st->kind == TY_F32) {
                                ab_u32(&code, 0x1E270120U);
                                ab_u32(&code, 0x9E380009U); /* FCVTZS x9, s0 */
                            } else {
                                ab_u32(&code, 0x9E670120U);
                                ab_u32(&code, 0x9E780009U); /* FCVTZS x9, d0 */
                            }
                            a64_narrow(&code, 9, dt);
                        } else {
                            a64_narrow(&code, 9, dt);
                        }
                        a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        break;
                    }
                    case IR_CALL:
                    case IR_CALL_INDIRECT: {
                        if (in->op == IR_CALL && strcmp(in->callee, "__nx_cpu_feat") == 0) {
                            if (in->arg_count > 0) a64_ld_vreg(&code, 9, in->call_args[0], &ra, reg_off);
                            else a64_mov_imm64(&code, 9, 0);
                            ab_u32(&code, 0x7100113FU); /* CMP w9, #4 (NEON) */
                            ab_u32(&code, 0x9A9F17E9U); /* CSET x9, EQ */
                            if (in->dst >= 0) a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                            break;
                        }
                        bool csret = a64_is_agg(in->type);
                        uint32_t ac = acopy_base;
                        uint32_t sret_dst = 0;
                        if (csret) {
                            if (in->dst >= 0) sret_dst = reg_off[in->dst];
                            else { sret_dst = ac; ac -= (uint32_t)a64_align_up(in->type->size, 8); }
                        }
                        uint32_t *coffs = in->arg_count ? (uint32_t *)nx_alloc(in->arg_count * sizeof(uint32_t)) : NULL;
                        for (size_t a = 0; a < in->arg_count; a++) {
                            const Type *at = fn->reg_types[in->call_args[a]];
                            if (a64_is_agg(at)) {
                                coffs[a] = ac; ac -= (uint32_t)a64_align_up(at->size, 8);
                                a64_fp_addr(&code, 12, reg_off[in->call_args[a]]);
                                a64_fp_addr(&code, 13, coffs[a]);
                                a64_memcpy_x12_x13(&code, at->size);
                            }
                        }
                        if (csret) a64_fp_addr(&code, 8, sret_dst);
                        size_t ci = 0, cf = 0, cstk = 0;
                        for (size_t a = 0; a < in->arg_count; a++) {
                            const Type *at = fn->reg_types[in->call_args[a]];
                            if (a64_is_agg(at)) {
                                if (ci < 8) a64_fp_addr(&code, (uint32_t)(ci++), coffs[a]);
                                else {
                                    a64_fp_addr(&code, 9, coffs[a]);
                                    ab_u32(&code, 0xF90003E9U | ((uint32_t)(cstk++) << 10)); /* STR x9, [sp, #cstk*8] */
                                }
                            } else if (ty_is_float(at)) {
                                a64_ld_slot(&code, 9, reg_off[in->call_args[a]]);
                                if (cf < 8) {
                                    uint32_t fr = (uint32_t)(cf++);
                                    ab_u32(&code, (at->kind == TY_F32 ? 0x1E270000U : 0x9E670000U) | (9U << 5) | fr);
                                } else {
                                    ab_u32(&code, 0xF90003E9U | ((uint32_t)(cstk++) << 10));
                                }
                            } else {
                                if (ci < 8) a64_ld_vreg(&code, (uint32_t)(ci++), in->call_args[a], &ra, reg_off);
                                else {
                                    a64_ld_vreg(&code, 9, in->call_args[a], &ra, reg_off);
                                    ab_u32(&code, 0xF90003E9U | ((uint32_t)(cstk++) << 10));
                                }
                            }
                        }
                        free(coffs);

                        if (in->op == IR_CALL_INDIRECT) {
                            a64_ld_vreg(&code, 9, in->src1, &ra, reg_off);
                            ab_u32(&code, 0xD63F0120U); /* BLR x9 */
                        } else {
                            int sysno = is_darwin ? arm64_darwin_syscall(in->callee) : arm64_linux_syscall(in->callee);
                            if (sysno >= 0) {
                                a64_mov_imm64(&code, is_darwin ? 16U : 8U, (uint64_t)sysno);
                                ab_u32(&code, is_darwin ? 0xD4001001U : 0xD4000001U); /* SVC #0x80 / #0 */
                            } else {
                                int d_idx = -1;
                                for (size_t k = 0; k < def_cnt; k++) if (strcmp(im->funcs[def_idxs[k]].name, in->callee) == 0) { d_idx = (int)k; break; }
                                if (d_idx < 0) {
                                    fprintf(stderr, "nexusc %s: unresolved extern '%s'\n",
                                            is_darwin ? "macho-arm64" : "arm64", in->callee);
                                    nx_ir_regalloc_free(&ra);
                                    free(bfix); free(bb_offs); free(reg_off); free(alloca_off);
                                    free(def_idxs); free(fn_offs); free(str_offs); free(glob_offs);
                                    free(rels); free(dbg_funcs); free(dbg_lines.items);
                                    free(code.data); free(rodata.data); free(data.data);
                                    return 1;
                                }
                                a64_add_reloc(&rels, &rel_cnt, &rel_cap, code.len, A64_REL_BL_FN, (size_t)d_idx, 0);
                                ab_u32(&code, 0x94000000U); /* BL fn */
                            }
                        }
                        if (in->dst >= 0 && !csret) {
                            if (ty_is_float(in->type)) {
                                ab_u32(&code, (in->type->kind == TY_F32 ? 0x1E260000U : 0x9E660000U) | 9U);
                                a64_st_slot(&code, reg_off[in->dst], 9);
                            } else {
                                a64_st_vreg(&code, in->dst, 0, &ra, reg_off);
                            }
                        }
                        break;
                    }
                    case IR_BR:
                        if (bfix_cnt == bfix_cap) { bfix_cap = bfix_cap ? bfix_cap * 2 : 32; bfix = (A64BbFix *)nx_realloc(bfix, bfix_cap * sizeof(A64BbFix)); }
                        bfix[bfix_cnt++] = (A64BbFix){ code.len, in->true_bb, false, 0 };
                        ab_u32(&code, 0x14000000U); /* B target */
                        break;
                    case IR_CONDBR:
                        a64_ld_vreg(&code, 9, in->src1, &ra, reg_off);
                        if (bfix_cnt + 2 > bfix_cap) { bfix_cap = bfix_cap ? bfix_cap * 2 + 2 : 32; bfix = (A64BbFix *)nx_realloc(bfix, bfix_cap * sizeof(A64BbFix)); }
                        bfix[bfix_cnt++] = (A64BbFix){ code.len, in->true_bb, true, 9 };
                        ab_u32(&code, 0xB5000009U); /* CBNZ x9, true_bb */
                        bfix[bfix_cnt++] = (A64BbFix){ code.len, in->false_bb, false, 0 };
                        ab_u32(&code, 0x14000000U); /* B false_bb */
                        break;
                    case IR_RET:
                        if (in->src1 >= 0) {
                            if (has_sret) {
                                a64_fp_addr(&code, 12, reg_off[in->src1]);
                                a64_ld_slot(&code, 13, sret_off);
                                a64_memcpy_x12_x13(&code, fn->ret_type->size);
                            } else if (ty_is_float(fn->ret_type)) {
                                a64_ld_slot(&code, 9, reg_off[in->src1]);
                                ab_u32(&code, (fn->ret_type->kind == TY_F32 ? 0x1E270000U : 0x9E670000U) | (9U << 5) | 0U);
                            } else {
                                a64_ld_vreg(&code, 0, in->src1, &ra, reg_off);
                            }
                        } else if (has_sret) {
                            a64_ld_slot(&code, 13, sret_off);
                            a64_memzero_x13(&code, fn->ret_type->size);
                        } else if (fn->ret_type && fn->ret_type->kind != TY_VOID) {
                            a64_mov_imm64(&code, 0, 0);
                        }
                        a64_emit_epilogue(&code, &ra, save_off);
                        break;
                    default: {
                        const Type *op_ty = fn->reg_types[in->src1];
                        if (op_ty && op_ty->is_simd) {
                            a64_emit_simd_binop(&code, in->op, op_ty, reg_off[in->src1], reg_off[in->src2], reg_off[in->dst]);
                            break;
                        }
                        a64_ld_vreg(&code, 9, in->src1, &ra, reg_off);
                        a64_ld_vreg(&code, 10, in->src2, &ra, reg_off);
                        if (ty_is_float(op_ty)) {
                            bool f64 = (op_ty->kind == TY_F64);
                            uint32_t tb = f64 ? (1U << 22) : 0U;
                            ab_u32(&code, (f64 ? 0x9E670000U : 0x1E270000U) | (9U << 5) | 0U);
                            ab_u32(&code, (f64 ? 0x9E670000U : 0x1E270000U) | (10U << 5) | 1U);
                            if (in->op == IR_ADD || in->op == IR_SUB || in->op == IR_MUL || in->op == IR_DIV) {
                                uint32_t base = (in->op == IR_ADD) ? 0x1E202800U : (in->op == IR_SUB) ? 0x1E203800U :
                                                (in->op == IR_MUL) ? 0x1E200800U : 0x1E201800U;
                                ab_u32(&code, base | tb | (1U << 16) | (0U << 5) | 0U);
                                ab_u32(&code, (f64 ? 0x9E660000U : 0x1E260000U) | 9U);
                            } else {
                                ab_u32(&code, 0x1E202000U | tb | (1U << 16) | (0U << 5)); /* FCMP */
                                uint32_t cc = (in->op == IR_EQ) ? 0 : (in->op == IR_NEQ) ? 1 : (in->op == IR_LT) ? 11 :
                                              (in->op == IR_LTE) ? 13 : (in->op == IR_GT) ? 12 : 10;
                                ab_u32(&code, 0x9A9F07E0U | ((cc ^ 1U) << 12) | 9U);
                            }
                        } else {
                            bool sg = ty_is_signed(op_ty);
                            switch (in->op) {
                                case IR_ADD: ab_u32(&code, 0x8B0A0129U); a64_narrow(&code, 9, in->type); break;
                                case IR_SUB: ab_u32(&code, 0xCB0A0129U); a64_narrow(&code, 9, in->type); break;
                                case IR_MUL: ab_u32(&code, 0x9B0A7D29U); a64_narrow(&code, 9, in->type); break;
                                case IR_DIV:
                                    ab_u32(&code, (sg ? 0x9ACA0D29U : 0x9ACA0929U));
                                    a64_narrow(&code, 9, in->type);
                                    break;
                                case IR_MOD:
                                    ab_u32(&code, (sg ? 0x9ACA0D2BU : 0x9ACA092BU)); /* x11 = x9 / x10 */
                                    ab_u32(&code, 0x9B0AA569U); /* MSUB x9, x11, x10, x9 */
                                    a64_narrow(&code, 9, in->type);
                                    break;
                                case IR_BIT_AND: ab_u32(&code, 0x8A0A0129U); break;
                                case IR_BIT_OR:  ab_u32(&code, 0xAA0A0129U); break;
                                case IR_BIT_XOR: ab_u32(&code, 0xCA0A0129U); break;
                                case IR_SHL: ab_u32(&code, 0x9ACA2129U); a64_narrow(&code, 9, in->type); break;
                                case IR_SHR: ab_u32(&code, sg ? 0x9ACA2929U : 0x9ACA2529U); a64_narrow(&code, 9, in->type); break;
                                default: {
                                    ab_u32(&code, 0xEB0A013FU); /* CMP x9, x10 */
                                    uint32_t cc = (in->op == IR_EQ) ? 0 : (in->op == IR_NEQ) ? 1 :
                                                  (in->op == IR_LT) ? (sg ? 11 : 3) : (in->op == IR_LTE) ? (sg ? 13 : 9) :
                                                  (in->op == IR_GT) ? (sg ? 12 : 8) : (sg ? 10 : 2);
                                    ab_u32(&code, 0x9A9F07E0U | ((cc ^ 1U) << 12) | 9U);
                                    break;
                                }
                            }
                        }
                        a64_st_vreg(&code, in->dst, 9, &ra, reg_off);
                        break;
                    }
                }
            }
        }

        for (size_t k = 0; k < bfix_cnt; k++) {
            size_t poff = bfix[k].patch_off;
            int64_t delta_insts = ((int64_t)bb_offs[bfix[k].target_bb] - (int64_t)poff) / 4;
            if (bfix[k].is_cbnz) {
                uint32_t imm19 = (uint32_t)(delta_insts & 0x7FFFF);
                apatch_u32(&code, poff, 0xB5000000U | (imm19 << 5) | bfix[k].rt);
            } else {
                uint32_t imm26 = (uint32_t)(delta_insts & 0x03FFFFFF);
                apatch_u32(&code, poff, 0x14000000U | imm26);
            }
        }
        a64_emit_epilogue(&code, &ra, save_off);
        dbg_funcs[df + 1].code_size = (uint64_t)code.len - dbg_funcs[df + 1].code_off;
        nx_ir_regalloc_free(&ra);
        free(bfix); free(bb_offs); free(reg_off); free(alloca_off);
    }

    out->code = (NxBinBuf){ code.data, code.len, code.cap };
    out->rodata = (NxBinBuf){ rodata.data, rodata.len, rodata.cap };
    out->data = (NxBinBuf){ data.data, data.len, data.cap };
    out->fn_offs = fn_offs;
    out->fn_count = def_cnt;
    out->str_offs = str_offs;
    out->glob_offs = glob_offs;
    out->rel_cnt = rel_cnt;
    out->rel_cap = rel_cnt;
    out->rels = rel_cnt ? (NxMachReloc *)nx_alloc(rel_cnt * sizeof(NxMachReloc)) : NULL;
    for (size_t i = 0; i < rel_cnt; i++) {
        NxMachRelKind mk = (rels[i].kind == A64_REL_BL_FN) ? NX_MREL_A64_BL_FN :
                           (rels[i].kind == A64_REL_ADRP_FN) ? NX_MREL_A64_ADRP_FN :
                           (rels[i].kind == A64_REL_ADRP_STR) ? NX_MREL_A64_ADRP_STR :
                           NX_MREL_A64_ADRP_GLOB;
        out->rels[i] = (NxMachReloc){ rels[i].patch_off, mk, rels[i].index, rels[i].rd };
    }
    out->dbg_funcs = dbg_funcs;
    out->dbg_func_cnt = def_cnt + 1;
    out->dbg_lines = dbg_lines;

    free(def_idxs);
    free(rels);
    return 0;
}

int nx_emit_arm64_elf_file_ex(const IrModule *im, const char *out_path, bool debug_info) {
    NxMachRawImg img;
    if (nx_codegen_a64_sysv(im, false, &img) != 0) {
        nx_mach_raw_free(&img);
        return 1;
    }
    int rc = nx_write_elf64_file(im, &img, 183, out_path, debug_info);
    nx_mach_raw_free(&img);
    return rc;
}

int nx_emit_arm64_elf_file(const IrModule *im, const char *out_path) {
    return nx_emit_arm64_elf_file_ex(im, out_path, false);
}