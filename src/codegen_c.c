#include "codegen.h"
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define nx_mkdir_local(p) ((void)_mkdir(p))
#define nx_getpid() ((unsigned long)_getpid())
#else
#include <sys/stat.h>
#include <unistd.h>
#define nx_mkdir_local(p) ((void)mkdir((p), 0755))
#define nx_getpid() ((unsigned long)getpid())
#endif

typedef struct {
    char **names;
    size_t count;
    size_t cap;
} NameSet;

static bool ns_has(const NameSet *ns, const char *s) {
    for (size_t i = 0; i < ns->count; i++) if (strcmp(ns->names[i], s) == 0) return true;
    return false;
}

static void ns_add(NameSet *ns, const char *s) {
    if (ns_has(ns, s)) return;
    if (ns->count == ns->cap) {
        ns->cap = ns->cap ? ns->cap * 2 : 32;
        ns->names = (char **)nx_realloc(ns->names, ns->cap * sizeof(char *));
    }
    ns->names[ns->count++] = nx_strdup(s);
}

static void ns_free(NameSet *ns) {
    for (size_t i = 0; i < ns->count; i++) free(ns->names[i]);
    free(ns->names);
}

static uint64_t fnv1a_type(const Type *t, uint64_t h) {
    if (!t) return (h ^ 0xFFULL) * 1099511628211ULL;
    h = (h ^ (uint64_t)t->kind) * 1099511628211ULL;
    if (t->kind == TY_STRUCT && t->name) {
        for (const char *p = t->name; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    } else if (t->kind == TY_PTR || t->kind == TY_SLICE) {
        h = fnv1a_type(t->inner, h);
    } else if (t->kind == TY_ARRAY) {
        h = (h ^ (uint64_t)t->array_len) * 1099511628211ULL;
        h = fnv1a_type(t->inner, h);
    } else if (t->kind == TY_FN) {
        h = (h ^ (uint64_t)t->param_count) * 1099511628211ULL;
        h = fnv1a_type(t->inner, h);
        for (size_t i = 0; i < t->param_count; i++) h = fnv1a_type(t->param_types[i], h);
    }
    return h;
}

static uint64_t fnv1a_bytes(const void *data, size_t len, uint64_t h) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static bool copy_binary_file(const char *src, const char *dst) {
    FILE *in = fopen(src, "rb");
    if (!in) return false;
    FILE *out = fopen(dst, "wb");
    if (!out) { fclose(in); return false; }
    uint8_t buf[16384];
    size_t n;
    bool ok = true;
    while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) { ok = false; break; }
    }
    fclose(in);
    if (fclose(out) != 0) ok = false;
    return ok;
}

static void mangle_type(const Type *t, char *buf, size_t sz) {
    if (!t) { snprintf(buf, sz, "void"); return; }
    char inner[160];
    switch (t->kind) {
        case TY_VOID:   snprintf(buf, sz, "void"); break;
        case TY_BOOL:   snprintf(buf, sz, "bool"); break;
        case TY_I8:     snprintf(buf, sz, "i8"); break;
        case TY_I16:    snprintf(buf, sz, "i16"); break;
        case TY_I32:    snprintf(buf, sz, "i32"); break;
        case TY_I64:    snprintf(buf, sz, "i64"); break;
        case TY_ISIZE:  snprintf(buf, sz, "isize"); break;
        case TY_U8:     snprintf(buf, sz, "u8"); break;
        case TY_U16:    snprintf(buf, sz, "u16"); break;
        case TY_U32:    snprintf(buf, sz, "u32"); break;
        case TY_U64:    snprintf(buf, sz, "u64"); break;
        case TY_USIZE:  snprintf(buf, sz, "usize"); break;
        case TY_F32:    snprintf(buf, sz, "f32"); break;
        case TY_F64:    snprintf(buf, sz, "f64"); break;
        case TY_NULL:   snprintf(buf, sz, "null"); break;
        case TY_STRUCT: snprintf(buf, sz, "S_%s", t->name); break;
        case TY_FN:     snprintf(buf, sz, "NxFn_%016llx", (unsigned long long)fnv1a_type(t, 14695981039346656037ULL)); break;
        case TY_PTR:
            mangle_type(t->inner, inner, sizeof(inner));
            snprintf(buf, sz, "P_%s", inner);
            break;
        case TY_SLICE:
            mangle_type(t->inner, inner, sizeof(inner));
            snprintf(buf, sz, "NxSlice_%s", inner);
            break;
        case TY_ARRAY:
            mangle_type(t->inner, inner, sizeof(inner));
            snprintf(buf, sz, "NxArr_%s_%lld", inner, (long long)t->array_len);
            break;
    }
}

static void c_type_str(const Type *t, char *buf, size_t sz) {
    if (!t) { snprintf(buf, sz, "void"); return; }
    char inner[160];
    switch (t->kind) {
        case TY_VOID:   snprintf(buf, sz, "void"); break;
        case TY_BOOL:   snprintf(buf, sz, "bool"); break;
        case TY_I8:     snprintf(buf, sz, "int8_t"); break;
        case TY_I16:    snprintf(buf, sz, "int16_t"); break;
        case TY_I32:    snprintf(buf, sz, "int32_t"); break;
        case TY_I64:    snprintf(buf, sz, "int64_t"); break;
        case TY_ISIZE:  snprintf(buf, sz, "intptr_t"); break;
        case TY_U8:     snprintf(buf, sz, "uint8_t"); break;
        case TY_U16:    snprintf(buf, sz, "uint16_t"); break;
        case TY_U32:    snprintf(buf, sz, "uint32_t"); break;
        case TY_U64:    snprintf(buf, sz, "uint64_t"); break;
        case TY_USIZE:  snprintf(buf, sz, "size_t"); break;
        case TY_F32:    snprintf(buf, sz, "float"); break;
        case TY_F64:    snprintf(buf, sz, "double"); break;
        case TY_NULL:   snprintf(buf, sz, "void*"); break;
        case TY_STRUCT: snprintf(buf, sz, "struct %s", t->name); break;
        case TY_PTR:
            c_type_str(t->inner, inner, sizeof(inner));
            snprintf(buf, sz, "%s*", inner);
            break;
        case TY_SLICE:
        case TY_ARRAY:
        case TY_FN:
            mangle_type(t, buf, sz);
            break;
    }
}

