#ifndef NEXUS_AST_H
#define NEXUS_AST_H

#include "common.h"

typedef struct Type Type;
typedef struct FnDecl FnDecl;

typedef enum {
    TOK_EOF = 0,
    TOK_NEWLINE,
    TOK_IDENT,
    TOK_INT,
    TOK_FLOAT,
    TOK_STR,

    /* Keywords */
    TOK_FN, TOK_LET, TOK_MUT, TOK_STRUCT, TOK_EXTERN,
    TOK_IF, TOK_ELSE, TOK_WHILE, TOK_FOR, TOK_IN,
    TOK_RETURN, TOK_BREAK, TOK_CONTINUE,
    TOK_TRUE, TOK_FALSE, TOK_NULL,
    TOK_UNSAFE, TOK_DEFER, TOK_AS, TOK_IMPORT, TOK_SIZEOF, TOK_CONST, TOK_IMPL, TOK_ENUM, TOK_MATCH, TOK_TRAIT, TOK_TRY, TOK_DYN, TOK_COMPTIME, TOK_ASYNC, TOK_AWAIT, TOK_MACRO,

    /* Punctuation */
    TOK_LPAREN, TOK_RPAREN, TOK_LBRACE, TOK_RBRACE,
    TOK_LBRACKET, TOK_RBRACKET,
    TOK_COMMA, TOK_COLON, TOK_COLONCOLON, TOK_SEMI, TOK_DOT, TOK_DOTDOT, TOK_ELLIPSIS, TOK_ARROW, TOK_FATARROW,
    TOK_QUESTION, TOK_DOLLAR,

    /* Operators */
    TOK_PLUS, TOK_MINUS, TOK_STAR, TOK_SLASH, TOK_PERCENT,
    TOK_ASSIGN, TOK_PLUSEQ, TOK_MINUSEQ, TOK_STAREQ, TOK_SLASHEQ,
    TOK_PERCENTEQ, TOK_AMPEQ, TOK_PIPEEQ, TOK_CARETEQ, TOK_SHLEQ, TOK_SHREQ,
    TOK_EQ, TOK_NEQ, TOK_LT, TOK_LTE, TOK_GT, TOK_GTE,
    TOK_AND, TOK_OR, TOK_BANG,
    TOK_AMP, TOK_PIPE, TOK_CARET, TOK_TILDE, TOK_SHL, TOK_SHR
} TokKind;

typedef struct {
    TokKind kind;
    char *lexeme;
    int64_t int_val;
    double float_val;
    Span span;
} Token;

typedef struct {
    Token *items;
    size_t count;
    size_t cap;
} TokenList;

/* Syntactic Types */
typedef enum {
    TYPE_NAMED,
    TYPE_PTR,
    TYPE_REF,
    TYPE_SLICE,
    TYPE_ARRAY,
    TYPE_FN,
    TYPE_CLOSURE,
    TYPE_DYN,
    TYPE_FUTURE
} TypeKind;

typedef struct TypeNode TypeNode;
typedef struct Expr Expr;
typedef struct Stmt Stmt;
struct TypeNode {
    TypeKind kind;
    Span span;
    char *name;
    TypeNode *inner;
    Expr *len_expr;
    int64_t array_len;
    bool is_mut;
    TypeNode **param_types;
    size_t param_count;
    TypeNode **type_args;
    size_t type_arg_count;
};

typedef struct {
    char *name;
    TypeNode *type;
    Span span;
    Type *resolved_type;
} FieldDecl;

typedef struct {
    char *name;
    Type *type;
    bool is_mut;
    char *move_guard_var;
} CaptureVar;

typedef struct {
    char *trait_name;
    TypeNode *concrete_type;
    Span span;
} GenericBoundCheck;

/* Expressions */
typedef enum {
    EXPR_INT,
    EXPR_FLOAT,
    EXPR_STR,
    EXPR_BOOL,
    EXPR_NULL,
    EXPR_IDENT,
    EXPR_UNARY,
    EXPR_BINARY,
    EXPR_CAST,
    EXPR_CALL,
    EXPR_FIELD,
    EXPR_INDEX,
    EXPR_SLICE,
    EXPR_STRUCT_LIT,
    EXPR_ARRAY_LIT,
    EXPR_SIZEOF,
    EXPR_IF,
    EXPR_MATCH,
    EXPR_TRY,
    EXPR_LAMBDA,
    EXPR_FN_TO_CLOSURE,
    EXPR_COMPTIME,
    EXPR_AWAIT
} ExprKind;

typedef struct {
    char *name;
    Expr *value;
} FieldInit;

typedef struct {
    Expr *pattern;
    Expr *value;
} ExprMatchArm;

