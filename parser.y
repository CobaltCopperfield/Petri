%code requires {
#include "ast.h"

#define TOKVAL_LEX 128

struct IdEntry;

/* Token value filled by the scanner */
typedef struct {
    char lex[TOKVAL_LEX];
    int  line;
    int  col;
    struct IdEntry *entry;
} TokVal;
}

%code provides {
extern TokVal last_token;
extern int cur_line;
extern int cur_col;
extern int lex_errors;
extern int syn_errors;

int  yylex(void);
void yyerror(const char *s);
}

/* Parser stack value */
%union {
    TokVal  tok;
    Node   *node;
}

%{
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "semantic.h"
#include "codegen.h"

TokVal last_token;
int cur_line   = 1;
int cur_col    = 1;
int lex_errors = 0;
int syn_errors = 0;

/* Node for an identifier */
static Node *id_node(NodeKind kind, TokVal id)
{
    Node *n = ast_new(kind, id.lex, id.line, id.col);
    n->entry = id.entry;
    return n;
}

/* Binary operator node */
static Node *binop(NodeKind kind, TokVal op, Node *left, Node *right)
{
    Node *n = ast_new(kind, op.lex, op.line, op.col);
    ast_add(n, left);
    ast_add(n, right);
    return n;
}

/* Start an access chain a.b[i].f(x) */
static Node *chain_new(TokVal id)
{
    Node *chain = ast_new(N_CHAIN, "", id.line, id.col);
    Node *elem  = id_node(N_ELEM_VAR, id);
    ast_add(elem, ast_new(N_INDEX_LIST, "", id.line, id.col));
    ast_add(chain, elem);
    return chain;
}

/* Append ".id" to a chain */
static Node *chain_next(Node *chain, TokVal id)
{
    Node *elem = id_node(N_ELEM_VAR, id);
    ast_add(elem, ast_new(N_INDEX_LIST, "", id.line, id.col));
    ast_add(chain, elem);
    return chain;
}

/* Turn the last chain element into a call */
static Node *chain_call(Node *chain, Node *args)
{
    Node *last = chain->kid[chain->nkid - 1];
    last->kind   = N_ELEM_CALL;
    last->kid[0] = args;
    return chain;
}

/* Add subscripts to the last chain element */
static Node *chain_index(Node *chain, Node *indices)
{
    Node *last = chain->kid[chain->nkid - 1];
    last->kid[0] = indices;
    return chain;
}

/* Store "public"/"private" in a member node */
static void set_visibility(Node *member, TokVal vis)
{
    strncpy(member->sval2, vis.lex, AST_STR - 1);
    member->sval2[AST_STR - 1] = '\0';
}
%}

/* Terminal tokens */
%token <tok> ID        "id"
%token <tok> INTNUM    "intNum"
%token <tok> FLOATNUM  "floatNum"

%token <tok> CLASS "class" INHERITS "inherits" PUBLIC "public" PRIVATE "private"
%token <tok> MAIN "main" LOCAL "local" DO "do" END "end"
%token <tok> IF "if" THEN "then" ELSE "else" WHILE "while"
%token <tok> READ "read" WRITE "write" RETURN "return"
%token <tok> NOT "not" AND "and" OR "or"
%token <tok> INTEGER "integer" FLOAT "float" VOID "void"
%token <tok> SR "sr"

%token <tok> ASSIGN "="
%token <tok> REL_EQ "==" REL_NE "<>" REL_LT "<" REL_GT ">" REL_LE "<=" REL_GE ">="
%token <tok> ARITH_ADD "+" ARITH_SUB "-" ARITH_MUL "*" ARITH_DIV "/"
%token <tok> LPAREN "(" RPAREN ")" LBRACE "{" RBRACE "}" LBRACK "[" RBRACK "]"
%token <tok> SEMICOL ";" COMMA "," COLON ":" DOT "."
%token <tok> ARROW "->"