static void emit_type_deps(const Type *t, FILE *out, NameSet *emitted) {
    if (!t) return;
    if (t->kind == TY_PTR) {
        emit_type_deps(t->inner, out, emitted);
        return;
    }
    if (t->kind == TY_FN) {
        emit_type_deps(t->inner, out, emitted);
        for (size_t i = 0; i < t->param_count; i++) emit_type_deps(t->param_types[i], out, emitted);
        char name[64], ret[192];
        mangle_type(t, name, sizeof(name));
        if (ns_has(emitted, name)) return;
        ns_add(emitted, name);
        c_type_str(t->inner, ret, sizeof(ret));
        fprintf(out, "typedef %s (*%s)(", ret, name);
        if (t->param_count == 0) fputs("void", out);
        else {
            for (size_t i = 0; i < t->param_count; i++) {
                char pt[192];
                c_type_str(t->param_types[i], pt, sizeof(pt));
                if (i > 0) fputs(", ", out);
                fputs(pt, out);
            }
        }
        fputs(");\n", out);
        return;
    }
    if (t->kind == TY_SLICE) {
        emit_type_deps(t->inner, out, emitted);
        char name[192], elem[192];
        mangle_type(t, name, sizeof(name));
        if (ns_has(emitted, name)) return;
        ns_add(emitted, name);
        c_type_str(t->inner, elem, sizeof(elem));
        fprintf(out, "typedef struct { %s* ptr; size_t len; } %s;\n", elem, name);
        return;
    }
    if (t->kind == TY_ARRAY) {
        emit_type_deps(t->inner, out, emitted);
        char name[192], elem[192];
        mangle_type(t, name, sizeof(name));
        if (ns_has(emitted, name)) return;
        ns_add(emitted, name);
        c_type_str(t->inner, elem, sizeof(elem));
        int64_t n = t->array_len > 0 ? t->array_len : 1;
        fprintf(out, "typedef struct { %s data[%lld]; } %s;\n", elem, (long long)n, name);
        return;
    }
    if (t->kind == TY_STRUCT) {
        char key[192];
        snprintf(key, sizeof(key), "struct:%s", t->name);
        if (ns_has(emitted, key)) return;
        ns_add(emitted, key);
        for (size_t i = 0; i < t->field_count; i++) {
            if (t->fields[i].type->kind != TY_PTR) {
                emit_type_deps(t->fields[i].type, out, emitted);
            }
        }
        fprintf(out, "struct %s {\n", t->name);
        if (t->field_count == 0) {
            fprintf(out, "    uint8_t _empty;\n");
        } else {
            for (size_t i = 0; i < t->field_count; i++) {
                char ft[192];
                c_type_str(t->fields[i].type, ft, sizeof(ft));
                fprintf(out, "    %s %s;\n", ft, t->fields[i].name);
            }
        }
        fprintf(out, "};\n");
    }
}

static void emit_c_string_lit(FILE *out, const char *s) {
    fputc('"', out);
    for (size_t i = 0; s[i]; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '"') fputs("\\\"", out);
        else if (c == '\\') fputs("\\\\", out);
        else if (c == '\n') fputs("\\n", out);
        else if (c == '\r') fputs("\\r", out);
        else if (c == '\t') fputs("\\t", out);
        else if (c < 32 || c >= 127) fprintf(out, "\\%03o", (unsigned)c);
        else fputc((int)c, out);
    }
    fputc('"', out);
}

static const char *c_binop_sym(IrOp op) {
    switch (op) {
        case IR_ADD: return "+";
        case IR_SUB: return "-";
        case IR_MUL: return "*";
        case IR_DIV: return "/";
        case IR_MOD: return "%";
        case IR_BIT_AND: return "&";
        case IR_BIT_OR:  return "|";
        case IR_BIT_XOR: return "^";
        case IR_SHL: return "<<";
        case IR_SHR: return ">>";
        case IR_EQ:  return "==";
        case IR_NEQ: return "!=";
        case IR_LT:  return "<";
        case IR_LTE: return "<=";
        case IR_GT:  return ">";
        case IR_GTE: return ">=";
        default: return "+";
    }
}

static bool ir_mod_uses_simd(const IrModule *im) {
    for (size_t i = 0; i < im->struct_count; i++) {
        if (im->structs[i] && im->structs[i]->is_simd) return true;
    }
    for (size_t i = 0; i < im->func_count; i++) {
        const IrFunc *fn = &im->funcs[i];
        if (strcmp(fn->name, "__nx_cpu_feat") == 0) return true;
        for (int r = 0; r < fn->reg_count; r++) {
            if (fn->reg_types[r] && fn->reg_types[r]->is_simd) return true;
        }
    }
    return false;
}

static int c_simd_op_id(IrOp op) {
    switch (op) {
        case IR_ADD:     return 1;
        case IR_SUB:     return 2;
        case IR_MUL:     return 3;
        case IR_DIV:     return 4;
        case IR_BIT_AND: return 5;
        case IR_BIT_OR:  return 6;
        case IR_BIT_XOR: return 7;
        case IR_SHL:     return 8;
        case IR_SHR:     return 9;
        default:         return 0;
    }
}

