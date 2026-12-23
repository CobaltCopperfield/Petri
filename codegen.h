#ifndef CODEGEN_H
#define CODEGEN_H

#include "ast.h"
#include "semantic.h"

#define INT_W   4
#define FLT_W   8
#define ADDR_W  8

/* Machine type of an operand */
typedef enum { T_INT, T_FLT, T_ADDR } VType;

/* Pass 3: storage allocation */
void mem_allocate(void);
int  mem_type_size(const TypeInfo *t);
int  mem_elem_size(const TypeInfo *t);
int  mem_class_size(SymTable *ct);
int  mem_suboffset(SymTable *cls, SymTable *base);
int  mem_is_scalar(const TypeInfo *t);
int  mem_is_float(const TypeInfo *t);
Symbol *mem_new_slot(SymTable *ftab, const char *name, TypeInfo t, int size);

/* Pass 4: three-address code */
typedef enum {
    OK_NONE,
    OK_INT,
    OK_FLT,
    OK_VAR,
    OK_TEMP,
    OK_LABEL
} OpdKind;

/* One operand */
typedef struct {
    OpdKind kind;
    long    ival;
    double  fval;
    Symbol *sym;
} Opd;

/* Quadruple operators */
typedef enum {
    Q_ADD, Q_SUB, Q_MUL, Q_DIV, Q_AND, Q_OR,
    Q_EQ, Q_NE, Q_LT, Q_GT, Q_LE, Q_GE,
    Q_MINUS, Q_NOT, Q_I2F,
    Q_ASSIGN,
    Q_ADDR,
    Q_INDEX,
    Q_INDEXSTORE,
    Q_DEREF,
    Q_STORE,
    Q_MEMCPY,
    Q_CHECK,
    Q_LABEL, Q_GOTO,
    Q_IFFALSE,
    Q_PARAM, Q_CALL, Q_RETURN,
    Q_READ, Q_WRITE,
    Q_LEAF
} QOp;

/* One quadruple (op, arg1, arg2, result) */
typedef struct Quad {
    QOp   op;
    VType typ;
    Opd   res, a, b;
    QOp   relop;
    long  n;
    int   line;
    char  callee[SCOPE_NAME];
    int   nparams;
    int   nu_res, nu_a, nu_b;
} Quad;

/* Temporary */
typedef struct {
    int    id;
    VType  typ;
    Symbol *slot;
} Temp;

/* Basic block */
typedef struct {
    int  first, last;
    int  succ[2], nsucc;
} Block;

/* Intermediate code of one function */
typedef struct FuncIR {
    char      label[SCOPE_NAME];
    char      src_name[SCOPE_NAME];
    Symbol   *fn;
    SymTable *scope;
    SymTable *class_ctx;
    int       is_main;
    Quad     *q;   int nq, capq;
    int       nq0;
    Temp     *t;   int nt, capt;
    Block    *b;   int nb;
    int       nlabels;
    int       nopt_cse, nopt_dead, nopt_fold;
    struct FuncIR *next;
} FuncIR;

extern FuncIR *ir_first;

Opd  opd_temp(FuncIR *f, VType typ);
VType opd_type(FuncIR *f, const Opd *o);
const char *opd_text(const Opd *o);
const char *op_name(const Quad *q);
void quad_text(const Quad *q, char *buf, size_t n);

void tac_generate(Node *root);
void tac_dump(const char *path, const char *src);
void tac_free(void);

/* Pass 5: basic blocks and DAG */
void opt_blocks(FuncIR *f);
void opt_next_use(FuncIR *f);
void opt_dag(const char *path, const char *src);

/* Pass 6: target code */
void cg_emit(const char *path, const char *src);

#endif