/* Non-terminal types */
%type <tok>  visibility assignOp relOp addOp multOp sign
%type <node> prog classDeclList funcDefList classDecl optInherits idListTail
%type <node> memberDeclList memberDecl memberDeclTail
%type <node> funcDef funcHead funcHeadTail funcBody optLocal
%type <node> varDeclList varDecl arraySizeList arraySize arraySizeTail
%type <node> statementList statement statIdTail statCallRest statVarRest statBlock
%type <node> expr exprTail relExpr arithExpr arithExprTail term termTail
%type <node> factor factorIdTail factorIdRest
%type <node> variable varTail varRest indiceList indice
%type <node> type primType returnType
%type <node> fParams fParamsTailList fParamsTail
%type <node> aParams aParamsTailList aParamsTail

%start prog
%define parse.error verbose

%%

/* Top-level program structure */
prog            : classDeclList funcDefList "main" funcBody
                  { Node *m = ast_new(N_MAIN, "main", $3.line, $3.col);
                    ast_add(m, $4);
                    $$ = ast_new(N_PROG, "", 1, 1);
                    ast_add($$, $1); ast_add($$, $2); ast_add($$, m);
                    ast_root = $$; } ;

classDeclList   : classDecl classDeclList   { $$ = ast_cons($1, $2); }
                | %empty                    { $$ = ast_new(N_CLASS_LIST, "", 0, 0); } ;

funcDefList     : funcDef funcDefList       { $$ = ast_cons($1, $2); }
                | %empty                    { $$ = ast_new(N_FUNC_LIST, "", 0, 0); } ;

/* Class declarations and members */
classDecl       : "class" "id" optInherits "{" memberDeclList "}" ";"
                  { $$ = id_node(N_CLASS, $2);
                    ast_add($$, $3); ast_add($$, $5); } ;

optInherits     : "inherits" "id" idListTail
                  { $$ = ast_cons(id_node(N_INHERIT, $2), $3); }
                | %empty   { $$ = ast_new(N_INHERIT_LIST, "", 0, 0); } ;

idListTail      : "," "id" idListTail
                  { $$ = ast_cons(id_node(N_INHERIT, $2), $3); }
                | %empty   { $$ = ast_new(N_INHERIT_LIST, "", 0, 0); } ;

memberDeclList  : visibility memberDecl memberDeclList  { $$ = ast_cons($2, $3); }
                | error ";" memberDeclList
                  { yyerrok; $$ = $3; }
                | error
                  { $$ = ast_new(N_MEMBER_LIST, "", 0, 0); }
                | %empty   { $$ = ast_new(N_MEMBER_LIST, "", 0, 0); } ;

visibility      : "public"     { $$ = $1; }
                | "private"    { $$ = $1; } ;

memberDecl      : "id" memberDeclTail
                  { $$ = $2;
                    set_visibility($$, $<tok>0); }
                | primType "id" ":" arraySizeList ";"
                  { $$ = id_node(N_MEMBER_VAR, $2);
                    ast_add($$, $1); ast_add($$, $4);
                    set_visibility($$, $<tok>0); } ;

memberDeclTail  : "(" fParams ")" ":" returnType ";"
                  { $$ = id_node(N_MEMBER_FUNC, $<tok>0);
                    ast_add($$, $2); ast_add($$, $5); }
                | "id" ":" arraySizeList ";"
                  { $$ = id_node(N_MEMBER_VAR, $1);
                    ast_add($$, id_node(N_TYPE, $<tok>0));
                    ast_add($$, $3); } ;

funcDef         : funcHead funcBody   { $$ = $1; ast_add($$, $2); } ;

funcHead        : "id" funcHeadTail   { $$ = $2; } ;

funcHeadTail    : "sr" "id" "(" fParams ")" ":" returnType ";"
                  { $$ = id_node(N_FUNC_DEF, $2);
                    strncpy($$->sval2, $<tok>0.lex, AST_STR - 1);
                    ast_add($$, $4); ast_add($$, $7); }
                | "(" fParams ")" ":" returnType ";"
                  { $$ = id_node(N_FUNC_DEF, $<tok>0);
                    ast_add($$, $2); ast_add($$, $5); } ;

funcBody        : optLocal "do" statementList "end"
                  { $$ = ast_new(N_FUNC_BODY, "", $2.line, $2.col);
                    ast_add($$, $1); ast_add($$, $3); } ;

optLocal        : "local" varDeclList  { $$ = $2; }
                | %empty   { $$ = ast_new(N_VARDECL_LIST, "", 0, 0); } ;