static void emit_c_simd_runtime(FILE *out, bool freestanding) {
    if (!freestanding) {
        fputs("#include <string.h>\n"
              "#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)\n"
              "#if defined(__GNUC__) || defined(__clang__)\n"
              "#include <cpuid.h>\n"
              "#include <immintrin.h>\n"
              "#elif defined(_MSC_VER)\n"
              "#include <intrin.h>\n"
              "#endif\n"
              "#elif defined(__aarch64__) || defined(_M_ARM64)\n"
              "#include <arm_neon.h>\n"
              "#endif\n", out);
    }
    fputs("static inline bool nx_cpu_feat(int32_t feat) {\n"
          "#if defined(__aarch64__) || defined(_M_ARM64)\n"
          "    return feat == 4;\n"
          "#elif (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86))\n"
          "    if (feat == 4) return false;\n"
          "    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;\n"
          "#if defined(__GNUC__) || defined(__clang__)\n"
          "#if !defined(NX_FREESTANDING) && __has_include(<cpuid.h>)\n"
          "    unsigned int max_leaf = __get_cpuid_max(0, 0);\n"
          "    if (max_leaf < 1) return false;\n"
          "    __cpuid(1, eax, ebx, ecx, edx);\n"
          "#else\n"
          "    __asm__ volatile(\"cpuid\" : \"=a\"(eax), \"=b\"(ebx), \"=c\"(ecx), \"=d\"(edx) : \"a\"(0), \"c\"(0));\n"
          "    unsigned int max_leaf = eax;\n"
          "    if (max_leaf < 1) return false;\n"
          "    __asm__ volatile(\"cpuid\" : \"=a\"(eax), \"=b\"(ebx), \"=c\"(ecx), \"=d\"(edx) : \"a\"(1), \"c\"(0));\n"
          "#endif\n"
          "    if (feat == 0) return (edx & (1U << 26)) != 0;\n"
          "    if ((ecx & (1U << 27)) == 0) return false;\n"
          "    unsigned int xcr_lo = 0, xcr_hi = 0;\n"
          "    __asm__ volatile(\"xgetbv\" : \"=a\"(xcr_lo), \"=d\"(xcr_hi) : \"c\"(0));\n"
          "    (void)xcr_hi;\n"
          "    if ((xcr_lo & 6U) != 6U) return false;\n"
          "    if (feat == 1) return (ecx & (1U << 28)) != 0;\n"
          "    if (feat == 3) return (ecx & (1U << 12)) != 0;\n"
          "    if (feat == 2 && max_leaf >= 7) {\n"
          "        unsigned int a7 = 0, b7 = 0, c7 = 0, d7 = 0;\n"
          "        __asm__ volatile(\"cpuid\" : \"=a\"(a7), \"=b\"(b7), \"=c\"(c7), \"=d\"(d7) : \"a\"(7), \"c\"(0));\n"
          "        return (b7 & (1U << 5)) != 0;\n"
          "    }\n"
          "    return false;\n"
          "#elif defined(_MSC_VER)\n"
          "    int info[4] = {0};\n"
          "    __cpuid(info, 0);\n"
          "    int max_leaf = info[0];\n"
          "    if (max_leaf < 1) return false;\n"
          "    __cpuid(info, 1);\n"
          "    if (feat == 0) return (info[3] & (1 << 26)) != 0;\n"
          "    if ((info[2] & (1 << 27)) == 0) return false;\n"
          "    if ((_xgetbv(0) & 6ULL) != 6ULL) return false;\n"
          "    if (feat == 1) return (info[2] & (1 << 28)) != 0;\n"
          "    if (feat == 3) return (info[2] & (1 << 12)) != 0;\n"
          "    if (feat == 2 && max_leaf >= 7) {\n"
          "        int info7[4] = {0};\n"
          "        __cpuidex(info7, 7, 0);\n"
          "        return (info7[1] & (1 << 5)) != 0;\n"
          "    }\n"
          "    return false;\n"
          "#else\n"
          "    (void)eax; (void)ebx; (void)ecx; (void)edx;\n"
          "    return false;\n"
          "#endif\n"
          "#else\n"
          "    (void)feat;\n"
          "    return false;\n"
          "#endif\n"
          "}\n", out);
}

