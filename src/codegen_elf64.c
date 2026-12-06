/*
 * NEXUS v7.0.0 -- Direct Clean-Room Linux x86_64 ELF64 Executable Backend
 * System V AMD64 ABI + Raw Linux Kernel Syscalls (Zero gcc, Zero ld, Zero libc).
 */
#include "codegen.h"

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} EBuf;

static void eb_reserve(EBuf *b, size_t extra) {
    while (b->len + extra > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 1024;
        b->data = (uint8_t *)nx_realloc(b->data, b->cap);
    }
}
static void eb_u8(EBuf *b, uint8_t v) { eb_reserve(b, 1); b->data[b->len++] = v; }
static void eb_u32(EBuf *b, uint32_t v) {
    eb_u8(b, (uint8_t)(v & 0xFF)); eb_u8(b, (uint8_t)((v >> 8) & 0xFF));
    eb_u8(b, (uint8_t)((v >> 16) & 0xFF)); eb_u8(b, (uint8_t)((v >> 24) & 0xFF));
}
static void eb_u64(EBuf *b, uint64_t v) { eb_u32(b, (uint32_t)(v & 0xFFFFFFFFULL)); eb_u32(b, (uint32_t)(v >> 32)); }
static void eb_bytes(EBuf *b, const void *p, size_t n) {
    if (!n) return;
    eb_reserve(b, n);
    memcpy(b->data + b->len, p, n);
    b->len += n;
}
static void eb_zeros(EBuf *b, size_t n) {
    if (!n) return;
    eb_reserve(b, n);
    memset(b->data + b->len, 0, n);
    b->len += n;
}
static void eb_align(EBuf *b, size_t a) {
    size_t rem = b->len % a;
    if (rem) eb_zeros(b, a - rem);
}
static void epatch_i32(EBuf *b, size_t off, int32_t v) {
    uint32_t u = (uint32_t)v;
    b->data[off + 0] = (uint8_t)(u & 0xFF);
    b->data[off + 1] = (uint8_t)((u >> 8) & 0xFF);
    b->data[off + 2] = (uint8_t)((u >> 16) & 0xFF);
    b->data[off + 3] = (uint8_t)((u >> 24) & 0xFF);
}
static size_t ealign_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

static bool elf_is_agg(const Type *t) {
    return t && (t->kind == TY_STRUCT || t->kind == TY_SLICE || t->kind == TY_ARRAY);
}

enum { ER_RAX=0, ER_RCX=1, ER_RDX=2, ER_RBX=3, ER_RSP=4, ER_RBP=5, ER_RSI=6, ER_RDI=7, ER_R8=8, ER_R9=9, ER_R10=10, ER_R11=11, ER_R12=12, ER_R13=13, ER_R14=14, ER_R15=15 };

static const int ELF_CALLEE_REGS[5] = { ER_RBX, ER_R12, ER_R13, ER_R14, ER_R15 };

typedef enum { EREL_FN, EREL_STR, EREL_GLOB } ERelKind;
typedef struct { size_t patch_off; ERelKind kind; size_t index; } EReloc;
typedef struct { size_t patch_off; int target_bb; } EBbFix;

static void eadd_reloc(EReloc **r, size_t *cnt, size_t *cap, size_t off, ERelKind k, size_t idx) {
    if (*cnt == *cap) { *cap = *cap ? *cap * 2 : 64; *r = (EReloc *)nx_realloc(*r, *cap * sizeof(EReloc)); }
    (*r)[(*cnt)++] = (EReloc){ off, k, idx };
}