struct Expr {
    ExprKind kind;
    Span span;
    int64_t int_val;
    double float_val;
    bool bool_val;
    char *str_val;
    TokKind op;
    Expr *lhs;
    Expr *rhs;
    Expr *end_expr;
    Stmt *comptime_body;
    ExprMatchArm *match_arms;
    size_t match_arm_count;
    Type *try_ret_type;
    TypeNode *cast_type;
    Expr **args;
    size_t arg_count;
    FieldInit *inits;
    size_t init_count;
    TypeNode **type_args;
    size_t type_arg_count;
    char *member_name;
    FnDecl *lambda_fn;
    CaptureVar *captures;
    size_t capture_count;
    Type *closure_env_type;
    char *lambda_callee;
    char *move_guard_var;
    bool borrow_is_ref;
    bool borrow_is_mut;
    int borrow_depth;
    char *borrow_root;
    Type *type;
};

/* Statements */
typedef enum {
    STMT_BLOCK,
    STMT_LET,
    STMT_ASSIGN,
    STMT_IF,
    STMT_WHILE,
    STMT_FOR_RANGE,
    STMT_MATCH,
    STMT_RETURN,
    STMT_BREAK,
    STMT_CONTINUE,
    STMT_DEFER,
    STMT_UNSAFE,
    STMT_EXPR
} StmtKind;

typedef struct {
    Expr *pattern;
    Stmt *body;
} MatchArm;

struct Stmt {
    StmtKind kind;
    Span span;
    char *name;
    bool is_mut;
    TypeNode *type_ann;
    TokKind op;
    Expr *target;
    Expr *expr;
    Stmt *then_branch;
    Stmt *else_branch;
    Stmt *body;
    Stmt **stmts;
    size_t stmt_count;
    MatchArm *arms;
    size_t arm_count;
    char *reinit_guard_var;
    char *drop_old_fn;
    Type *resolved_type;
};

/* Top-Level Declarations */
typedef enum {
    DECL_IMPORT,
    DECL_STRUCT,
    DECL_FN,
    DECL_EXTERN,
    DECL_CONST,
    DECL_IMPL,
    DECL_ENUM,
    DECL_GLOBAL,
    DECL_TRAIT
} DeclKind;

struct FnDecl {
    char *name;
    FieldDecl *params;
    size_t param_count;
    bool is_variadic;
    TypeNode *ret_type;
    Stmt *body;
    Span span;
    const char *file;
    char **type_params;
    char **type_bounds;
    size_t type_param_count;
    Type *resolved_ret;
    bool is_const;
    bool is_async;
    bool lambda_expr_body;
    CaptureVar *captures;
    size_t capture_count;
    Type *closure_env_type;
};

typedef struct {
    char *name;
    bool has_value;
    int64_t value;
    TypeNode *payload_type;
    Span span;
} EnumVariant;

typedef struct {
    DeclKind kind;
    Span span;
    char *name;
    char *trait_name;
    FieldDecl *fields;
    size_t field_count;
    FnDecl fn;
    FnDecl *extern_fns;
    size_t extern_count;
    FnDecl *methods;
    size_t method_count;
    EnumVariant *variants;
    size_t variant_count;
    Type *resolved_struct;
    TypeNode *const_type;
    Expr *const_expr;
    bool is_mut;
    char **type_params;
    char **type_bounds;
    size_t type_param_count;
    const char *file;
} Decl;

typedef struct {
    const char *filename;
    Decl **decls;
    size_t count;
    GenericBoundCheck *bound_checks;
    size_t bound_check_count;
    void *mono_ctx;
    void *tagged_ctx;
} Module;

/* Lexer, Macro, Parser, Monomorphizer & Lowering API */
typedef struct MacroTable MacroTable;
MacroTable *nx_macro_table_new(void);
void nx_macro_table_free(MacroTable *mt);
TokenList nx_macro_collect_and_strip(MacroTable *mt, const char *filename, TokenList in);
TokenList nx_macro_expand(MacroTable *mt, const char *filename, TokenList in);

const char *tok_kind_name(TokKind k);
TokenList nx_lex(const char *filename, const char *src);
Module nx_parse(const char *filename, TokenList tokens);
Module nx_load_module(const char *entry_path);
void nx_monomorphize(Module *mod);
bool nx_mono_has_fn_template(const Module *mod, const char *base);
Decl *nx_mono_find_fn_template(const Module *mod, const char *base);
void nx_mono_mangle_name(const char *base, TypeNode **args, size_t cnt, char *buf, size_t sz);
Decl *nx_mono_instantiate_fn_runtime(Module *mod, const char *base, TypeNode **args, size_t arg_cnt, Span span, Decl ***out_extra, size_t *out_extra_cnt);
void nx_lower_tagged_enums(Module *mod);
void nx_lower_tagged_enums_on_decl(Module *mod, Decl *d);
void nx_dump_tokens(const TokenList *tokens);
void nx_dump_module(const Module *mod);

#endif