static void emit_c_simd_vec_helpers(FILE *out, bool freestanding) {
    fputs("#if !defined(NX_FREESTANDING) && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(_M_X64))\n"
          "__attribute__((target(\"sse2\")))\n"
          "static inline void nx_simd_f32x4_bin_hw(const float *a, const float *b, float *r, int op) {\n"
          "    __m128 va = _mm_loadu_ps(a), vb = _mm_loadu_ps(b), vr = va;\n"
          "    if (op == 1) vr = _mm_add_ps(va, vb);\n"
          "    else if (op == 2) vr = _mm_sub_ps(va, vb);\n"
          "    else if (op == 3) vr = _mm_mul_ps(va, vb);\n"
          "    else if (op == 4) vr = _mm_div_ps(va, vb);\n"
          "    _mm_storeu_ps(r, vr);\n"
          "}\n"
          "__attribute__((target(\"sse2\")))\n"
          "static inline void nx_simd_f32x4_neg_hw(const float *a, float *r) {\n"
          "    _mm_storeu_ps(r, _mm_xor_ps(_mm_loadu_ps(a), _mm_set1_ps(-0.0f)));\n"
          "}\n"
          "__attribute__((target(\"sse2\")))\n"
          "static inline bool nx_simd_f32x4_eq_hw(const float *a, const float *b) {\n"
          "    return _mm_movemask_ps(_mm_cmpeq_ps(_mm_loadu_ps(a), _mm_loadu_ps(b))) == 0xF;\n"
          "}\n"
          "__attribute__((target(\"avx2\")))\n"
          "static inline void nx_simd_f32x8_bin_avx2(const float *a, const float *b, float *r, int op) {\n"
          "    __m256 va = _mm256_loadu_ps(a), vb = _mm256_loadu_ps(b), vr = va;\n"
          "    if (op == 1) vr = _mm256_add_ps(va, vb);\n"
          "    else if (op == 2) vr = _mm256_sub_ps(va, vb);\n"
          "    else if (op == 3) vr = _mm256_mul_ps(va, vb);\n"
          "    else if (op == 4) vr = _mm256_div_ps(va, vb);\n"
          "    _mm256_storeu_ps(r, vr);\n"
          "}\n"
          "__attribute__((target(\"avx2\")))\n"
          "static inline void nx_simd_f32x8_neg_avx2(const float *a, float *r) {\n"
          "    _mm256_storeu_ps(r, _mm256_xor_ps(_mm256_loadu_ps(a), _mm256_set1_ps(-0.0f)));\n"
          "}\n"
          "__attribute__((target(\"avx2\")))\n"
          "static inline bool nx_simd_f32x8_eq_avx2(const float *a, const float *b) {\n"
          "    return _mm256_movemask_ps(_mm256_cmp_ps(_mm256_loadu_ps(a), _mm256_loadu_ps(b), _CMP_EQ_OQ)) == 0xFF;\n"
          "}\n"
          "__attribute__((target(\"avx2\")))\n"
          "static inline void nx_simd_i64x4_bin_avx2(const int64_t *a, const int64_t *b, int64_t *r, int op) {\n"
          "    __m256i va = _mm256_loadu_si256((const __m256i *)a);\n"
          "    __m256i vb = _mm256_loadu_si256((const __m256i *)b);\n"
          "    __m256i vr = va;\n"
          "    if (op == 1) vr = _mm256_add_epi64(va, vb);\n"
          "    else if (op == 2) vr = _mm256_sub_epi64(va, vb);\n"
          "    else if (op == 5) vr = _mm256_and_si256(va, vb);\n"
          "    else if (op == 6) vr = _mm256_or_si256(va, vb);\n"
          "    else if (op == 7) vr = _mm256_xor_si256(va, vb);\n"
          "    else {\n"
          "        for (int i = 0; i < 4; i++) {\n"
          "            if (op == 3) r[i] = a[i] * b[i];\n"
          "            else if (op == 8) r[i] = (int64_t)((uint64_t)a[i] << (b[i] & 63));\n"
          "            else r[i] = a[i] >> (b[i] & 63);\n"
          "        }\n"
          "        return;\n"
          "    }\n"
          "    _mm256_storeu_si256((__m256i *)r, vr);\n"
          "}\n"
          "__attribute__((target(\"avx2\")))\n"
          "static inline bool nx_simd_i64x4_eq_avx2(const int64_t *a, const int64_t *b) {\n"
          "    __m256i eq = _mm256_cmpeq_epi64(_mm256_loadu_si256((const __m256i *)a), _mm256_loadu_si256((const __m256i *)b));\n"
          "    return _mm256_movemask_epi8(eq) == -1;\n"
          "}\n"
          "#endif\n", out);
    (void)freestanding;
    fputs("static inline struct __NxVec_f32x4 nx_simd_f32x4_binop(struct __NxVec_f32x4 a, struct __NxVec_f32x4 b, int op) {\n"
          "    struct __NxVec_f32x4 r;\n"
          "#if !defined(NX_FREESTANDING) && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(_M_X64))\n"
          "    nx_simd_f32x4_bin_hw(a.v.data, b.v.data, r.v.data, op);\n"
          "#else\n"
          "    for (int i = 0; i < 4; i++) {\n"
          "        if (op == 1) r.v.data[i] = a.v.data[i] + b.v.data[i];\n"
          "        else if (op == 2) r.v.data[i] = a.v.data[i] - b.v.data[i];\n"
          "        else if (op == 3) r.v.data[i] = a.v.data[i] * b.v.data[i];\n"
          "        else r.v.data[i] = a.v.data[i] / b.v.data[i];\n"
          "    }\n"
          "#endif\n"
          "    return r;\n"
          "}\n"
          "static inline struct __NxVec_f32x4 nx_simd_f32x4_neg(struct __NxVec_f32x4 a) {\n"
          "    struct __NxVec_f32x4 r;\n"
          "#if !defined(NX_FREESTANDING) && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(_M_X64))\n"
          "    nx_simd_f32x4_neg_hw(a.v.data, r.v.data);\n"
          "#else\n"
          "    for (int i = 0; i < 4; i++) r.v.data[i] = -a.v.data[i];\n"
          "#endif\n"
          "    return r;\n"
          "}\n"
          "static inline bool nx_simd_f32x4_eq(struct __NxVec_f32x4 a, struct __NxVec_f32x4 b, int neq) {\n"
          "    bool eq = true;\n"
          "#if !defined(NX_FREESTANDING) && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(_M_X64))\n"
          "    eq = nx_simd_f32x4_eq_hw(a.v.data, b.v.data);\n"
          "#else\n"
          "    for (int i = 0; i < 4; i++) if (!(a.v.data[i] == b.v.data[i])) { eq = false; break; }\n"
          "#endif\n"
          "    return neq ? !eq : eq;\n"
          "}\n"
          "static inline struct __NxVec_f32x8 nx_simd_f32x8_binop(struct __NxVec_f32x8 a, struct __NxVec_f32x8 b, int op) {\n"
          "    struct __NxVec_f32x8 r;\n"
          "#if !defined(NX_FREESTANDING) && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(_M_X64))\n"
          "    if (nx_cpu_feat(2)) { nx_simd_f32x8_bin_avx2(a.v.data, b.v.data, r.v.data, op); return r; }\n"
          "    nx_simd_f32x4_bin_hw(a.v.data, b.v.data, r.v.data, op);\n"
          "    nx_simd_f32x4_bin_hw(a.v.data + 4, b.v.data + 4, r.v.data + 4, op);\n"
          "#else\n"
          "    for (int i = 0; i < 8; i++) {\n"
          "        if (op == 1) r.v.data[i] = a.v.data[i] + b.v.data[i];\n"
          "        else if (op == 2) r.v.data[i] = a.v.data[i] - b.v.data[i];\n"
          "        else if (op == 3) r.v.data[i] = a.v.data[i] * b.v.data[i];\n"
          "        else r.v.data[i] = a.v.data[i] / b.v.data[i];\n"
          "    }\n"
          "#endif\n"
          "    return r;\n"
          "}\n"
          "static inline struct __NxVec_f32x8 nx_simd_f32x8_neg(struct __NxVec_f32x8 a) {\n"
          "    struct __NxVec_f32x8 r;\n"
          "#if !defined(NX_FREESTANDING) && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(_M_X64))\n"
          "    if (nx_cpu_feat(2)) { nx_simd_f32x8_neg_avx2(a.v.data, r.v.data); return r; }\n"
          "    nx_simd_f32x4_neg_hw(a.v.data, r.v.data);\n"
          "    nx_simd_f32x4_neg_hw(a.v.data + 4, r.v.data + 4);\n"
          "#else\n"
          "    for (int i = 0; i < 8; i++) r.v.data[i] = -a.v.data[i];\n"
          "#endif\n"
          "    return r;\n"
          "}\n"
          "static inline bool nx_simd_f32x8_eq(struct __NxVec_f32x8 a, struct __NxVec_f32x8 b, int neq) {\n"
          "    bool eq = true;\n"
          "#if !defined(NX_FREESTANDING) && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(_M_X64))\n"
          "    if (nx_cpu_feat(2)) eq = nx_simd_f32x8_eq_avx2(a.v.data, b.v.data);\n"
          "    else eq = nx_simd_f32x4_eq_hw(a.v.data, b.v.data) && nx_simd_f32x4_eq_hw(a.v.data + 4, b.v.data + 4);\n"
          "#else\n"
          "    for (int i = 0; i < 8; i++) if (!(a.v.data[i] == b.v.data[i])) { eq = false; break; }\n"
          "#endif\n"
          "    return neq ? !eq : eq;\n"
          "}\n"
          "static inline struct __NxVec_i64x4 nx_simd_i64x4_binop(struct __NxVec_i64x4 a, struct __NxVec_i64x4 b, int op) {\n"
          "    struct __NxVec_i64x4 r;\n"
          "#if !defined(NX_FREESTANDING) && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(_M_X64))\n"
          "    if (nx_cpu_feat(2)) { nx_simd_i64x4_bin_avx2(a.v.data, b.v.data, r.v.data, op); return r; }\n"
          "#endif\n"
          "    for (int i = 0; i < 4; i++) {\n"
          "        if (op == 1) r.v.data[i] = a.v.data[i] + b.v.data[i];\n"
          "        else if (op == 2) r.v.data[i] = a.v.data[i] - b.v.data[i];\n"
          "        else if (op == 3) r.v.data[i] = a.v.data[i] * b.v.data[i];\n"
          "        else if (op == 5) r.v.data[i] = a.v.data[i] & b.v.data[i];\n"
          "        else if (op == 6) r.v.data[i] = a.v.data[i] | b.v.data[i];\n"
          "        else if (op == 7) r.v.data[i] = a.v.data[i] ^ b.v.data[i];\n"
          "        else if (op == 8) r.v.data[i] = (int64_t)((uint64_t)a.v.data[i] << (b.v.data[i] & 63));\n"
          "        else r.v.data[i] = a.v.data[i] >> (b.v.data[i] & 63);\n"
          "    }\n"
          "    return r;\n"
          "}\n"
          "static inline struct __NxVec_i64x4 nx_simd_i64x4_neg(struct __NxVec_i64x4 a) {\n"
          "    struct __NxVec_i64x4 r;\n"
          "    for (int i = 0; i < 4; i++) r.v.data[i] = -a.v.data[i];\n"
          "    return r;\n"
          "}\n"
          "static inline bool nx_simd_i64x4_eq(struct __NxVec_i64x4 a, struct __NxVec_i64x4 b, int neq) {\n"
          "    bool eq = true;\n"
          "#if !defined(NX_FREESTANDING) && (defined(__GNUC__) || defined(__clang__)) && (defined(__x86_64__) || defined(_M_X64))\n"
          "    if (nx_cpu_feat(2)) eq = nx_simd_i64x4_eq_avx2(a.v.data, b.v.data);\n"
          "    else for (int i = 0; i < 4; i++) if (a.v.data[i] != b.v.data[i]) { eq = false; break; }\n"
          "#else\n"
          "    for (int i = 0; i < 4; i++) if (a.v.data[i] != b.v.data[i]) { eq = false; break; }\n"
          "#endif\n"
          "    return neq ? !eq : eq;\n"
          "}\n", out);
}

