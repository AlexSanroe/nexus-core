#include "codegen.h"

/* ---------------- Byte Buffer & LEB128 Helpers ---------------- */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} WBuf;

static void wb_push(WBuf *b, uint8_t v) {
    if (b->len == b->cap) {
        b->cap = b->cap ? b->cap * 2 : 256;
        b->data = (uint8_t *)nx_realloc(b->data, b->cap);
    }
    b->data[b->len++] = v;
}

static void wb_bytes(WBuf *b, const void *src, size_t n) {
    if (n == 0) return;
    while (b->len + n > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 256;
        b->data = (uint8_t *)nx_realloc(b->data, b->cap);
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void wb_uleb(WBuf *b, uint64_t v) {
    do {
        uint8_t byte = (uint8_t)(v & 0x7FU);
        v >>= 7;
        if (v != 0) byte |= 0x80U;
        wb_push(b, byte);
    } while (v != 0);
}

static void wb_sleb(WBuf *b, int64_t v) {
    bool more = true;
    while (more) {
        uint8_t byte = (uint8_t)(v & 0x7F);
        v >>= 7;
        if ((v == 0 && (byte & 0x40) == 0) || (v == -1 && (byte & 0x40) != 0)) {
            more = false;
        } else {
            byte |= 0x80U;
        }
        wb_push(b, byte);
    }
}

static void wb_str(WBuf *b, const char *s) {
    size_t n = strlen(s);
    wb_uleb(b, (uint64_t)n);
    wb_bytes(b, s, n);
}

static void wb_f32(WBuf *b, float f) {
    uint8_t raw[4];
    memcpy(raw, &f, 4);
    wb_bytes(b, raw, 4);
}

static void wb_f64(WBuf *b, double d) {
    uint8_t raw[8];
    memcpy(raw, &d, 8);
    wb_bytes(b, raw, 8);
}

static void wb_section(WBuf *out, uint8_t id, const WBuf *sec) {
    if (sec->len == 0) return;
    wb_push(out, id);
    wb_uleb(out, (uint64_t)sec->len);
    wb_bytes(out, sec->data, sec->len);
}

/* ---------------- WASM Type & ABI Layout Mapping ---------------- */

enum {
    WT_I32 = 0x7F,
    WT_I64 = 0x7E,
    WT_F32 = 0x7D,
    WT_F64 = 0x7C
};

static bool is_agg(const Type *t) {
    return t && (t->kind == TY_STRUCT || t->kind == TY_SLICE || t->kind == TY_ARRAY);
}

static uint8_t wasm_valtype(const Type *t) {
    if (!t) return WT_I32;
    switch (t->kind) {
        case TY_I64: case TY_U64: case TY_ISIZE: case TY_USIZE: return WT_I64;
        case TY_F32: return WT_F32;
        case TY_F64: return WT_F64;
        default:     return WT_I32;
    }
}

static size_t wasm_align_up(size_t v, size_t a) {
    if (a <= 1) return v;
    return (v + a - 1) & ~(a - 1);
}

static size_t wasm_type_align(const Type *t);
static size_t wasm_type_size(const Type *t);

static size_t wasm_type_align(const Type *t) {
    if (!t) return 1;
    switch (t->kind) {
        case TY_VOID: case TY_BOOL: case TY_I8: case TY_U8: return 1;
        case TY_I16: case TY_U16: return 2;
        case TY_I32: case TY_U32: case TY_F32: case TY_PTR: case TY_FN: case TY_NULL: return 4;
        case TY_I64: case TY_U64: case TY_ISIZE: case TY_USIZE: case TY_F64: case TY_SLICE: return 8;
        case TY_ARRAY: return wasm_type_align(t->inner);
        case TY_STRUCT: {
            size_t ma = 1;
            for (size_t i = 0; i < t->field_count; i++) {
                size_t fa = wasm_type_align(t->fields[i].type);
                if (fa > ma) ma = fa;
            }
            return ma;
        }
    }
    return 1;
}

static size_t wasm_type_size(const Type *t) {
    if (!t) return 0;
    switch (t->kind) {
        case TY_VOID: return 0;
        case TY_BOOL: case TY_I8: case TY_U8: return 1;
        case TY_I16: case TY_U16: return 2;
        case TY_I32: case TY_U32: case TY_F32: case TY_PTR: case TY_FN: case TY_NULL: return 4;
        case TY_I64: case TY_U64: case TY_ISIZE: case TY_USIZE: case TY_F64: return 8;
        case TY_SLICE: return 16; /* ptr(4) + pad(4) + len(8) */
        case TY_ARRAY: return wasm_type_size(t->inner) * (size_t)(t->array_len > 0 ? t->array_len : 0);
        case TY_STRUCT: {
            size_t off = 0, ma = 1;
            for (size_t i = 0; i < t->field_count; i++) {
                size_t fa = wasm_type_align(t->fields[i].type);
                if (fa > ma) ma = fa;
                off = wasm_align_up(off, fa);
                off += wasm_type_size(t->fields[i].type);
            }
            return off ? wasm_align_up(off, ma) : 1;
        }
    }
    return 0;
}

static size_t wasm_field_offset(const Type *st, int fidx) {
    if (st->kind == TY_SLICE) return (fidx == 0) ? 0 : 8;
    size_t off = 0;
    for (int i = 0; i <= fidx && (size_t)i < st->field_count; i++) {
        size_t fa = wasm_type_align(st->fields[i].type);
        off = wasm_align_up(off, fa);
        if (i == fidx) return off;
        off += wasm_type_size(st->fields[i].type);
    }
    return off;
}

/* ---------------- Low-Level WASM Instruction Emitters ---------------- */

static void emit_local_get(WBuf *b, uint32_t idx) { wb_push(b, 0x20); wb_uleb(b, idx); }
static void emit_local_set(WBuf *b, uint32_t idx) { wb_push(b, 0x21); wb_uleb(b, idx); }
static void emit_global_get(WBuf *b, uint32_t idx) { wb_push(b, 0x23); wb_uleb(b, idx); }
static void emit_global_set(WBuf *b, uint32_t idx) { wb_push(b, 0x24); wb_uleb(b, idx); }
static void emit_i32_const(WBuf *b, int32_t v) { wb_push(b, 0x41); wb_sleb(b, v); }
static void emit_i64_const(WBuf *b, int64_t v) { wb_push(b, 0x42); wb_sleb(b, v); }

static void emit_memcpy_loop(WBuf *b, uint32_t loc_d, uint32_t loc_s, uint32_t loc_i, size_t n) {
    if (n == 0) return;
    emit_i32_const(b, 0); emit_local_set(b, loc_i);
    wb_push(b, 0x02); wb_push(b, 0x40); /* block */
    wb_push(b, 0x03); wb_push(b, 0x40); /* loop */
    emit_local_get(b, loc_i);
    emit_i32_const(b, (int32_t)n);
    wb_push(b, 0x4F); /* i32.ge_u */
    wb_push(b, 0x0D); wb_uleb(b, 1); /* br_if 1 */
    emit_local_get(b, loc_d); emit_local_get(b, loc_i); wb_push(b, 0x6A); /* dst+i */
    emit_local_get(b, loc_s); emit_local_get(b, loc_i); wb_push(b, 0x6A); /* src+i */
    wb_push(b, 0x2D); wb_uleb(b, 0); wb_uleb(b, 0); /* i32.load8_u */
    wb_push(b, 0x3A); wb_uleb(b, 0); wb_uleb(b, 0); /* i32.store8 */
    emit_local_get(b, loc_i); emit_i32_const(b, 1); wb_push(b, 0x6A); emit_local_set(b, loc_i);
    wb_push(b, 0x0C); wb_uleb(b, 0); /* br 0 */
    wb_push(b, 0x0B); /* end loop */
    wb_push(b, 0x0B); /* end block */
}

static void emit_memset_zero(WBuf *b, uint32_t loc_d, uint32_t loc_i, size_t n) {
    if (n == 0) return;
    emit_i32_const(b, 0); emit_local_set(b, loc_i);
    wb_push(b, 0x02); wb_push(b, 0x40);
    wb_push(b, 0x03); wb_push(b, 0x40);
    emit_local_get(b, loc_i);
    emit_i32_const(b, (int32_t)n);
    wb_push(b, 0x4F);
    wb_push(b, 0x0D); wb_uleb(b, 1);
    emit_local_get(b, loc_d); emit_local_get(b, loc_i); wb_push(b, 0x6A);
    emit_i32_const(b, 0);
    wb_push(b, 0x3A); wb_uleb(b, 0); wb_uleb(b, 0);
    emit_local_get(b, loc_i); emit_i32_const(b, 1); wb_push(b, 0x6A); emit_local_set(b, loc_i);
    wb_push(b, 0x0C); wb_uleb(b, 0);
    wb_push(b, 0x0B);
    wb_push(b, 0x0B);
}

static void emit_scalar_load(WBuf *b, const Type *t) {
    switch (t->kind) {
        case TY_BOOL: case TY_U8:  wb_push(b, 0x2D); break; /* i32.load8_u */
        case TY_I8:                wb_push(b, 0x2C); break; /* i32.load8_s */
        case TY_U16:               wb_push(b, 0x2F); break; /* i32.load16_u */
        case TY_I16:               wb_push(b, 0x2E); break; /* i32.load16_s */
        case TY_I32: case TY_U32: case TY_PTR: case TY_FN: case TY_NULL: wb_push(b, 0x28); break;
        case TY_I64: case TY_U64: case TY_ISIZE: case TY_USIZE: wb_push(b, 0x29); break;
        case TY_F32:               wb_push(b, 0x2A); break;
        case TY_F64:               wb_push(b, 0x2B); break;
        default:                   wb_push(b, 0x28); break;
    }
    wb_uleb(b, 0); wb_uleb(b, 0);
}

static void emit_scalar_store(WBuf *b, const Type *t) {
    switch (t->kind) {
        case TY_BOOL: case TY_I8: case TY_U8:  wb_push(b, 0x3A); break; /* i32.store8 */
        case TY_I16: case TY_U16:              wb_push(b, 0x3B); break; /* i32.store16 */
        case TY_I32: case TY_U32: case TY_PTR: case TY_FN: case TY_NULL: wb_push(b, 0x36); break;
        case TY_I64: case TY_U64: case TY_ISIZE: case TY_USIZE: wb_push(b, 0x37); break;
        case TY_F32:                           wb_push(b, 0x38); break;
        case TY_F64:                           wb_push(b, 0x39); break;
        default:                               wb_push(b, 0x36); break;
    }
    wb_uleb(b, 0); wb_uleb(b, 0);
}

static void emit_narrow_mask(WBuf *b, const Type *t) {
    if (t->kind == TY_U8) { emit_i32_const(b, 0xFF); wb_push(b, 0x71); }
    else if (t->kind == TY_U16) { emit_i32_const(b, 0xFFFF); wb_push(b, 0x71); }
    else if (t->kind == TY_I8) { emit_i32_const(b, 24); wb_push(b, 0x74); emit_i32_const(b, 24); wb_push(b, 0x75); }
    else if (t->kind == TY_I16) { emit_i32_const(b, 16); wb_push(b, 0x74); emit_i32_const(b, 16); wb_push(b, 0x75); }
}

static void emit_cast_op(WBuf *b, const Type *src, const Type *dst) {
    uint8_t sw = wasm_valtype(src);
    uint8_t dw = wasm_valtype(dst);
    bool ss = ty_is_signed(src);
    bool ds = ty_is_signed(dst);

    if (sw == WT_I32 && dw == WT_I32) {
        emit_narrow_mask(b, dst);
        return;
    }
    if (sw == WT_I64 && dw == WT_I32) {
        wb_push(b, 0xA7); /* i32.wrap_i64 */
        emit_narrow_mask(b, dst);
        return;
    }
    if (sw == WT_I32 && dw == WT_I64) {
        wb_push(b, ss ? 0xAC : 0xAD); /* i64.extend_i32_s/u */
        return;
    }
    if (sw == WT_F32 && dw == WT_F64) { wb_push(b, 0xBB); return; }
    if (sw == WT_F64 && dw == WT_F32) { wb_push(b, 0xB6); return; }
    if (sw == WT_I32 && dw == WT_F32) { wb_push(b, ss ? 0xB2 : 0xB3); return; }
    if (sw == WT_I64 && dw == WT_F32) { wb_push(b, ss ? 0xB4 : 0xB5); return; }
    if (sw == WT_I32 && dw == WT_F64) { wb_push(b, ss ? 0xB7 : 0xB8); return; }
    if (sw == WT_I64 && dw == WT_F64) { wb_push(b, ss ? 0xB9 : 0xBA); return; }
    if (sw == WT_F32 && dw == WT_I32) { wb_push(b, ds ? 0xA8 : 0xA9); emit_narrow_mask(b, dst); return; }
    if (sw == WT_F64 && dw == WT_I32) { wb_push(b, ds ? 0xAA : 0xAB); emit_narrow_mask(b, dst); return; }
    if (sw == WT_F32 && dw == WT_I64) { wb_push(b, ds ? 0xAE : 0xAF); return; }
    if (sw == WT_F64 && dw == WT_I64) { wb_push(b, ds ? 0xB0 : 0xB1); return; }
}

static void emit_binop(WBuf *b, IrOp op, const Type *op_ty) {
    uint8_t wt = wasm_valtype(op_ty);
    bool sg = ty_is_signed(op_ty);
    if (wt == WT_I32) {
        switch (op) {
            case IR_ADD: wb_push(b, 0x6A); break;
            case IR_SUB: wb_push(b, 0x6B); break;
            case IR_MUL: wb_push(b, 0x6C); break;
            case IR_DIV: wb_push(b, sg ? 0x6D : 0x6E); break;
            case IR_MOD: wb_push(b, sg ? 0x6F : 0x70); break;
            case IR_BIT_AND: wb_push(b, 0x71); break;
            case IR_BIT_OR:  wb_push(b, 0x72); break;
            case IR_BIT_XOR: wb_push(b, 0x73); break;
            case IR_SHL: wb_push(b, 0x74); break;
            case IR_SHR: wb_push(b, sg ? 0x75 : 0x76); break;
            case IR_EQ:  wb_push(b, 0x46); break;
            case IR_NEQ: wb_push(b, 0x47); break;
            case IR_LT:  wb_push(b, sg ? 0x48 : 0x49); break;
            case IR_GT:  wb_push(b, sg ? 0x4A : 0x4B); break;
            case IR_LTE: wb_push(b, sg ? 0x4C : 0x4D); break;
            case IR_GTE: wb_push(b, sg ? 0x4E : 0x4F); break;
            default: break;
        }
    } else if (wt == WT_I64) {
        switch (op) {
            case IR_ADD: wb_push(b, 0x7C); break;
            case IR_SUB: wb_push(b, 0x7D); break;
            case IR_MUL: wb_push(b, 0x7E); break;
            case IR_DIV: wb_push(b, sg ? 0x7F : 0x80); break;
            case IR_MOD: wb_push(b, sg ? 0x81 : 0x82); break;
            case IR_BIT_AND: wb_push(b, 0x83); break;
            case IR_BIT_OR:  wb_push(b, 0x84); break;
            case IR_BIT_XOR: wb_push(b, 0x85); break;
            case IR_SHL: wb_push(b, 0x86); break;
            case IR_SHR: wb_push(b, sg ? 0x87 : 0x88); break;
            case IR_EQ:  wb_push(b, 0x51); break;
            case IR_NEQ: wb_push(b, 0x52); break;
            case IR_LT:  wb_push(b, sg ? 0x53 : 0x54); break;
            case IR_GT:  wb_push(b, sg ? 0x55 : 0x56); break;
            case IR_LTE: wb_push(b, sg ? 0x57 : 0x58); break;
            case IR_GTE: wb_push(b, sg ? 0x59 : 0x5A); break;
            default: break;
        }
    } else if (wt == WT_F32) {
        switch (op) {
            case IR_ADD: wb_push(b, 0x92); break;
            case IR_SUB: wb_push(b, 0x93); break;
            case IR_MUL: wb_push(b, 0x94); break;
            case IR_DIV: wb_push(b, 0x95); break;
            case IR_EQ:  wb_push(b, 0x5B); break;
            case IR_NEQ: wb_push(b, 0x5C); break;
            case IR_LT:  wb_push(b, 0x5D); break;
            case IR_GT:  wb_push(b, 0x5E); break;
            case IR_LTE: wb_push(b, 0x5F); break;
            case IR_GTE: wb_push(b, 0x60); break;
            default: break;
        }
    } else if (wt == WT_F64) {
        switch (op) {
            case IR_ADD: wb_push(b, 0xA0); break;
            case IR_SUB: wb_push(b, 0xA1); break;
            case IR_MUL: wb_push(b, 0xA2); break;
            case IR_DIV: wb_push(b, 0xA3); break;
            case IR_EQ:  wb_push(b, 0x61); break;
            case IR_NEQ: wb_push(b, 0x62); break;
            case IR_LT:  wb_push(b, 0x63); break;
            case IR_GT:  wb_push(b, 0x64); break;
            case IR_LTE: wb_push(b, 0x65); break;
            case IR_GTE: wb_push(b, 0x66); break;
            default: break;
        }
    }
}

/* ---------------- Module Compiler ---------------- */

static void emit_wasm_simd_op(WBuf *b, uint32_t uleb_op) {
    wb_push(b, 0xFD);
    wb_uleb(b, uleb_op);
}

static void emit_wasm_v128_load(WBuf *b, uint32_t addr_loc, uint32_t off) {
    emit_local_get(b, addr_loc);
    wb_push(b, 0xFD);
    wb_uleb(b, 0x00);
    wb_uleb(b, 0);
    wb_uleb(b, off);
}

static void emit_wasm_v128_store_begin(WBuf *b, uint32_t addr_loc) {
    emit_local_get(b, addr_loc);
}

static void emit_wasm_v128_store_end(WBuf *b, uint32_t off) {
    wb_push(b, 0xFD);
    wb_uleb(b, 0x0B);
    wb_uleb(b, 0);
    wb_uleb(b, off);
}

static bool is_wasm_builtin_fn(const IrFunc *fn) {
    return fn && fn->is_extern && fn->extern_abi && strcmp(fn->extern_abi, "builtin") == 0;
}

typedef struct {
    const char *name;
    uint32_t wasm_idx;
} FnMap;

static uint32_t lookup_fn(const FnMap *fm, size_t n, const char *name) {
    for (size_t i = 0; i < n; i++) if (strcmp(fm[i].name, name) == 0) return fm[i].wasm_idx;
    return 0;
}

static int compile_wasm_bytes(const IrModule *im, WBuf *out) {
    /* 1. Order functions: imports first (WASM spec requirement), then defined */
    size_t imp_cnt = 0, def_cnt = 0;
    for (size_t i = 0; i < im->func_count; i++) {
        if (is_wasm_builtin_fn(&im->funcs[i])) continue;
        if (im->funcs[i].is_extern) imp_cnt++;
        else def_cnt++;
    }
    size_t total_fns = imp_cnt + def_cnt;
    const IrFunc **ordered = total_fns ? (const IrFunc **)nx_alloc(total_fns * sizeof(IrFunc *)) : NULL;
    FnMap *fmap = total_fns ? (FnMap *)nx_alloc(total_fns * sizeof(FnMap)) : NULL;

    size_t cur_imp = 0, cur_def = imp_cnt;
    for (size_t i = 0; i < im->func_count; i++) {
        const IrFunc *fn = &im->funcs[i];
        if (is_wasm_builtin_fn(fn)) continue;
        size_t slot = fn->is_extern ? cur_imp++ : cur_def++;
        ordered[slot] = fn;
        fmap[slot] = (FnMap){ fn->name, (uint32_t)slot };
    }

    /* 2. Lay out string constants in linear memory starting at offset 1024 */
    uint32_t *str_addrs = im->string_count ? (uint32_t *)nx_alloc(im->string_count * sizeof(uint32_t)) : NULL;
    uint32_t data_cursor = 1024;
    WBuf str_blob = {0};
    for (size_t i = 0; i < im->string_count; i++) {
        str_addrs[i] = data_cursor;
        size_t n = strlen(im->strings[i]) + 1;
        wb_bytes(&str_blob, im->strings[i], n);
        data_cursor += (uint32_t)n;
    }

    uint32_t *glob_addrs = im->global_count ? (uint32_t *)nx_alloc(im->global_count * sizeof(uint32_t)) : NULL;
    for (size_t i = 0; i < im->global_count; i++) {
        while ((data_cursor & 7U) != 0) { wb_push(&str_blob, 0); data_cursor++; }
        glob_addrs[i] = data_cursor;
        const GlobalSym *g = &im->globals[i];
        size_t sz = wasm_type_size(g->type);
        if (sz > 8) sz = 8;
        uint8_t raw[8] = {0};
        if (g->is_null) { /* zero */ }
        else if (g->type->kind == TY_BOOL) raw[0] = g->bv ? 1 : 0;
        else if (g->type->kind == TY_F32) { float fv = (float)g->fv; memcpy(raw, &fv, 4); }
        else if (g->type->kind == TY_F64) { double dv = g->fv; memcpy(raw, &dv, 8); }
        else { int64_t iv = g->iv; memcpy(raw, &iv, sz); }
        wb_bytes(&str_blob, raw, sz);
        data_cursor += (uint32_t)sz;
    }

    /* NX_WASM_CALL_INDIRECT: Collect indirect call signatures */
    const Type **ind_sigs = NULL;
    size_t ind_sig_cnt = 0;
    for (size_t fi = 0; fi < def_cnt; fi++) {
        const IrFunc *fn = ordered[imp_cnt + fi];
        for (size_t bi = 0; bi < fn->block_count; bi++) {
            const IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (in->dead || in->op != IR_CALL_INDIRECT) continue;
                const Type *ft = fn->reg_types[in->src1];
                bool dup = false;
                for (size_t k = 0; k < ind_sig_cnt; k++) {
                    const Type *o = ind_sigs[k];
                    if (o->param_count != ft->param_count) continue;
                    bool r1 = (o->inner && o->inner->kind != TY_VOID);
                    bool r2 = (ft->inner && ft->inner->kind != TY_VOID);
                    if (r1 != r2 || (r1 && wasm_valtype(o->inner) != wasm_valtype(ft->inner))) continue;
                    bool same = true;
                    for (size_t p = 0; p < ft->param_count; p++) {
                        if (wasm_valtype(o->param_types[p]) != wasm_valtype(ft->param_types[p])) { same = false; break; }
                    }
                    if (same) { dup = true; break; }
                }
                if (!dup) {
                    ind_sigs = (const Type **)nx_realloc(ind_sigs, (ind_sig_cnt + 1) * sizeof(Type *));
                    ind_sigs[ind_sig_cnt++] = ft;
                }
            }
        }
    }

    /* Section 1: Type Section (ordered functions + indirect call signatures) */
    WBuf sec_type = {0};
    wb_uleb(&sec_type, total_fns + ind_sig_cnt);
    for (size_t i = 0; i < total_fns; i++) {
        const IrFunc *fn = ordered[i];
        wb_push(&sec_type, 0x60);
        wb_uleb(&sec_type, fn->param_count);
        for (size_t p = 0; p < fn->param_count; p++) wb_push(&sec_type, wasm_valtype(fn->param_types[p]));
        if (fn->ret_type && fn->ret_type->kind != TY_VOID) {
            wb_uleb(&sec_type, 1);
            wb_push(&sec_type, wasm_valtype(fn->ret_type));
        } else {
            wb_uleb(&sec_type, 0);
        }
    }
    for (size_t k = 0; k < ind_sig_cnt; k++) {
        const Type *ft = ind_sigs[k];
        wb_push(&sec_type, 0x60);
        wb_uleb(&sec_type, ft->param_count);
        for (size_t p = 0; p < ft->param_count; p++) wb_push(&sec_type, wasm_valtype(ft->param_types[p]));
        if (ft->inner && ft->inner->kind != TY_VOID) {
            wb_uleb(&sec_type, 1);
            wb_push(&sec_type, wasm_valtype(ft->inner));
        } else {
            wb_uleb(&sec_type, 0);
        }
    }

    /* Section 2: Import Section */
    WBuf sec_imp = {0};
    if (imp_cnt > 0) {
        wb_uleb(&sec_imp, imp_cnt);
        for (size_t i = 0; i < imp_cnt; i++) {
            const IrFunc *fn = ordered[i];
            const char *mod = (fn->extern_abi && strcmp(fn->extern_abi, "C") != 0) ? fn->extern_abi : "env";
            wb_str(&sec_imp, mod);
            wb_str(&sec_imp, fn->name);
            wb_push(&sec_imp, 0x00); /* func import */
            wb_uleb(&sec_imp, (uint64_t)i);
        }
    }

    /* Section 3: Function Section */
    WBuf sec_fn = {0};
    if (def_cnt > 0) {
        wb_uleb(&sec_fn, def_cnt);
        for (size_t i = 0; i < def_cnt; i++) wb_uleb(&sec_fn, (uint64_t)(imp_cnt + i));
    }

    /* Section 4: Table Section (funcref table for call_indirect) */
    WBuf sec_tbl = {0};
    if (total_fns > 0) {
        wb_uleb(&sec_tbl, 1);
        wb_push(&sec_tbl, 0x70); /* funcref */
        wb_push(&sec_tbl, 0x00); /* min only */
        wb_uleb(&sec_tbl, total_fns);
    }

    /* Section 5: Memory Section (min 64 pages = 4 MB linear memory) */
    WBuf sec_mem = {0};
    wb_uleb(&sec_mem, 1);
    wb_push(&sec_mem, 0x00); /* min only */
    wb_uleb(&sec_mem, 64);

    /* Section 6: Global Section (global 0 = mut i32 __sp initialized to 65536) */
    WBuf sec_glob = {0};
    wb_uleb(&sec_glob, 1);
    wb_push(&sec_glob, WT_I32);
    wb_push(&sec_glob, 0x01); /* mutable */
    emit_i32_const(&sec_glob, 65536);
    wb_push(&sec_glob, 0x0B);

    /* Section 7: Export Section ("memory" + every defined NEXUS function) */
    WBuf sec_exp = {0};
    wb_uleb(&sec_exp, 1 + def_cnt);
    wb_str(&sec_exp, "memory");
    wb_push(&sec_exp, 0x02);
    wb_uleb(&sec_exp, 0);
    for (size_t i = 0; i < def_cnt; i++) {
        const IrFunc *fn = ordered[imp_cnt + i];
        wb_str(&sec_exp, fn->name);
        wb_push(&sec_exp, 0x00);
        wb_uleb(&sec_exp, (uint64_t)(imp_cnt + i));
    }

    /* Section 10: Code Section */
    WBuf sec_code = {0};
    if (def_cnt > 0) {
        wb_uleb(&sec_code, def_cnt);
        for (size_t fi = 0; fi < def_cnt; fi++) {
            const IrFunc *fn = ordered[imp_cnt + fi];

            /* Build register -> WASM local map & stack frame layout */
            int *reg_loc = fn->reg_count ? (int *)nx_alloc((size_t)fn->reg_count * sizeof(int)) : NULL;
            int *reg_slot_off = fn->reg_count ? (int *)nx_alloc((size_t)fn->reg_count * sizeof(int)) : NULL;
            for (int r = 0; r < fn->reg_count; r++) { reg_loc[r] = -1; reg_slot_off[r] = -1; }

            for (size_t p = 0; p < fn->param_count; p++) {
                reg_loc[fn->param_regs[p]] = (int)p;
            }

            uint32_t next_loc = (uint32_t)fn->param_count;
            uint8_t *extra_types = NULL;
            size_t extra_cnt = 0, extra_cap = 0;
            size_t frame_size = 0;

            for (size_t bi = 0; bi < fn->block_count; bi++) {
                const IrBlock *blk = &fn->blocks[bi];
                if (blk->dead) continue;
                for (size_t ii = 0; ii < blk->count; ii++) {
                    const IrInst *in = &blk->insts[ii];
                    if (in->dead || in->dst < 0) continue;
                    if (reg_loc[in->dst] < 0) {
                        reg_loc[in->dst] = (int)next_loc++;
                        if (extra_cnt == extra_cap) {
                            extra_cap = extra_cap ? extra_cap * 2 : 32;
                            extra_types = (uint8_t *)nx_realloc(extra_types, extra_cap);
                        }
                        extra_types[extra_cnt++] = wasm_valtype(fn->reg_types[in->dst]);
                    }
                    if (in->op == IR_ALLOCA) {
                        size_t al = wasm_type_align(in->type);
                        frame_size = wasm_align_up(frame_size, al);
                        reg_slot_off[in->dst] = (int)frame_size;
                        frame_size += wasm_type_size(in->type);
                    } else if ((in->op == IR_LOAD || in->op == IR_COPY || in->op == IR_CALL || in->op == IR_CALL_INDIRECT ||
                                (in->type && in->type->is_simd)) && is_agg(in->type)) {
                        size_t al = wasm_type_align(in->type);
                        frame_size = wasm_align_up(frame_size, al);
                        reg_slot_off[in->dst] = (int)frame_size;
                        frame_size += wasm_type_size(in->type);
                    }
                }
            }
            frame_size = wasm_align_up(frame_size, 16);

            /* 5 scratch i32 locals: fp, bb, cp_d, cp_s, cp_i */
            uint32_t loc_fp   = next_loc++;
            uint32_t loc_bb   = next_loc++;
            uint32_t loc_cp_d = next_loc++;
            uint32_t loc_cp_s = next_loc++;
            uint32_t loc_cp_i = next_loc++;
            while (extra_cnt + 5 > extra_cap) {
                extra_cap = extra_cap ? extra_cap * 2 : 32;
                extra_types = (uint8_t *)nx_realloc(extra_types, extra_cap);
            }
            for (int k = 0; k < 5; k++) extra_types[extra_cnt++] = WT_I32;

            /* Collect live basic blocks & map bb_id -> dense index 0..K-1 */
            int *bb_dense = fn->block_count ? (int *)nx_alloc(fn->block_count * sizeof(int)) : NULL;
            const IrBlock **live_bbs = fn->block_count ? (const IrBlock **)nx_alloc(fn->block_count * sizeof(IrBlock *)) : NULL;
            size_t live_cnt = 0;
            for (size_t bi = 0; bi < fn->block_count; bi++) {
                bb_dense[bi] = -1;
                if (!fn->blocks[bi].dead) {
                    bb_dense[bi] = (int)live_cnt;
                    live_bbs[live_cnt++] = &fn->blocks[bi];
                }
            }

            WBuf body = {0};

            /* Local declarations (run-length grouped by type) */
            size_t grp_cnt = 0;
            for (size_t i = 0; i < extra_cnt; ) {
                size_t j = i + 1;
                while (j < extra_cnt && extra_types[j] == extra_types[i]) j++;
                grp_cnt++;
                i = j;
            }
            wb_uleb(&body, grp_cnt);
            for (size_t i = 0; i < extra_cnt; ) {
                size_t j = i + 1;
                while (j < extra_cnt && extra_types[j] == extra_types[i]) j++;
                wb_uleb(&body, (uint64_t)(j - i));
                wb_push(&body, extra_types[i]);
                i = j;
            }

            /* Function prologue: reserve linear stack frame */
            if (frame_size > 0) {
                emit_global_get(&body, 0);
                emit_local_set(&body, loc_fp);
                emit_local_get(&body, loc_fp);
                emit_i32_const(&body, (int32_t)frame_size);
                wb_push(&body, 0x6A); /* i32.add */
                emit_global_set(&body, 0);
            }

            /* CFG state-machine dispatcher: loop { block_K-1 ... block_0 { br_table } ... } */
            emit_i32_const(&body, 0);
            emit_local_set(&body, loc_bb);

            wb_push(&body, 0x03); wb_push(&body, 0x40); /* loop $dispatch */
            for (size_t k = 0; k < live_cnt; k++) {
                wb_push(&body, 0x02); wb_push(&body, 0x40); /* block $bk */
            }
            emit_local_get(&body, loc_bb);
            wb_push(&body, 0x0E); /* br_table */
            wb_uleb(&body, live_cnt);
            for (size_t k = 0; k < live_cnt; k++) wb_uleb(&body, k);
            wb_uleb(&body, 0); /* default */

            for (size_t k = 0; k < live_cnt; k++) {
                wb_push(&body, 0x0B); /* end block $bk -> execution lands here for live_bbs[k] */
                uint32_t loop_depth = (uint32_t)(live_cnt - 1 - k);
                const IrBlock *blk = live_bbs[k];

                for (size_t ii = 0; ii < blk->count; ii++) {
                    const IrInst *in = &blk->insts[ii];
                    if (in->dead) continue;

                    switch (in->op) {
                        case IR_CONST_INT:
                            if (wasm_valtype(in->type) == WT_I64) emit_i64_const(&body, in->imm_int);
                            else emit_i32_const(&body, (int32_t)in->imm_int);
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        case IR_CONST_FLOAT:
                            if (in->type->kind == TY_F32) { wb_push(&body, 0x43); wb_f32(&body, (float)in->imm_float); }
                            else { wb_push(&body, 0x44); wb_f64(&body, in->imm_float); }
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        case IR_CONST_BOOL:
                            emit_i32_const(&body, in->imm_bool ? 1 : 0);
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        case IR_CONST_NULL:
                            emit_i32_const(&body, 0);
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        case IR_CONST_STR:
                            emit_i32_const(&body, (int32_t)str_addrs[in->imm_int]);
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        case IR_FN_ADDR:
                            emit_i32_const(&body, (int32_t)lookup_fn(fmap, total_fns, in->callee));
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        case IR_GLOBAL_ADDR: {
                            uint32_t ga = 0;
                            for (size_t gi = 0; gi < im->global_count; gi++) {
                                if (strcmp(im->globals[gi].name, in->callee) == 0) { ga = glob_addrs[gi]; break; }
                            }
                            emit_i32_const(&body, (int32_t)ga);
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        }
                        case IR_ALLOCA:
                            emit_local_get(&body, loc_fp);
                            if (reg_slot_off[in->dst] > 0) {
                                emit_i32_const(&body, reg_slot_off[in->dst]);
                                wb_push(&body, 0x6A);
                            }
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        case IR_LOAD:
                            if (is_agg(in->type)) {
                                emit_local_get(&body, loc_fp);
                                if (reg_slot_off[in->dst] > 0) {
                                    emit_i32_const(&body, reg_slot_off[in->dst]);
                                    wb_push(&body, 0x6A);
                                }
                                emit_local_set(&body, loc_cp_d);
                                emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                                emit_local_set(&body, loc_cp_s);
                                emit_memcpy_loop(&body, loc_cp_d, loc_cp_s, loc_cp_i, wasm_type_size(in->type));
                                emit_local_get(&body, loc_cp_d);
                                emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            } else {
                                emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                                emit_scalar_load(&body, in->type);
                                emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            }
                            break;
                        case IR_STORE:
                            if (is_agg(in->type)) {
                                emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                                emit_local_set(&body, loc_cp_d);
                                emit_local_get(&body, (uint32_t)reg_loc[in->src2]);
                                emit_local_set(&body, loc_cp_s);
                                emit_memcpy_loop(&body, loc_cp_d, loc_cp_s, loc_cp_i, wasm_type_size(in->type));
                            } else {
                                emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                                emit_local_get(&body, (uint32_t)reg_loc[in->src2]);
                                emit_scalar_store(&body, in->type);
                            }
                            break;
                        case IR_ZERO:
                            emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                            emit_local_set(&body, loc_cp_d);
                            emit_memset_zero(&body, loc_cp_d, loc_cp_i, wasm_type_size(in->type));
                            break;
                        case IR_FIELD_PTR: {
                            const Type *base_ty = fn->reg_types[in->src1]->inner;
                            size_t off = wasm_field_offset(base_ty, (int)in->imm_int);
                            emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                            if (off > 0) {
                                emit_i32_const(&body, (int32_t)off);
                                wb_push(&body, 0x6A);
                            }
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        }
                        case IR_INDEX_PTR: {
                            const Type *base_ty = fn->reg_types[in->src1]->inner;
                            const Type *elem_ty = (base_ty->kind == TY_ARRAY) ? base_ty->inner : base_ty;
                            size_t esz = wasm_type_size(elem_ty);
                            emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                            emit_local_get(&body, (uint32_t)reg_loc[in->src2]);
                            if (wasm_valtype(fn->reg_types[in->src2]) == WT_I64) wb_push(&body, 0xA7); /* i32.wrap_i64 */
                            if (esz > 1) { emit_i32_const(&body, (int32_t)esz); wb_push(&body, 0x6C); }
                            wb_push(&body, 0x6A);
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        }
                        case IR_NEG: {
                            if (in->type && in->type->is_simd) {
                                size_t chunks = (in->type->size == 32) ? 2 : 1;
                                bool is_flt = (in->type->inner && ty_is_float(in->type->inner));
                                emit_local_get(&body, loc_fp);
                                if (reg_slot_off[in->dst] > 0) {
                                    emit_i32_const(&body, reg_slot_off[in->dst]);
                                    wb_push(&body, 0x6A);
                                }
                                emit_local_set(&body, loc_cp_d);
                                for (size_t c = 0; c < chunks; c++) {
                                    uint32_t off = (uint32_t)(c * 16);
                                    emit_wasm_v128_store_begin(&body, loc_cp_d);
                                    emit_wasm_v128_load(&body, (uint32_t)reg_loc[in->src1], off);
                                    emit_wasm_simd_op(&body, is_flt ? 0xE1 : 0xC1); /* f32x4.neg / i64x2.neg */
                                    emit_wasm_v128_store_end(&body, off);
                                }
                                emit_local_get(&body, loc_cp_d);
                                emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                                break;
                            }
                            uint8_t wt = wasm_valtype(in->type);
                            if (wt == WT_F32) { emit_local_get(&body, (uint32_t)reg_loc[in->src1]); wb_push(&body, 0x8C); }
                            else if (wt == WT_F64) { emit_local_get(&body, (uint32_t)reg_loc[in->src1]); wb_push(&body, 0x9A); }
                            else if (wt == WT_I64) { emit_i64_const(&body, 0); emit_local_get(&body, (uint32_t)reg_loc[in->src1]); wb_push(&body, 0x7D); }
                            else { emit_i32_const(&body, 0); emit_local_get(&body, (uint32_t)reg_loc[in->src1]); wb_push(&body, 0x6B); }
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        }
                        case IR_NOT:
                            emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                            wb_push(&body, 0x45); /* i32.eqz */
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        case IR_COPY:
                            if (is_agg(in->type)) {
                                emit_local_get(&body, loc_fp);
                                if (reg_slot_off[in->dst] > 0) {
                                    emit_i32_const(&body, reg_slot_off[in->dst]);
                                    wb_push(&body, 0x6A);
                                }
                                emit_local_set(&body, loc_cp_d);
                                emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                                emit_local_set(&body, loc_cp_s);
                                emit_memcpy_loop(&body, loc_cp_d, loc_cp_s, loc_cp_i, wasm_type_size(in->type));
                                emit_local_get(&body, loc_cp_d);
                                emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            } else {
                                emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                                emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            }
                            break;
                        case IR_CAST:
                            emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                            emit_cast_op(&body, fn->reg_types[in->src1], in->type);
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        case IR_BOUNDS_CHECK:
                            emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                            emit_local_get(&body, (uint32_t)reg_loc[in->src2]);
                            wb_push(&body, wasm_valtype(fn->reg_types[in->src1]) == WT_I64 ? 0x5A : 0x4F); /* ge_u */
                            wb_push(&body, 0x04); wb_push(&body, 0x40); /* if */
                            wb_push(&body, 0x00); /* unreachable (trap) */
                            wb_push(&body, 0x0B); /* end if */
                            break;
                        case IR_CALL: {
                            if (strcmp(in->callee, "__nx_cpu_feat") == 0) {
                                if (in->dst >= 0) {
                                    emit_i32_const(&body, 0);
                                    emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                                }
                                break;
                            }
                            for (size_t a = 0; a < in->arg_count; a++) {
                                emit_local_get(&body, (uint32_t)reg_loc[in->call_args[a]]);
                            }
                            wb_push(&body, 0x10);
                            wb_uleb(&body, lookup_fn(fmap, total_fns, in->callee));
                            if (in->dst >= 0) {
                                if (is_agg(in->type)) {
                                    /* Immediately copy returned struct into caller's safe frame slot */
                                    emit_local_set(&body, loc_cp_s);
                                    emit_local_get(&body, loc_fp);
                                    if (reg_slot_off[in->dst] > 0) {
                                        emit_i32_const(&body, reg_slot_off[in->dst]);
                                        wb_push(&body, 0x6A);
                                    }
                                    emit_local_set(&body, loc_cp_d);
                                    emit_memcpy_loop(&body, loc_cp_d, loc_cp_s, loc_cp_i, wasm_type_size(in->type));
                                    emit_local_get(&body, loc_cp_d);
                                    emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                                } else {
                                    emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                                }
                            }
                            break;
                        }
                        case IR_CALL_INDIRECT: {
                            for (size_t a = 0; a < in->arg_count; a++) {
                                emit_local_get(&body, (uint32_t)reg_loc[in->call_args[a]]);
                            }
                            emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                            const Type *ft = fn->reg_types[in->src1];
                            uint64_t sig_idx = total_fns;
                            for (size_t k = 0; k < ind_sig_cnt; k++) {
                                const Type *o = ind_sigs[k];
                                if (o->param_count != ft->param_count) continue;
                                bool r1 = (o->inner && o->inner->kind != TY_VOID);
                                bool r2 = (ft->inner && ft->inner->kind != TY_VOID);
                                if (r1 != r2 || (r1 && wasm_valtype(o->inner) != wasm_valtype(ft->inner))) continue;
                                bool same = true;
                                for (size_t p = 0; p < ft->param_count; p++) {
                                    if (wasm_valtype(o->param_types[p]) != wasm_valtype(ft->param_types[p])) { same = false; break; }
                                }
                                if (same) { sig_idx = total_fns + k; break; }
                            }
                            wb_push(&body, 0x11); /* call_indirect */
                            wb_uleb(&body, sig_idx);
                            wb_push(&body, 0x00); /* table 0 */
                            if (in->dst >= 0) {
                                if (is_agg(in->type)) {
                                    emit_local_set(&body, loc_cp_s);
                                    emit_local_get(&body, loc_fp);
                                    if (reg_slot_off[in->dst] > 0) {
                                        emit_i32_const(&body, reg_slot_off[in->dst]);
                                        wb_push(&body, 0x6A);
                                    }
                                    emit_local_set(&body, loc_cp_d);
                                    emit_memcpy_loop(&body, loc_cp_d, loc_cp_s, loc_cp_i, wasm_type_size(in->type));
                                    emit_local_get(&body, loc_cp_d);
                                    emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                                } else {
                                    emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                                }
                            }
                            break;
                        }
                        case IR_BR:
                            emit_i32_const(&body, bb_dense[in->true_bb]);
                            emit_local_set(&body, loc_bb);
                            wb_push(&body, 0x0C); wb_uleb(&body, loop_depth);
                            break;
                        case IR_CONDBR:
                            emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                            wb_push(&body, 0x04); wb_push(&body, 0x40); /* if */
                            emit_i32_const(&body, bb_dense[in->true_bb]);
                            emit_local_set(&body, loc_bb);
                            wb_push(&body, 0x05); /* else */
                            emit_i32_const(&body, bb_dense[in->false_bb]);
                            emit_local_set(&body, loc_bb);
                            wb_push(&body, 0x0B); /* end if */
                            wb_push(&body, 0x0C); wb_uleb(&body, loop_depth);
                            break;
                        case IR_RET:
                            if (frame_size > 0) {
                                emit_local_get(&body, loc_fp);
                                emit_global_set(&body, 0);
                            }
                            if (in->src1 >= 0) {
                                emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                            } else if (fn->ret_type && fn->ret_type->kind != TY_VOID) {
                                uint8_t rw = wasm_valtype(fn->ret_type);
                                if (rw == WT_I64) emit_i64_const(&body, 0);
                                else if (rw == WT_F32) { wb_push(&body, 0x43); wb_f32(&body, 0.0f); }
                                else if (rw == WT_F64) { wb_push(&body, 0x44); wb_f64(&body, 0.0); }
                                else emit_i32_const(&body, 0);
                            }
                            wb_push(&body, 0x0F); /* return */
                            break;
                        default: {
                            const Type *op_ty = fn->reg_types[in->src1];
                            if (op_ty && op_ty->is_simd) {
                                size_t chunks = (op_ty->size == 32) ? 2 : 1;
                                bool is_flt = (op_ty->inner && ty_is_float(op_ty->inner));
                                if (in->op == IR_EQ || in->op == IR_NEQ) {
                                    emit_wasm_v128_load(&body, (uint32_t)reg_loc[in->src1], 0);
                                    emit_wasm_v128_load(&body, (uint32_t)reg_loc[in->src2], 0);
                                    emit_wasm_simd_op(&body, is_flt ? 0x41 : 0xD6); /* f32x4.eq / i64x2.eq */
                                    if (chunks == 2) {
                                        emit_wasm_v128_load(&body, (uint32_t)reg_loc[in->src1], 16);
                                        emit_wasm_v128_load(&body, (uint32_t)reg_loc[in->src2], 16);
                                        emit_wasm_simd_op(&body, is_flt ? 0x41 : 0xD6);
                                        emit_wasm_simd_op(&body, 0x4E); /* v128.and */
                                    }
                                    emit_wasm_simd_op(&body, is_flt ? 0xA3 : 0xC3); /* all_true */
                                    if (in->op == IR_NEQ) wb_push(&body, 0x45); /* i32.eqz */
                                    emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                                    break;
                                }
                                emit_local_get(&body, loc_fp);
                                if (reg_slot_off[in->dst] > 0) {
                                    emit_i32_const(&body, reg_slot_off[in->dst]);
                                    wb_push(&body, 0x6A);
                                }
                                emit_local_set(&body, loc_cp_d);
                                if (!is_flt && (in->op == IR_MUL || in->op == IR_SHL || in->op == IR_SHR)) {
                                    for (size_t lane = 0; lane < op_ty->simd_lanes; lane++) {
                                        uint32_t off = (uint32_t)(lane * 8);
                                        emit_local_get(&body, loc_cp_d);
                                        emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                                        wb_push(&body, 0x29); wb_uleb(&body, 0); wb_uleb(&body, off); /* i64.load */
                                        emit_local_get(&body, (uint32_t)reg_loc[in->src2]);
                                        wb_push(&body, 0x29); wb_uleb(&body, 0); wb_uleb(&body, off); /* i64.load */
                                        wb_push(&body, (in->op == IR_MUL) ? 0x7E : (in->op == IR_SHL) ? 0x86 : 0x87);
                                        wb_push(&body, 0x37); wb_uleb(&body, 0); wb_uleb(&body, off); /* i64.store */
                                    }
                                } else {
                                    uint32_t sop = is_flt
                                        ? ((in->op == IR_ADD) ? 0xE4 : (in->op == IR_SUB) ? 0xE5 :
                                           (in->op == IR_MUL) ? 0xE6 : 0xE7)
                                        : ((in->op == IR_ADD) ? 0xCE : (in->op == IR_SUB) ? 0xD1 :
                                           (in->op == IR_BIT_AND) ? 0x4E : (in->op == IR_BIT_OR) ? 0x50 : 0x51);
                                    for (size_t c = 0; c < chunks; c++) {
                                        uint32_t off = (uint32_t)(c * 16);
                                        emit_wasm_v128_store_begin(&body, loc_cp_d);
                                        emit_wasm_v128_load(&body, (uint32_t)reg_loc[in->src1], off);
                                        emit_wasm_v128_load(&body, (uint32_t)reg_loc[in->src2], off);
                                        emit_wasm_simd_op(&body, sop);
                                        emit_wasm_v128_store_end(&body, off);
                                    }
                                }
                                emit_local_get(&body, loc_cp_d);
                                emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                                break;
                            }
                            emit_local_get(&body, (uint32_t)reg_loc[in->src1]);
                            emit_local_get(&body, (uint32_t)reg_loc[in->src2]);
                            emit_binop(&body, in->op, op_ty);
                            if (in->op == IR_ADD || in->op == IR_SUB || in->op == IR_MUL) {
                                emit_narrow_mask(&body, in->type);
                            }
                            emit_local_set(&body, (uint32_t)reg_loc[in->dst]);
                            break;
                        }
                    }
                }
            }

            wb_push(&body, 0x0B); /* end loop */
            wb_push(&body, 0x00); /* unreachable */
            wb_push(&body, 0x0B); /* end function */

            wb_uleb(&sec_code, body.len);
            wb_bytes(&sec_code, body.data, body.len);

            free(body.data);
            free(extra_types);
            free(reg_loc);
            free(reg_slot_off);
            free(bb_dense);
            free(live_bbs);
        }
    }

    /* Section 11: Data Section (string constants at offset 1024) */
    WBuf sec_data = {0};
    if (str_blob.len > 0) {
        wb_uleb(&sec_data, 1);
        wb_push(&sec_data, 0x00); /* active segment for memory 0 */
        emit_i32_const(&sec_data, 1024);
        wb_push(&sec_data, 0x0B);
        wb_uleb(&sec_data, str_blob.len);
        wb_bytes(&sec_data, str_blob.data, str_blob.len);
    }

    /* Section 9: Element Section (populate table 0 with all function indices) */
    WBuf sec_elem = {0};
    if (total_fns > 0) {
        wb_uleb(&sec_elem, 1);
        wb_push(&sec_elem, 0x00); /* active, table 0 */
        emit_i32_const(&sec_elem, 0);
        wb_push(&sec_elem, 0x0B);
        wb_uleb(&sec_elem, total_fns);
        for (size_t i = 0; i < total_fns; i++) wb_uleb(&sec_elem, (uint64_t)i);
    }

    /* Assemble final WASM 1.0 binary */
    static const uint8_t WASM_HDR[8] = { 0x00, 0x61, 0x73, 0x6D, 0x01, 0x00, 0x00, 0x00 };
    wb_bytes(out, WASM_HDR, 8);
    wb_section(out, 1,  &sec_type);
    wb_section(out, 2,  &sec_imp);
    wb_section(out, 3,  &sec_fn);
    wb_section(out, 4,  &sec_tbl);
    wb_section(out, 5,  &sec_mem);
    wb_section(out, 6,  &sec_glob);
    wb_section(out, 7,  &sec_exp);
    wb_section(out, 9,  &sec_elem);
    wb_section(out, 10, &sec_code);
    wb_section(out, 11, &sec_data);

    free(sec_type.data); free(sec_imp.data); free(sec_fn.data); free(sec_tbl.data);
    free(sec_mem.data);  free(sec_glob.data); free(sec_exp.data); free(sec_elem.data);
    free(sec_code.data); free(sec_data.data); free(str_blob.data);
    free(ind_sigs); free(glob_addrs); free(str_addrs); free(ordered); free(fmap);
    return 0;
}

int nx_emit_wasm_file(const IrModule *im, const char *out_path) {
    WBuf bin = {0};
    if (compile_wasm_bytes(im, &bin) != 0) { free(bin.data); return 1; }
    FILE *f = fopen(out_path, "wb");
    if (!f) { perror(out_path); free(bin.data); return 1; }
    fwrite(bin.data, 1, bin.len, f);
    fclose(f);
    free(bin.data);
    return 0;
}

static void write_base64(FILE *f, const uint8_t *data, size_t len) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = ((uint32_t)data[i] << 16);
        if (i + 1 < len) v |= ((uint32_t)data[i + 1] << 8);
        if (i + 2 < len) v |= (uint32_t)data[i + 2];
        fputc(T[(v >> 18) & 63], f);
        fputc(T[(v >> 12) & 63], f);
        fputc((i + 1 < len) ? T[(v >> 6) & 63] : '=', f);
        fputc((i + 2 < len) ? T[v & 63] : '=', f);
    }
}

