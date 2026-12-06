/*
 * NEXUS v24.0.0 -- Multi-Architecture Native Tiered Method JIT Compiler
 * Architectures:
 *   - x86_64 (Windows x64 & Linux/macOS SysV x64):
 *       1. JIT_I64    -- 64-bit Integer GPR + Bitwise/Shift + Cross-Function CALL rel32
 *       2. JIT_F64    -- Float64 SSE2 (10 regs) + Cross-Function CALL rel32
 *       3. JIT_TENSOR -- Direct 15-Reg SSE2 Tensor Memory Load/Store + Bounds Guard
 *   - ARM64 / AArch64 (Apple Silicon, Linux ARM64, Android):
 *       1. JIT_I64    -- Native 64-bit AArch64 GPR JIT (x19..x25 callee-saved, BL rel26)
 */
#ifndef NEXUS_JIT_H
#define NEXUS_JIT_H

#define JIT_NONE    0
#define JIT_I64     1
#define JIT_F64     2
#define JIT_TENSOR  3
#define JIT_FAIL   (-1)
#define JIT_BUSY   (-2)

typedef struct {
    double   fargs[4];  /* offset 0..31  */
    double  *tptrs[4];  /* offset 32..63 */
    uint64_t tlens[4];  /* offset 64..95 */
} JitTensorCtx;

typedef int64_t (*JitI64Fn)(int64_t, int64_t, int64_t, int64_t);
typedef double  (*JitF64Fn)(double, double, double, double);
typedef double  (*JitTensorFn)(JitTensorCtx *ctx);

static uint8_t *g_jit_mem = NULL;
static size_t   g_jit_off = 0;
static size_t   g_jit_cap = 0;
static size_t   g_jit_fns = 0;

static void jit_ensure_mem(void) {
    if (!g_jit_mem) {
        g_jit_cap = 2 * 1024 * 1024;
#ifdef _WIN32
        g_jit_mem = (uint8_t *)VirtualAlloc(NULL, g_jit_cap, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS 0x20
#endif
        int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#ifdef MAP_JIT
        flags |= MAP_JIT;
#endif
        void *p = mmap(NULL, g_jit_cap, PROT_READ | PROT_WRITE | PROT_EXEC, flags, -1, 0);
        g_jit_mem = (p == MAP_FAILED) ? NULL : (uint8_t *)p;
#endif
        g_jit_off = 0;
    }
}

/* Pure ARMv8-A (AArch64) 32-bit Instruction Encoders (verified on all host architectures) */
static inline uint32_t a64_enc_add(uint32_t rd, uint32_t rn, uint32_t rm)  { return 0x8B000000u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rd & 31u); }
static inline uint32_t a64_enc_sub(uint32_t rd, uint32_t rn, uint32_t rm)  { return 0xCB000000u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rd & 31u); }
static inline uint32_t a64_enc_mul(uint32_t rd, uint32_t rn, uint32_t rm)  { return 0x9B007C00u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rd & 31u); }
static inline uint32_t a64_enc_and(uint32_t rd, uint32_t rn, uint32_t rm)  { return 0x8A000000u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rd & 31u); }
static inline uint32_t a64_enc_orr(uint32_t rd, uint32_t rn, uint32_t rm)  { return 0xAA000000u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rd & 31u); }
static inline uint32_t a64_enc_eor(uint32_t rd, uint32_t rn, uint32_t rm)  { return 0xCA000000u | ((rm & 31u) << 16) | ((rn & 31u) << 5) | (rd & 31u); }
static inline uint32_t a64_enc_movz(uint32_t rd, uint16_t imm, uint32_t sh){ return 0xD2800000u | ((sh & 3u) << 21) | ((uint32_t)imm << 5) | (rd & 31u); }
static inline uint32_t a64_enc_ret(void)                                   { return 0xD65F03C0u; }

static Val bi_jit_verify_arm64(int argc, Val *argv) {
    (void)argc; (void)argv;
    uint32_t w_add  = a64_enc_add(0, 0, 1);      /* add x0, x0, x1 -> 0x8B010000 */
    uint32_t w_sub  = a64_enc_sub(0, 0, 1);      /* sub x0, x0, x1 -> 0xCB010000 */
    uint32_t w_mul  = a64_enc_mul(0, 0, 1);      /* mul x0, x0, x1 -> 0x9B017C00 */
    uint32_t w_and  = a64_enc_and(0, 0, 1);      /* and x0, x0, x1 -> 0x8A010000 */
    uint32_t w_orr  = a64_enc_orr(0, 0, 1);      /* orr x0, x0, x1 -> 0xAA010000 */
    uint32_t w_eor  = a64_enc_eor(0, 0, 1);      /* eor x0, x0, x1 -> 0xCA010000 */
    uint32_t w_movz = a64_enc_movz(0, 42, 0);    /* movz x0, #42   -> 0xD2800540 */
    uint32_t w_ret  = a64_enc_ret();             /* ret            -> 0xD65F03C0 */
    bool ok = (w_add == 0x8B010000u && w_sub == 0xCB010000u && w_mul == 0x9B017C00u &&
               w_and == 0x8A010000u && w_orr == 0xAA010000u && w_eor == 0xCA010000u &&
               w_movz == 0xD2800540u && w_ret == 0xD65F03C0u);
    return BOOL_VAL(ok);
}

static bool is_exact_i64(double d) { return isfinite(d) && floor(d) == d && fabs(d) < 4503599627370496.0; }
static size_t bc_inst_len(uint8_t op) {
    switch (op) {
        case OP_GET_LOCAL: case OP_SET_LOCAL: case OP_CALL: return 2;
        case OP_CONST: case OP_INC_LOCAL: case OP_GET_GLOBAL:
        case OP_JMP: case OP_JMP_FALSE: case OP_JMP_TRUE: case OP_LOOP: return 3;
        default: return 1;
    }
}
static inline int sm_get(uint64_t sm, int slot) { return (int)((sm >> (slot * 4)) & 0xFULL); }
static inline uint64_t sm_set(uint64_t sm, int slot, int v) {
    return (sm & ~(0xFULL << (slot * 4))) | (((uint64_t)(v & 0xF)) << (slot * 4));
}

typedef struct { size_t jit_patch_off; int bc_target; } JitFixup;

#if defined(__x86_64__) || defined(_M_X64)

typedef struct { uint8_t *base; size_t len, cap; } JitBuf;
static inline void jb_u8(JitBuf *b, uint8_t v)   { if (b->len < b->cap) b->base[b->len++] = v; }
static inline void jb_i32(JitBuf *b, int32_t v)  { if (b->len + 4 <= b->cap) { memcpy(b->base + b->len, &v, 4); b->len += 4; } }
static inline void jb_u64(JitBuf *b, uint64_t v) { if (b->len + 8 <= b->cap) { memcpy(b->base + b->len, &v, 8); b->len += 8; } }

enum {
    XR_RAX=0, XR_RCX=1, XR_RDX=2, XR_RBX=3, XR_RSP=4, XR_RBP=5, XR_RSI=6, XR_RDI=7,
    XR_R8=8, XR_R9=9, XR_R10=10, XR_R11=11, XR_R12=12, XR_R13=13, XR_R14=14, XR_R15=15
};

#ifdef _WIN32
#define JIT_MAX_I64_SLOTS 7
#define JIT_MAX_F64_SLOTS 10
#define JIT_CTX_ARG_REG   XR_RCX
static const uint8_t JIT_GREGS[7] = { XR_RBX, XR_RSI, XR_RDI, XR_R12, XR_R13, XR_R14, XR_R15 };
static const uint8_t JIT_IARGS[4] = { XR_RCX, XR_RDX, XR_R8, XR_R9 };
#else
#define JIT_MAX_I64_SLOTS 5
#define JIT_MAX_F64_SLOTS 10
#define JIT_CTX_ARG_REG   XR_RDI
static const uint8_t JIT_GREGS[7] = { XR_RBX, XR_R12, XR_R13, XR_R14, XR_R15, XR_RBX, XR_RBX };
static const uint8_t JIT_IARGS[4] = { XR_RDI, XR_RSI, XR_RDX, XR_RCX };
#endif

static inline uint8_t xrex(int w, int r, int x, int b) {
    return (uint8_t)(0x40 | (w ? 8 : 0) | ((r >> 3) << 2) | ((x >> 3) << 1) | (b >> 3));
}
static inline uint8_t xmodrm(int mod, int reg, int rm) {
    return (uint8_t)((mod << 6) | ((reg & 7) << 3) | (rm & 7));
}