static void emit_fn_proto(const IrFunc *fn, FILE *out, bool is_decl) {
    char rt[192];
    if (strcmp(fn->name, "main") == 0 && !fn->is_extern) {
        snprintf(rt, sizeof(rt), "int");
    } else {
        c_type_str(fn->ret_type, rt, sizeof(rt));
    }
    fprintf(out, "%s%s %s(", fn->is_extern ? "extern " : "", rt, fn->name);
    if (fn->param_count == 0 && !fn->is_variadic) {
        fputs("void", out);
    } else {
        for (size_t p = 0; p < fn->param_count; p++) {
            char pt[192];
            c_type_str(fn->param_types[p], pt, sizeof(pt));
            if (p > 0) fputs(", ", out);
            if (is_decl) fprintf(out, "%s", pt);
            else fprintf(out, "%s r_%d", pt, fn->param_regs[p]);
        }
        if (fn->is_variadic) {
            fprintf(out, "%s...", fn->param_count ? ", " : "");
        }
    }
    fputc(')', out);
}

int nx_emit_c_stream(const IrModule *im, FILE *out, bool freestanding) {
    bool uses_simd = ir_mod_uses_simd(im);
    fprintf(out, "/* Generated by NEXUS Compiler (nexusc) from NX-IR: %s */\n", im->filename);
    if (freestanding) fprintf(out, "#define NX_FREESTANDING 1\n");
    fprintf(out, "#include <stdint.h>\n#include <stddef.h>\n#include <stdbool.h>\n");
    if (uses_simd) emit_c_simd_runtime(out, freestanding);
    if (!freestanding) {
        fprintf(out, "/* Hosted native C11 ABI target */\n");
        fputs("#ifdef _WIN32\n"
              "extern int _write(int, const void*, unsigned int);\n"
              "extern void _exit(int);\n"
              "#define NX_ERR_WRITE(b, n) (void)_write(2, (b), (unsigned int)(n))\n"
              "#else\n"
              "extern long write(int, const void*, unsigned long);\n"
              "extern void _exit(int);\n"
              "#define NX_ERR_WRITE(b, n) (void)write(2, (b), (unsigned long)(n))\n"
              "#endif\n"
              "static void nx_panic_oob(int line, uint64_t idx, uint64_t len) {\n"
              "    char buf[160]; int p = 0; char tmp[24]; int t = 0; uint64_t v;\n"
              "    const char *s1 = \"[NEXUS PANIC] index out of bounds at line \";\n"
              "    while (*s1) buf[p++] = *s1++;\n"
              "    v = (uint64_t)line; if (!v) tmp[t++] = '0'; while (v) { tmp[t++] = (char)('0' + (v % 10)); v /= 10; }\n"
              "    while (t) buf[p++] = tmp[--t];\n"
              "    const char *s2 = \" (index \"; while (*s2) buf[p++] = *s2++;\n"
              "    v = idx; if (!v) tmp[t++] = '0'; while (v) { tmp[t++] = (char)('0' + (v % 10)); v /= 10; }\n"
              "    while (t) buf[p++] = tmp[--t];\n"
              "    const char *s3 = \" >= len \"; while (*s3) buf[p++] = *s3++;\n"
              "    v = len; if (!v) tmp[t++] = '0'; while (v) { tmp[t++] = (char)('0' + (v % 10)); v /= 10; }\n"
              "    while (t) buf[p++] = tmp[--t];\n"
              "    buf[p++] = ')'; buf[p++] = '\\n';\n"
              "    NX_ERR_WRITE(buf, p); _exit(101);\n"
              "}\n", out);
    }
    fputc('\n', out);

    for (size_t i = 0; i < im->struct_count; i++) {
        fprintf(out, "struct %s;\n", im->structs[i]->name);
    }
    if (im->struct_count > 0) fputc('\n', out);

    NameSet emitted = {0};
    for (size_t i = 0; i < im->struct_count; i++) {
        emit_type_deps(im->structs[i], out, &emitted);
    }
    for (size_t i = 0; i < im->func_count; i++) {
        const IrFunc *fn = &im->funcs[i];
        emit_type_deps(fn->ret_type, out, &emitted);
        for (size_t p = 0; p < fn->param_count; p++) emit_type_deps(fn->param_types[p], out, &emitted);
        for (int r = 0; r < fn->reg_count; r++) emit_type_deps(fn->reg_types[r], out, &emitted);
    }
    ns_free(&emitted);
    fputc('\n', out);
    if (uses_simd) {
        emit_c_simd_vec_helpers(out, freestanding);
        fputc('\n', out);
    }

    for (size_t i = 0; i < im->string_count; i++) {
        fprintf(out, "static const uint8_t nx_str_%zu[] = ", i);
        emit_c_string_lit(out, im->strings[i]);
        fputs(";\n", out);
    }
    if (im->string_count > 0) fputc('\n', out);

    for (size_t i = 0; i < im->global_count; i++) {
        const GlobalSym *g = &im->globals[i];
        char gt[192];
        c_type_str(g->type, gt, sizeof(gt));
        if (g->is_null) fprintf(out, "static %s nx_g_%s = (%s)0;\n", gt, g->name, gt);
        else if (g->type->kind == TY_BOOL) fprintf(out, "static %s nx_g_%s = %s;\n", gt, g->name, g->bv ? "true" : "false");
        else if (ty_is_float(g->type)) fprintf(out, "static %s nx_g_%s = %.17g;\n", gt, g->name, g->fv);
        else if (ty_is_unsigned(g->type)) fprintf(out, "static %s nx_g_%s = %lluULL;\n", gt, g->name, (unsigned long long)(uint64_t)g->iv);
        else if (g->iv == INT64_MIN) fprintf(out, "static %s nx_g_%s = (-9223372036854775807LL - 1LL);\n", gt, g->name);
        else fprintf(out, "static %s nx_g_%s = %lldLL;\n", gt, g->name, (long long)g->iv);
    }
    if (im->global_count > 0) fputc('\n', out);

    for (size_t i = 0; i < im->func_count; i++) {
        const IrFunc *fn = &im->funcs[i];
        if (fn->is_extern && fn->extern_abi && strcmp(fn->extern_abi, "builtin") == 0) continue;
        emit_fn_proto(fn, out, true);
        fputs(";\n", out);
    }
    fputc('\n', out);

    for (size_t i = 0; i < im->func_count; i++) {
        const IrFunc *fn = &im->funcs[i];
        if (fn->is_extern || fn->block_count == 0) continue;

        emit_fn_proto(fn, out, false);
        fputs(" {\n", out);

        bool *is_param = fn->reg_count ? (bool *)nx_alloc((size_t)fn->reg_count * sizeof(bool)) : NULL;
        bool *is_def   = fn->reg_count ? (bool *)nx_alloc((size_t)fn->reg_count * sizeof(bool)) : NULL;
        for (size_t p = 0; p < fn->param_count; p++) {
            if (fn->param_regs[p] >= 0) is_param[fn->param_regs[p]] = true;
        }
        for (size_t bi = 0; bi < fn->block_count; bi++) {
            const IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (in->dead || in->dst < 0) continue;
                is_def[in->dst] = true;
                if (in->op == IR_ALLOCA) {
                    char ct[192];
                    c_type_str(in->type, ct, sizeof(ct));
                    fprintf(out, "    %s s_%d;\n", ct, in->dst);
                }
            }
        }
        for (int r = 0; r < fn->reg_count; r++) {
            if (!is_def[r] || is_param[r]) continue;
            if (!fn->reg_types[r] || fn->reg_types[r]->kind == TY_VOID) continue;
            char ct[192];
            c_type_str(fn->reg_types[r], ct, sizeof(ct));
            fprintf(out, "    %s r_%d;\n", ct, r);
        }
        free(is_param);
        free(is_def);

        for (size_t bi = 0; bi < fn->block_count; bi++) {
            const IrBlock *blk = &fn->blocks[bi];
            if (blk->dead) continue;
            fprintf(out, "bb%d: ;\n", blk->id);
            for (size_t ii = 0; ii < blk->count; ii++) {
                const IrInst *in = &blk->insts[ii];
                if (in->dead) continue;
                char ct[192];
                switch (in->op) {
                    case IR_CONST_INT:
                        c_type_str(in->type, ct, sizeof(ct));
                        if (ty_is_unsigned(in->type)) {
                            fprintf(out, "    r_%d = (%s)%lluULL;\n", in->dst, ct, (unsigned long long)(uint64_t)in->imm_int);
                        } else if (in->imm_int == INT64_MIN) {
                            fprintf(out, "    r_%d = (%s)(-9223372036854775807LL - 1LL);\n", in->dst, ct);
                        } else {
                            fprintf(out, "    r_%d = (%s)%lldLL;\n", in->dst, ct, (long long)in->imm_int);
                        }
                        break;
                    case IR_CONST_FLOAT:
                        c_type_str(in->type, ct, sizeof(ct));
                        fprintf(out, "    r_%d = (%s)%.17g;\n", in->dst, ct, in->imm_float);
                        break;
                    case IR_CONST_BOOL:
                        fprintf(out, "    r_%d = %s;\n", in->dst, in->imm_bool ? "true" : "false");
                        break;
                    case IR_CONST_NULL:
                        c_type_str(in->type, ct, sizeof(ct));
                        fprintf(out, "    r_%d = (%s)0;\n", in->dst, ct);
                        break;
                    case IR_CONST_STR:
                        fprintf(out, "    r_%d = (uint8_t*)nx_str_%lld;\n", in->dst, (long long)in->imm_int);
                        break;
                    case IR_FN_ADDR:
                        c_type_str(in->type, ct, sizeof(ct));
                        fprintf(out, "    r_%d = (%s)&%s;\n", in->dst, ct, in->callee);
                        break;
                    case IR_GLOBAL_ADDR:
                        fprintf(out, "    r_%d = &nx_g_%s;\n", in->dst, in->callee);
                        break;
                    case IR_ALLOCA:
                        fprintf(out, "    r_%d = &s_%d;\n", in->dst, in->dst);
                        break;
                    case IR_LOAD:
                        fprintf(out, "    r_%d = *r_%d;\n", in->dst, in->src1);
                        break;
                    case IR_STORE:
                        fprintf(out, "    *r_%d = r_%d;\n", in->src1, in->src2);
                        break;
                    case IR_ZERO:
                        c_type_str(in->type, ct, sizeof(ct));
                        fprintf(out, "    *r_%d = (%s){0};\n", in->dst >= 0 ? in->dst : in->src1, ct);
                        break;
                    case IR_FIELD_PTR: {
                        const Type *base_ty = fn->reg_types[in->src1]->inner;
                        if (base_ty->kind == TY_STRUCT) {
                            fprintf(out, "    r_%d = &((r_%d)->%s);\n",
                                    in->dst, in->src1, base_ty->fields[in->imm_int].name);
                        } else {
                            fprintf(out, "    r_%d = &((r_%d)->%s);\n",
                                    in->dst, in->src1, in->imm_int == 0 ? "ptr" : "len");
                        }
                        break;
                    }
                    case IR_INDEX_PTR: {
                        const Type *base_ty = fn->reg_types[in->src1]->inner;
                        if (base_ty->kind == TY_ARRAY) {
                            fprintf(out, "    r_%d = &((r_%d)->data[r_%d]);\n", in->dst, in->src1, in->src2);
                        } else {
                            fprintf(out, "    r_%d = ((r_%d) + (r_%d));\n", in->dst, in->src1, in->src2);
                        }
                        break;
                    }
                    case IR_BOUNDS_CHECK:
                        if (freestanding) {
                            fprintf(out, "    if ((uint64_t)(r_%d) >= (uint64_t)(r_%d)) { __builtin_trap(); }\n",
                                    in->src1, in->src2);
                        } else {
                            fprintf(out, "    if ((uint64_t)(r_%d) >= (uint64_t)(r_%d)) nx_panic_oob(%lld, (uint64_t)(r_%d), (uint64_t)(r_%d));\n",
                                    in->src1, in->src2, (long long)in->imm_int, in->src1, in->src2);
                        }
                        break;
                    case IR_NEG:
                        if (in->type && in->type->is_simd) {
                            fprintf(out, "    r_%d = nx_simd_%s_neg(r_%d);\n",
                                    in->dst, in->type->name + 8, in->src1);
                        } else {
                            fprintf(out, "    r_%d = -r_%d;\n", in->dst, in->src1);
                        }
                        break;
                    case IR_NOT:
                        fprintf(out, "    r_%d = !r_%d;\n", in->dst, in->src1);
                        break;
                    case IR_COPY:
                        fprintf(out, "    r_%d = r_%d;\n", in->dst, in->src1);
                        break;
                    case IR_CAST: {
                        const Type *st = fn->reg_types[in->src1];
                        c_type_str(in->type, ct, sizeof(ct));
                        if (st->kind == TY_PTR || st->kind == TY_FN ||
                            in->type->kind == TY_PTR || in->type->kind == TY_FN) {
                            fprintf(out, "    r_%d = (%s)(uintptr_t)(r_%d);\n", in->dst, ct, in->src1);
                        } else {
                            fprintf(out, "    r_%d = (%s)(r_%d);\n", in->dst, ct, in->src1);
                        }
                        break;
                    }
                    case IR_CALL:
                        if (strcmp(in->callee, "__nx_cpu_feat") == 0) {
                            fprintf(out, "    ");
                            if (in->dst >= 0) fprintf(out, "r_%d = ", in->dst);
                            fprintf(out, "nx_cpu_feat(r_%d);\n", in->arg_count > 0 ? in->call_args[0] : 0);
                            break;
                        }
                        fprintf(out, "    ");
                        if (in->dst >= 0) fprintf(out, "r_%d = ", in->dst);
                        fprintf(out, "%s(", in->callee);
                        for (size_t a = 0; a < in->arg_count; a++) {
                            if (a > 0) fputs(", ", out);
                            fprintf(out, "r_%d", in->call_args[a]);
                        }
                        fputs(");\n", out);
                        break;
                    case IR_CALL_INDIRECT:
                        fprintf(out, "    ");
                        if (in->dst >= 0) fprintf(out, "r_%d = ", in->dst);
                        fprintf(out, "(r_%d)(", in->src1);
                        for (size_t a = 0; a < in->arg_count; a++) {
                            if (a > 0) fputs(", ", out);
                            fprintf(out, "r_%d", in->call_args[a]);
                        }
                        fputs(");\n", out);
                        break;
                    case IR_BR:
                        fprintf(out, "    goto bb%d;\n", in->true_bb);
                        break;
                    case IR_CONDBR:
                        fprintf(out, "    if (r_%d) goto bb%d; else goto bb%d;\n",
                                in->src1, in->true_bb, in->false_bb);
                        break;
                    case IR_RET:
                        if (in->src1 >= 0) {
                            fprintf(out, "    return r_%d;\n", in->src1);
                        } else if (fn->ret_type->kind == TY_VOID) {
                            fprintf(out, "    return;\n");
                        } else {
                            c_type_str(fn->ret_type, ct, sizeof(ct));
                            fprintf(out, "    { %s _z = {0}; return _z; }\n", ct);
                        }
                        break;
                    default: {
                        const Type *op_ty = (in->src1 >= 0) ? fn->reg_types[in->src1] : NULL;
                        if (op_ty && op_ty->is_simd) {
                            if (in->op == IR_EQ || in->op == IR_NEQ) {
                                fprintf(out, "    r_%d = nx_simd_%s_eq(r_%d, r_%d, %d);\n",
                                        in->dst, op_ty->name + 8, in->src1, in->src2, (in->op == IR_NEQ) ? 1 : 0);
                            } else {
                                fprintf(out, "    r_%d = nx_simd_%s_binop(r_%d, r_%d, %d);\n",
                                        in->dst, op_ty->name + 8, in->src1, in->src2, c_simd_op_id(in->op));
                            }
                        } else {
                            fprintf(out, "    r_%d = (r_%d %s r_%d);\n",
                                    in->dst, in->src1, c_binop_sym(in->op), in->src2);
                        }
                        break;
                    }
                }
            }
        }
        fputs("}\n\n", out);
    }

    return 0;
}