int nx_emit_wasm_html_file(const IrModule *im, const char *out_path) {
    WBuf bin = {0};
    if (compile_wasm_bytes(im, &bin) != 0) { free(bin.data); return 1; }
    FILE *f = fopen(out_path, "wb");
    if (!f) { perror(out_path); free(bin.data); return 1; }

    fprintf(f,
        "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"UTF-8\">"
        "<title>NEXUS 0.8.0 Native WebAssembly App</title>"
        "<style>body{margin:0;background:#0a0e17;color:#e6edf3;font-family:system-ui,monospace;display:flex;flex-direction:column;align-items:center;padding:24px;}"
        "canvas{border:1px solid #30363d;border-radius:10px;box-shadow:0 12px 40px rgba(0,0,0,0.55);background:#000;}"
        "pre{background:#121826;border:1px solid #263248;border-radius:8px;padding:12px 16px;min-width:512px;color:#7dd3fc;}</style></head><body>"
        "<h2>NEXUS 0.8.0 -- Native Compiled WebAssembly (.wasm)</h2>"
        "<canvas id=\"cv\" width=\"512\" height=\"320\"></canvas>"
        "<pre id=\"log\">Booting compiled NEXUS WebAssembly binary...</pre><script>\n"
        "const b64 = \"");
    write_base64(f, bin.data, bin.len);
    fprintf(f,
        "\";\n"
        "const bytes = Uint8Array.from(atob(b64), c => c.charCodeAt(0));\n"
        "const logEl = document.getElementById('log');\n"
        "function log(s){ logEl.textContent += '\\n' + s; }\n"
        "let mem = null;\n"
        "function readCStr(ptr){ const u=new Uint8Array(mem.buffer); let e=ptr; while(u[e]) e++; return new TextDecoder().decode(u.subarray(ptr,e)); }\n"
        "const env = { log_i64: x => log('i64: ' + x), log_f64: x => log('f64: ' + x), log_str: p => log(readCStr(p)) };\n"
        "WebAssembly.instantiate(bytes, { env }).then(({ instance }) => {\n"
        "  const ex = instance.exports; mem = ex.memory;\n"
        "  logEl.textContent = 'WASM Loaded (' + bytes.length + ' bytes) | Exports: ' + Object.keys(ex).join(', ');\n"
        "  if (ex.main) log('main() -> ' + ex.main());\n"
        "  if (ex.render_frame) {\n"
        "    const cv = document.getElementById('cv'), ctx = cv.getContext('2d');\n"
        "    const W = cv.width, H = cv.height, FB = 262144;\n"
        "    let tick = 0;\n"
        "    function step() {\n"
        "      ex.render_frame(FB, W, H, tick++);\n"
        "      const img = new ImageData(new Uint8ClampedArray(mem.buffer, FB, W * H * 4), W, H);\n"
        "      ctx.putImageData(img, 0, 0);\n"
        "      requestAnimationFrame(step);\n"
        "    }\n"
        "    requestAnimationFrame(step);\n"
        "  }\n"
        "});\n</script></body></html>\n");
    fclose(f);
    free(bin.data);
    return 0;
}