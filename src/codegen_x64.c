/*
 * NEXUS v2.0.0 -- Direct Clean-Room x86_64 Machine-Code + Windows PE32+ (.exe) Backend
 * Zero external assembler, zero linker, zero gcc dependency.
 */
#include "codegen.h"

/* ---------------- Growable Byte Buffer ---------------- */
typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} XBuf;

static void xb_reserve(XBuf *b, size_t extra) {
    while (b->len + extra > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 1024;
        b->data = (uint8_t *)nx_realloc(b->data, b->cap);
    }
}
static void xb_u8(XBuf *b, uint8_t v) { xb_reserve(b, 1); b->data[b->len++] = v; }
static void xb_u16(XBuf *b, uint16_t v) { xb_u8(b, (uint8_t)(v & 0xFF)); xb_u8(b, (uint8_t)(v >> 8)); }
static void xb_u32(XBuf *b, uint32_t v) {
    xb_u8(b, (uint8_t)(v & 0xFF)); xb_u8(b, (uint8_t)((v >> 8) & 0xFF));
    xb_u8(b, (uint8_t)((v >> 16) & 0xFF)); xb_u8(b, (uint8_t)((v >> 24) & 0xFF));
}
static void xb_u64(XBuf *b, uint64_t v) { xb_u32(b, (uint32_t)(v & 0xFFFFFFFFULL)); xb_u32(b, (uint32_t)(v >> 32)); }
static void xb_bytes(XBuf *b, const void *p, size_t n) {
    if (n == 0) return;
    xb_reserve(b, n);
    memcpy(b->data + b->len, p, n);
    b->len += n;
}
static void xb_zeros(XBuf *b, size_t n) {
    if (n == 0) return;
    xb_reserve(b, n);
    memset(b->data + b->len, 0, n);
    b->len += n;
}
static void xb_align(XBuf *b, size_t a) {
    size_t rem = b->len % a;
    if (rem) xb_zeros(b, a - rem);
}
static void patch_i32(XBuf *b, size_t off, int32_t v) {
    uint32_t u = (uint32_t)v;
    b->data[off + 0] = (uint8_t)(u & 0xFF);
    b->data[off + 1] = (uint8_t)((u >> 8) & 0xFF);
    b->data[off + 2] = (uint8_t)((u >> 16) & 0xFF);
    b->data[off + 3] = (uint8_t)((u >> 24) & 0xFF);
}
static void patch_u64(XBuf *b, size_t off, uint64_t v) {
    for (int i = 0; i < 8; i++) b->data[off + (size_t)i] = (uint8_t)((v >> (i * 8)) & 0xFF);
}
static size_t align_up(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

/* ---------------- Win64 ABI Type Helpers ---------------- */
static bool x64_is_agg(const Type *t) {
    return t && (t->kind == TY_STRUCT || t->kind == TY_SLICE || t->kind == TY_ARRAY);
}
static bool x64_is_byref_agg(const Type *t) {
    if (!x64_is_agg(t)) return false;
    size_t sz = t->size;
    return !(sz == 1 || sz == 2 || sz == 4 || sz == 8);
}

/* ---------------- Relocations & Imports ---------------- */
typedef enum { REL_FN, REL_IAT, REL_STR, REL_GLOB } RelKind;
typedef struct {
    size_t patch_off;
    RelKind kind;
    size_t index;
} XReloc;

typedef struct {
    size_t patch_off;
    int target_bb;
} BbFixup;

typedef struct {
    char *name;
    size_t dll_idx;
    size_t iat_off; /* offset in .data */
    size_t hn_off;  /* Hint/Name offset in .data */
} ImpSym;

typedef struct {
    char *dll_name;
    size_t name_off;
    size_t iat_start_off;
    size_t ilt_start_off;
    size_t *sym_indices;
    size_t sym_count;
} ImpDll;

typedef struct {
    ImpDll *dlls;
    size_t dll_count;
    ImpSym *syms;
    size_t sym_count;
} ImpTable;

static void map_dll_name(const char *abi, char *out, size_t sz) {
    if (!abi || strcmp(abi, "C") == 0) { snprintf(out, sz, "msvcrt.dll"); return; }
    size_t n = strlen(abi);
    if (n >= 4 && (abi[n-4] == '.') &&
        tolower((unsigned char)abi[n-3]) == 'd' &&
        tolower((unsigned char)abi[n-2]) == 'l' &&
        tolower((unsigned char)abi[n-1]) == 'l') {
        snprintf(out, sz, "%s", abi);
    } else {
        snprintf(out, sz, "%s.dll", abi);
    }
}

static size_t imp_add(ImpTable *it, const char *dll_name, const char *sym_name) {
    for (size_t i = 0; i < it->sym_count; i++) {
        if (strcmp(it->syms[i].name, sym_name) == 0) return i;
    }
    size_t di = (size_t)-1;
    for (size_t i = 0; i < it->dll_count; i++) {
        if (strcmp(it->dlls[i].dll_name, dll_name) == 0) { di = i; break; }
    }
    if (di == (size_t)-1) {
        di = it->dll_count++;
        it->dlls = (ImpDll *)nx_realloc(it->dlls, it->dll_count * sizeof(ImpDll));
        memset(&it->dlls[di], 0, sizeof(ImpDll));
        it->dlls[di].dll_name = nx_strdup(dll_name);
    }
    size_t si = it->sym_count++;
    it->syms = (ImpSym *)nx_realloc(it->syms, it->sym_count * sizeof(ImpSym));
    memset(&it->syms[si], 0, sizeof(ImpSym));
    it->syms[si].name = nx_strdup(sym_name);
    it->syms[si].dll_idx = di;

    ImpDll *d = &it->dlls[di];
    d->sym_indices = (size_t *)nx_realloc(d->sym_indices, (d->sym_count + 1) * sizeof(size_t));
    d->sym_indices[d->sym_count++] = si;
    return si;
}

static int imp_find(const ImpTable *it, const char *sym_name) {
    for (size_t i = 0; i < it->sym_count; i++) {
        if (strcmp(it->syms[i].name, sym_name) == 0) return (int)i;
    }
    return -1;
}

/* ---------------- Low-Level x86_64 Instruction Emitters ---------------- */
enum { R_RAX=0, R_RCX=1, R_RDX=2, R_RBX=3, R_RSP=4, R_RBP=5, R_RSI=6, R_RDI=7, R_R8=8, R_R9=9, R_R10=10, R_R11=11, R_R12=12, R_R13=13, R_R14=14, R_R15=15 };

static const int X64_CALLEE_REGS[7] = { R_RBX, R_RSI, R_RDI, R_R12, R_R13, R_R14, R_R15 };

static void add_reloc(XReloc **rels, size_t *cnt, size_t *cap, size_t off, RelKind kind, size_t idx) {
    if (*cnt == *cap) {
        *cap = *cap ? *cap * 2 : 64;
        *rels = (XReloc *)nx_realloc(*rels, *cap * sizeof(XReloc));
    }
    (*rels)[(*cnt)++] = (XReloc){ off, kind, idx };
}

static void emit_mov_r64_rbp(XBuf *b, int reg, int32_t disp) {
    xb_u8(b, reg >= 8 ? 0x4C : 0x48);
    xb_u8(b, 0x8B);
    xb_u8(b, (uint8_t)(0x85 | ((reg & 7) << 3)));
    xb_u32(b, (uint32_t)disp);
}

static void emit_mov_rbp_r64(XBuf *b, int32_t disp, int reg) {
    xb_u8(b, reg >= 8 ? 0x4C : 0x48);
    xb_u8(b, 0x89);
    xb_u8(b, (uint8_t)(0x85 | ((reg & 7) << 3)));
    xb_u32(b, (uint32_t)disp);
}

static void emit_mov_rsp_r64(XBuf *b, int32_t disp, int reg) {
    xb_u8(b, reg >= 8 ? 0x4C : 0x48);
    xb_u8(b, 0x89);
    xb_u8(b, (uint8_t)(0x84 | ((reg & 7) << 3)));
    xb_u8(b, 0x24);
    xb_u32(b, (uint32_t)disp);
}

static void emit_lea_r64_rbp(XBuf *b, int reg, int32_t disp) {
    xb_u8(b, reg >= 8 ? 0x4C : 0x48);
    xb_u8(b, 0x8D);
    xb_u8(b, (uint8_t)(0x85 | ((reg & 7) << 3)));
    xb_u32(b, (uint32_t)disp);
}

static void emit_mov_r64_imm64(XBuf *b, int reg, uint64_t imm) {
    if (imm == 0) {
        if (reg >= 8) xb_u8(b, 0x45);
        xb_u8(b, 0x31);
        xb_u8(b, (uint8_t)(0xC0 | ((reg & 7) << 3) | (reg & 7)));
    } else if (imm <= 0xFFFFFFFFULL) {
        if (reg >= 8) xb_u8(b, 0x41);
        xb_u8(b, (uint8_t)(0xB8 + (reg & 7)));
        xb_u32(b, (uint32_t)imm);
    } else {
        xb_u8(b, reg >= 8 ? 0x49 : 0x48);
        xb_u8(b, (uint8_t)(0xB8 + (reg & 7)));
        xb_u64(b, imm);
    }
}

static void emit_mov_r64_r64(XBuf *b, int dst, int src) {
    if (dst == src) return;
    uint8_t rex = (uint8_t)(0x48 | (src >= 8 ? 4 : 0) | (dst >= 8 ? 1 : 0));
    xb_u8(b, rex);
    xb_u8(b, 0x89);
    xb_u8(b, (uint8_t)(0xC0 | ((src & 7) << 3) | (dst & 7)));
}

static void emit_ld_vreg(XBuf *b, int dst_hw, int vreg, const NxRegAlloc *ra, const int32_t *reg_off) {
    if (vreg >= 0 && ra->phys_reg[vreg] >= 0) {
        emit_mov_r64_r64(b, dst_hw, X64_CALLEE_REGS[ra->phys_reg[vreg]]);
    } else {
        emit_mov_r64_rbp(b, dst_hw, reg_off[vreg]);
    }
}

static void emit_st_vreg(XBuf *b, int vreg, int src_hw, const NxRegAlloc *ra, const int32_t *reg_off) {
    if (vreg >= 0 && ra->phys_reg[vreg] >= 0) {
        emit_mov_r64_r64(b, X64_CALLEE_REGS[ra->phys_reg[vreg]], src_hw);
    } else {
        emit_mov_rbp_r64(b, reg_off[vreg], src_hw);
    }
}

static void emit_x64_epilogue(XBuf *b, const NxRegAlloc *ra, const int32_t *save_off) {
    for (int k = ra->used_count - 1; k >= 0; k--) {
        emit_mov_r64_rbp(b, X64_CALLEE_REGS[k], save_off[k]);
    }
    xb_u8(b, 0x48); xb_u8(b, 0x89); xb_u8(b, 0xEC); /* mov rsp, rbp */
    xb_u8(b, 0x5D);                                 /* pop rbp */
    xb_u8(b, 0xC3);                                 /* ret */
}

static void emit_load_rax_cached(XBuf *b, int ssa_reg, const NxRegAlloc *ra, const int32_t *reg_off, int *rax_cache) {
    if (*rax_cache == ssa_reg) return;
    emit_ld_vreg(b, R_RAX, ssa_reg, ra, reg_off);
    *rax_cache = ssa_reg;
}

static void emit_mov_xmm_rbp(XBuf *b, int xmm, int32_t disp, bool is_f32) {
    xb_u8(b, is_f32 ? 0xF3 : 0xF2);
    xb_u8(b, 0x0F); xb_u8(b, 0x10);
    xb_u8(b, (uint8_t)(0x85 | ((xmm & 7) << 3)));
    xb_u32(b, (uint32_t)disp);
}

static void emit_mov_rbp_xmm(XBuf *b, int32_t disp, int xmm, bool is_f32) {
    xb_u8(b, is_f32 ? 0xF3 : 0xF2);
    xb_u8(b, 0x0F); xb_u8(b, 0x11);
    xb_u8(b, (uint8_t)(0x85 | ((xmm & 7) << 3)));
    xb_u32(b, (uint32_t)disp);
}

static void emit_movq_r64_xmm(XBuf *b, int reg, int xmm) {
    /* movq reg, xmm */
    xb_u8(b, 0x66);
    xb_u8(b, reg >= 8 ? 0x49 : 0x48);
    xb_u8(b, 0x0F); xb_u8(b, 0x7E);
    xb_u8(b, (uint8_t)(0xC0 | ((xmm & 7) << 3) | (reg & 7)));
}

static void emit_movups_xmm_rbp(XBuf *b, int xmm, int32_t disp) {
    xb_u8(b, 0x0F); xb_u8(b, 0x10);
    xb_u8(b, (uint8_t)(0x85 | ((xmm & 7) << 3)));
    xb_u32(b, (uint32_t)disp);
}

static void emit_movups_rbp_xmm(XBuf *b, int32_t disp, int xmm) {
    xb_u8(b, 0x0F); xb_u8(b, 0x11);
    xb_u8(b, (uint8_t)(0x85 | ((xmm & 7) << 3)));
    xb_u32(b, (uint32_t)disp);
}

static void patch_x64_rel32(XBuf *b, size_t at) {
    patch_i32(b, at, (int32_t)((int64_t)b->len - (int64_t)(at + 4)));
}

static void emit_x64_cpu_feat(XBuf *b) {
    xb_u8(b, 0x53); /* push rbx */
    xb_u8(b, 0x41); xb_u8(b, 0x89); xb_u8(b, 0xC2); /* mov r10d, eax */
    xb_u8(b, 0x41); xb_u8(b, 0x83); xb_u8(b, 0xFA); xb_u8(b, 0x04); /* cmp r10d, 4 */
    xb_u8(b, 0x0F); xb_u8(b, 0x84); size_t j_neon = b->len; xb_u32(b, 0);
    xb_u8(b, 0x31); xb_u8(b, 0xC0); xb_u8(b, 0x31); xb_u8(b, 0xC9); xb_u8(b, 0x0F); xb_u8(b, 0xA2); /* cpuid(0) */
    xb_u8(b, 0x41); xb_u8(b, 0x89); xb_u8(b, 0xC0); /* mov r8d, eax */
    xb_u8(b, 0x41); xb_u8(b, 0x83); xb_u8(b, 0xF8); xb_u8(b, 0x01); /* cmp r8d, 1 */
    xb_u8(b, 0x0F); xb_u8(b, 0x82); size_t j_l1 = b->len; xb_u32(b, 0);
    xb_u8(b, 0xB8); xb_u32(b, 1); xb_u8(b, 0x31); xb_u8(b, 0xC9); xb_u8(b, 0x0F); xb_u8(b, 0xA2); /* cpuid(1) */
    xb_u8(b, 0x41); xb_u8(b, 0x89); xb_u8(b, 0xC9); /* mov r9d, ecx */
    xb_u8(b, 0x41); xb_u8(b, 0x89); xb_u8(b, 0xD3); /* mov r11d, edx */
    xb_u8(b, 0x41); xb_u8(b, 0x83); xb_u8(b, 0xFA); xb_u8(b, 0x00); /* cmp r10d, 0 */
    xb_u8(b, 0x0F); xb_u8(b, 0x85); size_t j_n0 = b->len; xb_u32(b, 0);
    xb_u8(b, 0x41); xb_u8(b, 0xF7); xb_u8(b, 0xC3); xb_u32(b, 1U << 26);
    xb_u8(b, 0x0F); xb_u8(b, 0x95); xb_u8(b, 0xC0);
    xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xB6); xb_u8(b, 0xC0);
    xb_u8(b, 0xE9); size_t j_d0 = b->len; xb_u32(b, 0);
    patch_x64_rel32(b, j_n0);
    xb_u8(b, 0x41); xb_u8(b, 0xF7); xb_u8(b, 0xC1); xb_u32(b, 1U << 27); /* OSXSAVE */
    xb_u8(b, 0x0F); xb_u8(b, 0x84); size_t j_ox = b->len; xb_u32(b, 0);
    xb_u8(b, 0x31); xb_u8(b, 0xC9); xb_u8(b, 0x0F); xb_u8(b, 0x01); xb_u8(b, 0xD0); /* xgetbv */
    xb_u8(b, 0x24); xb_u8(b, 0x06); xb_u8(b, 0x3C); xb_u8(b, 0x06);
    xb_u8(b, 0x0F); xb_u8(b, 0x85); size_t j_xg = b->len; xb_u32(b, 0);
    xb_u8(b, 0x41); xb_u8(b, 0x83); xb_u8(b, 0xFA); xb_u8(b, 0x01);
    xb_u8(b, 0x0F); xb_u8(b, 0x85); size_t j_n1 = b->len; xb_u32(b, 0);
    xb_u8(b, 0x41); xb_u8(b, 0xF7); xb_u8(b, 0xC1); xb_u32(b, 1U << 28);
    xb_u8(b, 0x0F); xb_u8(b, 0x95); xb_u8(b, 0xC0);
    xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xB6); xb_u8(b, 0xC0);
    xb_u8(b, 0xE9); size_t j_d1 = b->len; xb_u32(b, 0);
    patch_x64_rel32(b, j_n1);
    xb_u8(b, 0x41); xb_u8(b, 0x83); xb_u8(b, 0xFA); xb_u8(b, 0x03);
    xb_u8(b, 0x0F); xb_u8(b, 0x85); size_t j_n3 = b->len; xb_u32(b, 0);
    xb_u8(b, 0x41); xb_u8(b, 0xF7); xb_u8(b, 0xC1); xb_u32(b, 1U << 12);
    xb_u8(b, 0x0F); xb_u8(b, 0x95); xb_u8(b, 0xC0);
    xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xB6); xb_u8(b, 0xC0);
    xb_u8(b, 0xE9); size_t j_d3 = b->len; xb_u32(b, 0);
    patch_x64_rel32(b, j_n3);
    xb_u8(b, 0x41); xb_u8(b, 0x83); xb_u8(b, 0xFA); xb_u8(b, 0x02);
    xb_u8(b, 0x0F); xb_u8(b, 0x85); size_t j_n2 = b->len; xb_u32(b, 0);
    xb_u8(b, 0x41); xb_u8(b, 0x83); xb_u8(b, 0xF8); xb_u8(b, 0x07);
    xb_u8(b, 0x0F); xb_u8(b, 0x82); size_t j_l7 = b->len; xb_u32(b, 0);
    xb_u8(b, 0xB8); xb_u32(b, 7); xb_u8(b, 0x31); xb_u8(b, 0xC9); xb_u8(b, 0x0F); xb_u8(b, 0xA2); /* cpuid(7) */
    xb_u8(b, 0xF7); xb_u8(b, 0xC3); xb_u32(b, 1U << 5);
    xb_u8(b, 0x0F); xb_u8(b, 0x95); xb_u8(b, 0xC0);
    xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xB6); xb_u8(b, 0xC0);
    xb_u8(b, 0xE9); size_t j_d2 = b->len; xb_u32(b, 0);
    patch_x64_rel32(b, j_neon); patch_x64_rel32(b, j_l1); patch_x64_rel32(b, j_ox);
    patch_x64_rel32(b, j_xg); patch_x64_rel32(b, j_n2); patch_x64_rel32(b, j_l7);
    xb_u8(b, 0x31); xb_u8(b, 0xC0); /* xor eax, eax */
    patch_x64_rel32(b, j_d0); patch_x64_rel32(b, j_d1); patch_x64_rel32(b, j_d3); patch_x64_rel32(b, j_d2);
    xb_u8(b, 0x5B); /* pop rbx */
}