int nx_emit_c_file(const IrModule *im, const char *out_path, bool freestanding) {
    FILE *f = fopen(out_path, "wb");
    if (!f) { perror(out_path); return 1; }
    int rc = nx_emit_c_stream(im, f, freestanding);
    if (fclose(f) != 0) rc = 1;
    return rc;
}

int nx_build_exe_ex(const IrModule *im, const char *out_path, bool freestanding,
                    NxBuildMode mode, bool lto, bool no_cache, bool *out_cache_hit) {
    if (out_cache_hit) *out_cache_hit = false;

    nx_mkdir_local("build");
    nx_mkdir_local("build/.nx_tmp");
    nx_mkdir_local("build/.nx_cache");

    static unsigned long s_seq = 0;
    char c_path[512];
    snprintf(c_path, sizeof(c_path), "build/.nx_tmp/nx_%lu_%lu.c", nx_getpid(), ++s_seq);
    if (nx_emit_c_file(im, c_path, freestanding) != 0) return 1;

    const char *opt = "-O3";
    const char *ld_extra = "";
    switch (mode) {
        case NX_MODE_SIZE:
            opt = "-Os -s -ffunction-sections -fdata-sections";
            ld_extra = freestanding ? "" : " -Wl,--gc-sections";
            break;
        case NX_MODE_LOWPOWER:
            opt = "-Os -s -fno-unroll-loops -ffunction-sections -fdata-sections";
            ld_extra = freestanding ? "" : " -Wl,--gc-sections";
            break;
        case NX_MODE_DEBUG:
            opt = "-g -O0";
            ld_extra = "";
            break;
        case NX_MODE_PERF:
        default:
            opt = lto ? "-O3 -flto" : "-O3";
            ld_extra = "";
            break;
    }

    NameSet libs = {0};
    if (!freestanding) {
        for (size_t i = 0; i < im->func_count; i++) {
            const IrFunc *fn = &im->funcs[i];
            if (fn->is_extern && fn->extern_abi &&
                strcmp(fn->extern_abi, "C") != 0 &&
                strcmp(fn->extern_abi, "builtin") != 0) {
                ns_add(&libs, fn->extern_abi);
            }
        }
    }

    char cache_path[512] = {0};
    if (!no_cache) {
        FILE *cf = fopen(c_path, "rb");
        if (cf) {
            uint64_t h = 14695981039346656037ULL;
            const char *sig = "nexusc-cache-v10.1";
            h = fnv1a_bytes(sig, strlen(sig), h);
            h = fnv1a_bytes(opt, strlen(opt), h);
            h = fnv1a_bytes(ld_extra, strlen(ld_extra), h);
            uint8_t fbyte = freestanding ? 1 : 0;
            h = fnv1a_bytes(&fbyte, 1, h);
            for (size_t i = 0; i < libs.count; i++) {
                h = fnv1a_bytes(libs.names[i], strlen(libs.names[i]) + 1, h);
            }
            uint8_t buf[8192];
            size_t n;
            while ((n = fread(buf, 1, sizeof(buf), cf)) > 0) {
                h = fnv1a_bytes(buf, n, h);
            }
            fclose(cf);
            snprintf(cache_path, sizeof(cache_path), "build/.nx_cache/%016llx%s",
                     (unsigned long long)h, freestanding ? ".o" : ".bin");
            FILE *probe = fopen(cache_path, "rb");
            if (probe) {
                fclose(probe);
                if (copy_binary_file(cache_path, out_path)) {
                    remove(c_path);
                    ns_free(&libs);
                    if (out_cache_hit) *out_cache_hit = true;
                    return 0;
                }
            }
        }
    }

    char cmd[4096];
    if (freestanding) {
        snprintf(cmd, sizeof(cmd),
                 "gcc %s -std=c11 -ffreestanding -nostdlib -fno-builtin -Wno-unused-but-set-variable -c \"%s\" -o \"%s\"",
                 opt, c_path, out_path);
    } else {
        size_t pos = (size_t)snprintf(cmd, sizeof(cmd),
            "gcc %s -std=c11 -fno-builtin -Wno-unused-but-set-variable \"%s\" -o \"%s\"%s -lm",
            opt, c_path, out_path, ld_extra);
        for (size_t i = 0; i < libs.count && pos + 64 < sizeof(cmd); i++) {
            pos += (size_t)snprintf(cmd + pos, sizeof(cmd) - pos, " -l%s", libs.names[i]);
        }
    }
    ns_free(&libs);

    int rc = system(cmd);
    if (rc == 0) {
        if (!no_cache && cache_path[0]) {
            (void)copy_binary_file(out_path, cache_path);
        }
        remove(c_path);
    } else {
        fprintf(stderr, "nexusc: backend compilation failed (kept %s)\n", c_path);
    }
    return rc;
}

int nx_build_exe(const IrModule *im, const char *out_path, bool freestanding, bool debug_info) {
    return nx_build_exe_ex(im, out_path, freestanding, debug_info ? NX_MODE_DEBUG : NX_MODE_PERF, false, false, NULL);
}