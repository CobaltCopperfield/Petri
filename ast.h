#ifndef AST_H
#define AST_H

#include <stdio.h>

#define AST_STR   128
#define AST_TYPE  224

/* Node kinds */
typedef enum {
    N_PROG,
    N_CLASS_LIST,
    N_CLASS,
    N_INHERIT_LIST,
    N_INHERIT,
    N_MEMBER_LIST,
    N_MEMBER_VAR,
    N_MEMBER_FUNC,
    N_FUNC_LIST,
    N_FUNC_DEF,
    N_MAIN,
    N_FUNC_BODY,

    N_VARDECL_LIST,
    N_VAR_DECL,
    N_PARAM_LIST,
    N_PARAM,
    N_TYPE,
    N_DIM_LIST,
    N_DIM,

    N_STMT_LIST,
    N_BLOCK,
    N_ASSIGN,
    N_IF,
    N_WHILE,
    N_READ,
    N_WRITE,
    N_RETURN,
    N_CALL_STMT,

    N_CHAIN,
    N_ELEM_VAR,
    N_ELEM_CALL,
    N_INDEX_LIST,
    N_ARG_LIST,
    N_RELOP,
    N_ADDOP,
    N_MULTOP,
    N_NOT,
    N_SIGN,
    N_INTLIT,
    N_FLOATLIT,

    N_KIND_COUNT
} NodeKind;

struct IdEntry;

/* One AST node */
typedef struct Node {
    NodeKind kind;
    char     sval[AST_STR];
    struct IdEntry *entry;
    char     sval2[AST_STR];
    int      ival;
    double   fval;
    int      line, col;
    struct Node **kid;
    int      nkid, cap;
    char     etype[AST_TYPE];
} Node;

/* Construction (used by the parser actions) */
Node *ast_new (NodeKind k, const char *sval, int line, int col);
Node *ast_add (Node *parent, Node *child);
Node *ast_cons(Node *item,  Node *list);

/* Navigation */
Node *ast_kid  (Node *n, int i);
int   ast_count(Node *list);

/* Output and clean-up */
void  ast_dump (const char *path, Node *root, const char *src);
void  ast_free_all(void);

extern Node *ast_root;

#endif
