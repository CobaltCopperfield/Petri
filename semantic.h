#ifndef SEMANTIC_H
#define SEMANTIC_H

#include <stdio.h>
#include "ast.h"

#define ID_BUCKETS   211
#define SYM_NAME     128
#define SCOPE_NAME   (2 * SYM_NAME + 4)
#define SYM_MAXDIM     8
#define SYM_MAXPAR    16
#define SYM_MAXINH     8
#define SYM_MAXCLASS  64
#define TYPE_TEXT    (SYM_NAME + SYM_MAXDIM * 12)

struct Symbol;
struct SymTable;

/* Identifier table entry */
typedef struct IdEntry {
    char   lex[SYM_NAME];
    int    first_line;
    int    first_col;
    int    count;
    struct Symbol  *decls;
    struct IdEntry *chain;
    struct IdEntry *next;
} IdEntry;

IdEntry *install_id(const char *lexeme, int line, int col);
IdEntry *id_first(void);

/* Type: base type + dimensions */
typedef struct {
    char base[SYM_NAME];
    int  ndim;
    int  dim[SYM_MAXDIM];
} TypeInfo;

/* Symbol kinds */
typedef enum {
    SK_CLASS,
    SK_FUNCTION,
    SK_VARIABLE,
    SK_PARAM,
    SK_MAIN,
    SK_TEMP
} SymKind;

/* One declaration in one scope */
typedef struct Symbol {
    char     name[SYM_NAME];
    SymKind  kind;
    TypeInfo type;
    char     visibility[8];
    int      line, col;

    int      nparams;
    TypeInfo param[SYM_MAXPAR];
    char     param_name[SYM_MAXPAR][SYM_NAME];
    int      declared;
    int      defined;
    int      def_line, def_col;

    int      used;

    struct SymTable *scope;
    struct SymTable *owner;
    struct Symbol   *next;
    IdEntry         *id;
    struct Symbol   *id_next;

    int      size;
    int      offset;
    int      by_ref;
    struct Symbol *bound;
    char     label[SCOPE_NAME];
} Symbol;

/* One scope */
typedef struct SymTable {
    char   name[SCOPE_NAME];
    char   kind[16];
    struct SymTable *parent;
    Symbol *first, *last;

    int    ninh;
    char   inh_name[SYM_MAXINH][SYM_NAME];
    int    inh_line[SYM_MAXINH], inh_col[SYM_MAXINH];
    struct SymTable *inh[SYM_MAXINH];

    int    size;
    int    laid_out;
    int    base_off[SYM_MAXINH];
    int    locals;

    struct SymTable *next_created;
} SymTable;

/* Table creation and lookup */
SymTable *st_global (void);
SymTable *st_new    (const char *name, const char *kind, SymTable *parent);
Symbol   *st_add    (SymTable *t, const char *name, SymKind kind,
                     TypeInfo type, int line, int col);
void      st_bind_id(Symbol *s, IdEntry *e);
void      st_clear  (SymTable *t);

Symbol   *st_local  (SymTable *t, const char *name);
Symbol   *st_lookup (SymTable *t, const char *name, SymTable **found_in);
Symbol   *st_member (SymTable *classtab, const char *name, SymTable **found_in);
SymTable *st_class  (const char *name);
int       st_reaches(SymTable *from, SymTable *target);

extern const char *TYPE_ERROR;
TypeInfo    ti_make(const char *base, int ndim);
int         ti_same(const TypeInfo *a, const TypeInfo *b);
const char *ti_text(const TypeInfo *t);

/* Output and clean-up */
void st_dump (const char *path, const char *src);
void st_reset(void);

#define SEV_ERROR   0
#define SEV_WARNING 1

#define PH_SYMTAB   1
#define PH_TYPE     2
#define PH_MEMORY   3
#define PH_CODEGEN  4

void sem_diag(int sev, int phase, const char *code, int line, int col,
              const char *fmt, ...);

/* Semantic analyser */
void sem_analyse(Node *root);
int  sem_error_count(void);
int  sem_warning_count(void);
void sem_report(const char *path, const char *src);
void sem_report_stream(FILE *f);

#endif