varDeclList     : varDecl varDeclList  { $$ = ast_cons($1, $2); }
                | error ";" varDeclList
                  { yyerrok; $$ = $3; }
                | %empty   { $$ = ast_new(N_VARDECL_LIST, "", 0, 0); } ;

varDecl         : type "id" ":" arraySizeList ";"
                  { $$ = id_node(N_VAR_DECL, $2);
                    ast_add($$, $1); ast_add($$, $4); } ;

arraySizeList   : arraySize arraySizeList  { $$ = ast_cons($1, $2); }
                | %empty   { $$ = ast_new(N_DIM_LIST, "", 0, 0); } ;

arraySize       : "[" arraySizeTail   { $$ = $2; } ;

arraySizeTail   : "intNum" "]"
                  { $$ = ast_new(N_DIM, "", $<tok>0.line, $<tok>0.col);
                    $$->ival = atoi($1.lex); }
                | "]"
                  { $$ = ast_new(N_DIM, "", $<tok>0.line, $<tok>0.col);
                    $$->ival = -1; } ;

/* Statements */
statementList   : statement statementList  { $$ = ast_cons($1, $2); }
                | error ";" statementList
                  { yyerrok; $$ = $3; }
                | %empty   { $$ = ast_new(N_STMT_LIST, "", 0, 0); } ;

statement       : "id"  { $<node>$ = chain_new($1); }  statIdTail
                  { $$ = $3; }
                | "if" "(" relExpr ")" "then" statBlock "else" statBlock ";"
                  { $$ = ast_new(N_IF, "if", $1.line, $1.col);
                    ast_add($$, $3); ast_add($$, $6); ast_add($$, $8); }
                | "while" "(" relExpr ")" statBlock ";"
                  { $$ = ast_new(N_WHILE, "while", $1.line, $1.col);
                    ast_add($$, $3); ast_add($$, $5); }
                | "read" "(" variable ")" ";"
                  { $$ = ast_new(N_READ, "read", $1.line, $1.col);
                    ast_add($$, $3); }
                | "write" "(" expr ")" ";"
                  { $$ = ast_new(N_WRITE, "write", $1.line, $1.col);
                    ast_add($$, $3); }
                | "return" "(" expr ")" ";"
                  { $$ = ast_new(N_RETURN, "return", $1.line, $1.col);
                    ast_add($$, $3); } ;

statIdTail      : "(" aParams ")"  { $<node>$ = chain_call($<node>0, $2); }  statCallRest
                  { $$ = $5; }
                | indiceList       { $<node>$ = chain_index($<node>0, $1); } statVarRest
                  { $$ = $3; } ;

statCallRest    : "." "id"         { $<node>$ = chain_next($<node>0, $2); }  statIdTail
                  { $$ = $4; }
                | ";"
                  { Node *chain = $<node>0;
                    $$ = ast_new(N_CALL_STMT, "", chain->line, chain->col);
                    ast_add($$, chain); } ;

statVarRest     : "." "id"         { $<node>$ = chain_next($<node>0, $2); }  statIdTail
                  { $$ = $4; }
                | assignOp expr ";"
                  { Node *chain = $<node>0;
                    $$ = ast_new(N_ASSIGN, "=", chain->line, chain->col);
                    ast_add($$, chain); ast_add($$, $2); } ;

statBlock       : "do" statementList "end"
                  { $$ = ast_new(N_BLOCK, "", $1.line, $1.col); ast_add($$, $2); }
                | statement
                  { Node *l = ast_new(N_STMT_LIST, "", $1->line, $1->col);
                    ast_add(l, $1);
                    $$ = ast_new(N_BLOCK, "", $1->line, $1->col); ast_add($$, l); }
                | %empty
                  { $$ = ast_new(N_BLOCK, "", 0, 0);
                    ast_add($$, ast_new(N_STMT_LIST, "", 0, 0)); } ;

expr            : arithExpr exprTail    { $$ = $2; } ;

exprTail        : relOp arithExpr       { $$ = binop(N_RELOP, $1, $<node>0, $2); }
                | %empty                { $$ = $<node>0; } ;

relExpr         : arithExpr relOp arithExpr
                  { $$ = binop(N_RELOP, $2, $1, $3); } ;