static void emov_r64_rbp(EBuf *b, int reg, int32_t disp) {
    eb_u8(b, reg >= 8 ? 0x4C : 0x48); eb_u8(b, 0x8B);
    eb_u8(b, (uint8_t)(0x85 | ((reg & 7) << 3))); eb_u32(b, (uint32_t)disp);
}
static void emov_rbp_r64(EBuf *b, int32_t disp, int reg) {
    eb_u8(b, reg >= 8 ? 0x4C : 0x48); eb_u8(b, 0x89);
    eb_u8(b, (uint8_t)(0x85 | ((reg & 7) << 3))); eb_u32(b, (uint32_t)disp);
}
static void emov_rsp_r64(EBuf *b, int32_t disp, int reg) {
    eb_u8(b, reg >= 8 ? 0x4C : 0x48); eb_u8(b, 0x89);
    eb_u8(b, (uint8_t)(0x84 | ((reg & 7) << 3))); eb_u8(b, 0x24); eb_u32(b, (uint32_t)disp);
}
static void elea_r64_rbp(EBuf *b, int reg, int32_t disp) {
    eb_u8(b, reg >= 8 ? 0x4C : 0x48); eb_u8(b, 0x8D);
    eb_u8(b, (uint8_t)(0x85 | ((reg & 7) << 3))); eb_u32(b, (uint32_t)disp);
}
static void emov_imm64(EBuf *b, int reg, uint64_t imm) {
    if (imm == 0) {
        if (reg >= 8) eb_u8(b, 0x45);
        eb_u8(b, 0x31); eb_u8(b, (uint8_t)(0xC0 | ((reg & 7) << 3) | (reg & 7)));
    } else if (imm <= 0xFFFFFFFFULL) {
        if (reg >= 8) eb_u8(b, 0x41);
        eb_u8(b, (uint8_t)(0xB8 + (reg & 7))); eb_u32(b, (uint32_t)imm);
    } else {
        eb_u8(b, reg >= 8 ? 0x49 : 0x48); eb_u8(b, (uint8_t)(0xB8 + (reg & 7))); eb_u64(b, imm);
    }
}
static void emov_r64_r64(EBuf *b, int dst, int src) {
    if (dst == src) return;
    uint8_t rex = (uint8_t)(0x48 | (src >= 8 ? 4 : 0) | (dst >= 8 ? 1 : 0));
    eb_u8(b, rex); eb_u8(b, 0x89);
    eb_u8(b, (uint8_t)(0xC0 | ((src & 7) << 3) | (dst & 7)));
}
static void eld_vreg(EBuf *b, int dst_hw, int vreg, const NxRegAlloc *ra, const int32_t *reg_off) {
    if (vreg >= 0 && ra->phys_reg[vreg] >= 0) emov_r64_r64(b, dst_hw, ELF_CALLEE_REGS[ra->phys_reg[vreg]]);
    else emov_r64_rbp(b, dst_hw, reg_off[vreg]);
}
static void est_vreg(EBuf *b, int vreg, int src_hw, const NxRegAlloc *ra, const int32_t *reg_off) {
    if (vreg >= 0 && ra->phys_reg[vreg] >= 0) emov_r64_r64(b, ELF_CALLEE_REGS[ra->phys_reg[vreg]], src_hw);
    else emov_rbp_r64(b, reg_off[vreg], src_hw);
}
static void eemit_epilogue(EBuf *b, const NxRegAlloc *ra, const int32_t *save_off) {
    for (int k = ra->used_count - 1; k >= 0; k--) emov_r64_rbp(b, ELF_CALLEE_REGS[k], save_off[k]);
    eb_u8(b, 0x48); eb_u8(b, 0x89); eb_u8(b, 0xEC);
    eb_u8(b, 0x5D);
    eb_u8(b, 0xC3);
}
static void emov_xmm_rbp(EBuf *b, int xmm, int32_t disp, bool f32) {
    eb_u8(b, f32 ? 0xF3 : 0xF2); eb_u8(b, 0x0F); eb_u8(b, 0x10);
    eb_u8(b, (uint8_t)(0x85 | ((xmm & 7) << 3))); eb_u32(b, (uint32_t)disp);
}
static void emov_rbp_xmm(EBuf *b, int32_t disp, int xmm, bool f32) {
    eb_u8(b, f32 ? 0xF3 : 0xF2); eb_u8(b, 0x0F); eb_u8(b, 0x11);
    eb_u8(b, (uint8_t)(0x85 | ((xmm & 7) << 3))); eb_u32(b, (uint32_t)disp);
}
static void emovups_xmm_rbp(EBuf *b, int xmm, int32_t disp) {
    eb_u8(b, 0x0F); eb_u8(b, 0x10);
    eb_u8(b, (uint8_t)(0x85 | ((xmm & 7) << 3))); eb_u32(b, (uint32_t)disp);
}
static void emovups_rbp_xmm(EBuf *b, int32_t disp, int xmm) {
    eb_u8(b, 0x0F); eb_u8(b, 0x11);
    eb_u8(b, (uint8_t)(0x85 | ((xmm & 7) << 3))); eb_u32(b, (uint32_t)disp);
}
static void epatch_here(EBuf *b, size_t at) {
    epatch_i32(b, at, (int32_t)((int64_t)b->len - (int64_t)(at + 4)));
}
static void eemit_cpu_feat(EBuf *b) {
    eb_u8(b, 0x53);
    eb_u8(b, 0x41); eb_u8(b, 0x89); eb_u8(b, 0xC2);
    eb_u8(b, 0x41); eb_u8(b, 0x83); eb_u8(b, 0xFA); eb_u8(b, 0x04);
    eb_u8(b, 0x0F); eb_u8(b, 0x84); size_t j_neon = b->len; eb_u32(b, 0);
    eb_u8(b, 0x31); eb_u8(b, 0xC0); eb_u8(b, 0x31); eb_u8(b, 0xC9); eb_u8(b, 0x0F); eb_u8(b, 0xA2);
    eb_u8(b, 0x41); eb_u8(b, 0x89); eb_u8(b, 0xC0);
    eb_u8(b, 0x41); eb_u8(b, 0x83); eb_u8(b, 0xF8); eb_u8(b, 0x01);
    eb_u8(b, 0x0F); eb_u8(b, 0x82); size_t j_l1 = b->len; eb_u32(b, 0);
    eb_u8(b, 0xB8); eb_u32(b, 1); eb_u8(b, 0x31); eb_u8(b, 0xC9); eb_u8(b, 0x0F); eb_u8(b, 0xA2);
    eb_u8(b, 0x41); eb_u8(b, 0x89); eb_u8(b, 0xC9);
    eb_u8(b, 0x41); eb_u8(b, 0x89); eb_u8(b, 0xD3);
    eb_u8(b, 0x41); eb_u8(b, 0x83); eb_u8(b, 0xFA); eb_u8(b, 0x00);
    eb_u8(b, 0x0F); eb_u8(b, 0x85); size_t j_n0 = b->len; eb_u32(b, 0);
    eb_u8(b, 0x41); eb_u8(b, 0xF7); eb_u8(b, 0xC3); eb_u32(b, 1U << 26);
    eb_u8(b, 0x0F); eb_u8(b, 0x95); eb_u8(b, 0xC0);
    eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xB6); eb_u8(b, 0xC0);
    eb_u8(b, 0xE9); size_t j_d0 = b->len; eb_u32(b, 0);
    epatch_here(b, j_n0);
    eb_u8(b, 0x41); eb_u8(b, 0xF7); eb_u8(b, 0xC1); eb_u32(b, 1U << 27);
    eb_u8(b, 0x0F); eb_u8(b, 0x84); size_t j_ox = b->len; eb_u32(b, 0);
    eb_u8(b, 0x31); eb_u8(b, 0xC9); eb_u8(b, 0x0F); eb_u8(b, 0x01); eb_u8(b, 0xD0);
    eb_u8(b, 0x24); eb_u8(b, 0x06); eb_u8(b, 0x3C); eb_u8(b, 0x06);
    eb_u8(b, 0x0F); eb_u8(b, 0x85); size_t j_xg = b->len; eb_u32(b, 0);
    eb_u8(b, 0x41); eb_u8(b, 0x83); eb_u8(b, 0xFA); eb_u8(b, 0x01);
    eb_u8(b, 0x0F); eb_u8(b, 0x85); size_t j_n1 = b->len; eb_u32(b, 0);
    eb_u8(b, 0x41); eb_u8(b, 0xF7); eb_u8(b, 0xC1); eb_u32(b, 1U << 28);
    eb_u8(b, 0x0F); eb_u8(b, 0x95); eb_u8(b, 0xC0);
    eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xB6); eb_u8(b, 0xC0);
    eb_u8(b, 0xE9); size_t j_d1 = b->len; eb_u32(b, 0);
    epatch_here(b, j_n1);
    eb_u8(b, 0x41); eb_u8(b, 0x83); eb_u8(b, 0xFA); eb_u8(b, 0x03);
    eb_u8(b, 0x0F); eb_u8(b, 0x85); size_t j_n3 = b->len; eb_u32(b, 0);
    eb_u8(b, 0x41); eb_u8(b, 0xF7); eb_u8(b, 0xC1); eb_u32(b, 1U << 12);
    eb_u8(b, 0x0F); eb_u8(b, 0x95); eb_u8(b, 0xC0);
    eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xB6); eb_u8(b, 0xC0);
    eb_u8(b, 0xE9); size_t j_d3 = b->len; eb_u32(b, 0);
    epatch_here(b, j_n3);
    eb_u8(b, 0x41); eb_u8(b, 0x83); eb_u8(b, 0xFA); eb_u8(b, 0x02);
    eb_u8(b, 0x0F); eb_u8(b, 0x85); size_t j_n2 = b->len; eb_u32(b, 0);
    eb_u8(b, 0x41); eb_u8(b, 0x83); eb_u8(b, 0xF8); eb_u8(b, 0x07);
    eb_u8(b, 0x0F); eb_u8(b, 0x82); size_t j_l7 = b->len; eb_u32(b, 0);
    eb_u8(b, 0xB8); eb_u32(b, 7); eb_u8(b, 0x31); eb_u8(b, 0xC9); eb_u8(b, 0x0F); eb_u8(b, 0xA2);
    eb_u8(b, 0xF7); eb_u8(b, 0xC3); eb_u32(b, 1U << 5);
    eb_u8(b, 0x0F); eb_u8(b, 0x95); eb_u8(b, 0xC0);
    eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xB6); eb_u8(b, 0xC0);
    eb_u8(b, 0xE9); size_t j_d2 = b->len; eb_u32(b, 0);
    epatch_here(b, j_neon); epatch_here(b, j_l1); epatch_here(b, j_ox);
    epatch_here(b, j_xg); epatch_here(b, j_n2); epatch_here(b, j_l7);
    eb_u8(b, 0x31); eb_u8(b, 0xC0);
    epatch_here(b, j_d0); epatch_here(b, j_d1); epatch_here(b, j_d3); epatch_here(b, j_d2);
    eb_u8(b, 0x5B);
}
static void eemit_simd_neg(EBuf *b, const Type *t, int32_t src_d, int32_t dst_d) {
    size_t chunks = (t->size == 32) ? 2 : 1;
    if (t->inner && ty_is_float(t->inner)) {
        eb_u8(b, 0xB8); eb_u32(b, 0x80000000U);
        eb_u8(b, 0x66); eb_u8(b, 0x0F); eb_u8(b, 0x6E); eb_u8(b, 0xC8);
        eb_u8(b, 0x66); eb_u8(b, 0x0F); eb_u8(b, 0x70); eb_u8(b, 0xC9); eb_u8(b, 0x00);
        for (size_t c = 0; c < chunks; c++) {
            int32_t off = (int32_t)(c * 16);
            emovups_xmm_rbp(b, 0, src_d + off);
            eb_u8(b, 0x0F); eb_u8(b, 0x57); eb_u8(b, 0xC1);
            emovups_rbp_xmm(b, dst_d + off, 0);
        }
    } else {
        eb_u8(b, 0x66); eb_u8(b, 0x0F); eb_u8(b, 0xEF); eb_u8(b, 0xD2);
        for (size_t c = 0; c < chunks; c++) {
            int32_t off = (int32_t)(c * 16);
            emovups_xmm_rbp(b, 0, src_d + off);
            eb_u8(b, 0x66); eb_u8(b, 0x0F); eb_u8(b, 0x6F); eb_u8(b, 0xCA);
            eb_u8(b, 0x66); eb_u8(b, 0x0F); eb_u8(b, 0xFB); eb_u8(b, 0xC8);
            emovups_rbp_xmm(b, dst_d + off, 1);
        }
    }
}
static void eemit_simd_binop(EBuf *b, IrOp op, const Type *t, int32_t s1_d, int32_t s2_d, int32_t dst_d) {
    size_t chunks = (t->size == 32) ? 2 : 1;
    bool is_flt = (t->inner && ty_is_float(t->inner));
    if (op == IR_EQ || op == IR_NEQ) {
        if (is_flt) {
            emovups_xmm_rbp(b, 0, s1_d);
            emovups_xmm_rbp(b, 1, s2_d);
            eb_u8(b, 0x0F); eb_u8(b, 0xC2); eb_u8(b, 0xC1); eb_u8(b, 0x00);
            if (chunks == 2) {
                emovups_xmm_rbp(b, 2, s1_d + 16);
                emovups_xmm_rbp(b, 3, s2_d + 16);
                eb_u8(b, 0x0F); eb_u8(b, 0xC2); eb_u8(b, 0xD3); eb_u8(b, 0x00);
                eb_u8(b, 0x0F); eb_u8(b, 0x54); eb_u8(b, 0xC2);
            }
            eb_u8(b, 0x0F); eb_u8(b, 0x50); eb_u8(b, 0xC0);
            eb_u8(b, 0x83); eb_u8(b, 0xF8); eb_u8(b, 0x0F);
        } else {
            emovups_xmm_rbp(b, 0, s1_d);
            emovups_xmm_rbp(b, 1, s2_d);
            eb_u8(b, 0x66); eb_u8(b, 0x0F); eb_u8(b, 0x76); eb_u8(b, 0xC1);
            if (chunks == 2) {
                emovups_xmm_rbp(b, 2, s1_d + 16);
                emovups_xmm_rbp(b, 3, s2_d + 16);
                eb_u8(b, 0x66); eb_u8(b, 0x0F); eb_u8(b, 0x76); eb_u8(b, 0xD3);
                eb_u8(b, 0x66); eb_u8(b, 0x0F); eb_u8(b, 0xDB); eb_u8(b, 0xC2);
            }
            eb_u8(b, 0x66); eb_u8(b, 0x0F); eb_u8(b, 0xD7); eb_u8(b, 0xC0);
            eb_u8(b, 0x3D); eb_u32(b, 0xFFFFU);
        }
        eb_u8(b, 0x0F); eb_u8(b, op == IR_EQ ? 0x94 : 0x95); eb_u8(b, 0xC0);
        eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xB6); eb_u8(b, 0xC0);
        emov_rbp_r64(b, dst_d, ER_RAX);
        return;
    }
    if (!is_flt && (op == IR_MUL || op == IR_SHL || op == IR_SHR)) {
        for (size_t lane = 0; lane < t->simd_lanes; lane++) {
            int32_t off = (int32_t)(lane * 8);
            emov_r64_rbp(b, ER_RAX, s1_d + off);
            emov_r64_rbp(b, ER_RCX, s2_d + off);
            if (op == IR_MUL) { eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xAF); eb_u8(b, 0xC1); }
            else if (op == IR_SHL) { eb_u8(b, 0x48); eb_u8(b, 0xD3); eb_u8(b, 0xE0); }
            else { eb_u8(b, 0x48); eb_u8(b, 0xD3); eb_u8(b, 0xF8); }
            emov_rbp_r64(b, dst_d + off, ER_RAX);
        }
        return;
    }
    uint8_t opc = is_flt
        ? ((op == IR_ADD) ? 0x58 : (op == IR_SUB) ? 0x5C : (op == IR_MUL) ? 0x59 : 0x5E)
        : ((op == IR_ADD) ? 0xD4 : (op == IR_SUB) ? 0xFB :
           (op == IR_BIT_AND) ? 0xDB : (op == IR_BIT_OR) ? 0xEB : 0xEF);
    for (size_t c = 0; c < chunks; c++) {
        int32_t off = (int32_t)(c * 16);
        emovups_xmm_rbp(b, 0, s1_d + off);
        emovups_xmm_rbp(b, 1, s2_d + off);
        if (!is_flt) eb_u8(b, 0x66);
        eb_u8(b, 0x0F); eb_u8(b, opc); eb_u8(b, 0xC1);
        emovups_rbp_xmm(b, dst_d + off, 0);
    }
}
static void enarrow_rax(EBuf *b, const Type *t) {
    if (!t) return;
    switch (t->kind) {
        case TY_BOOL:
            eb_u8(b, 0x48); eb_u8(b, 0x85); eb_u8(b, 0xC0);
            eb_u8(b, 0x0F); eb_u8(b, 0x95); eb_u8(b, 0xC0);
            eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xB6); eb_u8(b, 0xC0);
            break;
        case TY_I8:  eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xBE); eb_u8(b, 0xC0); break;
        case TY_U8:  eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xB6); eb_u8(b, 0xC0); break;
        case TY_I16: eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xBF); eb_u8(b, 0xC0); break;
        case TY_U16: eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xB7); eb_u8(b, 0xC0); break;
        case TY_I32: eb_u8(b, 0x48); eb_u8(b, 0x63); eb_u8(b, 0xC0); break;
        case TY_U32: eb_u8(b, 0x89); eb_u8(b, 0xC0); break;
        default: break;
    }
}
static void ememcpy_r10_r11(EBuf *b, size_t n) {
    if (!n) return;
    emov_imm64(b, ER_RCX, (uint64_t)n);
    eb_u8(b, 0x41); eb_u8(b, 0x8A); eb_u8(b, 0x02);
    eb_u8(b, 0x41); eb_u8(b, 0x88); eb_u8(b, 0x03);
    eb_u8(b, 0x49); eb_u8(b, 0xFF); eb_u8(b, 0xC2);
    eb_u8(b, 0x49); eb_u8(b, 0xFF); eb_u8(b, 0xC3);
    eb_u8(b, 0x48); eb_u8(b, 0xFF); eb_u8(b, 0xC9);
    eb_u8(b, 0x75); eb_u8(b, 0xEF);
}
static void ememzero_r11(EBuf *b, size_t n) {
    if (!n) return;
    eb_u8(b, 0x31); eb_u8(b, 0xC0);
    emov_imm64(b, ER_RCX, (uint64_t)n);
    eb_u8(b, 0x41); eb_u8(b, 0x88); eb_u8(b, 0x03);
    eb_u8(b, 0x49); eb_u8(b, 0xFF); eb_u8(b, 0xC3);
    eb_u8(b, 0x48); eb_u8(b, 0xFF); eb_u8(b, 0xC9);
    eb_u8(b, 0x75); eb_u8(b, 0xF5);
}
static void esload_rax(EBuf *b, const Type *t) {
    switch (t->kind) {
        case TY_I8:  eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xBE); eb_u8(b, 0x00); break;
        case TY_U8:
        case TY_BOOL: eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xB6); eb_u8(b, 0x00); break;
        case TY_I16: eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xBF); eb_u8(b, 0x00); break;
        case TY_U16: eb_u8(b, 0x48); eb_u8(b, 0x0F); eb_u8(b, 0xB7); eb_u8(b, 0x00); break;
        case TY_I32: eb_u8(b, 0x48); eb_u8(b, 0x63); eb_u8(b, 0x00); break;
        case TY_U32:
        case TY_F32: eb_u8(b, 0x8B); eb_u8(b, 0x00); break;
        default:     eb_u8(b, 0x48); eb_u8(b, 0x8B); eb_u8(b, 0x00); break;
    }
}
static void esstore_rcx_rax(EBuf *b, const Type *t) {
    size_t sz = t ? t->size : 8;
    if (sz == 1)      { eb_u8(b, 0x88); eb_u8(b, 0x01); }
    else if (sz == 2) { eb_u8(b, 0x66); eb_u8(b, 0x89); eb_u8(b, 0x01); }
    else if (sz == 4) { eb_u8(b, 0x89); eb_u8(b, 0x01); }
    else              { eb_u8(b, 0x48); eb_u8(b, 0x89); eb_u8(b, 0x01); }
}