static void emit_x64_simd_neg(XBuf *b, const Type *t, int32_t src_d, int32_t dst_d) {
    size_t chunks = (t->size == 32) ? 2 : 1;
    if (t->inner && ty_is_float(t->inner)) {
        xb_u8(b, 0xB8); xb_u32(b, 0x80000000U);
        xb_u8(b, 0x66); xb_u8(b, 0x0F); xb_u8(b, 0x6E); xb_u8(b, 0xC8); /* movd xmm1, eax */
        xb_u8(b, 0x66); xb_u8(b, 0x0F); xb_u8(b, 0x70); xb_u8(b, 0xC9); xb_u8(b, 0x00); /* pshufd xmm1, xmm1, 0 */
        for (size_t c = 0; c < chunks; c++) {
            int32_t off = (int32_t)(c * 16);
            emit_movups_xmm_rbp(b, 0, src_d + off);
            xb_u8(b, 0x0F); xb_u8(b, 0x57); xb_u8(b, 0xC1); /* xorps xmm0, xmm1 */
            emit_movups_rbp_xmm(b, dst_d + off, 0);
        }
    } else {
        xb_u8(b, 0x66); xb_u8(b, 0x0F); xb_u8(b, 0xEF); xb_u8(b, 0xD2); /* pxor xmm2, xmm2 */
        for (size_t c = 0; c < chunks; c++) {
            int32_t off = (int32_t)(c * 16);
            emit_movups_xmm_rbp(b, 0, src_d + off);
            xb_u8(b, 0x66); xb_u8(b, 0x0F); xb_u8(b, 0x6F); xb_u8(b, 0xCA); /* movdqa xmm1, xmm2 */
            xb_u8(b, 0x66); xb_u8(b, 0x0F); xb_u8(b, 0xFB); xb_u8(b, 0xC8); /* psubq xmm1, xmm0 */
            emit_movups_rbp_xmm(b, dst_d + off, 1);
        }
    }
}