static void j_push(JitBuf *b, uint8_t r) { if (r >= 8) jb_u8(b, 0x41); jb_u8(b, (uint8_t)(0x50 + (r & 7))); }
static void j_pop(JitBuf *b, uint8_t r)  { if (r >= 8) jb_u8(b, 0x41); jb_u8(b, (uint8_t)(0x58 + (r & 7))); }
static void j_mov_rr(JitBuf *b, uint8_t dst, uint8_t src) {
    if (dst == src) return;
    jb_u8(b, xrex(1, src, 0, dst)); jb_u8(b, 0x89); jb_u8(b, xmodrm(3, src, dst));
}
static void j_mov_ri(JitBuf *b, uint8_t dst, int64_t imm) {
    if (imm == 0) {
        if (dst >= 8) jb_u8(b, xrex(0, dst, 0, dst));
        jb_u8(b, 0x31); jb_u8(b, xmodrm(3, dst, dst)); return;
    }
    if (imm >= -2147483648LL && imm <= 2147483647LL) {
        jb_u8(b, xrex(1, 0, 0, dst)); jb_u8(b, 0xC7); jb_u8(b, xmodrm(3, 0, dst)); jb_i32(b, (int32_t)imm); return;
    }
    jb_u8(b, xrex(1, 0, 0, dst)); jb_u8(b, (uint8_t)(0xB8 + (dst & 7))); jb_u64(b, (uint64_t)imm);
}
static void j_add_rr(JitBuf *b, uint8_t dst, uint8_t src) { jb_u8(b, xrex(1, src, 0, dst)); jb_u8(b, 0x01); jb_u8(b, xmodrm(3, src, dst)); }
static void j_sub_rr(JitBuf *b, uint8_t dst, uint8_t src) { jb_u8(b, xrex(1, src, 0, dst)); jb_u8(b, 0x29); jb_u8(b, xmodrm(3, src, dst)); }
static void j_add_ri(JitBuf *b, uint8_t dst, int64_t imm) {
    if (imm == 0) return;
    if (imm >= -128 && imm <= 127) { jb_u8(b, xrex(1, 0, 0, dst)); jb_u8(b, 0x83); jb_u8(b, xmodrm(3, 0, dst)); jb_u8(b, (uint8_t)(int8_t)imm); }
    else if (imm >= -2147483648LL && imm <= 2147483647LL) { jb_u8(b, xrex(1, 0, 0, dst)); jb_u8(b, 0x81); jb_u8(b, xmodrm(3, 0, dst)); jb_i32(b, (int32_t)imm); }
    else { j_mov_ri(b, XR_R10, imm); j_add_rr(b, dst, XR_R10); }
}
static void j_sub_ri(JitBuf *b, uint8_t dst, int64_t imm) {
    if (imm == 0) return;
    if (imm >= -128 && imm <= 127) { jb_u8(b, xrex(1, 0, 0, dst)); jb_u8(b, 0x83); jb_u8(b, xmodrm(3, 5, dst)); jb_u8(b, (uint8_t)(int8_t)imm); }
    else if (imm >= -2147483648LL && imm <= 2147483647LL) { jb_u8(b, xrex(1, 0, 0, dst)); jb_u8(b, 0x81); jb_u8(b, xmodrm(3, 5, dst)); jb_i32(b, (int32_t)imm); }
    else { j_mov_ri(b, XR_R10, imm); j_sub_rr(b, dst, XR_R10); }
}
static void j_imul_rr(JitBuf *b, uint8_t dst, uint8_t src) { jb_u8(b, xrex(1, dst, 0, src)); jb_u8(b, 0x0F); jb_u8(b, 0xAF); jb_u8(b, xmodrm(3, dst, src)); }
static void j_and_rr(JitBuf *b, uint8_t dst, uint8_t src)  { jb_u8(b, xrex(1, src, 0, dst)); jb_u8(b, 0x21); jb_u8(b, xmodrm(3, src, dst)); }
static void j_or_rr(JitBuf *b, uint8_t dst, uint8_t src)   { jb_u8(b, xrex(1, src, 0, dst)); jb_u8(b, 0x09); jb_u8(b, xmodrm(3, src, dst)); }
static void j_xor_rr(JitBuf *b, uint8_t dst, uint8_t src)  { jb_u8(b, xrex(1, src, 0, dst)); jb_u8(b, 0x31); jb_u8(b, xmodrm(3, src, dst)); }
static void j_shl_rr(JitBuf *b, uint8_t dst, uint8_t src)  { j_mov_rr(b, XR_RCX, src); jb_u8(b, xrex(1, 0, 0, dst)); jb_u8(b, 0xD3); jb_u8(b, xmodrm(3, 4, dst)); }
static void j_sar_rr(JitBuf *b, uint8_t dst, uint8_t src)  { j_mov_rr(b, XR_RCX, src); jb_u8(b, xrex(1, 0, 0, dst)); jb_u8(b, 0xD3); jb_u8(b, xmodrm(3, 7, dst)); }
static void j_neg(JitBuf *b, uint8_t r) { jb_u8(b, xrex(1, 0, 0, r)); jb_u8(b, 0xF7); jb_u8(b, xmodrm(3, 3, r)); }
static void j_cmp_rr(JitBuf *b, uint8_t a, uint8_t c) { jb_u8(b, xrex(1, c, 0, a)); jb_u8(b, 0x39); jb_u8(b, xmodrm(3, c, a)); }
static void j_cmp_ri(JitBuf *b, uint8_t a, int64_t imm) {
    if (imm >= -128 && imm <= 127) { jb_u8(b, xrex(1, 0, 0, a)); jb_u8(b, 0x83); jb_u8(b, xmodrm(3, 7, a)); jb_u8(b, (uint8_t)(int8_t)imm); }
    else if (imm >= -2147483648LL && imm <= 2147483647LL) { jb_u8(b, xrex(1, 0, 0, a)); jb_u8(b, 0x81); jb_u8(b, xmodrm(3, 7, a)); jb_i32(b, (int32_t)imm); }
    else { j_mov_ri(b, XR_R10, imm); j_cmp_rr(b, a, XR_R10); }
}
static void j_test_rr(JitBuf *b, uint8_t r) { jb_u8(b, xrex(1, r, 0, r)); jb_u8(b, 0x85); jb_u8(b, xmodrm(3, r, r)); }
static void j_setcc_rax(JitBuf *b, uint8_t setop) {
    jb_u8(b, 0x0F); jb_u8(b, setop); jb_u8(b, 0xC0);
    jb_u8(b, 0x48); jb_u8(b, 0x0F); jb_u8(b, 0xB6); jb_u8(b, 0xC0);
}
static size_t j_jmp_rel32(JitBuf *b) { jb_u8(b, 0xE9); size_t p = b->len; jb_i32(b, 0); return p; }
static size_t j_jcc_rel32(JitBuf *b, uint8_t cc) { jb_u8(b, 0x0F); jb_u8(b, cc); size_t p = b->len; jb_i32(b, 0); return p; }
static void j_call_target(JitBuf *b, uint8_t *target) {
    jb_u8(b, 0xE8); int32_t rel = (int32_t)(target - (b->base + b->len + 4)); jb_i32(b, rel);
}

static void j_movsd_rr(JitBuf *b, uint8_t dst, uint8_t src) {
    if (dst == src) return;
    jb_u8(b, 0xF2); if (dst >= 8 || src >= 8) jb_u8(b, xrex(0, dst, 0, src));
    jb_u8(b, 0x0F); jb_u8(b, 0x10); jb_u8(b, xmodrm(3, dst, src));
}
static void j_movsd_imm(JitBuf *b, uint8_t dst, double v) {
    uint64_t bits = 0; memcpy(&bits, &v, 8);
    if (bits == 0) {
        jb_u8(b, 0x66); if (dst >= 8) jb_u8(b, xrex(0, dst, 0, dst));
        jb_u8(b, 0x0F); jb_u8(b, 0x57); jb_u8(b, xmodrm(3, dst, dst)); return;
    }
    j_mov_ri(b, XR_RAX, (int64_t)bits);
    jb_u8(b, 0x66); jb_u8(b, xrex(1, dst, 0, 0)); jb_u8(b, 0x0F); jb_u8(b, 0x6E); jb_u8(b, xmodrm(3, dst, 0));
}
static void j_sse_op(JitBuf *b, uint8_t op, uint8_t dst, uint8_t src) {
    jb_u8(b, 0xF2); if (dst >= 8 || src >= 8) jb_u8(b, xrex(0, dst, 0, src));
    jb_u8(b, 0x0F); jb_u8(b, op); jb_u8(b, xmodrm(3, dst, src));
}
static void j_ucomisd(JitBuf *b, uint8_t a, uint8_t c) {
    jb_u8(b, 0x66); if (a >= 8 || c >= 8) jb_u8(b, xrex(0, a, 0, c));
    jb_u8(b, 0x0F); jb_u8(b, 0x2E); jb_u8(b, xmodrm(3, a, c));
}
static void j_store_xmm_rsp(JitBuf *b, uint8_t r, uint8_t disp) {
    jb_u8(b, 0xF2); if (r >= 8) jb_u8(b, xrex(0, r, 0, 0));
    jb_u8(b, 0x0F); jb_u8(b, 0x11); jb_u8(b, xmodrm(1, r, 4)); jb_u8(b, 0x24); jb_u8(b, disp);
}
static void j_load_xmm_rsp(JitBuf *b, uint8_t r, uint8_t disp) {
    jb_u8(b, 0xF2); if (r >= 8) jb_u8(b, xrex(0, r, 0, 0));
    jb_u8(b, 0x0F); jb_u8(b, 0x10); jb_u8(b, xmodrm(1, r, 4)); jb_u8(b, 0x24); jb_u8(b, disp);
}
static void j_cvtsi2sd_rax(JitBuf *b, uint8_t dst) {
    jb_u8(b, 0xF2); jb_u8(b, xrex(1, dst, 0, 0)); jb_u8(b, 0x0F); jb_u8(b, 0x2A); jb_u8(b, xmodrm(3, dst, 0));
}
static void j_cvttsd2si_rax(JitBuf *b, uint8_t src) {
    jb_u8(b, 0xF2); jb_u8(b, xrex(1, 0, 0, src)); jb_u8(b, 0x0F); jb_u8(b, 0x2C); jb_u8(b, xmodrm(3, 0, src));
}
static void j_mov_r_rbx(JitBuf *b, uint8_t dst, uint8_t disp) {
    jb_u8(b, xrex(1, dst, 0, XR_RBX)); jb_u8(b, 0x8B); jb_u8(b, xmodrm(1, dst, XR_RBX)); jb_u8(b, disp);
}
static void j_movsd_load_rbx(JitBuf *b, uint8_t dst, uint8_t disp) {
    jb_u8(b, 0xF2); if (dst >= 8) jb_u8(b, xrex(0, dst, 0, 0));
    jb_u8(b, 0x0F); jb_u8(b, 0x10); jb_u8(b, xmodrm(1, dst, XR_RBX)); jb_u8(b, disp);
}
static void j_cmp_rax_rbx(JitBuf *b, uint8_t disp) {
    jb_u8(b, 0x48); jb_u8(b, 0x3B); jb_u8(b, xmodrm(1, XR_RAX, XR_RBX)); jb_u8(b, disp);
}
static void j_movsd_load_idx(JitBuf *b, uint8_t dst, uint8_t base_r) {
    jb_u8(b, 0xF2); jb_u8(b, xrex(0, dst, XR_RAX, base_r));
    jb_u8(b, 0x0F); jb_u8(b, 0x10); jb_u8(b, xmodrm(1, dst, 4));
    jb_u8(b, (uint8_t)(0xC0 | (base_r & 7))); jb_u8(b, 0);
}
static void j_movsd_store_idx(JitBuf *b, uint8_t base_r, uint8_t src) {
    jb_u8(b, 0xF2); jb_u8(b, xrex(0, src, XR_RAX, base_r));
    jb_u8(b, 0x0F); jb_u8(b, 0x11); jb_u8(b, xmodrm(1, src, 4));
    jb_u8(b, (uint8_t)(0xC0 | (base_r & 7))); jb_u8(b, 0);
}