arithExpr       : term arithExprTail    { $$ = $2; } ;

arithExprTail   : addOp term   { $<node>$ = binop(N_ADDOP, $1, $<node>0, $2); }  arithExprTail
                  { $$ = $4; }
                | %empty                { $$ = $<node>0; } ;

term            : factor termTail       { $$ = $2; } ;

termTail        : multOp factor  { $<node>$ = binop(N_MULTOP, $1, $<node>0, $2); }  termTail
                  { $$ = $4; }
                | %empty                { $$ = $<node>0; } ;

factor          : "id"  { $<node>$ = chain_new($1); }  factorIdTail
                  { $$ = $3; }
                | "intNum"
                  { $$ = ast_new(N_INTLIT, $1.lex, $1.line, $1.col);
                    $$->ival = atoi($1.lex); }
                | "floatNum"
                  { $$ = ast_new(N_FLOATLIT, $1.lex, $1.line, $1.col);
                    $$->fval = atof($1.lex); }
                | "(" arithExpr ")"
                  { $$ = $2; }
                | "not" factor
                  { $$ = ast_new(N_NOT, "not", $1.line, $1.col); ast_add($$, $2); }
                | sign factor
                  { $$ = ast_new(N_SIGN, $1.lex, $1.line, $1.col); ast_add($$, $2); } ;

factorIdTail    : "(" aParams ")"  { $<node>$ = chain_call($<node>0, $2); }  factorIdRest
                  { $$ = $5; }
                | indiceList       { $<node>$ = chain_index($<node>0, $1); } factorIdRest
                  { $$ = $3; } ;

factorIdRest    : "." "id"         { $<node>$ = chain_next($<node>0, $2); }  factorIdTail
                  { $$ = $4; }
                | %empty           { $$ = $<node>0; } ;

variable        : "id"  { $<node>$ = chain_new($1); }  varTail
                  { $$ = $3; } ;

varTail         : "(" aParams ")" "." "id"
                       { $<node>$ = chain_next(chain_call($<node>0, $2), $5); }  varTail
                  { $$ = $7; }
                | indiceList       { $<node>$ = chain_index($<node>0, $1); } varRest
                  { $$ = $3; } ;

varRest         : "." "id"         { $<node>$ = chain_next($<node>0, $2); }  varTail
                  { $$ = $4; }
                | %empty           { $$ = $<node>0; } ;

indiceList      : indice indiceList    { $$ = ast_cons($1, $2); }
                | %empty   { $$ = ast_new(N_INDEX_LIST, "", 0, 0); } ;

indice          : "[" arithExpr "]"    { $$ = $2; } ;

/* Types, parameters, arguments, and operators */
type            : primType   { $$ = $1; }
                | "id"       { $$ = id_node(N_TYPE, $1); } ;

primType        : "integer"  { $$ = ast_new(N_TYPE, "integer", $1.line, $1.col); }
                | "float"    { $$ = ast_new(N_TYPE, "float",   $1.line, $1.col); } ;

returnType      : type       { $$ = $1; }
                | "void"     { $$ = ast_new(N_TYPE, "void", $1.line, $1.col); } ;

fParams         : type "id" arraySizeList fParamsTailList
                  { Node *p = id_node(N_PARAM, $2);
                    ast_add(p, $1); ast_add(p, $3);
                    $$ = ast_cons(p, $4); }
                | %empty   { $$ = ast_new(N_PARAM_LIST, "", 0, 0); } ;

fParamsTailList : fParamsTail fParamsTailList  { $$ = ast_cons($1, $2); }
                | %empty   { $$ = ast_new(N_PARAM_LIST, "", 0, 0); } ;

fParamsTail     : "," type "id" arraySizeList
                  { $$ = id_node(N_PARAM, $3);
                    ast_add($$, $2); ast_add($$, $4); } ;

aParams         : expr aParamsTailList         { $$ = ast_cons($1, $2); }
                | %empty   { $$ = ast_new(N_ARG_LIST, "", 0, 0); } ;

aParamsTailList : aParamsTail aParamsTailList  { $$ = ast_cons($1, $2); }
                | %empty   { $$ = ast_new(N_ARG_LIST, "", 0, 0); } ;

aParamsTail     : "," expr   { $$ = $2; } ;