static void emit_x64_simd_binop(XBuf *b, IrOp op, const Type *t, int32_t s1_d, int32_t s2_d, int32_t dst_d) {
    size_t chunks = (t->size == 32) ? 2 : 1;
    bool is_flt = (t->inner && ty_is_float(t->inner));
    if (op == IR_EQ || op == IR_NEQ) {
        if (is_flt) {
            emit_movups_xmm_rbp(b, 0, s1_d);
            emit_movups_xmm_rbp(b, 1, s2_d);
            xb_u8(b, 0x0F); xb_u8(b, 0xC2); xb_u8(b, 0xC1); xb_u8(b, 0x00); /* cmpeqps xmm0, xmm1 */
            if (chunks == 2) {
                emit_movups_xmm_rbp(b, 2, s1_d + 16);
                emit_movups_xmm_rbp(b, 3, s2_d + 16);
                xb_u8(b, 0x0F); xb_u8(b, 0xC2); xb_u8(b, 0xD3); xb_u8(b, 0x00);
                xb_u8(b, 0x0F); xb_u8(b, 0x54); xb_u8(b, 0xC2); /* andps xmm0, xmm2 */
            }
            xb_u8(b, 0x0F); xb_u8(b, 0x50); xb_u8(b, 0xC0); /* movmskps eax, xmm0 */
            xb_u8(b, 0x83); xb_u8(b, 0xF8); xb_u8(b, 0x0F); /* cmp eax, 15 */
        } else {
            emit_movups_xmm_rbp(b, 0, s1_d);
            emit_movups_xmm_rbp(b, 1, s2_d);
            xb_u8(b, 0x66); xb_u8(b, 0x0F); xb_u8(b, 0x76); xb_u8(b, 0xC1); /* pcmpeqd xmm0, xmm1 */
            if (chunks == 2) {
                emit_movups_xmm_rbp(b, 2, s1_d + 16);
                emit_movups_xmm_rbp(b, 3, s2_d + 16);
                xb_u8(b, 0x66); xb_u8(b, 0x0F); xb_u8(b, 0x76); xb_u8(b, 0xD3);
                xb_u8(b, 0x66); xb_u8(b, 0x0F); xb_u8(b, 0xDB); xb_u8(b, 0xC2); /* pand xmm0, xmm2 */
            }
            xb_u8(b, 0x66); xb_u8(b, 0x0F); xb_u8(b, 0xD7); xb_u8(b, 0xC0); /* pmovmskb eax, xmm0 */
            xb_u8(b, 0x3D); xb_u32(b, 0xFFFFU); /* cmp eax, 0xFFFF */
        }
        xb_u8(b, 0x0F); xb_u8(b, op == IR_EQ ? 0x94 : 0x95); xb_u8(b, 0xC0);
        xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xB6); xb_u8(b, 0xC0);
        emit_mov_rbp_r64(b, dst_d, R_RAX);
        return;
    }
    if (!is_flt && (op == IR_MUL || op == IR_SHL || op == IR_SHR)) {
        for (size_t lane = 0; lane < t->simd_lanes; lane++) {
            int32_t off = (int32_t)(lane * 8);
            emit_mov_r64_rbp(b, R_RAX, s1_d + off);
            emit_mov_r64_rbp(b, R_RCX, s2_d + off);
            if (op == IR_MUL) { xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xAF); xb_u8(b, 0xC1); }
            else if (op == IR_SHL) { xb_u8(b, 0x48); xb_u8(b, 0xD3); xb_u8(b, 0xE0); }
            else { xb_u8(b, 0x48); xb_u8(b, 0xD3); xb_u8(b, 0xF8); }
            emit_mov_rbp_r64(b, dst_d + off, R_RAX);
        }
        return;
    }
    uint8_t opc = 0x58;
    if (is_flt) {
        opc = (op == IR_ADD) ? 0x58 : (op == IR_SUB) ? 0x5C : (op == IR_MUL) ? 0x59 : 0x5E;
    } else {
        opc = (op == IR_ADD) ? 0xD4 : (op == IR_SUB) ? 0xFB :
              (op == IR_BIT_AND) ? 0xDB : (op == IR_BIT_OR) ? 0xEB : 0xEF;
    }
    for (size_t c = 0; c < chunks; c++) {
        int32_t off = (int32_t)(c * 16);
        emit_movups_xmm_rbp(b, 0, s1_d + off);
        emit_movups_xmm_rbp(b, 1, s2_d + off);
        if (!is_flt) xb_u8(b, 0x66);
        xb_u8(b, 0x0F); xb_u8(b, opc); xb_u8(b, 0xC1);
        emit_movups_rbp_xmm(b, dst_d + off, 0);
    }
}

static void emit_narrow_rax(XBuf *b, const Type *t) {
    if (!t) return;
    switch (t->kind) {
        case TY_BOOL:
            xb_u8(b, 0x48); xb_u8(b, 0x85); xb_u8(b, 0xC0); /* test rax, rax */
            xb_u8(b, 0x0F); xb_u8(b, 0x95); xb_u8(b, 0xC0); /* setne al */
            xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xB6); xb_u8(b, 0xC0); /* movzx rax, al */
            break;
        case TY_I8:  xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xBE); xb_u8(b, 0xC0); break;
        case TY_U8:  xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xB6); xb_u8(b, 0xC0); break;
        case TY_I16: xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xBF); xb_u8(b, 0xC0); break;
        case TY_U16: xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xB7); xb_u8(b, 0xC0); break;
        case TY_I32: xb_u8(b, 0x48); xb_u8(b, 0x63); xb_u8(b, 0xC0); break;
        case TY_U32: xb_u8(b, 0x89); xb_u8(b, 0xC0); break;
        default: break;
    }
}

/* Fast 64-bit QWORD block copy from [r10] to [r11] (volatile regs only) */
static void emit_memcpy_r10_r11(XBuf *b, size_t n) {
    if (n == 0) return;
    size_t q = n >> 3;
    size_t rem = n & 7;
    if (q > 0 && q <= 4) {
        for (size_t i = 0; i < q; i++) {
            xb_u8(b, 0x49); xb_u8(b, 0x8B); xb_u8(b, 0x02); /* mov rax, [r10] */
            xb_u8(b, 0x49); xb_u8(b, 0x89); xb_u8(b, 0x03); /* mov [r11], rax */
            if (i + 1 < q || rem > 0) {
                xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC2); xb_u8(b, 8);
                xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC3); xb_u8(b, 8);
            }
        }
    } else if (q > 4) {
        emit_mov_r64_imm64(b, R_RCX, (uint64_t)q);
        xb_u8(b, 0x49); xb_u8(b, 0x8B); xb_u8(b, 0x02);
        xb_u8(b, 0x49); xb_u8(b, 0x89); xb_u8(b, 0x03);
        xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC2); xb_u8(b, 8);
        xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC3); xb_u8(b, 8);
        xb_u8(b, 0x48); xb_u8(b, 0xFF); xb_u8(b, 0xC9);
        xb_u8(b, 0x75); xb_u8(b, 0xED); /* jnz -19 */
    }
    if (rem >= 4) {
        xb_u8(b, 0x41); xb_u8(b, 0x8B); xb_u8(b, 0x02);
        xb_u8(b, 0x41); xb_u8(b, 0x89); xb_u8(b, 0x03);
        if (rem > 4) {
            xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC2); xb_u8(b, 4);
            xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC3); xb_u8(b, 4);
        }
        rem -= 4;
    }
    if (rem >= 2) {
        xb_u8(b, 0x66); xb_u8(b, 0x41); xb_u8(b, 0x8B); xb_u8(b, 0x02);
        xb_u8(b, 0x66); xb_u8(b, 0x41); xb_u8(b, 0x89); xb_u8(b, 0x03);
        if (rem > 2) {
            xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC2); xb_u8(b, 2);
            xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC3); xb_u8(b, 2);
        }
        rem -= 2;
    }
    if (rem == 1) {
        xb_u8(b, 0x41); xb_u8(b, 0x8A); xb_u8(b, 0x02);
        xb_u8(b, 0x41); xb_u8(b, 0x88); xb_u8(b, 0x03);
    }
}

/* Fast 64-bit QWORD block zero at [r11] */
static void emit_memzero_r11(XBuf *b, size_t n) {
    if (n == 0) return;
    xb_u8(b, 0x31); xb_u8(b, 0xC0); /* xor eax, eax */
    size_t q = n >> 3;
    size_t rem = n & 7;
    if (q > 0 && q <= 4) {
        for (size_t i = 0; i < q; i++) {
            xb_u8(b, 0x49); xb_u8(b, 0x89); xb_u8(b, 0x03);
            if (i + 1 < q || rem > 0) { xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC3); xb_u8(b, 8); }
        }
    } else if (q > 4) {
        emit_mov_r64_imm64(b, R_RCX, (uint64_t)q);
        xb_u8(b, 0x49); xb_u8(b, 0x89); xb_u8(b, 0x03);
        xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC3); xb_u8(b, 8);
        xb_u8(b, 0x48); xb_u8(b, 0xFF); xb_u8(b, 0xC9);
        xb_u8(b, 0x75); xb_u8(b, 0xF4); /* jnz -12 */
    }
    if (rem >= 4) {
        xb_u8(b, 0x41); xb_u8(b, 0x89); xb_u8(b, 0x03);
        if (rem > 4) { xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC3); xb_u8(b, 4); }
        rem -= 4;
    }
    if (rem >= 2) {
        xb_u8(b, 0x66); xb_u8(b, 0x41); xb_u8(b, 0x89); xb_u8(b, 0x03);
        if (rem > 2) { xb_u8(b, 0x49); xb_u8(b, 0x83); xb_u8(b, 0xC3); xb_u8(b, 2); }
        rem -= 2;
    }
    if (rem == 1) { xb_u8(b, 0x41); xb_u8(b, 0x88); xb_u8(b, 0x03); }
}

/* Scalar load from [rax] into rax (or xmm0 for float) */
static void emit_scalar_load_rax(XBuf *b, const Type *t) {
    switch (t->kind) {
        case TY_I8:  xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xBE); xb_u8(b, 0x00); break;
        case TY_U8:
        case TY_BOOL: xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xB6); xb_u8(b, 0x00); break;
        case TY_I16: xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xBF); xb_u8(b, 0x00); break;
        case TY_U16: xb_u8(b, 0x48); xb_u8(b, 0x0F); xb_u8(b, 0xB7); xb_u8(b, 0x00); break;
        case TY_I32: xb_u8(b, 0x48); xb_u8(b, 0x63); xb_u8(b, 0x00); break;
        case TY_U32: xb_u8(b, 0x8B); xb_u8(b, 0x00); break;
        case TY_F32: xb_u8(b, 0x8B); xb_u8(b, 0x00); break; /* load 32-bit raw float bits */
        default:     xb_u8(b, 0x48); xb_u8(b, 0x8B); xb_u8(b, 0x00); break; /* 64-bit */
    }
}

/* Scalar store rax into [rcx] */
static void emit_scalar_store_rcx_rax(XBuf *b, const Type *t) {
    size_t sz = t ? t->size : 8;
    if (sz == 1) { xb_u8(b, 0x88); xb_u8(b, 0x01); }
    else if (sz == 2) { xb_u8(b, 0x66); xb_u8(b, 0x89); xb_u8(b, 0x01); }
    else if (sz == 4) { xb_u8(b, 0x89); xb_u8(b, 0x01); }
    else { xb_u8(b, 0x48); xb_u8(b, 0x89); xb_u8(b, 0x01); }
}

