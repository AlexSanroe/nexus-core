#include "ast.h"

#ifdef _WIN32
  #define WIN32_LEAN_AND_MEAN
  #include <windows.h>
#endif

typedef struct {
    char **items;
    size_t count;
    size_t cap;
} PathSet;

static void norm_slashes(char *s) {
    for (size_t i = 0; s[i]; i++) {
#ifdef _WIN32
        if (s[i] == '/') s[i] = '\\';
#else
        if (s[i] == '\\') s[i] = '/';
#endif
    }
}

static bool path_exists(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static void canonicalize_path(const char *in, char *out, size_t out_sz) {
#ifdef _WIN32
    DWORD n = GetFullPathNameA(in, (DWORD)out_sz, out, NULL);
    if (n == 0 || n >= out_sz) snprintf(out, out_sz, "%s", in);
    for (size_t i = 0; out[i]; i++) out[i] = (char)tolower((unsigned char)out[i]);
#else
    snprintf(out, out_sz, "%s", in);
#endif
    norm_slashes(out);
}

static bool ps_has(const PathSet *ps, const char *p) {
    for (size_t i = 0; i < ps->count; i++) if (strcmp(ps->items[i], p) == 0) return true;
    return false;
}

static void ps_add(PathSet *ps, const char *p) {
    if (ps->count == ps->cap) {
        ps->cap = ps->cap ? ps->cap * 2 : 16;
        ps->items = (char **)nx_realloc(ps->items, ps->cap * sizeof(char *));
    }
    ps->items[ps->count++] = nx_strdup(p);
}

static void ps_free(PathSet *ps) {
    for (size_t i = 0; i < ps->count; i++) free(ps->items[i]);
    free(ps->items);
}

static void dir_of(const char *path, char *out, size_t out_sz) {
    snprintf(out, out_sz, "%s", path);
    norm_slashes(out);
    char *s1 = strrchr(out, '\\');
    char *s2 = strrchr(out, '/');
    char *s = (s1 && s2) ? (s1 > s2 ? s1 : s2) : (s1 ? s1 : s2);
    if (s) *s = '\0';
    else snprintf(out, out_sz, ".");
}

static void get_exe_dir(char *out, size_t out_sz) {
#ifdef _WIN32
    char exe[512] = {0};
    GetModuleFileNameA(NULL, exe, (DWORD)sizeof(exe));
    dir_of(exe, out, out_sz);
#else
    snprintf(out, out_sz, ".");
#endif
}

static bool resolve_import_path(const char *cur_file, const char *spec, char *out, size_t out_sz) {
    char cand[1024];

    /* 1. Direct path */
    snprintf(cand, sizeof(cand), "%.900s", spec);
    norm_slashes(cand);
    if (path_exists(cand)) { snprintf(out, out_sz, "%s", cand); return true; }
    snprintf(cand, sizeof(cand), "%.900s.nx", spec);
    norm_slashes(cand);
    if (path_exists(cand)) { snprintf(out, out_sz, "%s", cand); return true; }

    /* 2. Relative to importing file */
    char cur_dir[512];
    dir_of(cur_file, cur_dir, sizeof(cur_dir));
    snprintf(cand, sizeof(cand), "%.450s\\%.400s", cur_dir, spec);
    norm_slashes(cand);
    if (path_exists(cand)) { snprintf(out, out_sz, "%s", cand); return true; }
    snprintf(cand, sizeof(cand), "%.450s\\%.400s.nx", cur_dir, spec);
    norm_slashes(cand);
    if (path_exists(cand)) { snprintf(out, out_sz, "%s", cand); return true; }

    /* 3. Standard library: std/<name> -> ./std/, <exe>/../std/, <exe>/../core_std/ */
    if (strncmp(spec, "std/", 4) == 0 || strncmp(spec, "std\\", 4) == 0) {
        const char *sub = spec + 4;
        char exe_dir[512];
        get_exe_dir(exe_dir, sizeof(exe_dir));

        const char *roots[3] = { ".", exe_dir, exe_dir };
        const char *folders[3] = { "std", "..\\std", "..\\core_std" };
        for (int i = 0; i < 3; i++) {
            snprintf(cand, sizeof(cand), "%.400s\\%s\\%.300s", roots[i], folders[i], sub);
            norm_slashes(cand);
            if (path_exists(cand)) { snprintf(out, out_sz, "%s", cand); return true; }

            snprintf(cand, sizeof(cand), "%.400s\\%s\\%.300s.nx", roots[i], folders[i], sub);
            norm_slashes(cand);
            if (path_exists(cand)) { snprintf(out, out_sz, "%s", cand); return true; }
        }
    }
    return false;
}

typedef struct {
    char *path;
    TokenList tokens;
} LoadedFile;

static void load_files_topo(const char *path, PathSet *seen,
                            LoadedFile **files, size_t *file_cnt, size_t *file_cap) {
    char canon[1024];
    canonicalize_path(path, canon, sizeof(canon));
    if (ps_has(seen, canon)) return;
    ps_add(seen, canon);

    char *src = nx_read_file(path);
    TokenList toks = nx_lex(path, src);

    int depth = 0;
    for (size_t i = 0; i < toks.count; i++) {
        TokKind k = toks.items[i].kind;
        if (k == TOK_LBRACE) depth++;
        else if (k == TOK_RBRACE && depth > 0) depth--;
        else if (depth == 0 && k == TOK_IMPORT && i + 1 < toks.count && toks.items[i + 1].kind == TOK_STR) {
            char resolved[1024];
            if (!resolve_import_path(path, toks.items[i + 1].lexeme, resolved, sizeof(resolved))) {
                nx_fatal(path, toks.items[i].span, "cannot resolve import '%s'", toks.items[i + 1].lexeme);
            }
            load_files_topo(resolved, seen, files, file_cnt, file_cap);
            i++;
        }
    }

    if (*file_cnt == *file_cap) {
        *file_cap = *file_cap ? (*file_cap) * 2 : 16;
        *files = (LoadedFile *)nx_realloc(*files, (*file_cap) * sizeof(LoadedFile));
    }
    (*files)[(*file_cnt)++] = (LoadedFile){ nx_strdup(path), toks };
}

static bool toklist_uses_ident_in(const TokenList *tl, const char *const *names, size_t nnames) {
    for (size_t i = 0; i < tl->count; i++) {
        if (tl->items[i].kind != TOK_IDENT || !tl->items[i].lexeme) continue;
        for (size_t k = 0; k < nnames; k++) {
            if (strcmp(tl->items[i].lexeme, names[k]) == 0) return true;
        }
    }
    return false;
}

static bool toklist_uses_str(const TokenList *tl) {
    static const char *const STR_SYMS[] = { "str" };
    return toklist_uses_ident_in(tl, STR_SYMS, 1);
}

static bool toklist_uses_simd(const TokenList *tl) {
    static const char *const SIMD_SYMS[] = {
        "f32x4", "f32x8", "i64x4",
        "cpu_has_sse2", "cpu_has_avx", "cpu_has_avx2", "cpu_has_fma", "cpu_has_neon",
        "simd_dot_f32", "simd_saxpy_f32", "simd_sum_i64"
    };
    if (toklist_uses_ident_in(tl, SIMD_SYMS, sizeof(SIMD_SYMS) / sizeof(SIMD_SYMS[0]))) return true;
    for (size_t i = 0; i < tl->count; i++) {
        if (tl->items[i].kind != TOK_IDENT || !tl->items[i].lexeme) continue;
        const char *lx = tl->items[i].lexeme;
        if (strncmp(lx, "f32x4__", 7) == 0 || strncmp(lx, "f32x8__", 7) == 0 ||
            strncmp(lx, "i64x4__", 7) == 0) {
            return true;
        }
    }
    return false;
}

static void append_parsed_module(const char *path, Module mod, Module *merged) {
    for (size_t i = 0; i < mod.count; i++) {
        Decl *d = mod.decls[i];
        if (d->kind == DECL_IMPORT) continue;
        d->file = nx_strdup(path);
        if (d->kind == DECL_FN) d->fn.file = d->file;
        else if (d->kind == DECL_IMPL) {
            for (size_t m = 0; m < d->method_count; m++) d->methods[m].file = d->file;
        } else if (d->kind == DECL_EXTERN) {
            for (size_t e = 0; e < d->extern_count; e++) d->extern_fns[e].file = d->file;
        }
        merged->decls = (Decl **)nx_realloc(merged->decls, (merged->count + 1) * sizeof(Decl *));
        merged->decls[merged->count++] = d;
    }
    free(mod.decls);
}

static void prepend_implicit_stdlib(const char *entry_path, const char *mod_name,
                                    PathSet *seen, MacroTable *mt, Module *merged) {
    char rt_path[1024];
    if (!resolve_import_path(entry_path, mod_name, rt_path, sizeof(rt_path))) return;
    LoadedFile *rt_files = NULL;
    size_t rt_cnt = 0, rt_cap = 0;
    load_files_topo(rt_path, seen, &rt_files, &rt_cnt, &rt_cap);
    for (size_t ri = 0; ri < rt_cnt; ri++) {
        TokenList rt_st = nx_macro_collect_and_strip(mt, rt_files[ri].path, rt_files[ri].tokens);
        for (size_t ti = 0; ti < rt_files[ri].tokens.count; ti++) free(rt_files[ri].tokens.items[ti].lexeme);
        free(rt_files[ri].tokens.items);
        TokenList rt_ex = nx_macro_expand(mt, rt_files[ri].path, rt_st);
        for (size_t ti = 0; ti < rt_st.count; ti++) free(rt_st.items[ti].lexeme);
        free(rt_st.items);
        Module mod = nx_parse(rt_files[ri].path, rt_ex);
        for (size_t ti = 0; ti < rt_ex.count; ti++) free(rt_ex.items[ti].lexeme);
        free(rt_ex.items);
        append_parsed_module(rt_files[ri].path, mod, merged);
        free(rt_files[ri].path);
    }
    free(rt_files);
}

Module nx_load_module(const char *entry_path) {
    Module merged = { .filename = entry_path, .decls = NULL, .count = 0 };
    PathSet seen = {0};
    LoadedFile *files = NULL;
    size_t file_cnt = 0, file_cap = 0;
    load_files_topo(entry_path, &seen, &files, &file_cnt, &file_cap);

    MacroTable *mt = nx_macro_table_new();
    TokenList *stripped = file_cnt ? (TokenList *)nx_alloc(file_cnt * sizeof(TokenList)) : NULL;
    for (size_t fi = 0; fi < file_cnt; fi++) {
        stripped[fi] = nx_macro_collect_and_strip(mt, files[fi].path, files[fi].tokens);
        for (size_t ti = 0; ti < files[fi].tokens.count; ti++) free(files[fi].tokens.items[ti].lexeme);
        free(files[fi].tokens.items);
    }

    TokenList *expanded_all = file_cnt ? (TokenList *)nx_alloc(file_cnt * sizeof(TokenList)) : NULL;
    bool needs_str_rt = false;
    bool needs_simd = false;
    for (size_t fi = 0; fi < file_cnt; fi++) {
        expanded_all[fi] = nx_macro_expand(mt, files[fi].path, stripped[fi]);
        for (size_t ti = 0; ti < stripped[fi].count; ti++) free(stripped[fi].items[ti].lexeme);
        free(stripped[fi].items);
        if (!needs_str_rt && toklist_uses_str(&expanded_all[fi])) needs_str_rt = true;
        if (!needs_simd && toklist_uses_simd(&expanded_all[fi])) needs_simd = true;
    }
    free(stripped);

    if (needs_str_rt) {
        prepend_implicit_stdlib(entry_path, "std/str_rt", &seen, mt, &merged);
    }
    if (needs_simd) {
        prepend_implicit_stdlib(entry_path, "std/simd", &seen, mt, &merged);
    }
    ps_free(&seen);

    for (size_t fi = 0; fi < file_cnt; fi++) {
        Module mod = nx_parse(files[fi].path, expanded_all[fi]);
        for (size_t ti = 0; ti < expanded_all[fi].count; ti++) free(expanded_all[fi].items[ti].lexeme);
        free(expanded_all[fi].items);
        append_parsed_module(files[fi].path, mod, &merged);
        free(files[fi].path);
    }

    free(expanded_all);
    free(files);
    nx_macro_table_free(mt);
    return merged;
}