assignOp        : "="    { $$ = $1; } ;

relOp           : "=="   { $$ = $1; }
                | "<>"   { $$ = $1; }
                | "<"    { $$ = $1; }
                | ">"    { $$ = $1; }
                | "<="   { $$ = $1; }
                | ">="   { $$ = $1; } ;

addOp           : "+"    { $$ = $1; }
                | "-"    { $$ = $1; }
                | "or"   { $$ = $1; } ;

multOp          : "*"    { $$ = $1; }
                | "/"    { $$ = $1; }
                | "and"  { $$ = $1; } ;

sign            : "+"    { $$ = $1; }
                | "-"    { $$ = $1; } ;

%%

Node *ast_root = NULL;

#define ARENA_MAX 65536
static Node *arena[ARENA_MAX];
static int   arena_n = 0;

/* New node with no children */
Node *ast_new(NodeKind k, const char *sval, int line, int col)
{
    Node *n = (Node *)calloc(1, sizeof(Node));
    if (!n) { fprintf(stderr, "out of memory building the AST\n"); exit(4); }
    n->kind = k;
    if (sval) { strncpy(n->sval, sval, AST_STR - 1); n->sval[AST_STR - 1] = '\0'; }
    n->line = line;
    n->col  = col;
    if (arena_n < ARENA_MAX) arena[arena_n++] = n;
    return n;
}

/* Append a child */
Node *ast_add(Node *parent, Node *child)
{
    if (!parent) return parent;
    if (parent->nkid == parent->cap) {
        parent->cap = parent->cap ? parent->cap * 2 : 4;
        parent->kid = (Node **)realloc(parent->kid, parent->cap * sizeof(Node *));
        if (!parent->kid) { fprintf(stderr, "out of memory building the AST\n"); exit(4); }
    }
    parent->kid[parent->nkid++] = child;
    return parent;
}

/* Prepend an item to a list */
Node *ast_cons(Node *item, Node *list)
{
    if (!list) return NULL;
    if (!item) return list;
    ast_add(list, NULL);
    for (int i = list->nkid - 1; i > 0; i--)
        list->kid[i] = list->kid[i - 1];
    list->kid[0] = item;
    if (list->line == 0) { list->line = item->line; list->col = item->col; }
    return list;
}

/* Child i, or NULL if it does not exist */
Node *ast_kid(Node *n, int i)
{
    if (!n || i < 0 || i >= n->nkid) return NULL;
    return n->kid[i];
}

/* Number of children (0 for NULL) */
int ast_count(Node *list) { return list ? list->nkid : 0; }

static const char *KIND_NAME[N_KIND_COUNT] = {
    "prog", "classList", "class", "inheritList", "inherit",
    "memberList", "memberVar", "memberFunc",
    "funcList", "funcDef", "main", "funcBody",
    "varDeclList", "varDecl", "paramList", "param", "type", "dimList", "dim",
    "stmtList", "block", "assign", "if", "while", "read", "write", "return",
    "callStmt",
    "chain", "elemVar", "elemCall", "indexList", "argList",
    "relOp", "addOp", "multOp", "not", "sign", "intLit", "floatLit"
};

static const char *ast_kind_name(NodeKind k)
{
    if (k < 0 || k >= N_KIND_COUNT) return "?";
    return KIND_NAME[k];
}

/* Print the AST (DFS preorder) */
static void ast_print(FILE *f, Node *n, int indent)
{
    if (!n) return;
    for (int i = 0; i < indent; i++) fputs("|  ", f);
    fprintf(f, "%s", ast_kind_name(n->kind));

    if (n->sval[0])  fprintf(f, " '%s'", n->sval);
    if (n->sval2[0]) fprintf(f, " [%s]", n->sval2);
    if (n->kind == N_INTLIT)   fprintf(f, " = %d", n->ival);
    if (n->kind == N_FLOATLIT) fprintf(f, " = %g", n->fval);
    if (n->kind == N_DIM) {
        if (n->ival >= 0) fprintf(f, " = %d", n->ival);
        else              fprintf(f, " = unspecified");
    }
    if (n->line)     fprintf(f, "   @%d:%d", n->line, n->col);
    if (n->etype[0]) fprintf(f, "   : %s", n->etype);
    fputc('\n', f);

    for (int i = 0; i < n->nkid; i++) ast_print(f, n->kid[i], indent + 1);
}