static int linux_syscall_num(const char *name) {
    if (strcmp(name, "sys_read") == 0)  return 0;
    if (strcmp(name, "sys_write") == 0) return 1;
    if (strcmp(name, "sys_open") == 0)  return 2;
    if (strcmp(name, "sys_close") == 0) return 3;
    if (strcmp(name, "sys_brk") == 0)   return 12;
    if (strcmp(name, "sys_exit") == 0)  return 60;
    return -1;
}

static int darwin_syscall_num(const char *name) {
    if (strcmp(name, "sys_read") == 0)  return 0x2000003;
    if (strcmp(name, "sys_write") == 0) return 0x2000004;
    if (strcmp(name, "sys_open") == 0)  return 0x2000005;
    if (strcmp(name, "sys_close") == 0) return 0x2000006;
    if (strcmp(name, "sys_brk") == 0)   return 0x20000C5;
    if (strcmp(name, "sys_exit") == 0)  return 0x2000001;
    return -1;
}

int nx_codegen_x64_sysv(const IrModule *im, bool is_darwin, NxMachRawImg *out) {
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
        fprintf(stderr, "nexusc %s: no 'main' function found for native SysV executable\n",
                is_darwin ? "macho-x64" : "linux-x64");
        free(def_idxs);
        return 1;
    }

    /* .rodata (strings) & .data (globals) */
    EBuf rodata = {0}, data = {0}, code = {0};
    size_t *str_offs = im->string_count ? (size_t *)nx_alloc(im->string_count * sizeof(size_t)) : NULL;
    for (size_t i = 0; i < im->string_count; i++) {
        str_offs[i] = rodata.len;
        eb_bytes(&rodata, im->strings[i], strlen(im->strings[i]) + 1);
    }
    size_t *glob_offs = im->global_count ? (size_t *)nx_alloc(im->global_count * sizeof(size_t)) : NULL;
    for (size_t i = 0; i < im->global_count; i++) {
        eb_align(&data, 8);
        glob_offs[i] = data.len;
        const GlobalSym *g = &im->globals[i];
        uint64_t raw = 0;
        if (g->is_null) raw = 0;
        else if (g->type->kind == TY_BOOL) raw = g->bv ? 1 : 0;
        else if (g->type->kind == TY_F32) { float fv = (float)g->fv; memcpy(&raw, &fv, 4); }
        else if (g->type->kind == TY_F64) { double dv = g->fv; memcpy(&raw, &dv, 8); }
        else raw = (uint64_t)g->iv;
        eb_u64(&data, raw);
    }
    if (data.len == 0) eb_zeros(&data, 16);

    EReloc *rels = NULL;
    size_t rel_cnt = 0, rel_cap = 0;
    size_t *fn_offs = (size_t *)nx_alloc(def_cnt * sizeof(size_t));
    NxDbgFunc *dbg_funcs = (NxDbgFunc *)nx_alloc((def_cnt + 1) * sizeof(NxDbgFunc));
    NxDbgLineVec dbg_lines = {0};
    dbg_funcs[0] = (NxDbgFunc){ "_start", 0ULL, 0ULL };

    /* _start (System V Linux/Darwin entry): and rsp, -16; call main; mov edi, eax; mov eax, sys_exit; syscall */
    eb_u8(&code, 0x48); eb_u8(&code, 0x83); eb_u8(&code, 0xE4); eb_u8(&code, 0xF0);
    eb_u8(&code, 0xE8);
    eadd_reloc(&rels, &rel_cnt, &rel_cap, code.len, EREL_FN, (size_t)main_idx);
    eb_u32(&code, 0);
    if (main_ir->ret_type && main_ir->ret_type->kind != TY_VOID) {
        eb_u8(&code, 0x89); eb_u8(&code, 0xC7); /* mov edi, eax */
    } else {
        eb_u8(&code, 0x31); eb_u8(&code, 0xFF); /* xor edi, edi */
    }
    eb_u8(&code, 0xB8); eb_u32(&code, is_darwin ? 0x2000001U : 60U); /* mov eax, SYS_exit */
    eb_u8(&code, 0x0F); eb_u8(&code, 0x05); /* syscall */
    dbg_funcs[0].code_size = (uint64_t)code.len;
    eb_align(&code, 16);

    static const int SYSV_REGS[6] = { ER_RDI, ER_RSI, ER_RDX, ER_RCX, ER_R8, ER_R9 };

    for (size_t df = 0; df < def_cnt; df++) {
        const IrFunc *fn = &im->funcs[def_idxs[df]];
        eb_align(&code, 16);
        fn_offs[df] = code.len;
        dbg_funcs[df + 1] = (NxDbgFunc){ fn->name, (uint64_t)code.len, 0ULL };
        bool has_sret = elf_is_agg(fn->ret_type);

        int32_t sc = 0, sret_off = 0;
        if (has_sret) { sc += 8; sret_off = -sc; }

        NxRegAlloc ra;
        nx_ir_regalloc_linear_scan(fn, 5, &ra);
        int32_t save_off[5] = {0};

        int32_t *reg_off = fn->reg_count ? (int32_t *)nx_alloc((size_t)fn->reg_count * sizeof(int32_t)) : NULL;
        int32_t *alloca_off = fn->reg_count ? (int32_t *)nx_alloc((size_t)fn->reg_count * sizeof(int32_t)) : NULL;
        for (int r = 0; r < fn->reg_count; r++) {
            if (ra.phys_reg[r] >= 0) continue;
            const Type *rt = fn->reg_types[r];
            size_t sz = (rt && elf_is_agg(rt)) ? ealign_up(rt->size ? rt->size : 8, 8) : 8;
            sc += (int32_t)sz;
            reg_off[r] = -sc;
        }
        for (int k = 0; k < ra.used_count; k++) { sc += 8; save_off[k] = -sc; }

        size_t max_stk_args = 0, max_acopy = 0;
        for (size_t bi = 0; bi < fn->block_count; bi++) {
            const IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (in->dead) continue;
                if (in->op == IR_ALLOCA) {
                    sc += (int32_t)ealign_up(in->type && in->type->size ? in->type->size : 8, 8);
                    alloca_off[in->dst] = -sc;
                } else if (in->op == IR_CALL || in->op == IR_CALL_INDIRECT) {
                    if (in->arg_count > max_stk_args) max_stk_args = in->arg_count;
                    size_t cb = (elf_is_agg(in->type) && in->dst < 0) ? ealign_up(in->type->size, 8) : 0;
                    for (size_t a = 0; a < in->arg_count; a++) {
                        if (elf_is_agg(fn->reg_types[in->call_args[a]])) cb += ealign_up(fn->reg_types[in->call_args[a]]->size, 8);
                    }
                    if (cb > max_acopy) max_acopy = cb;
                }
            }
        }
        int32_t acopy_base = 0;
        if (max_acopy > 0) { sc += (int32_t)ealign_up(max_acopy, 8); acopy_base = -sc; }
        size_t frame_sz = ealign_up((size_t)sc + max_stk_args * 8 + 16, 16);

        /* Prologue */
        eb_u8(&code, 0x55);
        eb_u8(&code, 0x48); eb_u8(&code, 0x89); eb_u8(&code, 0xE5);
        eb_u8(&code, 0x48); eb_u8(&code, 0x81); eb_u8(&code, 0xEC); eb_u32(&code, (uint32_t)frame_sz);
        for (int k = 0; k < ra.used_count; k++) emov_rbp_r64(&code, save_off[k], ELF_CALLEE_REGS[k]);

        size_t islot = 0, fslot = 0, stk_in = 0;
        if (has_sret) { emov_rbp_r64(&code, sret_off, SYSV_REGS[islot++]); }
        for (size_t p = 0; p < fn->param_count; p++) {
            const Type *pt = fn->param_types[p];
            int preg = fn->param_regs[p];
            if (elf_is_agg(pt)) {
                if (islot < 6) {
                    int sr = SYSV_REGS[islot++];
                    eb_u8(&code, sr >= 8 ? 0x4D : 0x49); eb_u8(&code, 0x89);
                    eb_u8(&code, (uint8_t)(0xC2 | ((sr & 7) << 3))); /* mov r10, sr */
                } else {
                    emov_r64_rbp(&code, ER_R10, (int32_t)(16 + (stk_in++) * 8));
                }
                elea_r64_rbp(&code, ER_R11, reg_off[preg]);
                ememcpy_r10_r11(&code, pt->size);
            } else if (ty_is_float(pt)) {
                if (fslot < 8) emov_rbp_xmm(&code, reg_off[preg], (int)(fslot++), pt->kind == TY_F32);
                else { emov_r64_rbp(&code, ER_RAX, (int32_t)(16 + (stk_in++) * 8)); emov_rbp_r64(&code, reg_off[preg], ER_RAX); }
            } else {
                if (islot < 6) est_vreg(&code, preg, SYSV_REGS[islot++], &ra, reg_off);
                else { emov_r64_rbp(&code, ER_RAX, (int32_t)(16 + (stk_in++) * 8)); est_vreg(&code, preg, ER_RAX, &ra, reg_off); }
            }
        }

        int max_bb = 0;
        for (size_t bi = 0; bi < fn->block_count; bi++) if (fn->blocks[bi].id > max_bb) max_bb = fn->blocks[bi].id;
        size_t *bb_offs = (size_t *)nx_alloc((size_t)(max_bb + 1) * sizeof(size_t));
        EBbFix *bfix = NULL; size_t bfix_cnt = 0, bfix_cap = 0;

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
                        emov_imm64(&code, ER_RAX, (uint64_t)in->imm_int);
                        enarrow_rax(&code, in->type);
                        est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        break;
                    case IR_CONST_FLOAT: {
                        uint64_t bits = 0;
                        if (in->type->kind == TY_F32) { float f = (float)in->imm_float; memcpy(&bits, &f, 4); }
                        else { double d = in->imm_float; memcpy(&bits, &d, 8); }
                        emov_imm64(&code, ER_RAX, bits);
                        emov_rbp_r64(&code, reg_off[in->dst], ER_RAX);
                        break;
                    }
                    case IR_CONST_BOOL:
                        if (in->dst >= 0 && ra.phys_reg[in->dst] >= 0) {
                            emov_imm64(&code, ELF_CALLEE_REGS[ra.phys_reg[in->dst]], in->imm_bool ? 1ULL : 0ULL);
                        } else {
                            emov_imm64(&code, ER_RAX, in->imm_bool ? 1ULL : 0ULL);
                            emov_rbp_r64(&code, reg_off[in->dst], ER_RAX);
                        }
                        break;
                    case IR_CONST_NULL:
                        if (in->dst >= 0 && ra.phys_reg[in->dst] >= 0) {
                            emov_imm64(&code, ELF_CALLEE_REGS[ra.phys_reg[in->dst]], 0ULL);
                        } else {
                            emov_imm64(&code, ER_RAX, 0ULL);
                            emov_rbp_r64(&code, reg_off[in->dst], ER_RAX);
                        }
                        break;
                    case IR_CONST_STR:
                        eb_u8(&code, 0x48); eb_u8(&code, 0x8D); eb_u8(&code, 0x05);
                        eadd_reloc(&rels, &rel_cnt, &rel_cap, code.len, EREL_STR, (size_t)in->imm_int);
                        eb_u32(&code, 0);
                        est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        break;
                    case IR_GLOBAL_ADDR: {
                        size_t gi = 0;
                        for (size_t k = 0; k < im->global_count; k++) if (strcmp(im->globals[k].name, in->callee) == 0) { gi = k; break; }
                        eb_u8(&code, 0x48); eb_u8(&code, 0x8D); eb_u8(&code, 0x05);
                        eadd_reloc(&rels, &rel_cnt, &rel_cap, code.len, EREL_GLOB, gi);
                        eb_u32(&code, 0);
                        est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        break;
                    }
                    case IR_FN_ADDR: {
                        size_t di = 0;
                        for (size_t k = 0; k < def_cnt; k++) if (strcmp(im->funcs[def_idxs[k]].name, in->callee) == 0) { di = k; break; }
                        eb_u8(&code, 0x48); eb_u8(&code, 0x8D); eb_u8(&code, 0x05);
                        eadd_reloc(&rels, &rel_cnt, &rel_cap, code.len, EREL_FN, di);
                        eb_u32(&code, 0);
                        est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        break;
                    }
                    case IR_ALLOCA:
                        elea_r64_rbp(&code, ER_RAX, alloca_off[in->dst]);
                        est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        break;
                    case IR_COPY:
                        if (in->dst >= 0 && in->src1 >= 0 && in->dst != in->src1) {
                            if (in->type && elf_is_agg(in->type)) {
                                elea_r64_rbp(&code, ER_R10, reg_off[in->src1]);
                                elea_r64_rbp(&code, ER_R11, reg_off[in->dst]);
                                ememcpy_r10_r11(&code, in->type->size);
                            } else {
                                int ps = ra.phys_reg[in->src1], pd = ra.phys_reg[in->dst];
                                if (ps >= 0 && pd >= 0) emov_r64_r64(&code, ELF_CALLEE_REGS[pd], ELF_CALLEE_REGS[ps]);
                                else if (ps >= 0) emov_rbp_r64(&code, reg_off[in->dst], ELF_CALLEE_REGS[ps]);
                                else if (pd >= 0) emov_r64_rbp(&code, ELF_CALLEE_REGS[pd], reg_off[in->src1]);
                                else { emov_r64_rbp(&code, ER_RAX, reg_off[in->src1]); emov_rbp_r64(&code, reg_off[in->dst], ER_RAX); }
                            }
                        }
                        break;
                    case IR_LOAD:
                        if (elf_is_agg(in->type)) {
                            eld_vreg(&code, ER_R10, in->src1, &ra, reg_off);
                            elea_r64_rbp(&code, ER_R11, reg_off[in->dst]);
                            ememcpy_r10_r11(&code, in->type->size);
                        } else {
                            eld_vreg(&code, ER_RAX, in->src1, &ra, reg_off);
                            esload_rax(&code, in->type);
                            est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        }
                        break;
                    case IR_STORE:
                        if (elf_is_agg(in->type)) {
                            elea_r64_rbp(&code, ER_R10, reg_off[in->src2]);
                            eld_vreg(&code, ER_R11, in->src1, &ra, reg_off);
                            ememcpy_r10_r11(&code, in->type->size);
                        } else {
                            eld_vreg(&code, ER_RCX, in->src1, &ra, reg_off);
                            eld_vreg(&code, ER_RAX, in->src2, &ra, reg_off);
                            esstore_rcx_rax(&code, in->type);
                        }
                        break;
                    case IR_ZERO:
                        eld_vreg(&code, ER_R11, in->src1, &ra, reg_off);
                        ememzero_r11(&code, in->type->size ? in->type->size : 8);
                        break;
                    case IR_FIELD_PTR: {
                        const Type *bt = fn->reg_types[in->src1]->inner;
                        size_t foff = (bt->kind == TY_STRUCT) ? bt->fields[in->imm_int].offset : (size_t)(in->imm_int == 0 ? 0 : 8);
                        eld_vreg(&code, ER_RAX, in->src1, &ra, reg_off);
                        if (foff > 0) { emov_imm64(&code, ER_RCX, (uint64_t)foff); eb_u8(&code, 0x48); eb_u8(&code, 0x01); eb_u8(&code, 0xC8); }
                        est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        break;
                    }
                    case IR_INDEX_PTR: {
                        size_t esz = in->type->inner->size ? in->type->inner->size : 1;
                        eld_vreg(&code, ER_RAX, in->src2, &ra, reg_off);
                        if (esz > 1) { emov_imm64(&code, ER_RCX, (uint64_t)esz); eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0xAF); eb_u8(&code, 0xC1); }
                        eld_vreg(&code, ER_RCX, in->src1, &ra, reg_off);
                        eb_u8(&code, 0x48); eb_u8(&code, 0x01); eb_u8(&code, 0xC8);
                        est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        break;
                    }
                    case IR_BOUNDS_CHECK:
                        eld_vreg(&code, ER_RAX, in->src1, &ra, reg_off);
                        eld_vreg(&code, ER_RCX, in->src2, &ra, reg_off);
                        eb_u8(&code, 0x48); eb_u8(&code, 0x39); eb_u8(&code, 0xC8); /* cmp rax, rcx */
                        eb_u8(&code, 0x72); eb_u8(&code, 0x0C); /* jb +12 */
                        eb_u8(&code, 0xBF); eb_u32(&code, 101); /* mov edi, 101 (5B) */
                        eb_u8(&code, 0xB8); eb_u32(&code, is_darwin ? 0x2000001U : 60U);  /* mov eax, sys_exit (5B) */
                        eb_u8(&code, 0x0F); eb_u8(&code, 0x05); /* syscall (2B) */
                        break;
                    case IR_NEG:
                        if (in->type && in->type->is_simd) {
                            eemit_simd_neg(&code, in->type, reg_off[in->src1], reg_off[in->dst]);
                        } else {
                            eld_vreg(&code, ER_RAX, in->src1, &ra, reg_off);
                            if (in->type->kind == TY_F64) { emov_imm64(&code, ER_RCX, 0x8000000000000000ULL); eb_u8(&code, 0x48); eb_u8(&code, 0x31); eb_u8(&code, 0xC8); }
                            else if (in->type->kind == TY_F32) { emov_imm64(&code, ER_RCX, 0x80000000ULL); eb_u8(&code, 0x48); eb_u8(&code, 0x31); eb_u8(&code, 0xC8); }
                            else { eb_u8(&code, 0x48); eb_u8(&code, 0xF7); eb_u8(&code, 0xD8); enarrow_rax(&code, in->type); }
                            est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        }
                        break;
                    case IR_NOT:
                        eld_vreg(&code, ER_RAX, in->src1, &ra, reg_off);
                        eb_u8(&code, 0x48); eb_u8(&code, 0x85); eb_u8(&code, 0xC0);
                        eb_u8(&code, 0x0F); eb_u8(&code, 0x94); eb_u8(&code, 0xC0);
                        eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0xB6); eb_u8(&code, 0xC0);
                        est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        break;
                    case IR_CAST: {
                        const Type *st = fn->reg_types[in->src1], *dt = in->type;
                        bool sf = ty_is_float(st), df = ty_is_float(dt);
                        if (sf && df) {
                            emov_xmm_rbp(&code, 0, reg_off[in->src1], st->kind == TY_F32);
                            if (st->kind == TY_F32 && dt->kind == TY_F64) { eb_u8(&code, 0xF3); eb_u8(&code, 0x0F); eb_u8(&code, 0x5A); eb_u8(&code, 0xC0); }
                            else if (st->kind == TY_F64 && dt->kind == TY_F32) { eb_u8(&code, 0xF2); eb_u8(&code, 0x0F); eb_u8(&code, 0x5A); eb_u8(&code, 0xC0); }
                            emov_rbp_xmm(&code, reg_off[in->dst], 0, dt->kind == TY_F32);
                        } else if (!sf && df) {
                            eld_vreg(&code, ER_RAX, in->src1, &ra, reg_off);
                            eb_u8(&code, dt->kind == TY_F32 ? 0xF3 : 0xF2); eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0x2A); eb_u8(&code, 0xC0);
                            emov_rbp_xmm(&code, reg_off[in->dst], 0, dt->kind == TY_F32);
                        } else if (sf && !df) {
                            emov_xmm_rbp(&code, 0, reg_off[in->src1], st->kind == TY_F32);
                            eb_u8(&code, st->kind == TY_F32 ? 0xF3 : 0xF2); eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0x2C); eb_u8(&code, 0xC0);
                            enarrow_rax(&code, dt);
                            est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        } else {
                            eld_vreg(&code, ER_RAX, in->src1, &ra, reg_off);
                            enarrow_rax(&code, dt);
                            est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        }
                        break;
                    }
                    case IR_CALL:
                    case IR_CALL_INDIRECT: {
                        if (in->op == IR_CALL && strcmp(in->callee, "__nx_cpu_feat") == 0) {
                            if (in->arg_count > 0) eld_vreg(&code, ER_RAX, in->call_args[0], &ra, reg_off);
                            else emov_imm64(&code, ER_RAX, 0);
                            eemit_cpu_feat(&code);
                            if (in->dst >= 0) est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                            break;
                        }
                        bool csret = elf_is_agg(in->type);
                        int32_t ac = acopy_base;
                        int32_t sret_dst = 0;
                        if (csret) {
                            if (in->dst >= 0) sret_dst = reg_off[in->dst];
                            else { sret_dst = ac; ac += (int32_t)ealign_up(in->type->size, 8); }
                        }
                        int32_t *coffs = in->arg_count ? (int32_t *)nx_alloc(in->arg_count * sizeof(int32_t)) : NULL;
                        for (size_t a = 0; a < in->arg_count; a++) {
                            const Type *at = fn->reg_types[in->call_args[a]];
                            if (elf_is_agg(at)) {
                                coffs[a] = ac; ac += (int32_t)ealign_up(at->size, 8);
                                elea_r64_rbp(&code, ER_R10, reg_off[in->call_args[a]]);
                                elea_r64_rbp(&code, ER_R11, coffs[a]);
                                ememcpy_r10_r11(&code, at->size);
                            }
                        }

                        size_t ci = 0, cf = 0, cstk = 0;
                        if (csret) elea_r64_rbp(&code, SYSV_REGS[ci++], sret_dst);
                        for (size_t a = 0; a < in->arg_count; a++) {
                            const Type *at = fn->reg_types[in->call_args[a]];
                            if (elf_is_agg(at)) {
                                if (ci < 6) elea_r64_rbp(&code, SYSV_REGS[ci++], coffs[a]);
                                else { elea_r64_rbp(&code, ER_RAX, coffs[a]); emov_rsp_r64(&code, (int32_t)((cstk++) * 8), ER_RAX); }
                            } else if (ty_is_float(at)) {
                                if (cf < 8) emov_xmm_rbp(&code, (int)(cf++), reg_off[in->call_args[a]], at->kind == TY_F32);
                                else { emov_r64_rbp(&code, ER_RAX, reg_off[in->call_args[a]]); emov_rsp_r64(&code, (int32_t)((cstk++) * 8), ER_RAX); }
                            } else {
                                if (ci < 6) eld_vreg(&code, SYSV_REGS[ci++], in->call_args[a], &ra, reg_off);
                                else { eld_vreg(&code, ER_RAX, in->call_args[a], &ra, reg_off); emov_rsp_r64(&code, (int32_t)((cstk++) * 8), ER_RAX); }
                            }
                        }
                        free(coffs);

                        if (in->op == IR_CALL_INDIRECT) {
                            eld_vreg(&code, ER_RAX, in->src1, &ra, reg_off);
                            eb_u8(&code, 0xFF); eb_u8(&code, 0xD0);
                        } else {
                            int sysno = is_darwin ? darwin_syscall_num(in->callee) : linux_syscall_num(in->callee);
                            if (sysno >= 0) {
                                /* Linux/Darwin syscall uses r10 for 4th arg instead of rcx */
                                eb_u8(&code, 0x49); eb_u8(&code, 0x89); eb_u8(&code, 0xCA); /* mov r10, rcx */
                                eb_u8(&code, 0xB8); eb_u32(&code, (uint32_t)sysno);
                                eb_u8(&code, 0x0F); eb_u8(&code, 0x05);
                            } else {
                                int d_idx = -1;
                                for (size_t k = 0; k < def_cnt; k++) if (strcmp(im->funcs[def_idxs[k]].name, in->callee) == 0) { d_idx = (int)k; break; }
                                if (d_idx < 0) {
                                    fprintf(stderr, "nexusc %s: unresolved extern '%s' (use extern \"syscall\" sys_write/sys_exit/sys_brk)\n",
                                            is_darwin ? "macho-x64" : "linux-x64", in->callee);
                                    nx_ir_regalloc_free(&ra);
                                    free(bfix); free(bb_offs); free(reg_off); free(alloca_off);
                                    free(def_idxs); free(fn_offs); free(str_offs); free(glob_offs);
                                    free(rels); free(dbg_funcs); free(dbg_lines.items);
                                    free(code.data); free(rodata.data); free(data.data);
                                    return 1;
                                }
                                eb_u8(&code, 0xE8);
                                eadd_reloc(&rels, &rel_cnt, &rel_cap, code.len, EREL_FN, (size_t)d_idx);
                                eb_u32(&code, 0);
                            }
                        }

                        if (in->dst >= 0 && !csret) {
                            if (ty_is_float(in->type)) {
                                emov_rbp_xmm(&code, reg_off[in->dst], 0, in->type->kind == TY_F32);
                            } else {
                                if (in->type) {
                                    switch (in->type->kind) {
                                        case TY_BOOL:
                                            eb_u8(&code, 0x84); eb_u8(&code, 0xC0);
                                            eb_u8(&code, 0x0F); eb_u8(&code, 0x95); eb_u8(&code, 0xC0);
                                            eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0xB6); eb_u8(&code, 0xC0);
                                            break;
                                        case TY_I8:  eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0xBE); eb_u8(&code, 0xC0); break;
                                        case TY_U8:  eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0xB6); eb_u8(&code, 0xC0); break;
                                        case TY_I16: eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0xBF); eb_u8(&code, 0xC0); break;
                                        case TY_U16: eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0xB7); eb_u8(&code, 0xC0); break;
                                        case TY_I32: eb_u8(&code, 0x48); eb_u8(&code, 0x63); eb_u8(&code, 0xC0); break;
                                        case TY_U32: eb_u8(&code, 0x89); eb_u8(&code, 0xC0); break;
                                        default: break;
                                    }
                                }
                                est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                            }
                        }
                        break;
                    }
                    case IR_BR:
                        eb_u8(&code, 0xE9);
                        if (bfix_cnt == bfix_cap) { bfix_cap = bfix_cap ? bfix_cap * 2 : 32; bfix = (EBbFix *)nx_realloc(bfix, bfix_cap * sizeof(EBbFix)); }
                        bfix[bfix_cnt++] = (EBbFix){ code.len, in->true_bb };
                        eb_u32(&code, 0);
                        break;
                    case IR_CONDBR:
                        eld_vreg(&code, ER_RAX, in->src1, &ra, reg_off);
                        eb_u8(&code, 0x48); eb_u8(&code, 0x85); eb_u8(&code, 0xC0);
                        eb_u8(&code, 0x0F); eb_u8(&code, 0x85);
                        if (bfix_cnt + 2 > bfix_cap) { bfix_cap = bfix_cap ? bfix_cap * 2 + 2 : 32; bfix = (EBbFix *)nx_realloc(bfix, bfix_cap * sizeof(EBbFix)); }
                        bfix[bfix_cnt++] = (EBbFix){ code.len, in->true_bb };
                        eb_u32(&code, 0);
                        eb_u8(&code, 0xE9);
                        bfix[bfix_cnt++] = (EBbFix){ code.len, in->false_bb };
                        eb_u32(&code, 0);
                        break;
                    case IR_RET:
                        if (in->src1 >= 0) {
                            if (has_sret) {
                                elea_r64_rbp(&code, ER_R10, reg_off[in->src1]);
                                emov_r64_rbp(&code, ER_R11, sret_off);
                                ememcpy_r10_r11(&code, fn->ret_type->size);
                                emov_r64_rbp(&code, ER_RAX, sret_off);
                            } else if (ty_is_float(fn->ret_type)) {
                                emov_xmm_rbp(&code, 0, reg_off[in->src1], fn->ret_type->kind == TY_F32);
                            } else {
                                eld_vreg(&code, ER_RAX, in->src1, &ra, reg_off);
                            }
                        } else if (has_sret) {
                            emov_r64_rbp(&code, ER_R11, sret_off);
                            ememzero_r11(&code, fn->ret_type->size);
                            emov_r64_rbp(&code, ER_RAX, sret_off);
                        } else if (fn->ret_type && fn->ret_type->kind != TY_VOID) {
                            eb_u8(&code, 0x31); eb_u8(&code, 0xC0);
                        }
                        eemit_epilogue(&code, &ra, save_off);
                        break;
                    default: {
                        const Type *op_ty = fn->reg_types[in->src1];
                        if (op_ty && op_ty->is_simd) {
                            eemit_simd_binop(&code, in->op, op_ty, reg_off[in->src1], reg_off[in->src2], reg_off[in->dst]);
                        } else if (ty_is_float(op_ty)) {
                            bool f32 = (op_ty->kind == TY_F32);
                            emov_xmm_rbp(&code, 0, reg_off[in->src1], f32);
                            emov_xmm_rbp(&code, 1, reg_off[in->src2], f32);
                            if (in->op == IR_ADD || in->op == IR_SUB || in->op == IR_MUL || in->op == IR_DIV) {
                                uint8_t opc = (in->op == IR_ADD) ? 0x58 : (in->op == IR_SUB) ? 0x5C : (in->op == IR_MUL) ? 0x59 : 0x5E;
                                eb_u8(&code, f32 ? 0xF3 : 0xF2); eb_u8(&code, 0x0F); eb_u8(&code, opc); eb_u8(&code, 0xC1);
                                emov_rbp_xmm(&code, reg_off[in->dst], 0, f32);
                            } else {
                                if (!f32) eb_u8(&code, 0x66);
                                eb_u8(&code, 0x0F); eb_u8(&code, 0x2E); eb_u8(&code, 0xC1);
                                uint8_t cc = (in->op == IR_EQ) ? 0x94 : (in->op == IR_NEQ) ? 0x95 : (in->op == IR_LT) ? 0x92 : (in->op == IR_LTE) ? 0x96 : (in->op == IR_GT) ? 0x97 : 0x93;
                                eb_u8(&code, 0x0F); eb_u8(&code, cc); eb_u8(&code, 0xC0);
                                eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0xB6); eb_u8(&code, 0xC0);
                                est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                            }
                        } else {
                            eld_vreg(&code, ER_RAX, in->src1, &ra, reg_off);
                            eld_vreg(&code, ER_RCX, in->src2, &ra, reg_off);
                            bool sg = ty_is_signed(op_ty);
                            switch (in->op) {
                                case IR_ADD: eb_u8(&code, 0x48); eb_u8(&code, 0x01); eb_u8(&code, 0xC8); enarrow_rax(&code, in->type); break;
                                case IR_SUB: eb_u8(&code, 0x48); eb_u8(&code, 0x29); eb_u8(&code, 0xC8); enarrow_rax(&code, in->type); break;
                                case IR_MUL: eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0xAF); eb_u8(&code, 0xC1); enarrow_rax(&code, in->type); break;
                                case IR_DIV:
                                case IR_MOD:
                                    if (sg) { eb_u8(&code, 0x48); eb_u8(&code, 0x99); eb_u8(&code, 0x48); eb_u8(&code, 0xF7); eb_u8(&code, 0xF9); }
                                    else    { eb_u8(&code, 0x31); eb_u8(&code, 0xD2); eb_u8(&code, 0x48); eb_u8(&code, 0xF7); eb_u8(&code, 0xF1); }
                                    if (in->op == IR_MOD) { eb_u8(&code, 0x48); eb_u8(&code, 0x89); eb_u8(&code, 0xD0); }
                                    enarrow_rax(&code, in->type);
                                    break;
                                case IR_BIT_AND: eb_u8(&code, 0x48); eb_u8(&code, 0x21); eb_u8(&code, 0xC8); enarrow_rax(&code, in->type); break;
                                case IR_BIT_OR:  eb_u8(&code, 0x48); eb_u8(&code, 0x09); eb_u8(&code, 0xC8); enarrow_rax(&code, in->type); break;
                                case IR_BIT_XOR: eb_u8(&code, 0x48); eb_u8(&code, 0x31); eb_u8(&code, 0xC8); enarrow_rax(&code, in->type); break;
                                case IR_SHL: eb_u8(&code, 0x48); eb_u8(&code, 0xD3); eb_u8(&code, 0xE0); enarrow_rax(&code, in->type); break;
                                case IR_SHR: eb_u8(&code, 0x48); eb_u8(&code, 0xD3); eb_u8(&code, sg ? 0xF8 : 0xE8); enarrow_rax(&code, in->type); break;
                                default: {
                                    eb_u8(&code, 0x48); eb_u8(&code, 0x39); eb_u8(&code, 0xC8);
                                    uint8_t cc = (in->op == IR_EQ) ? 0x94 : (in->op == IR_NEQ) ? 0x95 :
                                                 (in->op == IR_LT) ? (sg ? 0x9C : 0x92) : (in->op == IR_LTE) ? (sg ? 0x9E : 0x96) :
                                                 (in->op == IR_GT) ? (sg ? 0x9F : 0x97) : (sg ? 0x9D : 0x93);
                                    eb_u8(&code, 0x0F); eb_u8(&code, cc); eb_u8(&code, 0xC0);
                                    eb_u8(&code, 0x48); eb_u8(&code, 0x0F); eb_u8(&code, 0xB6); eb_u8(&code, 0xC0);
                                    break;
                                }
                            }
                            est_vreg(&code, in->dst, ER_RAX, &ra, reg_off);
                        }
                        break;
                    }
                }
            }
        }

        for (size_t k = 0; k < bfix_cnt; k++) {
            size_t poff = bfix[k].patch_off;
            epatch_i32(&code, poff, (int32_t)((int64_t)bb_offs[bfix[k].target_bb] - (int64_t)(poff + 4)));
        }
        eemit_epilogue(&code, &ra, save_off);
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
        NxMachRelKind mk = (rels[i].kind == EREL_FN) ? NX_MREL_FN :
                           (rels[i].kind == EREL_STR) ? NX_MREL_STR : NX_MREL_GLOB;
        out->rels[i] = (NxMachReloc){ rels[i].patch_off, mk, rels[i].index, 0U };
    }
    out->dbg_funcs = dbg_funcs;
    out->dbg_func_cnt = def_cnt + 1;
    out->dbg_lines = dbg_lines;

    free(def_idxs);
    free(rels);
    return 0;
}

int nx_emit_elf64_file_ex(const IrModule *im, const char *out_path, bool debug_info) {
    NxMachRawImg img;
    if (nx_codegen_x64_sysv(im, false, &img) != 0) {
        nx_mach_raw_free(&img);
        return 1;
    }
    int rc = nx_write_elf64_file(im, &img, 62, out_path, debug_info);
    nx_mach_raw_free(&img);
    return rc;
}

int nx_emit_elf64_file(const IrModule *im, const char *out_path) {
    return nx_emit_elf64_file_ex(im, out_path, false);
}