static bool is_cmp_op(uint8_t op) { return op == OP_EQ || op == OP_NEQ || op == OP_LT || op == OP_LTE || op == OP_GT || op == OP_GTE; }
static uint8_t cmp_inv_jcc_i64(uint8_t op) {
    switch (op) { case OP_EQ: return 0x85; case OP_NEQ: return 0x84; case OP_LT: return 0x8D; case OP_LTE: return 0x8F; case OP_GT: return 0x8E; case OP_GTE: return 0x8C; default: return 0x84; }
}
static uint8_t cmp_inv_jcc_f64(uint8_t op) {
    switch (op) { case OP_EQ: return 0x85; case OP_NEQ: return 0x84; case OP_LT: return 0x83; case OP_LTE: return 0x87; case OP_GT: return 0x86; case OP_GTE: return 0x82; default: return 0x84; }
}
static uint8_t cmp_setcc_i64(uint8_t op) {
    switch (op) { case OP_EQ: return 0x94; case OP_NEQ: return 0x95; case OP_LT: return 0x9C; case OP_LTE: return 0x9E; case OP_GT: return 0x9F; case OP_GTE: return 0x9D; default: return 0x94; }
}
static uint8_t cmp_setcc_f64(uint8_t op) {
    switch (op) { case OP_EQ: return 0x94; case OP_NEQ: return 0x95; case OP_LT: return 0x92; case OP_LTE: return 0x96; case OP_GT: return 0x97; case OP_GTE: return 0x93; default: return 0x94; }
}