/* Write outputs/ast.txt */
void ast_dump(const char *path, Node *root, const char *src)
{
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); return; }
    fprintf(f, "ABSTRACT SYNTAX TREE OF %s\n", src ? src : "(source)");
    fprintf(f, "Built by the syntax-directed translation in parser.y.\n");
    fprintf(f, "'@line:col' is the source position the node is stamped with;\n");
    fprintf(f, "': type' is the annotation written back by the type checker.\n\n");
    if (!root) fprintf(f, "(no tree -- the parse failed)\n");
    else       ast_print(f, root, 0);
    fclose(f);
}

/* Free every node through the arena */
void ast_free_all(void)
{
    for (int i = 0; i < arena_n; i++) { free(arena[i]->kid); free(arena[i]); }
    arena_n = 0;
    ast_root = NULL;
}

/* Report a syntax error (once per position) */
void yyerror(const char *s)
{
    static int last_line = -1, last_col = -1;
    if (last_token.line == last_line && last_token.col == last_col) return;
    last_line = last_token.line; last_col = last_token.col;
    syn_errors++;
    fprintf(stderr, "Syntax error at line %d, col %d near '%s': %s\n",
            last_token.line, last_token.col,
            last_token.lex[0] ? last_token.lex : "<eof>", s);
}

/* Driver */

#include <sys/stat.h>

extern FILE *yyin;

/* Main compiler driver */
int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: %s source.src\n", argv[0]);
        return 2;
    }
    const char *src = argv[1];
    yyin = fopen(src, "r");
    if (!yyin) { perror(src); return 1; }

    int rc = yyparse();
    fclose(yyin);

    mkdir("outputs", 0755);
    const char *p_ast = "outputs/ast.txt", *p_sym = "outputs/symboltable.txt",
               *p_err = "outputs/semantic_errors.txt", *p_tac = "outputs/code.3ac",
               *p_dag = "outputs/dag.txt", *p_asm = "outputs/program.s";
    remove(p_ast); remove(p_sym); remove(p_err);
    remove(p_tac); remove(p_dag); remove(p_asm);

    printf("Source           : %s\n", src);
    printf("Lexical errors   : %d\n", lex_errors);
    printf("Syntax errors    : %d\n", syn_errors);

    if (rc != 0 || !ast_root || syn_errors) {
        printf("\nThe parse failed, so there is no AST to analyse.\n"
               "Fix the syntax errors above and run again.\n");
        ast_dump(p_ast, NULL, src);
        return 1;
    }

    /* Passes 1-2: semantic analysis */
    sem_analyse(ast_root);
    int failed = lex_errors || syn_errors || sem_error_count();

    /* Passes 3-6: code generation */
    int generated = 0;
    if (!failed) {
        mem_allocate();
        tac_generate(ast_root);
        if (!sem_error_count()) {
            tac_dump(p_tac, src);
            opt_dag(p_dag, src);
            cg_emit(p_asm, src);
            generated = 1;
        }
        failed = sem_error_count() > 0;
    }

    ast_dump  (p_ast, ast_root, src);
    st_dump   (p_sym, src);
    sem_report(p_err, src);

    printf("Semantic errors  : %d\n", sem_error_count());
    printf("Semantic warnings: %d\n", sem_warning_count());
    printf("\nAST              -> %s\n", p_ast);
    printf("Symbol table     -> %s\n", p_sym);
    printf("Error report     -> %s\n", p_err);
    if (generated) {
        printf("Three-address    -> %s\n", p_tac);
        printf("Blocks and DAGs  -> %s\n", p_dag);
        printf("x86-64 assembly  -> %s\n", p_asm);
    }

    if (sem_error_count() || sem_warning_count()) {
        printf("\n--- %s ---\n", p_err);
        sem_report_stream(stdout);
    }

    printf("\n%s\n", failed
           ? "*** COMPILATION FAILED -- see the messages above. ***"
           : "*** COMPILATION SUCCESSFUL. ***");

    tac_free();
    st_reset();
    ast_free_all();
    return failed ? 1 : 0;
}
