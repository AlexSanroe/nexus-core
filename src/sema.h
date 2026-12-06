#ifndef NEXUS_SEMA_H
#define NEXUS_SEMA_H

#include "ast.h"

typedef enum {
    TY_VOID,
    TY_BOOL,
    TY_I8, TY_I16, TY_I32, TY_I64, TY_ISIZE,
    TY_U8, TY_U16, TY_U32, TY_U64, TY_USIZE,
    TY_F32, TY_F64,
    TY_PTR,
    TY_SLICE,
    TY_ARRAY,
    TY_STRUCT,
    TY_FN,
    TY_NULL
} TyKind;

typedef struct {
    char *name;
    Type *type;
    size_t offset;
} StructField;

struct Type {
    TyKind kind;
    size_t size;
    size_t align;
    char *name;          /* For TY_STRUCT */
    Type *inner;         /* For TY_PTR, TY_SLICE, TY_ARRAY, TY_FN, closure ret */
    int64_t array_len;   /* For TY_ARRAY */
    Type **param_types;  /* For TY_FN and closure TY_STRUCT */
    size_t param_count;  /* For TY_FN and closure TY_STRUCT */
    StructField *fields; /* For TY_STRUCT */
    size_t field_count;
    int layout_state;    /* 0 = pending, 1 = visiting, 2 = done */
    bool is_closure;     /* true when TY_STRUCT represents Fn(Args) -> Ret */
    bool is_dyn;         /* true when TY_STRUCT represents dyn Trait fat pointer */
    bool is_future;      /* true when TY_STRUCT represents Future<T> state-machine handle */
    bool is_str;         /* true when TY_STRUCT represents unified managed __NxStr */
    bool is_simd;        /* true when TY_STRUCT represents native SIMD vector (f32x4/f32x8/i64x4) */
    uint8_t simd_lanes;  /* lane count (4 or 8) when is_simd is true */
    bool is_ref;         /* true for safe &T / &mut T or &dyn / &mut dyn references */
    bool is_mut_ref;     /* true for &mut T or &mut dyn Trait */
    char *dyn_trait;     /* trait name when is_dyn */
    bool has_drop;       /* true if Struct__drop exists */
    bool is_owned;       /* true if move-only / requires RAII drop */
    Decl *struct_decl;   /* Back-pointer to AST decl */
};

typedef struct {
    char *name;
    Type **param_types;
    size_t param_count;
    Type *ret_type;
    Type *async_inner_ret;
    bool is_variadic;
    bool is_extern;
    bool is_synth;
    bool is_const;
    bool is_async;
    bool checked;
    const char *extern_abi;
    FnDecl *decl;
} FnSym;

typedef struct {
    char *name;
    Type *type;
    bool is_mut;
    int64_t iv;
    double fv;
    bool bv;
    bool is_null;
} GlobalSym;

typedef struct {
    const char *filename;
    Type **structs;
    size_t struct_count;
    FnSym *fns;
    size_t fn_count;
    GlobalSym *globals;
    size_t global_count;
} SemaResult;

bool ty_is_signed(const Type *t);
bool ty_is_unsigned(const Type *t);
bool ty_is_int(const Type *t);
bool ty_is_float(const Type *t);
bool ty_is_num(const Type *t);
bool ty_equal(const Type *a, const Type *b);
void ty_format(const Type *t, char *buf, size_t sz);

Type *ty_void(void);
Type *ty_bool(void);
Type *ty_u8(void);
Type *ty_u64(void);
Type *ty_usize(void);
Type *ty_ptr_of(Type *inner);
Type *ty_fn_of(Type **params, size_t count, Type *ret);

SemaResult nx_sema_check(Module *mod);
void nx_dump_sema(const SemaResult *sr);

#endif