/* Direct 15-Reg SSE2 Tensor-Loop JIT Compiler (Win64 + Linux SysV x64) */
static void jit_compile_tensor(ObjFn *fn, uint8_t tmask) {
    if (g_debug_mode) { fn->jit_state = JIT_FAIL; return; }
    fn->jit_state = JIT_FAIL;
    if (fn->arity > 4 || fn->upval_cnt > 0 || fn->chunk.len == 0 || fn->chunk.len > 4096) return;

    const uint8_t *code = fn->chunk.code;
    size_t clen = fn->chunk.len;
    const Val *consts = fn->chunk.consts;

    int *depth = (int *)malloc(clen * sizeof(int));
    uint64_t *tstate = (uint64_t *)calloc(clen, sizeof(uint64_t));
    int *trefs = (int *)calloc(clen + 1, sizeof(int));
    for (size_t i = 0; i < clen; i++) depth[i] = -1;

    uint64_t init_ts = 0;
    for (int k = 0; k < fn->arity; k++) {
        if ((tmask >> k) & 1) init_ts = sm_set(init_ts, k + 1, k + 1);
    }

    int max_depth = 1 + fn->arity, max_local = fn->arity;
    depth[0] = 1 + fn->arity;
    tstate[0] = init_ts;

    bool changed = true, ok = true;
    int iters = 0;
    while (changed && ok && iters++ < 64) {
        changed = false;
        for (size_t i = 0; i < clen && ok; ) {
            uint8_t op = code[i]; size_t ilen = bc_inst_len(op);
            if (depth[i] < 0) { i += ilen; continue; }
            int d = depth[i], nd = d;
            uint64_t ts = tstate[i], nts = ts;
            int jtgt = -1; bool fall = true;

            switch (op) {
                case OP_CONST: {
                    uint16_t ci = (uint16_t)(code[i+1] | (code[i+2] << 8));
                    if (!IS_NUM(consts[ci])) { ok = false; break; }
                    nts = sm_set(ts, d, 0); nd = d + 1; break;
                }
                case OP_TRUE: case OP_FALSE: case OP_NIL: nts = sm_set(ts, d, 0); nd = d + 1; break;
                case OP_DUP: nts = sm_set(ts, d, sm_get(ts, d - 1)); nd = d + 1; break;
                case OP_GET_LOCAL: {
                    uint8_t s = code[i+1];
                    if (s == 0 || s > 15) { ok = false; break; }
                    if (s > max_local) max_local = s;
                    int tv = (s <= fn->arity && ((tmask >> (s - 1)) & 1)) ? s : 0;
                    nts = sm_set(ts, d, tv); nd = d + 1; break;
                }
                case OP_SET_LOCAL: {
                    uint8_t s = code[i+1];
                    if (s == 0 || s > 15 || d < 2) { ok = false; break; }
                    if (s <= fn->arity && ((tmask >> (s - 1)) & 1)) { ok = false; break; }
                    if (sm_get(ts, d - 1) != 0) { ok = false; break; }
                    if (s > max_local) max_local = s;
                    nd = d; break;
                }
                case OP_INC_LOCAL: {
                    uint8_t s = code[i+1];
                    if (s == 0 || s > 15 || (s <= fn->arity && ((tmask >> (s - 1)) & 1))) { ok = false; break; }
                    if (s > max_local) max_local = s;
                    nd = d; break;
                }
                case OP_POP: if (d <= 1) { ok = false; break; } nd = d - 1; nts = sm_set(ts, nd, 0); break;
                case OP_GET_IDX:
                    if (d < 3 || sm_get(ts, d - 2) == 0 || sm_get(ts, d - 1) != 0) { ok = false; break; }
                    nd = d - 1; nts = sm_set(ts, d - 2, 0); nts = sm_set(nts, d - 1, 0); break;
                case OP_SET_IDX:
                    if (d < 4 || sm_get(ts, d - 3) == 0 || sm_get(ts, d - 2) != 0 || sm_get(ts, d - 1) != 0) { ok = false; break; }
                    nd = d - 2; nts = sm_set(ts, d - 3, 0); nts = sm_set(nts, d - 2, 0); nts = sm_set(nts, d - 1, 0); break;
                case OP_LEN:
                    if (d < 2 || sm_get(ts, d - 1) == 0) { ok = false; break; }
                    nd = d; nts = sm_set(ts, d - 1, 0); break;
                case OP_ADD: case OP_SUB: case OP_MUL: case OP_DIV:
                case OP_EQ: case OP_NEQ: case OP_LT: case OP_LTE: case OP_GT: case OP_GTE:
                    if (d < 3 || sm_get(ts, d - 2) != 0 || sm_get(ts, d - 1) != 0) { ok = false; break; }
                    nd = d - 1; nts = sm_set(ts, nd, 0); break;
                case OP_NEG: case OP_NOT: if (d < 2 || sm_get(ts, d - 1) != 0) { ok = false; break; } nd = d; break;
                case OP_JMP: jtgt = (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)); fall = false; break;
                case OP_JMP_FALSE: case OP_JMP_TRUE:
                    if (d < 2 || sm_get(ts, d - 1) != 0) { ok = false; break; }
                    jtgt = (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)); break;
                case OP_LOOP: jtgt = (int)i + 3 - (uint16_t)(code[i+1] | (code[i+2] << 8)); fall = false; break;
                case OP_RETURN: if (d < 2 || sm_get(ts, d - 1) != 0) { ok = false; break; } fall = false; break;
                default: ok = false; break;
            }
            if (!ok || nd > 16) { ok = false; break; }
            if (nd > max_depth) max_depth = nd;

            if (fall && i + ilen < clen) {
                size_t nx = i + ilen;
                if (depth[nx] < 0) { depth[nx] = nd; tstate[nx] = nts; changed = true; }
                else if (depth[nx] != nd || tstate[nx] != nts) { ok = false; break; }
            }
            if (jtgt >= 0) {
                if ((size_t)jtgt >= clen) { ok = false; break; }
                if (depth[jtgt] < 0) { depth[jtgt] = nd; tstate[jtgt] = nts; changed = true; }
                else if (depth[jtgt] != nd || tstate[jtgt] != nts) { ok = false; break; }
            }
            i += ilen;
        }
    }

    if (!ok || max_depth > 16 || max_local > 15) { free(depth); free(tstate); free(trefs); return; }

    for (size_t i = 0; i < clen; ) {
        uint8_t op = code[i]; size_t ilen = bc_inst_len(op);
        if (depth[i] >= 0) {
            if (op == OP_JMP || op == OP_JMP_FALSE || op == OP_JMP_TRUE) trefs[i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8))]++;
            else if (op == OP_LOOP) trefs[i + 3 - (uint16_t)(code[i+1] | (code[i+2] << 8))]++;
        }
        i += ilen;
    }

    jit_ensure_mem();
    if (!g_jit_mem || g_jit_off + 65536 > g_jit_cap) { free(depth); free(tstate); free(trefs); return; }
    g_jit_off = (g_jit_off + 15) & ~(size_t)15;

    JitBuf jb = { g_jit_mem + g_jit_off, 0, g_jit_cap - g_jit_off };
    size_t *bc_to_jit = (size_t *)calloc(clen + 1, sizeof(size_t));
    JitFixup *fixups = (JitFixup *)malloc((clen + 16) * sizeof(JitFixup));
    size_t fix_cnt = 0;

    int max_slot = max_depth - 1;
    if (max_local > max_slot) max_slot = max_local;
    if (max_slot > 15) max_slot = 15;
    int n_saved_xmm = (max_slot >= 6) ? (max_slot - 5) : 0;

    j_push(&jb, XR_RBX); j_push(&jb, XR_R12); j_push(&jb, XR_R13); j_push(&jb, XR_R14); j_push(&jb, XR_R15);
    int fbytes = ((n_saved_xmm * 8) + 15) & ~15;
    if (fbytes > 0) j_sub_ri(&jb, XR_RSP, fbytes);
    for (int k = 0; k < n_saved_xmm; k++) j_store_xmm_rsp(&jb, (uint8_t)(6 + k), (uint8_t)(k * 8));

    j_mov_rr(&jb, XR_RBX, JIT_CTX_ARG_REG);
    for (int k = 0; k < fn->arity; k++) {
        if ((tmask >> k) & 1) j_mov_r_rbx(&jb, (uint8_t)(XR_R12 + k), (uint8_t)(32 + k * 8));
        else j_movsd_load_rbx(&jb, (uint8_t)(1 + k), (uint8_t)(k * 8));
    }

    for (size_t i = 0; i < clen; ) {
        bc_to_jit[i] = jb.len;
        uint8_t op = code[i]; size_t ilen = bc_inst_len(op);
        if (depth[i] < 0) { i += ilen; continue; }
        int d = depth[i];
        uint64_t ts = tstate[i];

        if (op == OP_GET_LOCAL && i + 8 <= clen &&
            !trefs[i+2] && !trefs[i+4] && !trefs[i+5] && !trefs[i+8] &&
            code[i+2] == OP_GET_LOCAL && is_cmp_op(code[i+4]) && code[i+5] == OP_JMP_FALSE && code[i+8] == OP_POP) {
            uint8_t sa = code[i+1], sb2 = code[i+3];
            bool a_num = !(sa <= fn->arity && ((tmask >> (sa - 1)) & 1));
            bool b_num = !(sb2 <= fn->arity && ((tmask >> (sb2 - 1)) & 1));
            int tgt = (int)(i + 8) + (uint16_t)(code[i+6] | (code[i+7] << 8));
            if (a_num && b_num && (size_t)tgt < clen && code[tgt] == OP_POP && trefs[tgt] == 1) {
                j_ucomisd(&jb, sa, sb2);
                fixups[fix_cnt++] = (JitFixup){ j_jcc_rel32(&jb, cmp_inv_jcc_f64(code[i+4])), tgt + 1 };
                i += 9; continue;
            }
        }
        if (op == OP_GET_LOCAL && i + 7 < clen &&
            !trefs[i+2] && !trefs[i+4] && !trefs[i+5] && !trefs[i+7] &&
            code[i+2] == OP_GET_LOCAL &&
            (code[i+4] == OP_ADD || code[i+4] == OP_SUB || code[i+4] == OP_MUL || code[i+4] == OP_DIV) &&
            code[i+5] == OP_SET_LOCAL && code[i+6] == code[i+1] && code[i+7] == OP_POP) {
            uint8_t sop = code[i+4]==OP_ADD?0x58 : code[i+4]==OP_SUB?0x5C : code[i+4]==OP_MUL?0x59 : 0x5E;
            j_sse_op(&jb, sop, code[i+1], code[i+3]);
            i += 8; continue;
        }

        switch (op) {
            case OP_CONST: { uint16_t ci = (uint16_t)(code[i+1] | (code[i+2] << 8)); j_movsd_imm(&jb, (uint8_t)d, as_num(consts[ci])); break; }
            case OP_TRUE:  j_movsd_imm(&jb, (uint8_t)d, 1.0); break;
            case OP_FALSE: case OP_NIL: j_movsd_imm(&jb, (uint8_t)d, 0.0); break;
            case OP_DUP:   if (sm_get(ts, d - 1) == 0) j_movsd_rr(&jb, (uint8_t)d, (uint8_t)(d - 1)); break;
            case OP_POP:   break;
            case OP_GET_LOCAL: {
                uint8_t s = code[i+1];
                if (!(s <= fn->arity && ((tmask >> (s - 1)) & 1))) j_movsd_rr(&jb, (uint8_t)d, s);
                break;
            }
            case OP_SET_LOCAL: j_movsd_rr(&jb, code[i+1], (uint8_t)(d - 1)); break;
            case OP_INC_LOCAL: j_movsd_imm(&jb, 0, (double)(int8_t)code[i+2]); j_sse_op(&jb, 0x58, code[i+1], 0); break;
            case OP_GET_IDX: {
                int tid = sm_get(ts, d - 2) - 1;
                j_cvttsd2si_rax(&jb, (uint8_t)(d - 1));
                j_cmp_rax_rbx(&jb, (uint8_t)(64 + tid * 8));
                jb_u8(&jb, 0x73); size_t j_oob = jb.len; jb_u8(&jb, 0);
                j_movsd_load_idx(&jb, (uint8_t)(d - 2), (uint8_t)(XR_R12 + tid));
                jb_u8(&jb, 0xEB); size_t j_done = jb.len; jb_u8(&jb, 0);
                jb.base[j_oob] = (uint8_t)(jb.len - (j_oob + 1));
                j_movsd_imm(&jb, (uint8_t)(d - 2), 0.0);
                jb.base[j_done] = (uint8_t)(jb.len - (j_done + 1));
                break;
            }
            case OP_SET_IDX: {
                int tid = sm_get(ts, d - 3) - 1;
                j_cvttsd2si_rax(&jb, (uint8_t)(d - 2));
                j_cmp_rax_rbx(&jb, (uint8_t)(64 + tid * 8));
                jb_u8(&jb, 0x73); size_t j_oob = jb.len; jb_u8(&jb, 0);
                j_movsd_store_idx(&jb, (uint8_t)(XR_R12 + tid), (uint8_t)(d - 1));
                jb.base[j_oob] = (uint8_t)(jb.len - (j_oob + 1));
                if (i + 1 < clen && code[i+1] == OP_POP && !trefs[i+1]) { i += 2; continue; }
                j_movsd_rr(&jb, (uint8_t)(d - 3), (uint8_t)(d - 1));
                break;
            }
            case OP_LEN: {
                int tid = sm_get(ts, d - 1) - 1;
                j_mov_r_rbx(&jb, XR_RAX, (uint8_t)(64 + tid * 8));
                j_cvtsi2sd_rax(&jb, (uint8_t)(d - 1));
                break;
            }
            case OP_ADD: j_sse_op(&jb, 0x58, (uint8_t)(d - 2), (uint8_t)(d - 1)); break;
            case OP_SUB: j_sse_op(&jb, 0x5C, (uint8_t)(d - 2), (uint8_t)(d - 1)); break;
            case OP_MUL: j_sse_op(&jb, 0x59, (uint8_t)(d - 2), (uint8_t)(d - 1)); break;
            case OP_DIV: j_sse_op(&jb, 0x5E, (uint8_t)(d - 2), (uint8_t)(d - 1)); break;
            case OP_NEG:
                j_mov_ri(&jb, XR_RAX, (int64_t)0x8000000000000000ULL);
                jb_u8(&jb, 0x66); jb_u8(&jb, 0x48); jb_u8(&jb, 0x0F); jb_u8(&jb, 0x6E); jb_u8(&jb, 0xC0);
                jb_u8(&jb, 0x66); if ((d - 1) >= 8) jb_u8(&jb, xrex(0, d - 1, 0, 0));
                jb_u8(&jb, 0x0F); jb_u8(&jb, 0x57); jb_u8(&jb, xmodrm(3, d - 1, 0)); break;
            case OP_NOT:
                j_movsd_imm(&jb, 0, 0.0); j_ucomisd(&jb, (uint8_t)(d - 1), 0);
                j_setcc_rax(&jb, 0x94); j_cvtsi2sd_rax(&jb, (uint8_t)(d - 1)); break;
            case OP_EQ: case OP_NEQ: case OP_LT: case OP_LTE: case OP_GT: case OP_GTE:
                j_ucomisd(&jb, (uint8_t)(d - 2), (uint8_t)(d - 1));
                j_setcc_rax(&jb, cmp_setcc_f64(op)); j_cvtsi2sd_rax(&jb, (uint8_t)(d - 2)); break;
            case OP_JMP: fixups[fix_cnt++] = (JitFixup){ j_jmp_rel32(&jb), (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
            case OP_JMP_FALSE: j_movsd_imm(&jb, 0, 0.0); j_ucomisd(&jb, (uint8_t)(d - 1), 0); fixups[fix_cnt++] = (JitFixup){ j_jcc_rel32(&jb, 0x84), (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
            case OP_JMP_TRUE:  j_movsd_imm(&jb, 0, 0.0); j_ucomisd(&jb, (uint8_t)(d - 1), 0); fixups[fix_cnt++] = (JitFixup){ j_jcc_rel32(&jb, 0x85), (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
            case OP_LOOP: fixups[fix_cnt++] = (JitFixup){ j_jmp_rel32(&jb), (int)i + 3 - (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
            case OP_RETURN:
                j_movsd_rr(&jb, 0, (uint8_t)(d - 1));
                for (int k = 0; k < n_saved_xmm; k++) j_load_xmm_rsp(&jb, (uint8_t)(6 + k), (uint8_t)(k * 8));
                if (fbytes > 0) j_add_ri(&jb, XR_RSP, fbytes);
                j_pop(&jb, XR_R15); j_pop(&jb, XR_R14); j_pop(&jb, XR_R13); j_pop(&jb, XR_R12); j_pop(&jb, XR_RBX);
                jb_u8(&jb, 0xC3);
                break;
            default: break;
        }
        i += ilen;
    }

    for (size_t fi = 0; fi < fix_cnt; fi++) {
        size_t p = fixups[fi].jit_patch_off;
        size_t dst = bc_to_jit[fixups[fi].bc_target];
        int32_t rel = (int32_t)dst - (int32_t)(p + 4);
        memcpy(jb.base + p, &rel, 4);
    }

    fn->jit_state = JIT_TENSOR;
    fn->jit_tmask = tmask;
    fn->jit_code = jb.base;
    g_jit_off += jb.len;
    g_jit_fns++;
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), jb.base, jb.len);
#endif
    free(depth); free(tstate); free(trefs); free(bc_to_jit); free(fixups);
}

static void jit_try_compile(ObjFn *fn) {
    if (g_debug_mode) { fn->jit_state = JIT_FAIL; return; }
    if (fn->jit_state != JIT_NONE) return;
    fn->jit_state = JIT_BUSY;
    if (fn->arity > 4 || fn->upval_cnt > 0 || fn->chunk.len == 0 || fn->chunk.len > 4096) {
        fn->jit_state = JIT_FAIL; return;
    }

    const uint8_t *code = fn->chunk.code;
    size_t clen = fn->chunk.len;
    const Val *consts = fn->chunk.consts;

    int *depth = (int *)malloc(clen * sizeof(int));
    uint64_t *smask = (uint64_t *)calloc(clen, sizeof(uint64_t));
    int *trefs = (int *)calloc(clen + 1, sizeof(int));
    ObjFn **call_fns = (ObjFn **)calloc(clen, sizeof(ObjFn *));
    ObjFn *ext_fns[14];
    int ext_cnt = 0;

    for (size_t i = 0; i < clen; i++) depth[i] = -1;

    bool need_f64 = false, has_mod = false, has_ext_i64 = false, has_ext_f64 = false;
    int max_depth = 1 + fn->arity, max_local = fn->arity;
    depth[0] = 1 + fn->arity;

    bool changed = true, ok = true;
    int iters = 0;
    while (changed && ok && iters++ < 64) {
        changed = false;
        for (size_t i = 0; i < clen && ok; ) {
            uint8_t op = code[i]; size_t ilen = bc_inst_len(op);
            if (depth[i] < 0) { i += ilen; continue; }
            int d = depth[i], nd = d;
            uint64_t sm = smask[i], nsm = sm;
            int jtgt = -1; bool fall = true;

            switch (op) {
                case OP_CONST: {
                    uint16_t ci = (uint16_t)(code[i + 1] | (code[i + 2] << 8));
                    if (!IS_NUM(consts[ci])) { ok = false; break; }
                    if (!is_exact_i64(as_num(consts[ci]))) need_f64 = true;
                    nsm = sm_set(sm, d, 0); nd = d + 1; break;
                }
                case OP_TRUE: case OP_FALSE: case OP_NIL: nsm = sm_set(sm, d, 0); nd = d + 1; break;
                case OP_DUP: nsm = sm_set(sm, d, sm_get(sm, d - 1)); nd = d + 1; break;
                case OP_GET_LOCAL: {
                    uint8_t s = code[i + 1];
                    if (s == 0 || s > 10) { ok = false; break; }
                    if (s > max_local) max_local = s;
                    nsm = sm_set(sm, d, 0); nd = d + 1; break;
                }
                case OP_SET_LOCAL: {
                    uint8_t s = code[i + 1];
                    if (s == 0 || s > 10 || d < 2) { ok = false; break; }
                    if (s > max_local) max_local = s;
                    nd = d; break;
                }
                case OP_INC_LOCAL: {
                    uint8_t s = code[i + 1];
                    if (s == 0 || s > 10) { ok = false; break; }
                    if (s > max_local) max_local = s;
                    nd = d; break;
                }
                case OP_POP: if (d <= 1) { ok = false; break; } nd = d - 1; nsm = sm_set(sm, nd, 0); break;
                case OP_DIV: need_f64 = true; if (d < 3) { ok = false; break; } nd = d - 1; nsm = sm_set(sm, nd, 0); break;
                case OP_MOD: case OP_BIT_AND: case OP_BIT_OR: case OP_BIT_XOR: case OP_SHL: case OP_SHR:
                    has_mod = true; if (d < 3) { ok = false; break; } nd = d - 1; nsm = sm_set(sm, nd, 0); break;
                case OP_ADD: case OP_SUB: case OP_MUL:
                case OP_EQ: case OP_NEQ: case OP_LT: case OP_LTE: case OP_GT: case OP_GTE:
                    if (d < 3) { ok = false; break; } nd = d - 1; nsm = sm_set(sm, nd, 0); break;
                case OP_NEG: case OP_NOT: if (d < 2) { ok = false; break; } nd = d; break;
                case OP_GET_GLOBAL: {
                    uint16_t ci = (uint16_t)(code[i + 1] | (code[i + 2] << 8));
                    if (!IS_KIND(consts[ci], OBJ_STR) || d >= 11) { ok = false; break; }
                    ObjStr *gn = AS_STR(consts[ci]);
                    int cid = 0;
                    if (str_eq(gn, fn->name)) { cid = 1; }
                    else {
                        Val gv = VAL_NIL;
                        if (map_get(vm.globals, gn, &gv) && IS_KIND(gv, OBJ_CLOSURE) && AS_CLOSURE(gv)->fn->upval_cnt == 0) {
                            ObjFn *cf = AS_CLOSURE(gv)->fn;
                            if (cf->jit_state == JIT_NONE) jit_try_compile(cf);
                            if (cf->jit_state == JIT_I64 || cf->jit_state == JIT_F64) {
                                int idx = -1;
                                for (int e = 0; e < ext_cnt; e++) { if (ext_fns[e] == cf) { idx = e; break; } }
                                if (idx < 0 && ext_cnt < 14) { idx = ext_cnt++; ext_fns[idx] = cf; }
                                if (idx >= 0) { cid = 2 + idx; if (cf->jit_state == JIT_I64) has_ext_i64 = true; else has_ext_f64 = true; }
                            }
                        }
                    }
                    if (cid == 0) { ok = false; break; }
                    nsm = sm_set(sm, d, cid); nd = d + 1; break;
                }
                case OP_CALL: {
                    uint8_t argc = code[i + 1]; int base = d - 1 - argc;
                    int cid = (base >= 1) ? sm_get(sm, base) : 0;
                    if (cid == 0) { ok = false; break; }
                    ObjFn *tfn = (cid == 1) ? fn : ext_fns[cid - 2];
                    if (argc != tfn->arity) { ok = false; break; }
                    for (int k = 0; k < argc; k++) { if (sm_get(sm, base + 1 + k) != 0) ok = false; }
                    if (!ok) break;
                    call_fns[i] = tfn; nsm = sm_set(sm, base, 0); nd = base + 1; break;
                }
                case OP_JMP: jtgt = (int)i + 3 + (uint16_t)(code[i + 1] | (code[i + 2] << 8)); fall = false; break;
                case OP_JMP_FALSE: case OP_JMP_TRUE: jtgt = (int)i + 3 + (uint16_t)(code[i + 1] | (code[i + 2] << 8)); break;
                case OP_LOOP: jtgt = (int)i + 3 - (uint16_t)(code[i + 1] | (code[i + 2] << 8)); fall = false; break;
                case OP_RETURN: if (d < 2) { ok = false; break; } fall = false; break;
                default: ok = false; break;
            }
            if (!ok || nd > 11) { ok = false; break; }
            if (nd > max_depth) max_depth = nd;

            if (fall && i + ilen < clen) {
                size_t nx = i + ilen;
                if (depth[nx] < 0) { depth[nx] = nd; smask[nx] = nsm; changed = true; }
                else if (depth[nx] != nd || smask[nx] != nsm) { ok = false; break; }
            }
            if (jtgt >= 0) {
                if ((size_t)jtgt >= clen) { ok = false; break; }
                if (depth[jtgt] < 0) { depth[jtgt] = nd; smask[jtgt] = nsm; changed = true; }
                else if (depth[jtgt] != nd || smask[jtgt] != nsm) { ok = false; break; }
            }
            i += ilen;
        }
    }

    if (has_ext_f64) need_f64 = true;
    if (need_f64 && has_ext_i64) ok = false;
    int max_slots = need_f64 ? JIT_MAX_F64_SLOTS : JIT_MAX_I64_SLOTS;
    if (max_slots == 0 || (need_f64 && has_mod)) ok = false;
    if (max_depth > max_slots + 1 || max_local > max_slots) ok = false;
    if (!ok) { fn->jit_state = JIT_FAIL; free(depth); free(smask); free(trefs); free(call_fns); return; }

    for (size_t i = 0; i < clen; ) {
        uint8_t op = code[i]; size_t ilen = bc_inst_len(op);
        if (depth[i] >= 0) {
            if (op == OP_JMP || op == OP_JMP_FALSE || op == OP_JMP_TRUE) trefs[i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8))]++;
            else if (op == OP_LOOP) trefs[i + 3 - (uint16_t)(code[i+1] | (code[i+2] << 8))]++;
        }
        i += ilen;
    }

    jit_ensure_mem();
    if (!g_jit_mem || g_jit_off + 65536 > g_jit_cap) { fn->jit_state = JIT_FAIL; free(depth); free(smask); free(trefs); free(call_fns); return; }
    g_jit_off = (g_jit_off + 15) & ~(size_t)15;

    JitBuf jb = { g_jit_mem + g_jit_off, 0, g_jit_cap - g_jit_off };
    size_t *bc_to_jit = (size_t *)calloc(clen + 1, sizeof(size_t));
    JitFixup *fixups = (JitFixup *)malloc((clen + 16) * sizeof(JitFixup));
    size_t fix_cnt = 0;

    int n_saved = max_depth - 1;
    if (n_saved < max_local) n_saved = max_local;
    if (n_saved > max_slots) n_saved = max_slots;

    if (!need_f64) {
        for (int k = 0; k < n_saved; k++) j_push(&jb, JIT_GREGS[k]);
        for (int k = 0; k < fn->arity; k++) j_mov_rr(&jb, JIT_GREGS[k], JIT_IARGS[k]);

        for (size_t i = 0; i < clen; ) {
            bc_to_jit[i] = jb.len;
            uint8_t op = code[i]; size_t ilen = bc_inst_len(op);
            if (depth[i] < 0) { i += ilen; continue; }
            int d = depth[i];

            if (op == OP_GET_LOCAL && i + 8 <= clen &&
                !trefs[i+2] && !trefs[i+4] && !trefs[i+5] && !trefs[i+8] &&
                code[i+2] == OP_GET_LOCAL && is_cmp_op(code[i+4]) && code[i+5] == OP_JMP_FALSE && code[i+8] == OP_POP) {
                int tgt = (int)(i + 8) + (uint16_t)(code[i+6] | (code[i+7] << 8));
                if ((size_t)tgt < clen && code[tgt] == OP_POP && trefs[tgt] == 1) {
                    j_cmp_rr(&jb, JIT_GREGS[code[i+1] - 1], JIT_GREGS[code[i+3] - 1]);
                    fixups[fix_cnt++] = (JitFixup){ j_jcc_rel32(&jb, cmp_inv_jcc_i64(code[i+4])), tgt + 1 };
                    i += 9; continue;
                }
            }
            if (op == OP_GET_LOCAL && i + 9 <= clen &&
                !trefs[i+2] && !trefs[i+5] && !trefs[i+6] && !trefs[i+9] &&
                code[i+2] == OP_CONST && is_cmp_op(code[i+5]) && code[i+6] == OP_JMP_FALSE && code[i+9] == OP_POP) {
                int tgt = (int)(i + 9) + (uint16_t)(code[i+7] | (code[i+8] << 8));
                if ((size_t)tgt < clen && code[tgt] == OP_POP && trefs[tgt] == 1) {
                    uint16_t ci = (uint16_t)(code[i+3] | (code[i+4] << 8));
                    j_cmp_ri(&jb, JIT_GREGS[code[i+1] - 1], (int64_t)as_num(consts[ci]));
                    fixups[fix_cnt++] = (JitFixup){ j_jcc_rel32(&jb, cmp_inv_jcc_i64(code[i+5])), tgt + 1 };
                    i += 10; continue;
                }
            }
            if (op == OP_GET_LOCAL && i + 7 < clen &&
                !trefs[i+2] && !trefs[i+4] && !trefs[i+5] && !trefs[i+7] &&
                code[i+2] == OP_GET_LOCAL && (code[i+4] == OP_ADD || code[i+4] == OP_SUB) &&
                code[i+5] == OP_SET_LOCAL && code[i+6] == code[i+1] && code[i+7] == OP_POP) {
                if (code[i+4] == OP_ADD) j_add_rr(&jb, JIT_GREGS[code[i+1] - 1], JIT_GREGS[code[i+3] - 1]);
                else j_sub_rr(&jb, JIT_GREGS[code[i+1] - 1], JIT_GREGS[code[i+3] - 1]);
                i += 8; continue;
            }
            if (op == OP_GET_LOCAL && i + 5 < clen &&
                !trefs[i+2] && !trefs[i+5] &&
                code[i+2] == OP_CONST && (code[i+5] == OP_ADD || code[i+5] == OP_SUB)) {
                uint16_t ci = (uint16_t)(code[i+3] | (code[i+4] << 8));
                uint8_t dst = JIT_GREGS[d - 1];
                j_mov_rr(&jb, dst, JIT_GREGS[code[i+1] - 1]);
                if (code[i+5] == OP_ADD) j_add_ri(&jb, dst, (int64_t)as_num(consts[ci]));
                else j_sub_ri(&jb, dst, (int64_t)as_num(consts[ci]));
                i += 6; continue;
            }
            if (op == OP_GET_LOCAL && i + 2 < clen && !trefs[i+2] && code[i+2] == OP_RETURN) {
                j_mov_rr(&jb, XR_RAX, JIT_GREGS[code[i+1] - 1]);
                for (int k = n_saved - 1; k >= 0; k--) j_pop(&jb, JIT_GREGS[k]);
                jb_u8(&jb, 0xC3);
                i += 3; continue;
            }

            switch (op) {
                case OP_CONST: { uint16_t ci = (uint16_t)(code[i+1] | (code[i+2] << 8)); j_mov_ri(&jb, JIT_GREGS[d - 1], (int64_t)as_num(consts[ci])); break; }
                case OP_TRUE:  j_mov_ri(&jb, JIT_GREGS[d - 1], 1); break;
                case OP_FALSE: case OP_NIL: j_mov_ri(&jb, JIT_GREGS[d - 1], 0); break;
                case OP_DUP:   j_mov_rr(&jb, JIT_GREGS[d - 1], JIT_GREGS[d - 2]); break;
                case OP_POP: case OP_GET_GLOBAL: break;
                case OP_GET_LOCAL: j_mov_rr(&jb, JIT_GREGS[d - 1], JIT_GREGS[code[i+1] - 1]); break;
                case OP_SET_LOCAL: j_mov_rr(&jb, JIT_GREGS[code[i+1] - 1], JIT_GREGS[d - 2]); break;
                case OP_INC_LOCAL: j_add_ri(&jb, JIT_GREGS[code[i+1] - 1], (int8_t)code[i+2]); break;
                case OP_ADD:     j_add_rr(&jb, JIT_GREGS[d - 3], JIT_GREGS[d - 2]); break;
                case OP_SUB:     j_sub_rr(&jb, JIT_GREGS[d - 3], JIT_GREGS[d - 2]); break;
                case OP_MUL:     j_imul_rr(&jb, JIT_GREGS[d - 3], JIT_GREGS[d - 2]); break;
                case OP_BIT_AND: j_and_rr(&jb, JIT_GREGS[d - 3], JIT_GREGS[d - 2]); break;
                case OP_BIT_OR:  j_or_rr(&jb, JIT_GREGS[d - 3], JIT_GREGS[d - 2]); break;
                case OP_BIT_XOR: j_xor_rr(&jb, JIT_GREGS[d - 3], JIT_GREGS[d - 2]); break;
                case OP_SHL:     j_shl_rr(&jb, JIT_GREGS[d - 3], JIT_GREGS[d - 2]); break;
                case OP_SHR:     j_sar_rr(&jb, JIT_GREGS[d - 3], JIT_GREGS[d - 2]); break;
                case OP_MOD: {
                    j_mov_rr(&jb, XR_RAX, JIT_GREGS[d - 3]);
                    j_mov_rr(&jb, XR_RCX, JIT_GREGS[d - 2]);
                    j_test_rr(&jb, XR_RCX);
                    size_t jz = j_jcc_rel32(&jb, 0x84);
                    jb_u8(&jb, 0x48); jb_u8(&jb, 0x99);
                    jb_u8(&jb, 0x48); jb_u8(&jb, 0xF7); jb_u8(&jb, 0xF9);
                    size_t jdone = j_jmp_rel32(&jb);
                    int32_t dz = (int32_t)(jb.len - (jz + 4)); memcpy(jb.base + jz, &dz, 4);
                    j_mov_ri(&jb, XR_RDX, 0);
                    int32_t dn = (int32_t)(jb.len - (jdone + 4)); memcpy(jb.base + jdone, &dn, 4);
                    j_mov_rr(&jb, JIT_GREGS[d - 3], XR_RDX);
                    break;
                }
                case OP_NEG: j_neg(&jb, JIT_GREGS[d - 2]); break;
                case OP_NOT: j_test_rr(&jb, JIT_GREGS[d - 2]); j_setcc_rax(&jb, 0x94); j_mov_rr(&jb, JIT_GREGS[d - 2], XR_RAX); break;
                case OP_EQ: case OP_NEQ: case OP_LT: case OP_LTE: case OP_GT: case OP_GTE:
                    j_cmp_rr(&jb, JIT_GREGS[d - 3], JIT_GREGS[d - 2]); j_setcc_rax(&jb, cmp_setcc_i64(op)); j_mov_rr(&jb, JIT_GREGS[d - 3], XR_RAX); break;
                case OP_JMP: fixups[fix_cnt++] = (JitFixup){ j_jmp_rel32(&jb), (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
                case OP_JMP_FALSE: j_test_rr(&jb, JIT_GREGS[d - 2]); fixups[fix_cnt++] = (JitFixup){ j_jcc_rel32(&jb, 0x84), (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
                case OP_JMP_TRUE:  j_test_rr(&jb, JIT_GREGS[d - 2]); fixups[fix_cnt++] = (JitFixup){ j_jcc_rel32(&jb, 0x85), (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
                case OP_LOOP: fixups[fix_cnt++] = (JitFixup){ j_jmp_rel32(&jb), (int)i + 3 - (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
                case OP_CALL: {
                    uint8_t argc = code[i+1]; int base = d - 1 - argc;
                    for (int k = 0; k < argc; k++) j_mov_rr(&jb, JIT_IARGS[k], JIT_GREGS[base + k]);
                    ObjFn *tfn = call_fns[i];
                    j_call_target(&jb, (tfn == fn) ? jb.base : (uint8_t *)tfn->jit_code);
                    j_mov_rr(&jb, JIT_GREGS[base - 1], XR_RAX);
                    break;
                }
                case OP_RETURN:
                    j_mov_rr(&jb, XR_RAX, JIT_GREGS[d - 2]);
                    for (int k = n_saved - 1; k >= 0; k--) j_pop(&jb, JIT_GREGS[k]);
                    jb_u8(&jb, 0xC3);
                    break;
                default: break;
            }
            i += ilen;
        }
        fn->jit_state = JIT_I64;
    } else {
        int fbytes = ((n_saved * 8) + 15) & ~15;
        if (fbytes == 0) fbytes = 8;
        else fbytes += 8;
        j_sub_ri(&jb, XR_RSP, fbytes);
        for (int k = 0; k < n_saved; k++) j_store_xmm_rsp(&jb, (uint8_t)(6 + k), (uint8_t)(k * 8));
        for (int k = 0; k < fn->arity; k++) j_movsd_rr(&jb, (uint8_t)(6 + k), (uint8_t)k);

        for (size_t i = 0; i < clen; ) {
            bc_to_jit[i] = jb.len;
            uint8_t op = code[i]; size_t ilen = bc_inst_len(op);
            if (depth[i] < 0) { i += ilen; continue; }
            int d = depth[i];

            if (op == OP_GET_LOCAL && i + 8 <= clen &&
                !trefs[i+2] && !trefs[i+4] && !trefs[i+5] && !trefs[i+8] &&
                code[i+2] == OP_GET_LOCAL && is_cmp_op(code[i+4]) && code[i+5] == OP_JMP_FALSE && code[i+8] == OP_POP) {
                int tgt = (int)(i + 8) + (uint16_t)(code[i+6] | (code[i+7] << 8));
                if ((size_t)tgt < clen && code[tgt] == OP_POP && trefs[tgt] == 1) {
                    j_ucomisd(&jb, (uint8_t)(5 + code[i+1]), (uint8_t)(5 + code[i+3]));
                    fixups[fix_cnt++] = (JitFixup){ j_jcc_rel32(&jb, cmp_inv_jcc_f64(code[i+4])), tgt + 1 };
                    i += 9; continue;
                }
            }
            if (op == OP_GET_LOCAL && i + 7 < clen &&
                !trefs[i+2] && !trefs[i+4] && !trefs[i+5] && !trefs[i+7] &&
                code[i+2] == OP_GET_LOCAL &&
                (code[i+4] == OP_ADD || code[i+4] == OP_SUB || code[i+4] == OP_MUL || code[i+4] == OP_DIV) &&
                code[i+5] == OP_SET_LOCAL && code[i+6] == code[i+1] && code[i+7] == OP_POP) {
                uint8_t sop = code[i+4]==OP_ADD?0x58 : code[i+4]==OP_SUB?0x5C : code[i+4]==OP_MUL?0x59 : 0x5E;
                j_sse_op(&jb, sop, (uint8_t)(5 + code[i+1]), (uint8_t)(5 + code[i+3]));
                i += 8; continue;
            }

            switch (op) {
                case OP_CONST: { uint16_t ci = (uint16_t)(code[i+1] | (code[i+2] << 8)); j_movsd_imm(&jb, (uint8_t)(5 + d), as_num(consts[ci])); break; }
                case OP_TRUE:  j_movsd_imm(&jb, (uint8_t)(5 + d), 1.0); break;
                case OP_FALSE: case OP_NIL: j_movsd_imm(&jb, (uint8_t)(5 + d), 0.0); break;
                case OP_DUP:   j_movsd_rr(&jb, (uint8_t)(5 + d), (uint8_t)(4 + d)); break;
                case OP_POP: case OP_GET_GLOBAL: break;
                case OP_GET_LOCAL: j_movsd_rr(&jb, (uint8_t)(5 + d), (uint8_t)(5 + code[i+1])); break;
                case OP_SET_LOCAL: j_movsd_rr(&jb, (uint8_t)(5 + code[i+1]), (uint8_t)(4 + d)); break;
                case OP_INC_LOCAL: j_movsd_imm(&jb, 0, (double)(int8_t)code[i+2]); j_sse_op(&jb, 0x58, (uint8_t)(5 + code[i+1]), 0); break;
                case OP_ADD: j_sse_op(&jb, 0x58, (uint8_t)(3 + d), (uint8_t)(4 + d)); break;
                case OP_SUB: j_sse_op(&jb, 0x5C, (uint8_t)(3 + d), (uint8_t)(4 + d)); break;
                case OP_MUL: j_sse_op(&jb, 0x59, (uint8_t)(3 + d), (uint8_t)(4 + d)); break;
                case OP_DIV: j_sse_op(&jb, 0x5E, (uint8_t)(3 + d), (uint8_t)(4 + d)); break;
                case OP_NEG:
                    j_mov_ri(&jb, XR_RAX, (int64_t)0x8000000000000000ULL);
                    jb_u8(&jb, 0x66); jb_u8(&jb, 0x48); jb_u8(&jb, 0x0F); jb_u8(&jb, 0x6E); jb_u8(&jb, 0xC0);
                    jb_u8(&jb, 0x66); if ((4 + d) >= 8) jb_u8(&jb, xrex(0, 4 + d, 0, 0));
                    jb_u8(&jb, 0x0F); jb_u8(&jb, 0x57); jb_u8(&jb, xmodrm(3, 4 + d, 0)); break;
                case OP_NOT:
                    j_movsd_imm(&jb, 0, 0.0); j_ucomisd(&jb, (uint8_t)(4 + d), 0);
                    j_setcc_rax(&jb, 0x94); j_cvtsi2sd_rax(&jb, (uint8_t)(4 + d)); break;
                case OP_EQ: case OP_NEQ: case OP_LT: case OP_LTE: case OP_GT: case OP_GTE:
                    j_ucomisd(&jb, (uint8_t)(3 + d), (uint8_t)(4 + d)); j_setcc_rax(&jb, cmp_setcc_f64(op)); j_cvtsi2sd_rax(&jb, (uint8_t)(3 + d)); break;
                case OP_JMP: fixups[fix_cnt++] = (JitFixup){ j_jmp_rel32(&jb), (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
                case OP_JMP_FALSE: j_movsd_imm(&jb, 0, 0.0); j_ucomisd(&jb, (uint8_t)(4 + d), 0); fixups[fix_cnt++] = (JitFixup){ j_jcc_rel32(&jb, 0x84), (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
                case OP_JMP_TRUE:  j_movsd_imm(&jb, 0, 0.0); j_ucomisd(&jb, (uint8_t)(4 + d), 0); fixups[fix_cnt++] = (JitFixup){ j_jcc_rel32(&jb, 0x85), (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
                case OP_LOOP: fixups[fix_cnt++] = (JitFixup){ j_jmp_rel32(&jb), (int)i + 3 - (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
                case OP_CALL: {
                    uint8_t argc = code[i+1]; int base = d - 1 - argc;
                    for (int k = 0; k < argc; k++) j_movsd_rr(&jb, (uint8_t)k, (uint8_t)(6 + base + k));
                    ObjFn *tfn = call_fns[i];
                    j_call_target(&jb, (tfn == fn) ? jb.base : (uint8_t *)tfn->jit_code);
                    j_movsd_rr(&jb, (uint8_t)(5 + base), 0);
                    break;
                }
                case OP_RETURN:
                    j_movsd_rr(&jb, 0, (uint8_t)(4 + d));
                    for (int k = 0; k < n_saved; k++) j_load_xmm_rsp(&jb, (uint8_t)(6 + k), (uint8_t)(k * 8));
                    j_add_ri(&jb, XR_RSP, fbytes);
                    jb_u8(&jb, 0xC3);
                    break;
                default: break;
            }
            i += ilen;
        }
        fn->jit_state = JIT_F64;
    }

    for (size_t fi = 0; fi < fix_cnt; fi++) {
        size_t p = fixups[fi].jit_patch_off;
        size_t dst = bc_to_jit[fixups[fi].bc_target];
        int32_t rel = (int32_t)dst - (int32_t)(p + 4);
        memcpy(jb.base + p, &rel, 4);
    }

    fn->jit_code = jb.base;
    g_jit_off += jb.len;
    g_jit_fns++;
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), jb.base, jb.len);
#endif
    free(depth); free(smask); free(trefs); free(call_fns); free(bc_to_jit); free(fixups);
}

#elif defined(__aarch64__) || defined(_M_ARM64)

/* Native ARM64 (AArch64) 64-bit Integer JIT Compiler (Apple Silicon / Linux ARM64 / Android) */
typedef struct { uint32_t *base; size_t len, cap; } A64Buf;
static inline void a64_emit(A64Buf *b, uint32_t w) { if (b->len < b->cap) b->base[b->len++] = w; }
static inline void a64_mov_rr(A64Buf *b, uint32_t rd, uint32_t rm) { a64_emit(b, a64_enc_orr(rd, 31, rm)); }
static inline void a64_mov_ri(A64Buf *b, uint32_t rd, int64_t imm) {
    uint64_t u = (uint64_t)imm;
    a64_emit(b, a64_enc_movz(rd, (uint16_t)(u & 0xFFFFu), 0));
    if ((u >> 16) & 0xFFFFu) a64_emit(b, 0xF2A00000u | (((uint32_t)((u >> 16) & 0xFFFFu)) << 5) | rd);
    if ((u >> 32) & 0xFFFFu) a64_emit(b, 0xF2C00000u | (((uint32_t)((u >> 32) & 0xFFFFu)) << 5) | rd);
    if ((u >> 48) & 0xFFFFu) a64_emit(b, 0xF2E00000u | (((uint32_t)((u >> 48) & 0xFFFFu)) << 5) | rd);
}
static inline void a64_cmp_rr(A64Buf *b, uint32_t rn, uint32_t rm) { a64_emit(b, 0xEB00001Fu | ((rm & 31u) << 16) | ((rn & 31u) << 5)); }
static inline void a64_cset(A64Buf *b, uint32_t rd, uint32_t cond) { a64_emit(b, 0x9A9F07E0u | (((cond ^ 1u) & 15u) << 12) | (rd & 31u)); }
static inline size_t a64_b_placeholder(A64Buf *b) { size_t p = b->len; a64_emit(b, 0x14000000u); return p; }
static inline size_t a64_cbz_placeholder(A64Buf *b, uint32_t rt, bool nz) { size_t p = b->len; a64_emit(b, (nz ? 0xB5000000u : 0xB4000000u) | (rt & 31u)); return p; }

static void jit_compile_tensor(ObjFn *fn, uint8_t tmask) { (void)tmask; fn->jit_state = JIT_FAIL; }

static void jit_try_compile(ObjFn *fn) {
    if (g_debug_mode) { fn->jit_state = JIT_FAIL; return; }
    if (fn->jit_state != JIT_NONE) return;
    fn->jit_state = JIT_BUSY;
    if (fn->arity > 4 || fn->upval_cnt > 0 || fn->chunk.len == 0 || fn->chunk.len > 4096) { fn->jit_state = JIT_FAIL; return; }

    const uint8_t *code = fn->chunk.code;
    size_t clen = fn->chunk.len;
    const Val *consts = fn->chunk.consts;
    int *depth = (int *)malloc(clen * sizeof(int));
    for (size_t i = 0; i < clen; i++) depth[i] = -1;
    depth[0] = 1 + fn->arity;
    int max_depth = 1 + fn->arity, max_local = fn->arity;
    bool changed = true, ok = true; int iters = 0;

    while (changed && ok && iters++ < 64) {
        changed = false;
        for (size_t i = 0; i < clen && ok; ) {
            uint8_t op = code[i]; size_t ilen = bc_inst_len(op);
            if (depth[i] < 0) { i += ilen; continue; }
            int d = depth[i], nd = d, jtgt = -1; bool fall = true;
            switch (op) {
                case OP_CONST: { uint16_t ci = (uint16_t)(code[i+1] | (code[i+2] << 8)); if (!IS_NUM(consts[ci]) || !is_exact_i64(as_num(consts[ci]))) ok = false; nd = d + 1; break; }
                case OP_TRUE: case OP_FALSE: case OP_NIL: case OP_DUP: nd = d + 1; break;
                case OP_GET_LOCAL: { uint8_t s = code[i+1]; if (s == 0 || s > 8) ok = false; if (s > max_local) max_local = s; nd = d + 1; break; }
                case OP_SET_LOCAL: { uint8_t s = code[i+1]; if (s == 0 || s > 8 || d < 2) ok = false; if (s > max_local) max_local = s; break; }
                case OP_INC_LOCAL: { uint8_t s = code[i+1]; if (s == 0 || s > 8) ok = false; if (s > max_local) max_local = s; break; }
                case OP_POP: if (d <= 1) ok = false; nd = d - 1; break;
                case OP_ADD: case OP_SUB: case OP_MUL: case OP_BIT_AND: case OP_BIT_OR: case OP_BIT_XOR:
                case OP_EQ: case OP_NEQ: case OP_LT: case OP_LTE: case OP_GT: case OP_GTE:
                    if (d < 3) ok = false; nd = d - 1; break;
                case OP_NEG: case OP_NOT: if (d < 2) ok = false; break;
                case OP_JMP: jtgt = (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)); fall = false; break;
                case OP_JMP_FALSE: case OP_JMP_TRUE: jtgt = (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)); break;
                case OP_LOOP: jtgt = (int)i + 3 - (uint16_t)(code[i+1] | (code[i+2] << 8)); fall = false; break;
                case OP_RETURN: if (d < 2) ok = false; fall = false; break;
                default: ok = false; break;
            }
            if (!ok || nd > 9) { ok = false; break; }
            if (nd > max_depth) max_depth = nd;
            if (fall && i + ilen < clen) { if (depth[i+ilen] < 0) { depth[i+ilen] = nd; changed = true; } else if (depth[i+ilen] != nd) ok = false; }
            if (jtgt >= 0) { if ((size_t)jtgt >= clen) ok = false; else if (depth[jtgt] < 0) { depth[jtgt] = nd; changed = true; } else if (depth[jtgt] != nd) ok = false; }
            i += ilen;
        }
    }
    if (!ok || max_depth > 9 || max_local > 8) { fn->jit_state = JIT_FAIL; free(depth); return; }

    jit_ensure_mem();
    if (!g_jit_mem || g_jit_off + 65536 > g_jit_cap) { fn->jit_state = JIT_FAIL; free(depth); return; }
    g_jit_off = (g_jit_off + 15) & ~(size_t)15;
    A64Buf ab = { (uint32_t *)(g_jit_mem + g_jit_off), 0, (g_jit_cap - g_jit_off) / 4 };
    size_t *bc_to_w = (size_t *)calloc(clen + 1, sizeof(size_t));
    JitFixup *fixups = (JitFixup *)malloc((clen + 16) * sizeof(JitFixup));
    size_t fix_cnt = 0;

    /* Save x19..x26 (4 pairs = 64 bytes) */
    a64_emit(&ab, 0xA9BC53F3u); /* stp x19, x20, [sp, #-64]! */
    a64_emit(&ab, 0xA9015BF5u); /* stp x21, x22, [sp, #16]   */
    a64_emit(&ab, 0xA90263F7u); /* stp x23, x24, [sp, #32]   */
    a64_emit(&ab, 0xA9036BF9u); /* stp x25, x26, [sp, #48]   */
    for (int k = 0; k < fn->arity; k++) a64_mov_rr(&ab, (uint32_t)(19 + k), (uint32_t)k);

    for (size_t i = 0; i < clen; ) {
        bc_to_w[i] = ab.len;
        uint8_t op = code[i]; size_t ilen = bc_inst_len(op);
        if (depth[i] < 0) { i += ilen; continue; }
        int d = depth[i];
        uint32_t r_top = (uint32_t)(18 + d), r_m1 = (uint32_t)(17 + d), r_m2 = (uint32_t)(16 + d);
        switch (op) {
            case OP_CONST: { uint16_t ci = (uint16_t)(code[i+1] | (code[i+2] << 8)); a64_mov_ri(&ab, r_top, (int64_t)as_num(consts[ci])); break; }
            case OP_TRUE: a64_mov_ri(&ab, r_top, 1); break;
            case OP_FALSE: case OP_NIL: a64_mov_ri(&ab, r_top, 0); break;
            case OP_DUP: a64_mov_rr(&ab, r_top, r_m1); break;
            case OP_POP: break;
            case OP_GET_LOCAL: a64_mov_rr(&ab, r_top, (uint32_t)(18 + code[i+1])); break;
            case OP_SET_LOCAL: a64_mov_rr(&ab, (uint32_t)(18 + code[i+1]), r_m1); break;
            case OP_INC_LOCAL: a64_mov_ri(&ab, 9, (int8_t)code[i+2]); a64_emit(&ab, a64_enc_add((uint32_t)(18 + code[i+1]), (uint32_t)(18 + code[i+1]), 9)); break;
            case OP_ADD: a64_emit(&ab, a64_enc_add(r_m2, r_m2, r_m1)); break;
            case OP_SUB: a64_emit(&ab, a64_enc_sub(r_m2, r_m2, r_m1)); break;
            case OP_MUL: a64_emit(&ab, a64_enc_mul(r_m2, r_m2, r_m1)); break;
            case OP_BIT_AND: a64_emit(&ab, a64_enc_and(r_m2, r_m2, r_m1)); break;
            case OP_BIT_OR:  a64_emit(&ab, a64_enc_orr(r_m2, r_m2, r_m1)); break;
            case OP_BIT_XOR: a64_emit(&ab, a64_enc_eor(r_m2, r_m2, r_m1)); break;
            case OP_NEG: a64_emit(&ab, a64_enc_sub(r_m1, 31, r_m1)); break;
            case OP_NOT: a64_cmp_rr(&ab, r_m1, 31); a64_cset(&ab, r_m1, 0); break;
            case OP_EQ:  a64_cmp_rr(&ab, r_m2, r_m1); a64_cset(&ab, r_m2, 0); break;
            case OP_NEQ: a64_cmp_rr(&ab, r_m2, r_m1); a64_cset(&ab, r_m2, 1); break;
            case OP_LT:  a64_cmp_rr(&ab, r_m2, r_m1); a64_cset(&ab, r_m2, 11); break;
            case OP_LTE: a64_cmp_rr(&ab, r_m2, r_m1); a64_cset(&ab, r_m2, 13); break;
            case OP_GT:  a64_cmp_rr(&ab, r_m2, r_m1); a64_cset(&ab, r_m2, 12); break;
            case OP_GTE: a64_cmp_rr(&ab, r_m2, r_m1); a64_cset(&ab, r_m2, 10); break;
            case OP_JMP: fixups[fix_cnt++] = (JitFixup){ a64_b_placeholder(&ab), (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
            case OP_JMP_FALSE: fixups[fix_cnt++] = (JitFixup){ a64_cbz_placeholder(&ab, r_m1, false), (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
            case OP_JMP_TRUE:  fixups[fix_cnt++] = (JitFixup){ a64_cbz_placeholder(&ab, r_m1, true),  (int)i + 3 + (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
            case OP_LOOP: fixups[fix_cnt++] = (JitFixup){ a64_b_placeholder(&ab), (int)i + 3 - (uint16_t)(code[i+1] | (code[i+2] << 8)) }; break;
            case OP_RETURN:
                a64_mov_rr(&ab, 0, r_m1);
                a64_emit(&ab, 0xA9436BF9u); a64_emit(&ab, 0xA94263F7u); a64_emit(&ab, 0xA9415BF5u); a64_emit(&ab, 0xA8C453F3u);
                a64_emit(&ab, a64_enc_ret());
                break;
            default: break;
        }
        i += ilen;
    }

    for (size_t fi = 0; fi < fix_cnt; fi++) {
        size_t p = fixups[fi].jit_patch_off;
        int32_t diff = (int32_t)bc_to_w[fixups[fi].bc_target] - (int32_t)p;
        if ((ab.base[p] & 0xFC000000u) == 0x14000000u) ab.base[p] |= ((uint32_t)diff & 0x03FFFFFFu);
        else ab.base[p] |= (((uint32_t)diff & 0x7FFFFu) << 5);
    }

    fn->jit_state = JIT_I64;
    fn->jit_code = (void *)ab.base;
    g_jit_off += ab.len * 4;
    g_jit_fns++;
    __builtin___clear_cache((char *)ab.base, (char *)(ab.base + ab.len));
    free(depth); free(bc_to_w); free(fixups);
}

#else
static void jit_compile_tensor(ObjFn *fn, uint8_t tmask) { (void)tmask; fn->jit_state = JIT_FAIL; }
static void jit_try_compile(ObjFn *fn) { fn->jit_state = JIT_FAIL; }
#endif

static Val bi_jit_stats(int argc, Val *argv) {
    (void)argc; (void)argv;
    printf("[JIT] compiled_fns=%zu code_bytes=%zu\n", g_jit_fns, g_jit_off);
    fflush(stdout);
    return num_val((double)g_jit_fns);
}
#endif