/* ---------------- Main PE32+ x86_64 Compiler ---------------- */
int nx_emit_x64_pe_file_ex(const IrModule *im, const char *out_path, bool debug_info) {
    /* 1. Build import table: always include kernel32.dll!ExitProcess */
    ImpTable imp = {0};
    size_t exit_proc_idx = imp_add(&imp, "kernel32.dll", "ExitProcess");

    /* Map defined functions */
    size_t *def_fn_indices = NULL;
    size_t def_fn_count = 0;
    int main_def_idx = -1;
    const IrFunc *main_ir = NULL;

    for (size_t i = 0; i < im->func_count; i++) {
        const IrFunc *fn = &im->funcs[i];
        if (fn->is_extern) {
            if (fn->extern_abi && strcmp(fn->extern_abi, "builtin") == 0) continue;
            char dll[128];
            map_dll_name(fn->extern_abi, dll, sizeof(dll));
            (void)imp_add(&imp, dll, fn->name);
        } else {
            if (strcmp(fn->name, "main") == 0) {
                main_def_idx = (int)def_fn_count;
                main_ir = fn;
            }
            def_fn_indices = (size_t *)nx_realloc(def_fn_indices, (def_fn_count + 1) * sizeof(size_t));
            def_fn_indices[def_fn_count++] = i;
        }
    }
    if (main_def_idx < 0) {
        fprintf(stderr, "nexusc x64: no 'main' function found for Windows PE executable\n");
        return 1;
    }

    /* 2. Build .rdata section (string constants + optional CodeView debug dir) */
    XBuf rdata = {0};
    size_t *str_offs = im->string_count ? (size_t *)nx_alloc(im->string_count * sizeof(size_t)) : NULL;
    for (size_t i = 0; i < im->string_count; i++) {
        str_offs[i] = rdata.len;
        xb_bytes(&rdata, im->strings[i], strlen(im->strings[i]) + 1);
    }
    size_t dbg_dir_off = 0, cv_off = 0, cv_len = 0;
    if (debug_info) {
        xb_align(&rdata, 4);
        dbg_dir_off = rdata.len;
        xb_zeros(&rdata, 28); /* IMAGE_DEBUG_DIRECTORY */
        cv_off = rdata.len;
        xb_bytes(&rdata, "RSDS", 4);
        uint64_t g1 = 14695981039346656037ULL, g2 = 1099511628211ULL;
        const char *fnm = im->filename ? im->filename : "module.nx";
        for (size_t k = 0; fnm[k]; k++) { g1 ^= (uint8_t)fnm[k]; g1 *= 1099511628211ULL; g2 = (g2 << 5) ^ g1; }
        xb_u64(&rdata, g1); xb_u64(&rdata, g2); /* 16-byte deterministic GUID */
        xb_u32(&rdata, 1U); /* Age */
        const char *s1 = strrchr(out_path, '/'); const char *s2 = strrchr(out_path, '\\');
        const char *ob = (s1 > s2 ? s1 : s2); ob = ob ? ob + 1 : out_path;
        char pdb_nm[256];
        snprintf(pdb_nm, sizeof(pdb_nm), "%.240s.pdb", ob);
        xb_bytes(&rdata, pdb_nm, strlen(pdb_nm) + 1);
        cv_len = rdata.len - cv_off;
    }
    if (rdata.len == 0) xb_zeros(&rdata, 16);

    /* 3. Build .data section (globals + IAT + IDT + ILT + DLL names + Hint/Names) */
    XBuf data = {0};
    size_t *glob_offs = im->global_count ? (size_t *)nx_alloc(im->global_count * sizeof(size_t)) : NULL;
    for (size_t i = 0; i < im->global_count; i++) {
        xb_align(&data, 8);
        glob_offs[i] = data.len;
        const GlobalSym *g = &im->globals[i];
        uint64_t raw = 0;
        if (g->is_null) raw = 0;
        else if (g->type->kind == TY_BOOL) raw = g->bv ? 1 : 0;
        else if (g->type->kind == TY_F32) { float fv = (float)g->fv; memcpy(&raw, &fv, 4); }
        else if (g->type->kind == TY_F64) { double dv = g->fv; memcpy(&raw, &dv, 8); }
        else raw = (uint64_t)g->iv;
        xb_u64(&data, raw);
    }
    xb_align(&data, 8);

    /* IAT area */
    size_t iat_base_off = data.len;
    for (size_t d = 0; d < imp.dll_count; d++) {
        imp.dlls[d].iat_start_off = data.len;
        for (size_t k = 0; k < imp.dlls[d].sym_count; k++) {
            size_t si = imp.dlls[d].sym_indices[k];
            imp.syms[si].iat_off = data.len;
            xb_u64(&data, 0);
        }
        xb_u64(&data, 0); /* NULL terminator */
    }
    size_t iat_size = data.len - iat_base_off;

    /* IDT area (20 bytes per DLL + 20-byte NULL terminator) */
    xb_align(&data, 4);
    size_t idt_base_off = data.len;
    size_t idt_size = (imp.dll_count + 1) * 20;
    xb_zeros(&data, idt_size);

    /* ILT area */
    xb_align(&data, 8);
    for (size_t d = 0; d < imp.dll_count; d++) {
        imp.dlls[d].ilt_start_off = data.len;
        xb_zeros(&data, (imp.dlls[d].sym_count + 1) * 8);
    }

    /* DLL name strings */
    for (size_t d = 0; d < imp.dll_count; d++) {
        xb_align(&data, 2);
        imp.dlls[d].name_off = data.len;
        xb_bytes(&data, imp.dlls[d].dll_name, strlen(imp.dlls[d].dll_name) + 1);
    }

    /* Hint/Name entries */
    for (size_t i = 0; i < imp.sym_count; i++) {
        xb_align(&data, 2);
        imp.syms[i].hn_off = data.len;
        xb_u16(&data, 0); /* Hint = 0 */
        xb_bytes(&data, imp.syms[i].name, strlen(imp.syms[i].name) + 1);
    }

    /* 4. Emit .text section (_start + all defined NEXUS functions) */
    XBuf code = {0};
    XReloc *rels = NULL;
    size_t rel_cnt = 0, rel_cap = 0;
    size_t *fn_code_offs = (size_t *)nx_alloc(def_fn_count * sizeof(size_t));
    NxDbgFunc *dbg_funcs = debug_info ? (NxDbgFunc *)nx_alloc((def_fn_count + 1) * sizeof(NxDbgFunc)) : NULL;
    NxDbgLineVec dbg_lines = {0};
    if (dbg_funcs) dbg_funcs[0] = (NxDbgFunc){ "_start", 0ULL, 0ULL };

    /* _start entry point (at text offset 0, RVA 0x1000) */
    /* sub rsp, 40 */
    xb_u8(&code, 0x48); xb_u8(&code, 0x83); xb_u8(&code, 0xEC); xb_u8(&code, 40);
    /* call main */
    xb_u8(&code, 0xE8);
    add_reloc(&rels, &rel_cnt, &rel_cap, code.len, REL_FN, (size_t)main_def_idx);
    xb_u32(&code, 0);
    /* exit code -> ecx */
    if (main_ir->ret_type && main_ir->ret_type->kind != TY_VOID) {
        xb_u8(&code, 0x89); xb_u8(&code, 0xC1); /* mov ecx, eax */
    } else {
        xb_u8(&code, 0x31); xb_u8(&code, 0xC9); /* xor ecx, ecx */
    }
    /* call [rip + ExitProcess_IAT] */
    xb_u8(&code, 0xFF); xb_u8(&code, 0x15);
    add_reloc(&rels, &rel_cnt, &rel_cap, code.len, REL_IAT, exit_proc_idx);
    xb_u32(&code, 0);
    xb_u8(&code, 0xCC); /* int3 */
    if (dbg_funcs) dbg_funcs[0].code_size = (uint64_t)code.len;
    xb_align(&code, 16);

    static const int WIN64_INT_REGS[4] = { R_RCX, R_RDX, R_R8, R_R9 };

    /* Compile each defined function */
    for (size_t df = 0; df < def_fn_count; df++) {
        const IrFunc *fn = &im->funcs[def_fn_indices[df]];
        xb_align(&code, 16);
        fn_code_offs[df] = code.len;
        if (dbg_funcs) dbg_funcs[df + 1] = (NxDbgFunc){ fn->name, (uint64_t)code.len, 0ULL };

        bool has_sret = x64_is_byref_agg(fn->ret_type);

        /* Stack layout relative to RBP (all negative offsets) */
        int32_t stack_cursor = 0;
        int32_t sret_off = 0;
        if (has_sret) { stack_cursor += 8; sret_off = -stack_cursor; }

        NxRegAlloc ra;
        nx_ir_regalloc_linear_scan(fn, 7, &ra);
        int32_t save_off[7] = {0};

        int32_t *reg_off = fn->reg_count ? (int32_t *)nx_alloc((size_t)fn->reg_count * sizeof(int32_t)) : NULL;
        int32_t *alloca_off = fn->reg_count ? (int32_t *)nx_alloc((size_t)fn->reg_count * sizeof(int32_t)) : NULL;

        for (int r = 0; r < fn->reg_count; r++) {
            if (ra.phys_reg[r] >= 0) continue;
            const Type *rt = fn->reg_types[r];
            size_t sz = (rt && x64_is_agg(rt)) ? align_up(rt->size ? rt->size : 8, 8) : 8;
            stack_cursor += (int32_t)sz;
            reg_off[r] = -stack_cursor;
        }
        for (int k = 0; k < ra.used_count; k++) {
            stack_cursor += 8;
            save_off[k] = -stack_cursor;
        }

        size_t max_call_slots = 4;
        size_t max_argcopy_bytes = 0;
        for (size_t bi = 0; bi < fn->block_count; bi++) {
            const IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (in->dead) continue;
                if (in->op == IR_ALLOCA) {
                    size_t asz = align_up(in->type && in->type->size ? in->type->size : 8, 8);
                    stack_cursor += (int32_t)asz;
                    alloca_off[in->dst] = -stack_cursor;
                } else if (in->op == IR_CALL || in->op == IR_CALL_INDIRECT) {
                    bool csret = x64_is_byref_agg(in->type);
                    size_t slots = in->arg_count + (csret ? 1 : 0);
                    if (slots > max_call_slots) max_call_slots = slots;
                    size_t cbytes = 0;
                    if (csret && in->dst < 0) cbytes += align_up(in->type->size, 8);
                    for (size_t a = 0; a < in->arg_count; a++) {
                        const Type *at = fn->reg_types[in->call_args[a]];
                        if (x64_is_byref_agg(at)) cbytes += align_up(at->size, 8);
                    }
                    if (cbytes > max_argcopy_bytes) max_argcopy_bytes = cbytes;
                }
            }
        }
        int32_t argcopy_base = 0;
        if (max_argcopy_bytes > 0) {
            stack_cursor += (int32_t)align_up(max_argcopy_bytes, 8);
            argcopy_base = -stack_cursor;
        }

        size_t out_call_area = align_up(max_call_slots * 8, 16);
        size_t frame_size = align_up((size_t)stack_cursor + out_call_area, 16);

        /* Prologue: push rbp; mov rbp, rsp */
        xb_u8(&code, 0x55);                             /* push rbp */
        xb_u8(&code, 0x48); xb_u8(&code, 0x89); xb_u8(&code, 0xE5); /* mov rbp, rsp */

        /* Stack allocation with Windows 4KB guard-page probing when >= 4096 */
        if (frame_size >= 4096) {
            /* mov rax, frame_size */
            emit_mov_r64_imm64(&code, R_RAX, (uint64_t)frame_size);
            size_t lp = code.len;
            /* cmp rax, 4096 (48 3D 00 10 00 00) */
            xb_u8(&code, 0x48); xb_u8(&code, 0x3D); xb_u32(&code, 4096);
            /* jbe done (0F 86 rel32) */
            xb_u8(&code, 0x0F); xb_u8(&code, 0x86);
            size_t jbe_patch = code.len; xb_u32(&code, 0);
            /* sub rsp, 4096 */
            xb_u8(&code, 0x48); xb_u8(&code, 0x81); xb_u8(&code, 0xEC); xb_u32(&code, 4096);
            /* mov byte ptr [rsp], 0 (C6 04 24 00) */
            xb_u8(&code, 0xC6); xb_u8(&code, 0x04); xb_u8(&code, 0x24); xb_u8(&code, 0x00);
            /* sub rax, 4096 */
            xb_u8(&code, 0x48); xb_u8(&code, 0x2D); xb_u32(&code, 4096);
            /* jmp lp */
            xb_u8(&code, 0xE9);
            int32_t back = (int32_t)((int64_t)lp - (int64_t)(code.len + 4));
            xb_u32(&code, (uint32_t)back);
            patch_i32(&code, jbe_patch, (int32_t)(code.len - (jbe_patch + 4)));
            /* sub rsp, rax (48 29 C4) */
            xb_u8(&code, 0x48); xb_u8(&code, 0x29); xb_u8(&code, 0xC4);
        } else if (frame_size > 0) {
            xb_u8(&code, 0x48); xb_u8(&code, 0x81); xb_u8(&code, 0xEC);
            xb_u32(&code, (uint32_t)frame_size);
        }

        /* Save callee-saved physical registers used by linear-scan */
        for (int k = 0; k < ra.used_count; k++) {
            emit_mov_rbp_r64(&code, save_off[k], X64_CALLEE_REGS[k]);
        }

        /* Save incoming sret pointer & parameters */
        if (has_sret) emit_mov_rbp_r64(&code, sret_off, R_RCX);
        for (size_t p = 0; p < fn->param_count; p++) {
            size_t slot = p + (has_sret ? 1 : 0);
            const Type *pt = fn->param_types[p];
            int preg = fn->param_regs[p];

            if (x64_is_byref_agg(pt)) {
                /* Incoming param is a pointer to aggregate */
                if (slot < 4) {
                    /* mov r10, WIN64_INT_REGS[slot] */
                    int srcr = WIN64_INT_REGS[slot];
                    xb_u8(&code, srcr >= 8 ? 0x4D : 0x49);
                    xb_u8(&code, 0x89);
                    xb_u8(&code, (uint8_t)(0xC2 | ((srcr & 7) << 3))); /* mov r10, srcr */
                } else {
                    emit_mov_r64_rbp(&code, R_R10, (int32_t)(16 + slot * 8));
                }
                emit_lea_r64_rbp(&code, R_R11, reg_off[preg]);
                emit_memcpy_r10_r11(&code, pt->size);
            } else if (ty_is_float(pt)) {
                if (slot < 4) {
                    emit_mov_rbp_xmm(&code, reg_off[preg], (int)slot, pt->kind == TY_F32);
                } else {
                    emit_mov_r64_rbp(&code, R_RAX, (int32_t)(16 + slot * 8));
                    emit_mov_rbp_r64(&code, reg_off[preg], R_RAX);
                }
            } else {
                if (slot < 4) {
                    emit_st_vreg(&code, preg, WIN64_INT_REGS[slot], &ra, reg_off);
                } else {
                    emit_mov_r64_rbp(&code, R_RAX, (int32_t)(16 + slot * 8));
                    emit_st_vreg(&code, preg, R_RAX, &ra, reg_off);
                }
            }
        }

        /* Emit basic blocks */
        int max_bb = 0;
        for (size_t bi = 0; bi < fn->block_count; bi++) {
            if (fn->blocks[bi].id > max_bb) max_bb = fn->blocks[bi].id;
        }
        size_t *bb_offs = (size_t *)nx_alloc((size_t)(max_bb + 1) * sizeof(size_t));
        BbFixup *bfix = NULL;
        size_t bfix_cnt = 0, bfix_cap = 0;

        for (size_t bi = 0; bi < fn->block_count; bi++) {
            const IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            bb_offs[blk->id] = code.len;
            int rax_cache = -1;

            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (in->dead) continue;
                if (debug_info) nx_dbg_push_line(&dbg_lines, (uint64_t)code.len, in->line);
                int next_rax = -1;

                switch (in->op) {
                    case IR_CONST_INT:
                        emit_mov_r64_imm64(&code, R_RAX, (uint64_t)in->imm_int);
                        emit_narrow_rax(&code, in->type);
                        emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        next_rax = in->dst;
                        break;

                    case IR_CONST_FLOAT: {
                        uint64_t bits = 0;
                        if (in->type->kind == TY_F32) {
                            float f = (float)in->imm_float;
                            memcpy(&bits, &f, 4);
                        } else {
                            double d = in->imm_float;
                            memcpy(&bits, &d, 8);
                        }
                        emit_mov_r64_imm64(&code, R_RAX, bits);
                        emit_mov_rbp_r64(&code, reg_off[in->dst], R_RAX);
                        break;
                    }

                    case IR_CONST_BOOL:
                        if (in->dst >= 0 && ra.phys_reg[in->dst] >= 0) {
                            emit_mov_r64_imm64(&code, X64_CALLEE_REGS[ra.phys_reg[in->dst]], in->imm_bool ? 1ULL : 0ULL);
                        } else {
                            emit_mov_r64_imm64(&code, R_RAX, in->imm_bool ? 1ULL : 0ULL);
                            emit_mov_rbp_r64(&code, reg_off[in->dst], R_RAX);
                        }
                        break;

                    case IR_CONST_NULL:
                        if (in->dst >= 0 && ra.phys_reg[in->dst] >= 0) {
                            emit_mov_r64_imm64(&code, X64_CALLEE_REGS[ra.phys_reg[in->dst]], 0ULL);
                        } else {
                            emit_mov_r64_imm64(&code, R_RAX, 0ULL);
                            emit_mov_rbp_r64(&code, reg_off[in->dst], R_RAX);
                        }
                        break;

                    case IR_CONST_STR:
                        xb_u8(&code, 0x48); xb_u8(&code, 0x8D); xb_u8(&code, 0x05); /* lea rax, [rip+rel32] */
                        add_reloc(&rels, &rel_cnt, &rel_cap, code.len, REL_STR, (size_t)in->imm_int);
                        xb_u32(&code, 0);
                        emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        break;

                    case IR_GLOBAL_ADDR: {
                        size_t gi = 0;
                        for (size_t k = 0; k < im->global_count; k++) {
                            if (strcmp(im->globals[k].name, in->callee) == 0) { gi = k; break; }
                        }
                        xb_u8(&code, 0x48); xb_u8(&code, 0x8D); xb_u8(&code, 0x05);
                        add_reloc(&rels, &rel_cnt, &rel_cap, code.len, REL_GLOB, gi);
                        xb_u32(&code, 0);
                        emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        break;
                    }

                    case IR_FN_ADDR: {
                        int d_idx = -1;
                        for (size_t k = 0; k < def_fn_count; k++) {
                            if (strcmp(im->funcs[def_fn_indices[k]].name, in->callee) == 0) { d_idx = (int)k; break; }
                        }
                        if (d_idx >= 0) {
                            xb_u8(&code, 0x48); xb_u8(&code, 0x8D); xb_u8(&code, 0x05); /* lea rax, [rip+fn] */
                            add_reloc(&rels, &rel_cnt, &rel_cap, code.len, REL_FN, (size_t)d_idx);
                            xb_u32(&code, 0);
                        } else {
                            int ii_idx = imp_find(&imp, in->callee);
                            xb_u8(&code, 0x48); xb_u8(&code, 0x8B); xb_u8(&code, 0x05); /* mov rax, [rip+iat] */
                            add_reloc(&rels, &rel_cnt, &rel_cap, code.len, REL_IAT, (size_t)(ii_idx >= 0 ? ii_idx : 0));
                            xb_u32(&code, 0);
                        }
                        emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        break;
                    }

                    case IR_ALLOCA:
                        emit_lea_r64_rbp(&code, R_RAX, alloca_off[in->dst]);
                        emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        break;

                    case IR_COPY:
                        if (in->dst >= 0 && in->src1 >= 0 && in->dst != in->src1) {
                            if (in->type && x64_is_agg(in->type)) {
                                emit_lea_r64_rbp(&code, R_R10, reg_off[in->src1]);
                                emit_lea_r64_rbp(&code, R_R11, reg_off[in->dst]);
                                emit_memcpy_r10_r11(&code, in->type->size);
                            } else {
                                int ps = ra.phys_reg[in->src1], pd = ra.phys_reg[in->dst];
                                if (ps >= 0 && pd >= 0) {
                                    emit_mov_r64_r64(&code, X64_CALLEE_REGS[pd], X64_CALLEE_REGS[ps]);
                                } else if (ps >= 0) {
                                    emit_mov_rbp_r64(&code, reg_off[in->dst], X64_CALLEE_REGS[ps]);
                                } else if (pd >= 0) {
                                    emit_mov_r64_rbp(&code, X64_CALLEE_REGS[pd], reg_off[in->src1]);
                                } else {
                                    emit_mov_r64_rbp(&code, R_RAX, reg_off[in->src1]);
                                    emit_mov_rbp_r64(&code, reg_off[in->dst], R_RAX);
                                }
                            }
                        }
                        break;

                    case IR_LOAD:
                        if (x64_is_agg(in->type)) {
                            emit_ld_vreg(&code, R_R10, in->src1, &ra, reg_off);
                            emit_lea_r64_rbp(&code, R_R11, reg_off[in->dst]);
                            emit_memcpy_r10_r11(&code, in->type->size);
                        } else {
                            emit_ld_vreg(&code, R_RAX, in->src1, &ra, reg_off);
                            emit_scalar_load_rax(&code, in->type);
                            emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        }
                        break;

                    case IR_STORE:
                        if (x64_is_agg(in->type)) {
                            emit_lea_r64_rbp(&code, R_R10, reg_off[in->src2]);
                            emit_ld_vreg(&code, R_R11, in->src1, &ra, reg_off);
                            emit_memcpy_r10_r11(&code, in->type->size);
                        } else {
                            emit_ld_vreg(&code, R_RCX, in->src1, &ra, reg_off);
                            emit_ld_vreg(&code, R_RAX, in->src2, &ra, reg_off);
                            emit_scalar_store_rcx_rax(&code, in->type);
                        }
                        break;

                    case IR_ZERO:
                        emit_ld_vreg(&code, R_R11, in->src1, &ra, reg_off);
                        emit_memzero_r11(&code, in->type->size ? in->type->size : 8);
                        break;

                    case IR_FIELD_PTR: {
                        const Type *base_ty = fn->reg_types[in->src1]->inner;
                        size_t foff = (base_ty->kind == TY_STRUCT)
                            ? base_ty->fields[in->imm_int].offset
                            : (size_t)(in->imm_int == 0 ? 0 : 8);
                        emit_ld_vreg(&code, R_RAX, in->src1, &ra, reg_off);
                        if (foff > 0) {
                            emit_mov_r64_imm64(&code, R_RCX, (uint64_t)foff);
                            xb_u8(&code, 0x48); xb_u8(&code, 0x01); xb_u8(&code, 0xC8); /* add rax, rcx */
                        }
                        emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        break;
                    }

                    case IR_INDEX_PTR: {
                        size_t esz = in->type->inner->size ? in->type->inner->size : 1;
                        emit_load_rax_cached(&code, in->src2, &ra, reg_off, &rax_cache);
                        if (esz == 2)      { xb_u8(&code, 0x48); xb_u8(&code, 0xC1); xb_u8(&code, 0xE0); xb_u8(&code, 1); }
                        else if (esz == 4) { xb_u8(&code, 0x48); xb_u8(&code, 0xC1); xb_u8(&code, 0xE0); xb_u8(&code, 2); }
                        else if (esz == 8) { xb_u8(&code, 0x48); xb_u8(&code, 0xC1); xb_u8(&code, 0xE0); xb_u8(&code, 3); }
                        else if (esz == 16){ xb_u8(&code, 0x48); xb_u8(&code, 0xC1); xb_u8(&code, 0xE0); xb_u8(&code, 4); }
                        else if (esz > 1) {
                            emit_mov_r64_imm64(&code, R_RCX, (uint64_t)esz);
                            xb_u8(&code, 0x48); xb_u8(&code, 0x0F); xb_u8(&code, 0xAF); xb_u8(&code, 0xC1);
                        }
                        emit_ld_vreg(&code, R_RCX, in->src1, &ra, reg_off);
                        xb_u8(&code, 0x48); xb_u8(&code, 0x01); xb_u8(&code, 0xC8);
                        emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        next_rax = in->dst;
                        break;
                    }

                    case IR_BOUNDS_CHECK:
                        emit_ld_vreg(&code, R_RAX, in->src1, &ra, reg_off);
                        emit_ld_vreg(&code, R_RCX, in->src2, &ra, reg_off);
                        xb_u8(&code, 0x48); xb_u8(&code, 0x39); xb_u8(&code, 0xC8); /* cmp rax, rcx */
                        xb_u8(&code, 0x72); xb_u8(&code, 0x0C);                     /* jb +12 */
                        xb_u8(&code, 0xB9); xb_u32(&code, 101);                     /* mov ecx, 101 (5B) */
                        xb_u8(&code, 0xFF); xb_u8(&code, 0x15);                     /* call [ExitProcess] (6B) */
                        add_reloc(&rels, &rel_cnt, &rel_cap, code.len, REL_IAT, exit_proc_idx);
                        xb_u32(&code, 0);
                        xb_u8(&code, 0xCC);                                         /* int3 (1B) */
                        break;

                    case IR_NEG:
                        if (in->type && in->type->is_simd) {
                            emit_x64_simd_neg(&code, in->type, reg_off[in->src1], reg_off[in->dst]);
                            next_rax = -1;
                        } else {
                            emit_ld_vreg(&code, R_RAX, in->src1, &ra, reg_off);
                            if (in->type->kind == TY_F64) {
                                emit_mov_r64_imm64(&code, R_RCX, 0x8000000000000000ULL);
                                xb_u8(&code, 0x48); xb_u8(&code, 0x31); xb_u8(&code, 0xC8);
                            } else if (in->type->kind == TY_F32) {
                                emit_mov_r64_imm64(&code, R_RCX, 0x80000000ULL);
                                xb_u8(&code, 0x48); xb_u8(&code, 0x31); xb_u8(&code, 0xC8);
                            } else {
                                xb_u8(&code, 0x48); xb_u8(&code, 0xF7); xb_u8(&code, 0xD8); /* neg rax */
                                emit_narrow_rax(&code, in->type);
                            }
                            emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        }
                        break;

                    case IR_NOT:
                        emit_ld_vreg(&code, R_RAX, in->src1, &ra, reg_off);
                        xb_u8(&code, 0x48); xb_u8(&code, 0x85); xb_u8(&code, 0xC0); /* test rax, rax */
                        xb_u8(&code, 0x0F); xb_u8(&code, 0x94); xb_u8(&code, 0xC0); /* sete al */
                        xb_u8(&code, 0x48); xb_u8(&code, 0x0F); xb_u8(&code, 0xB6); xb_u8(&code, 0xC0);
                        emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        break;

                    case IR_CAST: {
                        const Type *st = fn->reg_types[in->src1];
                        const Type *dt = in->type;
                        bool sf = ty_is_float(st), df = ty_is_float(dt);
                        if (sf && df) {
                            emit_mov_xmm_rbp(&code, 0, reg_off[in->src1], st->kind == TY_F32);
                            if (st->kind == TY_F32 && dt->kind == TY_F64) {
                                xb_u8(&code, 0xF3); xb_u8(&code, 0x0F); xb_u8(&code, 0x5A); xb_u8(&code, 0xC0);
                            } else if (st->kind == TY_F64 && dt->kind == TY_F32) {
                                xb_u8(&code, 0xF2); xb_u8(&code, 0x0F); xb_u8(&code, 0x5A); xb_u8(&code, 0xC0);
                            }
                            emit_mov_rbp_xmm(&code, reg_off[in->dst], 0, dt->kind == TY_F32);
                        } else if (!sf && df) {
                            emit_ld_vreg(&code, R_RAX, in->src1, &ra, reg_off);
                            xb_u8(&code, dt->kind == TY_F32 ? 0xF3 : 0xF2);
                            xb_u8(&code, 0x48); xb_u8(&code, 0x0F); xb_u8(&code, 0x2A); xb_u8(&code, 0xC0);
                            emit_mov_rbp_xmm(&code, reg_off[in->dst], 0, dt->kind == TY_F32);
                        } else if (sf && !df) {
                            emit_mov_xmm_rbp(&code, 0, reg_off[in->src1], st->kind == TY_F32);
                            xb_u8(&code, st->kind == TY_F32 ? 0xF3 : 0xF2);
                            xb_u8(&code, 0x48); xb_u8(&code, 0x0F); xb_u8(&code, 0x2C); xb_u8(&code, 0xC0);
                            emit_narrow_rax(&code, dt);
                            emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        } else {
                            emit_ld_vreg(&code, R_RAX, in->src1, &ra, reg_off);
                            emit_narrow_rax(&code, dt);
                            emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                        }
                        break;
                    }

                    case IR_CALL:
                    case IR_CALL_INDIRECT: {
                        if (in->op == IR_CALL && strcmp(in->callee, "__nx_cpu_feat") == 0) {
                            if (in->arg_count > 0) emit_ld_vreg(&code, R_RAX, in->call_args[0], &ra, reg_off);
                            else emit_mov_r64_imm64(&code, R_RAX, 0);
                            emit_x64_cpu_feat(&code);
                            if (in->dst >= 0) emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                            next_rax = in->dst;
                            break;
                        }
                        bool csret = x64_is_byref_agg(in->type);
                        int32_t ac_cur = argcopy_base;

                        /* Step A: prepare any by-ref aggregate copies & stack arguments (slot >= 4) */
                        int32_t *copy_offs = in->arg_count ? (int32_t *)nx_alloc(in->arg_count * sizeof(int32_t)) : NULL;
                        int32_t sret_dst_off = 0;
                        if (csret) {
                            if (in->dst >= 0) sret_dst_off = reg_off[in->dst];
                            else { sret_dst_off = ac_cur; ac_cur += (int32_t)align_up(in->type->size, 8); }
                        }
                        for (size_t a = 0; a < in->arg_count; a++) {
                            const Type *at = fn->reg_types[in->call_args[a]];
                            if (x64_is_byref_agg(at)) {
                                copy_offs[a] = ac_cur;
                                ac_cur += (int32_t)align_up(at->size, 8);
                                emit_lea_r64_rbp(&code, R_R10, reg_off[in->call_args[a]]);
                                emit_lea_r64_rbp(&code, R_R11, copy_offs[a]);
                                emit_memcpy_r10_r11(&code, at->size);
                            }
                        }

                        /* Store stack args (slot >= 4) */
                        for (size_t a = 0; a < in->arg_count; a++) {
                            size_t slot = a + (csret ? 1 : 0);
                            if (slot < 4) continue;
                            const Type *at = fn->reg_types[in->call_args[a]];
                            if (x64_is_byref_agg(at)) emit_lea_r64_rbp(&code, R_RAX, copy_offs[a]);
                            else emit_ld_vreg(&code, R_RAX, in->call_args[a], &ra, reg_off);
                            emit_mov_rsp_r64(&code, (int32_t)(slot * 8), R_RAX);
                        }

                        /* Load register args (slot 0..3) */
                        if (csret) emit_lea_r64_rbp(&code, R_RCX, sret_dst_off);
                        for (size_t a = 0; a < in->arg_count; a++) {
                            size_t slot = a + (csret ? 1 : 0);
                            if (slot >= 4) break;
                            const Type *at = fn->reg_types[in->call_args[a]];
                            if (x64_is_byref_agg(at)) {
                                emit_lea_r64_rbp(&code, WIN64_INT_REGS[slot], copy_offs[a]);
                            } else if (ty_is_float(at)) {
                                /* Win64 variadic rule: mirror float into BOTH XMMn and INT reg */
                                emit_mov_xmm_rbp(&code, (int)slot, reg_off[in->call_args[a]], at->kind == TY_F32);
                                emit_movq_r64_xmm(&code, WIN64_INT_REGS[slot], (int)slot);
                            } else {
                                emit_ld_vreg(&code, WIN64_INT_REGS[slot], in->call_args[a], &ra, reg_off);
                            }
                        }
                        free(copy_offs);

                        /* Emit call */
                        if (in->op == IR_CALL_INDIRECT) {
                            emit_ld_vreg(&code, R_RAX, in->src1, &ra, reg_off);
                            xb_u8(&code, 0xFF); xb_u8(&code, 0xD0); /* call rax */
                        } else {
                            int d_idx = -1;
                            for (size_t k = 0; k < def_fn_count; k++) {
                                if (strcmp(im->funcs[def_fn_indices[k]].name, in->callee) == 0) { d_idx = (int)k; break; }
                            }
                            if (d_idx >= 0) {
                                xb_u8(&code, 0xE8);
                                add_reloc(&rels, &rel_cnt, &rel_cap, code.len, REL_FN, (size_t)d_idx);
                                xb_u32(&code, 0);
                            } else {
                                int ii_idx = imp_find(&imp, in->callee);
                                if (ii_idx < 0) {
                                    fprintf(stderr, "nexusc x64: unresolved extern '%s'\n", in->callee);
                                    return 1;
                                }
                                xb_u8(&code, 0xFF); xb_u8(&code, 0x15);
                                add_reloc(&rels, &rel_cnt, &rel_cap, code.len, REL_IAT, (size_t)ii_idx);
                                xb_u32(&code, 0);
                            }
                        }

                        /* Store return value */
                        if (in->dst >= 0 && !csret) {
                            if (ty_is_float(in->type)) {
                                emit_mov_rbp_xmm(&code, reg_off[in->dst], 0, in->type->kind == TY_F32);
                            } else {
                                if (in->type && in->type->kind == TY_BOOL) {
                                    xb_u8(&code, 0x84); xb_u8(&code, 0xC0);
                                    xb_u8(&code, 0x0F); xb_u8(&code, 0x95); xb_u8(&code, 0xC0);
                                    xb_u8(&code, 0x48); xb_u8(&code, 0x0F); xb_u8(&code, 0xB6); xb_u8(&code, 0xC0);
                                } else {
                                    emit_narrow_rax(&code, in->type);
                                }
                                emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                            }
                        }
                        break;
                    }

                    case IR_BR:
                        xb_u8(&code, 0xE9);
                        if (bfix_cnt == bfix_cap) {
                            bfix_cap = bfix_cap ? bfix_cap * 2 : 32;
                            bfix = (BbFixup *)nx_realloc(bfix, bfix_cap * sizeof(BbFixup));
                        }
                        bfix[bfix_cnt++] = (BbFixup){ code.len, in->true_bb };
                        xb_u32(&code, 0);
                        break;

                    case IR_CONDBR:
                        emit_load_rax_cached(&code, in->src1, &ra, reg_off, &rax_cache);
                        xb_u8(&code, 0x48); xb_u8(&code, 0x85); xb_u8(&code, 0xC0); /* test rax, rax */
                        xb_u8(&code, 0x0F); xb_u8(&code, 0x85); /* jnz true_bb */
                        if (bfix_cnt + 2 > bfix_cap) {
                            bfix_cap = bfix_cap ? bfix_cap * 2 + 2 : 32;
                            bfix = (BbFixup *)nx_realloc(bfix, bfix_cap * sizeof(BbFixup));
                        }
                        bfix[bfix_cnt++] = (BbFixup){ code.len, in->true_bb };
                        xb_u32(&code, 0);
                        xb_u8(&code, 0xE9); /* jmp false_bb */
                        bfix[bfix_cnt++] = (BbFixup){ code.len, in->false_bb };
                        xb_u32(&code, 0);
                        break;

                    case IR_RET:
                        if (in->src1 >= 0) {
                            if (has_sret) {
                                emit_lea_r64_rbp(&code, R_R10, reg_off[in->src1]);
                                emit_mov_r64_rbp(&code, R_R11, sret_off);
                                emit_memcpy_r10_r11(&code, fn->ret_type->size);
                                emit_mov_r64_rbp(&code, R_RAX, sret_off);
                            } else if (ty_is_float(fn->ret_type)) {
                                emit_mov_xmm_rbp(&code, 0, reg_off[in->src1], fn->ret_type->kind == TY_F32);
                            } else {
                                emit_ld_vreg(&code, R_RAX, in->src1, &ra, reg_off);
                            }
                        } else if (has_sret) {
                            emit_mov_r64_rbp(&code, R_R11, sret_off);
                            emit_memzero_r11(&code, fn->ret_type->size);
                            emit_mov_r64_rbp(&code, R_RAX, sret_off);
                        } else if (fn->ret_type && fn->ret_type->kind != TY_VOID) {
                            xb_u8(&code, 0x31); xb_u8(&code, 0xC0); /* xor eax, eax */
                            if (ty_is_float(fn->ret_type)) {
                                xb_u8(&code, 0x66); xb_u8(&code, 0x0F); xb_u8(&code, 0xEF); xb_u8(&code, 0xC0); /* pxor xmm0, xmm0 */
                            }
                        }
                        emit_x64_epilogue(&code, &ra, save_off);
                        break;

                    default: {
                        /* Binary arithmetic, bitwise, shift, comparison */
                        const Type *op_ty = fn->reg_types[in->src1];
                        if (op_ty && op_ty->is_simd) {
                            emit_x64_simd_binop(&code, in->op, op_ty, reg_off[in->src1], reg_off[in->src2], reg_off[in->dst]);
                            next_rax = -1;
                        } else if (ty_is_float(op_ty)) {
                            bool f32 = (op_ty->kind == TY_F32);
                            emit_mov_xmm_rbp(&code, 0, reg_off[in->src1], f32);
                            emit_mov_xmm_rbp(&code, 1, reg_off[in->src2], f32);
                            if (in->op == IR_ADD || in->op == IR_SUB || in->op == IR_MUL || in->op == IR_DIV) {
                                uint8_t opc = (in->op == IR_ADD) ? 0x58 : (in->op == IR_SUB) ? 0x5C : (in->op == IR_MUL) ? 0x59 : 0x5E;
                                xb_u8(&code, f32 ? 0xF3 : 0xF2); xb_u8(&code, 0x0F); xb_u8(&code, opc); xb_u8(&code, 0xC1);
                                emit_mov_rbp_xmm(&code, reg_off[in->dst], 0, f32);
                            } else {
                                if (!f32) xb_u8(&code, 0x66);
                                xb_u8(&code, 0x0F); xb_u8(&code, 0x2E); xb_u8(&code, 0xC1); /* ucomisd/ss xmm0, xmm1 */
                                uint8_t cc = 0x94;
                                if (in->op == IR_EQ) cc = 0x94;
                                else if (in->op == IR_NEQ) cc = 0x95;
                                else if (in->op == IR_LT) cc = 0x92;
                                else if (in->op == IR_LTE) cc = 0x96;
                                else if (in->op == IR_GT) cc = 0x97;
                                else if (in->op == IR_GTE) cc = 0x93;
                                xb_u8(&code, 0x0F); xb_u8(&code, cc); xb_u8(&code, 0xC0);
                                xb_u8(&code, 0x48); xb_u8(&code, 0x0F); xb_u8(&code, 0xB6); xb_u8(&code, 0xC0);
                                emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                            }
                        } else {
                            emit_ld_vreg(&code, R_RAX, in->src1, &ra, reg_off);
                            emit_ld_vreg(&code, R_RCX, in->src2, &ra, reg_off);
                            bool sg = ty_is_signed(op_ty);
                            switch (in->op) {
                                case IR_ADD: xb_u8(&code, 0x48); xb_u8(&code, 0x01); xb_u8(&code, 0xC8); emit_narrow_rax(&code, in->type); break;
                                case IR_SUB: xb_u8(&code, 0x48); xb_u8(&code, 0x29); xb_u8(&code, 0xC8); emit_narrow_rax(&code, in->type); break;
                                case IR_MUL: xb_u8(&code, 0x48); xb_u8(&code, 0x0F); xb_u8(&code, 0xAF); xb_u8(&code, 0xC1); emit_narrow_rax(&code, in->type); break;
                                case IR_DIV:
                                case IR_MOD:
                                    if (sg) {
                                        xb_u8(&code, 0x48); xb_u8(&code, 0x99); /* cqo */
                                        xb_u8(&code, 0x48); xb_u8(&code, 0xF7); xb_u8(&code, 0xF9); /* idiv rcx */
                                    } else {
                                        xb_u8(&code, 0x31); xb_u8(&code, 0xD2); /* xor edx, edx */
                                        xb_u8(&code, 0x48); xb_u8(&code, 0xF7); xb_u8(&code, 0xF1); /* div rcx */
                                    }
                                    if (in->op == IR_MOD) { xb_u8(&code, 0x48); xb_u8(&code, 0x89); xb_u8(&code, 0xD0); } /* mov rax, rdx */
                                    emit_narrow_rax(&code, in->type);
                                    break;
                                case IR_BIT_AND: xb_u8(&code, 0x48); xb_u8(&code, 0x21); xb_u8(&code, 0xC8); emit_narrow_rax(&code, in->type); break;
                                case IR_BIT_OR:  xb_u8(&code, 0x48); xb_u8(&code, 0x09); xb_u8(&code, 0xC8); emit_narrow_rax(&code, in->type); break;
                                case IR_BIT_XOR: xb_u8(&code, 0x48); xb_u8(&code, 0x31); xb_u8(&code, 0xC8); emit_narrow_rax(&code, in->type); break;
                                case IR_SHL: xb_u8(&code, 0x48); xb_u8(&code, 0xD3); xb_u8(&code, 0xE0); emit_narrow_rax(&code, in->type); break;
                                case IR_SHR: xb_u8(&code, 0x48); xb_u8(&code, 0xD3); xb_u8(&code, sg ? 0xF8 : 0xE8); emit_narrow_rax(&code, in->type); break;
                                default: {
                                    xb_u8(&code, 0x48); xb_u8(&code, 0x39); xb_u8(&code, 0xC8); /* cmp rax, rcx */
                                    uint8_t cc = 0x94;
                                    if (in->op == IR_EQ) cc = 0x94;
                                    else if (in->op == IR_NEQ) cc = 0x95;
                                    else if (in->op == IR_LT) cc = sg ? 0x9C : 0x92;
                                    else if (in->op == IR_LTE) cc = sg ? 0x9E : 0x96;
                                    else if (in->op == IR_GT) cc = sg ? 0x9F : 0x97;
                                    else if (in->op == IR_GTE) cc = sg ? 0x9D : 0x93;
                                    xb_u8(&code, 0x0F); xb_u8(&code, cc); xb_u8(&code, 0xC0);
                                    xb_u8(&code, 0x48); xb_u8(&code, 0x0F); xb_u8(&code, 0xB6); xb_u8(&code, 0xC0);
                                    break;
                                }
                            }
                            emit_st_vreg(&code, in->dst, R_RAX, &ra, reg_off);
                            next_rax = in->dst;
                        }
                        break;
                    }
                }
                rax_cache = next_rax;
            }
        }

        /* Patch intra-function basic block jumps */
        for (size_t k = 0; k < bfix_cnt; k++) {
            size_t poff = bfix[k].patch_off;
            size_t toff = bb_offs[bfix[k].target_bb];
            patch_i32(&code, poff, (int32_t)((int64_t)toff - (int64_t)(poff + 4)));
        }

        /* Safety epilogue in case void function falls off end */
        emit_x64_epilogue(&code, &ra, save_off);
        if (dbg_funcs) dbg_funcs[df + 1].code_size = (uint64_t)code.len - dbg_funcs[df + 1].code_off;
        nx_ir_regalloc_free(&ra);

        free(bfix); free(bb_offs); free(reg_off); free(alloca_off);
    }

    /* 5. Compute final PE32+ RVAs & File Offsets */
    const uint32_t FILE_ALIGN = 0x200;
    const uint32_t SECT_ALIGN = 0x1000;
    const uint32_t HDR_SIZE   = debug_info ? 0x400 : 0x200;

    uint32_t text_vsize  = (uint32_t)code.len;
    uint32_t text_rsize  = (uint32_t)align_up(code.len, FILE_ALIGN);
    uint32_t text_rva    = SECT_ALIGN;
    uint32_t text_foff   = HDR_SIZE;

    uint32_t rdata_vsize = (uint32_t)rdata.len;
    uint32_t rdata_rsize = (uint32_t)align_up(rdata.len, FILE_ALIGN);
    uint32_t rdata_rva   = text_rva + (uint32_t)align_up(text_vsize, SECT_ALIGN);
    uint32_t rdata_foff  = text_foff + text_rsize;

    uint32_t data_vsize  = (uint32_t)data.len;
    uint32_t data_rsize  = (uint32_t)align_up(data.len, FILE_ALIGN);
    uint32_t data_rva    = rdata_rva + (uint32_t)align_up(rdata_vsize, SECT_ALIGN);
    uint32_t data_foff   = rdata_foff + rdata_rsize;

    if (debug_info) {
        patch_i32(&rdata, dbg_dir_off + 12, 2); /* IMAGE_DEBUG_TYPE_CODEVIEW */
        patch_i32(&rdata, dbg_dir_off + 16, (int32_t)cv_len);
        patch_i32(&rdata, dbg_dir_off + 20, (int32_t)(rdata_rva + cv_off));
        patch_i32(&rdata, dbg_dir_off + 24, (int32_t)(rdata_foff + cv_off));
    }

    NxBinBuf dbg_abbrev = {0}, dbg_info = {0}, dbg_line = {0};
    XBuf coff_syms = {0}, coff_str = {0};
    char nm_da[9] = {0}, nm_di[9] = {0}, nm_dl[9] = {0};
    uint32_t da_rva = 0, da_foff = 0, da_rsize = 0, di_rva = 0, di_foff = 0, di_rsize = 0, dl_rva = 0, dl_foff = 0, dl_rsize = 0;
    uint32_t sym_file_off = 0, num_coff_syms = 0;

    uint32_t image_size  = data_rva + (uint32_t)align_up(data_vsize, SECT_ALIGN);

    if (debug_info) {
        nx_build_dwarf4(im->filename, 0x0000000140000000ULL + (uint64_t)text_rva,
                        (uint64_t)text_vsize, dbg_lines.items, dbg_lines.count,
                        dbg_funcs, def_fn_count + 1, 1,
                        &dbg_abbrev, &dbg_info, &dbg_line);
        da_rva   = image_size;
        da_foff  = data_foff + data_rsize;
        da_rsize = (uint32_t)align_up(dbg_abbrev.len ? dbg_abbrev.len : 1, FILE_ALIGN);

        di_rva   = da_rva + (uint32_t)align_up(dbg_abbrev.len ? dbg_abbrev.len : 1, SECT_ALIGN);
        di_foff  = da_foff + da_rsize;
        di_rsize = (uint32_t)align_up(dbg_info.len ? dbg_info.len : 1, FILE_ALIGN);

        dl_rva   = di_rva + (uint32_t)align_up(dbg_info.len ? dbg_info.len : 1, SECT_ALIGN);
        dl_foff  = di_foff + di_rsize;
        dl_rsize = (uint32_t)align_up(dbg_line.len ? dbg_line.len : 1, FILE_ALIGN);

        image_size = dl_rva + (uint32_t)align_up(dbg_line.len ? dbg_line.len : 1, SECT_ALIGN);

        /* COFF String Table (starts with 4-byte total length) */
        xb_u32(&coff_str, 4U);
        size_t o_da = coff_str.len; xb_bytes(&coff_str, ".debug_abbrev", 14);
        size_t o_di = coff_str.len; xb_bytes(&coff_str, ".debug_info", 12);
        size_t o_dl = coff_str.len; xb_bytes(&coff_str, ".debug_line", 12);
        snprintf(nm_da, sizeof(nm_da), "/%zu", o_da);
        snprintf(nm_di, sizeof(nm_di), "/%zu", o_di);
        snprintf(nm_dl, sizeof(nm_dl), "/%zu", o_dl);

        for (size_t si = 0; si < def_fn_count + 1; si++) {
            const char *snm = dbg_funcs[si].name ? dbg_funcs[si].name : "fn";
            size_t slen = strlen(snm);
            if (slen <= 8) {
                char shortn[8] = {0};
                memcpy(shortn, snm, slen);
                xb_bytes(&coff_syms, shortn, 8);
            } else {
                uint32_t so = (uint32_t)coff_str.len;
                xb_bytes(&coff_str, snm, slen + 1);
                xb_u32(&coff_syms, 0U);
                xb_u32(&coff_syms, so);
            }
            xb_u32(&coff_syms, (uint32_t)dbg_funcs[si].code_off); /* Value in .text */
            xb_u16(&coff_syms, 1U);     /* SectionNumber = 1 (.text) */
            xb_u16(&coff_syms, 0x0020U);/* DT_FUNCTION */
            xb_u8(&coff_syms, 2U);      /* IMAGE_SYM_CLASS_EXTERNAL */
            xb_u8(&coff_syms, 0U);      /* NumberOfAuxSymbols */
        }
        patch_i32(&coff_str, 0, (int32_t)coff_str.len);
        num_coff_syms = (uint32_t)(def_fn_count + 1);
        sym_file_off = dl_foff + dl_rsize;
    }

    /* Fill IDT, ILT, and IAT entries in .data with final RVAs */
    for (size_t d = 0; d < imp.dll_count; d++) {
        size_t idt_e = idt_base_off + d * 20;
        patch_i32(&data, idt_e + 0,  (int32_t)(data_rva + imp.dlls[d].ilt_start_off));
        patch_i32(&data, idt_e + 12, (int32_t)(data_rva + imp.dlls[d].name_off));
        patch_i32(&data, idt_e + 16, (int32_t)(data_rva + imp.dlls[d].iat_start_off));
        for (size_t k = 0; k < imp.dlls[d].sym_count; k++) {
            size_t si = imp.dlls[d].sym_indices[k];
            uint64_t hn_rva = (uint64_t)(data_rva + imp.syms[si].hn_off);
            patch_u64(&data, imp.dlls[d].ilt_start_off + k * 8, hn_rva);
            patch_u64(&data, imp.syms[si].iat_off, hn_rva);
        }
    }

    /* Patch all RIP-relative relocations in .text */
    for (size_t i = 0; i < rel_cnt; i++) {
        uint64_t target_rva = 0;
        if (rels[i].kind == REL_FN)        target_rva = text_rva + fn_code_offs[rels[i].index];
        else if (rels[i].kind == REL_IAT)  target_rva = data_rva + imp.syms[rels[i].index].iat_off;
        else if (rels[i].kind == REL_STR)  target_rva = rdata_rva + str_offs[rels[i].index];
        else if (rels[i].kind == REL_GLOB) target_rva = data_rva + glob_offs[rels[i].index];
        uint64_t next_rip_rva = (uint64_t)text_rva + rels[i].patch_off + 4;
        patch_i32(&code, rels[i].patch_off, (int32_t)((int64_t)target_rva - (int64_t)next_rip_rva));
    }

    /* 6. Assemble Final Windows PE32+ Executable */
    XBuf pe = {0};

    /* DOS Header (64 bytes) */
    xb_u16(&pe, 0x5A4D);        /* "MZ" */
    xb_zeros(&pe, 58);
    xb_u32(&pe, 0x40);          /* e_lfanew = 64 */

    /* PE Signature + COFF Header (24 bytes) */
    xb_bytes(&pe, "PE\0\0", 4);
    xb_u16(&pe, 0x8664);        /* Machine: AMD64 */
    xb_u16(&pe, debug_info ? 6 : 3); /* NumberOfSections */
    xb_u32(&pe, 0);             /* TimeDateStamp */
    xb_u32(&pe, sym_file_off);  /* PointerToSymbolTable */
    xb_u32(&pe, num_coff_syms); /* NumberOfSymbols */
    xb_u16(&pe, 240);           /* SizeOfOptionalHeader (PE32+) */
    xb_u16(&pe, 0x0022);        /* Characteristics: EXECUTABLE | LARGE_ADDRESS_AWARE */

    /* Optional Header PE32+ (240 bytes) */
    xb_u16(&pe, 0x020B);        /* Magic: PE32+ */
    xb_u8(&pe, 2); xb_u8(&pe, 0); /* Linker v2.0 */
    xb_u32(&pe, text_rsize);    /* SizeOfCode */
    xb_u32(&pe, rdata_rsize + data_rsize); /* SizeOfInitializedData */
    xb_u32(&pe, 0);             /* SizeOfUninitializedData */
    xb_u32(&pe, text_rva);      /* AddressOfEntryPoint (_start) */
    xb_u32(&pe, text_rva);      /* BaseOfCode */
    xb_u64(&pe, 0x0000000140000000ULL); /* ImageBase */
    xb_u32(&pe, SECT_ALIGN);    /* SectionAlignment */
    xb_u32(&pe, FILE_ALIGN);    /* FileAlignment */
    xb_u16(&pe, 6); xb_u16(&pe, 0); /* OS Version 6.0 */
    xb_u16(&pe, 2); xb_u16(&pe, 0); /* Image Version 2.0 */
    xb_u16(&pe, 6); xb_u16(&pe, 0); /* Subsystem Version 6.0 */
    xb_u32(&pe, 0);             /* Win32VersionValue */
    xb_u32(&pe, image_size);    /* SizeOfImage */
    xb_u32(&pe, HDR_SIZE);      /* SizeOfHeaders */
    xb_u32(&pe, 0);             /* CheckSum */
    xb_u16(&pe, 3);             /* Subsystem: WINDOWS_CUI (Console) */
    xb_u16(&pe, 0x0100);        /* DllCharacteristics: NX_COMPAT */
    xb_u64(&pe, 0x100000ULL);   /* SizeOfStackReserve (1 MB) */
    xb_u64(&pe, 0x10000ULL);    /* SizeOfStackCommit (64 KB) */
    xb_u64(&pe, 0x100000ULL);   /* SizeOfHeapReserve */
    xb_u64(&pe, 0x1000ULL);     /* SizeOfHeapCommit */
    xb_u32(&pe, 0);             /* LoaderFlags */
    xb_u32(&pe, 16);            /* NumberOfRvaAndSizes */

    /* 16 Data Directories */
    for (int d = 0; d < 16; d++) {
        if (d == 1) { xb_u32(&pe, data_rva + (uint32_t)idt_base_off); xb_u32(&pe, (uint32_t)idt_size); }
        else if (d == 6 && debug_info) { xb_u32(&pe, rdata_rva + (uint32_t)dbg_dir_off); xb_u32(&pe, 28U); }
        else if (d == 12) { xb_u32(&pe, data_rva + (uint32_t)iat_base_off); xb_u32(&pe, (uint32_t)iat_size); }
        else { xb_u32(&pe, 0); xb_u32(&pe, 0); }
    }

    /* Section Header 1: .text */
    xb_bytes(&pe, ".text\0\0\0", 8);
    xb_u32(&pe, text_vsize); xb_u32(&pe, text_rva);
    xb_u32(&pe, text_rsize); xb_u32(&pe, text_foff);
    xb_u32(&pe, 0); xb_u32(&pe, 0); xb_u16(&pe, 0); xb_u16(&pe, 0);
    xb_u32(&pe, 0x60000020U);

    /* Section Header 2: .rdata */
    xb_bytes(&pe, ".rdata\0\0", 8);
    xb_u32(&pe, rdata_vsize); xb_u32(&pe, rdata_rva);
    xb_u32(&pe, rdata_rsize); xb_u32(&pe, rdata_foff);
    xb_u32(&pe, 0); xb_u32(&pe, 0); xb_u16(&pe, 0); xb_u16(&pe, 0);
    xb_u32(&pe, 0x40000040U);

    /* Section Header 3: .data */
    xb_bytes(&pe, ".data\0\0\0", 8);
    xb_u32(&pe, data_vsize); xb_u32(&pe, data_rva);
    xb_u32(&pe, data_rsize); xb_u32(&pe, data_foff);
    xb_u32(&pe, 0); xb_u32(&pe, 0); xb_u16(&pe, 0); xb_u16(&pe, 0);
    xb_u32(&pe, 0xC0000040U);

    if (debug_info) {
        xb_bytes(&pe, nm_da, 8);
        xb_u32(&pe, (uint32_t)dbg_abbrev.len); xb_u32(&pe, da_rva);
        xb_u32(&pe, da_rsize); xb_u32(&pe, da_foff);
        xb_u32(&pe, 0); xb_u32(&pe, 0); xb_u16(&pe, 0); xb_u16(&pe, 0);
        xb_u32(&pe, 0x42000040U);

        xb_bytes(&pe, nm_di, 8);
        xb_u32(&pe, (uint32_t)dbg_info.len); xb_u32(&pe, di_rva);
        xb_u32(&pe, di_rsize); xb_u32(&pe, di_foff);
        xb_u32(&pe, 0); xb_u32(&pe, 0); xb_u16(&pe, 0); xb_u16(&pe, 0);
        xb_u32(&pe, 0x42000040U);

        xb_bytes(&pe, nm_dl, 8);
        xb_u32(&pe, (uint32_t)dbg_line.len); xb_u32(&pe, dl_rva);
        xb_u32(&pe, dl_rsize); xb_u32(&pe, dl_foff);
        xb_u32(&pe, 0); xb_u32(&pe, 0); xb_u16(&pe, 0); xb_u16(&pe, 0);
        xb_u32(&pe, 0x42000040U);
    }

    xb_align(&pe, HDR_SIZE);
    xb_bytes(&pe, code.data, code.len); xb_align(&pe, FILE_ALIGN);
    xb_bytes(&pe, rdata.data, rdata.len); xb_align(&pe, FILE_ALIGN);
    xb_bytes(&pe, data.data, data.len); xb_align(&pe, FILE_ALIGN);
    if (debug_info) {
        if (dbg_abbrev.len) xb_bytes(&pe, dbg_abbrev.data, dbg_abbrev.len);
        else xb_u8(&pe, 0);
        xb_align(&pe, FILE_ALIGN);
        if (dbg_info.len) xb_bytes(&pe, dbg_info.data, dbg_info.len);
        else xb_u8(&pe, 0);
        xb_align(&pe, FILE_ALIGN);
        if (dbg_line.len) xb_bytes(&pe, dbg_line.data, dbg_line.len);
        else xb_u8(&pe, 0);
        xb_align(&pe, FILE_ALIGN);
        xb_bytes(&pe, coff_syms.data, coff_syms.len);
        xb_bytes(&pe, coff_str.data, coff_str.len);
    }

    FILE *f = fopen(out_path, "wb");
    if (!f) { perror(out_path); }
    int wrc = 1;
    if (f) {
        wrc = (fwrite(pe.data, 1, pe.len, f) == pe.len) ? 0 : 1;
        fclose(f);
    }

    /* Cleanup */
    free(dbg_abbrev.data); free(dbg_info.data); free(dbg_line.data);
    free(coff_syms.data); free(coff_str.data);
    free(dbg_funcs); free(dbg_lines.items);
    for (size_t i = 0; i < imp.dll_count; i++) { free(imp.dlls[i].dll_name); free(imp.dlls[i].sym_indices); }
    for (size_t i = 0; i < imp.sym_count; i++) free(imp.syms[i].name);
    free(imp.dlls); free(imp.syms);
    free(def_fn_indices); free(fn_code_offs); free(str_offs); free(glob_offs);
    free(rels); free(code.data); free(rdata.data); free(data.data); free(pe.data);
    return wrc;
}

int nx_emit_x64_pe_file(const IrModule *im, const char *out_path) {
    return nx_emit_x64_pe_file_ex(im, out_path, false);
}