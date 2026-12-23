#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "semantic.h"

#define MAX_DIAG 512

/* One error or warning */
typedef struct {
    int  line, col;
    int  sev;
    int  phase;
    int  seq;
    char code[8];
    char msg[400];
} Diag;

static Diag diag[MAX_DIAG];
static int  n_diag = 0, n_err = 0, n_warn = 0, seq = 0;
static int  suppressed = 0;
static int  phase = PH_SYMTAB;

/* Store one message (printf-style text) */
static void diag_add(int sev, int ph, const char *code,
                     int line, int col, const char *fmt, ...)
{
    if (n_diag >= MAX_DIAG) { suppressed++; return; }
    Diag *d = &diag[n_diag++];
    d->line = line; d->col = col; d->sev = sev; d->phase = ph;
    d->seq = seq++;
    strncpy(d->code, code, sizeof d->code - 1);
    d->code[sizeof d->code - 1] = '\0';
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(d->msg, sizeof d->msg, fmt, ap);
    va_end(ap);
    if (sev == SEV_ERROR) n_err++; else n_warn++;
}

/* Report from other passes */
void sem_diag(int sev, int ph, const char *code, int line, int col,
              const char *fmt, ...)
{
    char buf[400];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    diag_add(sev, ph, code, line, col, "%s", buf);
}

/* Report from this pass */
#define ERROR_AT(code, line, col, ...) diag_add(SEV_ERROR,   phase, code, line, col, __VA_ARGS__)
#define WARN_AT(code, line, col, ...)  diag_add(SEV_WARNING, phase, code, line, col, __VA_ARGS__)

/* Totals printed by the driver */
int sem_error_count(void)   { return n_err; }
int sem_warning_count(void) { return n_warn; }

/* Sort by line, column, pass */
static int diag_cmp(const void *a, const void *b)
{
    const Diag *x = (const Diag *)a, *y = (const Diag *)b;
    if (x->line  != y->line)  return x->line  - y->line;
    if (x->col   != y->col)   return x->col   - y->col;
    if (x->phase != y->phase) return x->phase - y->phase;
    return x->seq - y->seq;
}

/* Sorted messages to a stream (the console) */
void sem_report_stream(FILE *f)
{
    qsort(diag, n_diag, sizeof(Diag), diag_cmp);
    for (int i = 0; i < n_diag; i++) {
        Diag *d = &diag[i];
        fprintf(f, "%-4d:%-4d  %-8s %-5s [pass %d] %s\n",
                d->line, d->col,
                d->sev == SEV_ERROR ? "ERROR" : "WARNING",
                d->code, d->phase, d->msg);
    }
}

/* Write outputs/errors.txt */
void sem_report(const char *path, const char *src)
{
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); return; }

    qsort(diag, n_diag, sizeof(Diag), diag_cmp);

    fprintf(f, "SEMANTIC ERROR REPORT FOR %s\n", src ? src : "(source)");
    fprintf(f, "Messages from both passes, merged and sorted by source position\n");
    fprintf(f, "(line, then column, then pass), so the listing follows the program\n");
    fprintf(f, "even though the two passes visit it in different orders.\n");
    fprintf(f, "  pass 1 = symbol-table construction, pass 2 = semantic and type checking,\n");
    fprintf(f, "  pass 3 = storage allocation, pass 4 = intermediate (three-address) code.\n\n");
    fprintf(f, "%-5s %-5s %-8s %-6s %-7s %s\n",
            "LINE", "COL", "SEVERITY", "CODE", "PASS", "MESSAGE");
    fprintf(f, "--------------------------------------------------------------------------------\n");

    if (!n_diag) fprintf(f, "(none -- the program is semantically correct)\n");

    for (int i = 0; i < n_diag; i++) {
        Diag *d = &diag[i];
        fprintf(f, "%-5d %-5d %-8s %-6s pass %-2d %s\n",
                d->line, d->col,
                d->sev == SEV_ERROR ? "ERROR" : "WARNING",
                d->code, d->phase, d->msg);
    }

    fprintf(f, "--------------------------------------------------------------------------------\n");
    fprintf(f, "%d error(s), %d warning(s).\n", n_err, n_warn);
    if (suppressed) fprintf(f, "%d further message(s) suppressed.\n", suppressed);
    fclose(f);
}

static SymTable *G;

/* Integer or float */
static int is_prim(const char *n)
{
    return !strcmp(n, "integer") || !strcmp(n, "float");
}

/* Error type / numeric type */
static int is_error_t(const TypeInfo *t) { return !strcmp(t->base, TYPE_ERROR); }
static int is_num(const TypeInfo *t)     { return t->ndim == 0 && is_prim(t->base); }

/* Shorthand type constructors */
static TypeInfo T_ERR(void) { return ti_make(TYPE_ERROR, 0); }
static TypeInfo T_INT(void) { return ti_make("integer", 0); }

/* Type from a type node */
static TypeInfo type_of(Node *type_node, Node *dims)
{
    TypeInfo t = ti_make(type_node && type_node->sval[0] ? type_node->sval : TYPE_ERROR, 0);
    for (int i = 0; dims && i < dims->nkid && t.ndim < SYM_MAXDIM; i++) {
        Node *d = dims->kid[i];
        t.dim[t.ndim++] = d ? d->ival : -1;
    }
    return t;
}

/* Type after k subscripts */
static TypeInfo type_index(const TypeInfo *t, int k)
{
    TypeInfo r = *t;
    if (k <= 0) return r;
    if (k > r.ndim) k = r.ndim;
    for (int i = 0; i + k < r.ndim; i++) r.dim[i] = r.dim[i + k];
    r.ndim -= k;
    return r;
}

/* Result type of arithmetic */
static TypeInfo type_max(const TypeInfo *a, const TypeInfo *b)
{
    if (!strcmp(a->base, "float") || !strcmp(b->base, "float"))
        return ti_make("float", 0);
    return T_INT();
}

/* Is sub derived from sup? */
static int class_is_a(const char *sub, const char *sup)
{
    if (!strcmp(sub, sup)) return 1;
    return st_reaches(st_class(sub), st_class(sup));
}

/* Assignment compatibility */
static int assign_ok(const TypeInfo *dst, const TypeInfo *src)
{
    if (is_error_t(dst) || is_error_t(src)) return 1;
    if (dst->ndim != src->ndim) return 0;
    if (!strcmp(dst->base, src->base)) return 1;
    if (!strcmp(dst->base, "float") && !strcmp(src->base, "integer")) return 2;
    if (!is_prim(dst->base) && !is_prim(src->base) && dst->ndim == 0)
        return class_is_a(src->base, dst->base);
    return 0;
}

/* Add the parameters of a function */
static void add_params(SymTable *ftab, Symbol *fs, Node *plist)
{
    fs->nparams = 0;
    for (int i = 0; i < ast_count(plist); i++) {
        Node *p = plist->kid[i];
        if (!p) continue;
        TypeInfo t = type_of(ast_kid(p, 0), ast_kid(p, 1));

        if (st_local(ftab, p->sval)) {
            ERROR_AT("E08", p->line, p->col,
                     "duplicate parameter name '%s' in function '%s'", p->sval, fs->name);
            continue;
        }
        if (fs->nparams < SYM_MAXPAR) {
            fs->param[fs->nparams] = t;
            strncpy(fs->param_name[fs->nparams], p->sval, SYM_NAME - 1);
            fs->nparams++;
        }
        Symbol *ps = st_add(ftab, p->sval, SK_PARAM, t, p->line, p->col);
        st_bind_id(ps, p->entry);
    }
}

/* Add the local variables of a function */
static void add_locals(SymTable *ftab, Node *vlist, SymTable *class_ctx)
{
    for (int i = 0; i < ast_count(vlist); i++) {
        Node *v = vlist->kid[i];
        if (!v) continue;
        TypeInfo t = type_of(ast_kid(v, 0), ast_kid(v, 1));

        Symbol *prev = st_local(ftab, v->sval);
        if (prev) {
            ERROR_AT("E04", v->line, v->col,
                     "redeclaration of '%s' in scope '%s' (previous declaration at line %d)",
                     v->sval, ftab->name, prev->line);
            continue;
        }
        if (class_ctx && st_member(class_ctx, v->sval, NULL))
            WARN_AT("W02", v->line, v->col,
                    "local '%s' shadows a member of class '%s'", v->sval, class_ctx->name);

        for (int d = 0; d < t.ndim; d++) {
            if (t.dim[d] == 0)
                WARN_AT("W07", v->line, v->col,
                        "array '%s' is declared with a zero-sized dimension", v->sval);
            if (t.dim[d] < 0)
                WARN_AT("W06", v->line, v->col,
                        "local array '%s' has an unspecified bound '[]', so no storage size is known",
                        v->sval);
        }
        Symbol *vs = st_add(ftab, v->sval, SK_VARIABLE, t, v->line, v->col);
        st_bind_id(vs, v->entry);
    }
}

/* Check A::f against its declaration */
static void check_signature(Symbol *decl, Node *plist, Node *rt, const char *cls)
{
    int n = ast_count(plist);
    if (n != decl->nparams) {
        ERROR_AT("E13", plist && plist->line ? plist->line : decl->def_line,
                 plist && plist->line ? plist->col : decl->def_col,
                 "definition of '%s::%s' takes %d parameter(s) but its declaration "
                 "at line %d takes %d", cls, decl->name, n, decl->line, decl->nparams);
        return;
    }
    for (int i = 0; i < n; i++) {
        Node *p = plist->kid[i];
        TypeInfo t = type_of(ast_kid(p, 0), ast_kid(p, 1));
        if (!ti_same(&t, &decl->param[i]))
            ERROR_AT("E13", p->line, p->col,
                     "parameter %d of '%s::%s' is declared '%s' at line %d but defined '%s'",
                     i + 1, cls, decl->name, ti_text(&decl->param[i]), decl->line, ti_text(&t));
    }
    TypeInfo r = type_of(rt, NULL);
    if (!ti_same(&r, &decl->type))
        ERROR_AT("E13", rt ? rt->line : decl->def_line, rt ? rt->col : decl->def_col,
                 "'%s::%s' is declared to return '%s' at line %d but defined to return '%s'",
                 cls, decl->name, ti_text(&decl->type), decl->line, ti_text(&r));
}

/* Pass 1: add a class and its members */
static void pass1_class(Node *c)
{
    Symbol *prev = st_local(G, c->sval);
    if (prev) {
        ERROR_AT("E05", c->line, c->col,
                 "class '%s' is already declared at line %d", c->sval, prev->line);
        return;
    }
    Symbol   *cs = st_add(G, c->sval, SK_CLASS, ti_make(c->sval, 0), c->line, c->col);
    st_bind_id(cs, c->entry);
    SymTable *ct = st_new(c->sval, "class", G);
    cs->scope = ct;

    Node *inh = ast_kid(c, 0);
    for (int i = 0; i < ast_count(inh); i++) {
        Node *b = inh->kid[i];
        int dup = 0;
        for (int k = 0; k < ct->ninh; k++)
            if (!strcmp(ct->inh_name[k], b->sval)) dup = 1;
        if (dup) {
            ERROR_AT("E09", b->line, b->col,
                     "class '%s' inherits from '%s' more than once", c->sval, b->sval);
            continue;
        }
        if (ct->ninh < SYM_MAXINH) {
            strncpy(ct->inh_name[ct->ninh], b->sval, SYM_NAME - 1);
            ct->inh_line[ct->ninh] = b->line;
            ct->inh_col[ct->ninh]  = b->col;
            ct->ninh++;
        }
    }

    Node *members = ast_kid(c, 1);
    for (int i = 0; i < ast_count(members); i++) {
        Node *m = members->kid[i];
        if (!m) continue;

        Symbol *dup = st_local(ct, m->sval);
        if (dup) {
            ERROR_AT("E07", m->line, m->col,
                     "member '%s' is already declared in class '%s' at line %d",
                     m->sval, c->sval, dup->line);
            continue;
        }
        if (m->kind == N_MEMBER_VAR) {
            TypeInfo t = type_of(ast_kid(m, 0), ast_kid(m, 1));
            Symbol *s = st_add(ct, m->sval, SK_VARIABLE, t, m->line, m->col);
            st_bind_id(s, m->entry);
            strncpy(s->visibility, m->sval2, sizeof s->visibility - 1);
            for (int d = 0; d < t.ndim; d++)
                if (t.dim[d] == 0)
                    WARN_AT("W07", m->line, m->col,
                            "member array '%s' is declared with a zero-sized dimension", m->sval);
        } else {
            TypeInfo r = type_of(ast_kid(m, 1), NULL);
            Symbol *s = st_add(ct, m->sval, SK_FUNCTION, r, m->line, m->col);
            st_bind_id(s, m->entry);
            strncpy(s->visibility, m->sval2, sizeof s->visibility - 1);
            s->declared = 1;
            char fname[SCOPE_NAME];
            snprintf(fname, sizeof fname, "%s::%s", c->sval, m->sval);
            s->scope = st_new(fname, "function", ct);
            add_params(s->scope, s, ast_kid(m, 0));
        }
    }
}

/* Pass 1: add a function definition */
static void pass1_funcdef(Node *f)
{
    Node *plist = ast_kid(f, 0), *rt = ast_kid(f, 1), *body = ast_kid(f, 2);

    if (f->sval2[0]) {
        SymTable *ct = st_class(f->sval2);
        if (!ct) {
            ERROR_AT("E03", f->line, f->col,
                     "definition '%s::%s' names class '%s', which is not declared",
                     f->sval2, f->sval, f->sval2);
            return;
        }
        Symbol *decl = st_local(ct, f->sval);
        if (!decl || decl->kind != SK_FUNCTION) {
            ERROR_AT("E12", f->line, f->col,
                     "'%s::%s' is defined here but class '%s' declares no member function '%s'",
                     f->sval2, f->sval, f->sval2, f->sval);
            return;
        }
        if (decl->defined) {
            ERROR_AT("E06", f->line, f->col,
                     "'%s::%s' is already defined at line %d",
                     f->sval2, f->sval, decl->def_line);
            return;
        }
        decl->defined  = 1;
        decl->def_line = f->line;
        decl->def_col  = f->col;
        check_signature(decl, plist, rt, f->sval2);

        st_clear(decl->scope);
        add_params(decl->scope, decl, plist);
        add_locals(decl->scope, ast_kid(body, 0), ct);
        return;
    }

    Symbol *prev = st_local(G, f->sval);
    if (prev) {
        if (prev->kind == SK_FUNCTION)
            ERROR_AT("E06", f->line, f->col,
                     "function '%s' is already defined at line %d", f->sval, prev->line);
        else
            ERROR_AT("E04", f->line, f->col,
                     "'%s' is already declared at line %d as a %s",
                     f->sval, prev->line,
                     prev->kind == SK_CLASS ? "class" : "symbol");
        return;
    }
    TypeInfo r  = type_of(rt, NULL);
    Symbol  *fs = st_add(G, f->sval, SK_FUNCTION, r, f->line, f->col);
    st_bind_id(fs, f->entry);
    fs->defined  = 1;
    fs->def_line = f->line;
    fs->def_col  = f->col;
    fs->scope    = st_new(f->sval, "function", G);
    add_params(fs->scope, fs, plist);
    add_locals(fs->scope, ast_kid(body, 0), NULL);
}

/* Pass 1: add main */
static void pass1_main(Node *m)
{
    Symbol *ms = st_add(G, "main", SK_MAIN, ti_make("void", 0), m->line, m->col);
    ms->defined  = 1;
    ms->def_line = m->line;
    ms->def_col  = m->col;
    ms->used     = 1;
    ms->scope    = st_new("main", "function", G);
    add_locals(ms->scope, ast_kid(ast_kid(m, 0), 0), NULL);
}

/* Pass 1: declarations */
static void sem_pass1(Node *root)
{
    phase = PH_SYMTAB;
    G = st_global();

    Node *classes = ast_kid(root, 0);
    for (int i = 0; i < ast_count(classes); i++) pass1_class(classes->kid[i]);

    Node *funcs = ast_kid(root, 1);
    for (int i = 0; i < ast_count(funcs); i++) pass1_funcdef(funcs->kid[i]);

    pass1_main(ast_kid(root, 2));
}

/* Check a type name (E03) */
static void check_type_name(const TypeInfo *t, const char *what,
                            const char *owner, int line, int col)
{
    if (is_error_t(t) || is_prim(t->base) || !strcmp(t->base, "void")) return;
    if (!st_class(t->base))
        ERROR_AT("E03", line, col, "%s of '%s' names type '%s', which is not declared",
                 what, owner, t->base);
    else {
        Symbol *cs = st_local(G, t->base);
        if (cs) cs->used = 1;
    }
}

/* Link step */
static void sem_link(void)
{
    phase = PH_SYMTAB;

    for (Symbol *s = G->first; s; s = s->next) {
        if (s->kind != SK_CLASS) continue;
        SymTable *ct = s->scope;
        for (int i = 0; i < ct->ninh; i++) {
            SymTable *base = st_class(ct->inh_name[i]);
            if (!base) {
                ERROR_AT("E10", ct->inh_line[i], ct->inh_col[i],
                         "class '%s' inherits from '%s', which is not declared",
                         ct->name, ct->inh_name[i]);
                continue;
            }
            if (base == ct) {
                ERROR_AT("E09", ct->inh_line[i], ct->inh_col[i],
                         "class '%s' inherits from itself", ct->name);
                continue;
            }
            ct->inh[i] = base;
            Symbol *bs = st_local(G, ct->inh_name[i]);
            if (bs) bs->used = 1;
        }
    }

    for (Symbol *s = G->first; s; s = s->next) {
        if (s->kind != SK_CLASS) continue;
        if (st_reaches(s->scope, s->scope))
            ERROR_AT("E09", s->line, s->col,
                     "class '%s' takes part in a circular inheritance chain", s->name);
    }

    for (Symbol *s = G->first; s; s = s->next) {
        if (s->kind == SK_CLASS) {
            for (Symbol *m = s->scope->first; m; m = m->next) {
                if (m->kind == SK_VARIABLE)
                    check_type_name(&m->type, "declaration", m->name, m->line, m->col);
                if (m->kind == SK_FUNCTION) {
                    check_type_name(&m->type, "return type", m->name, m->line, m->col);
                    for (int i = 0; i < m->nparams; i++)
                        check_type_name(&m->param[i], "parameter", m->param_name[i],
                                        m->line, m->col);
                    if (m->declared && !m->defined)
                        ERROR_AT("E11", m->line, m->col,
                                 "member function '%s::%s' is declared but never defined",
                                 s->name, m->name);
                }
            }
        } else if (s->kind == SK_FUNCTION || s->kind == SK_MAIN) {
            check_type_name(&s->type, "return type", s->name, s->line, s->col);
            for (int i = 0; i < s->nparams; i++)
                check_type_name(&s->param[i], "parameter", s->param_name[i], s->line, s->col);
        }
        if (s->scope && strcmp(s->scope->kind, "function") == 0)
            for (Symbol *v = s->scope->first; v; v = v->next)
                check_type_name(&v->type, "declaration", v->name, v->line, v->col);
    }
}

/* Function being checked */
typedef struct {
    SymTable *scope;
    SymTable *class_ctx;
    Symbol   *func;
    int       saw_return;
    int       is_main;
} Ctx;

static TypeInfo check_expr (Node *e, Ctx *c);
static TypeInfo check_chain(Node *ch, Ctx *c, int as_lvalue, int as_stmt);
static void     check_stmt (Node *s, Ctx *c);

/* Check subscripts (E17) */
static void check_indices(Node *ixl, Ctx *c, const char *name)
{
    for (int i = 0; i < ast_count(ixl); i++) {
        TypeInfo it = check_expr(ixl->kid[i], c);
        if (is_error_t(&it)) continue;
        if (strcmp(it.base, "integer") != 0 || it.ndim != 0)
            ERROR_AT("E17", ixl->kid[i]->line, ixl->kid[i]->col,
                     "subscript of '%s' has type '%s'; an integer is required",
                     name, ti_text(&it));
    }
}

/* Check call arguments */
static void check_args(Node *args, Symbol *fn, Ctx *c, int line, int col)
{
    int n = ast_count(args);
    if (n != fn->nparams)
        ERROR_AT("E20", line, col,
                 "'%s' expects %d argument(s) but %d %s given",
                 fn->name, fn->nparams, n, n == 1 ? "was" : "were");

    int lim = n < fn->nparams ? n : fn->nparams;
    for (int i = 0; i < lim; i++) {
        TypeInfo at = check_expr(args->kid[i], c);
        int ok = assign_ok(&fn->param[i], &at);
        if (ok == 0)
            ERROR_AT("E21", args->kid[i]->line, args->kid[i]->col,
                     "argument %d of '%s' has type '%s' but parameter '%s' is '%s'",
                     i + 1, fn->name, ti_text(&at), fn->param_name[i],
                     ti_text(&fn->param[i]));
        else if (ok == 2)
            WARN_AT("W03", args->kid[i]->line, args->kid[i]->col,
                    "argument %d of '%s' is widened from 'integer' to 'float'", i + 1, fn->name);
    }
    for (int i = lim; i < n; i++) check_expr(args->kid[i], c);
}

/* Check an access chain a.b[i].f(x) */
static TypeInfo check_chain(Node *ch, Ctx *c, int as_lvalue, int as_stmt)
{
    TypeInfo cur = T_ERR();
    SymTable *cur_class = NULL;
    int n = ast_count(ch);

    for (int i = 0; i < n; i++) {
        Node *el = ch->kid[i];
        if (!el) return T_ERR();
        int last = (i == n - 1);
        int is_call = (el->kind == N_ELEM_CALL);
        Symbol *s = NULL;
        SymTable *found_in = NULL;

        if (i == 0) {
            s = st_lookup(c->scope, el->sval, &found_in);
            if (!s) {
                if (is_call)
                    ERROR_AT("E02", el->line, el->col,
                             "call to '%s', which is not a declared function", el->sval);
                else
                    ERROR_AT("E01", el->line, el->col,
                             "'%s' is not declared in this scope", el->sval);
                return T_ERR();
            }
            if (is_call && s->kind != SK_FUNCTION) {
                ERROR_AT("E22", el->line, el->col,
                         "'%s' is a %s, it cannot be called", el->sval,
                         s->kind == SK_CLASS ? "class" : "variable");
                return T_ERR();
            }
            if (!is_call && s->kind == SK_FUNCTION) {
                ERROR_AT("E23", el->line, el->col,
                         "'%s' is a function; it cannot be used as a variable "
                         "(a call needs '( )')", el->sval);
                return T_ERR();
            }
            if (!is_call && s->kind == SK_CLASS) {
                ERROR_AT("E23", el->line, el->col,
                         "'%s' is a class name, not a variable", el->sval);
                return T_ERR();
            }
        } else {
            if (is_error_t(&cur)) return T_ERR();
            if (cur.ndim > 0) {
                ERROR_AT("E24", el->line, el->col,
                         "'%s' is applied to a value of array type '%s'; "
                         "the array must be subscripted first", el->sval, ti_text(&cur));
                return T_ERR();
            }
            if (!cur_class) {
                ERROR_AT("E24", el->line, el->col,
                         "'%s' is not a class type, so it has no member '%s'",
                         ti_text(&cur), el->sval);
                return T_ERR();
            }
            s = st_member(cur_class, el->sval, &found_in);
            if (!s) {
                ERROR_AT("E25", el->line, el->col,
                         "class '%s' has no member '%s'", cur_class->name, el->sval);
                return T_ERR();
            }
            if (is_call && s->kind != SK_FUNCTION) {
                ERROR_AT("E22", el->line, el->col,
                         "member '%s' is a variable, it cannot be called", el->sval);
                return T_ERR();
            }
            if (!is_call && s->kind == SK_FUNCTION) {
                ERROR_AT("E23", el->line, el->col,
                         "member '%s' is a function; it cannot be used as a variable", el->sval);
                return T_ERR();
            }
        }

        if (!strcmp(s->visibility, "private") && found_in &&
            !strcmp(found_in->kind, "class") && c->class_ctx != found_in)
            ERROR_AT("E26", el->line, el->col,
                     "member '%s' is private to class '%s' and cannot be used here",
                     el->sval, found_in->name);

        s->used = 1;

        if (is_call) {
            check_args(ast_kid(el, 0), s, c, el->line, el->col);
            cur = s->type;
            if (!strcmp(cur.base, "void") && !(last && as_stmt)) {
                ERROR_AT("E27", el->line, el->col,
                         "'%s' returns void; its result cannot be used in an expression",
                         el->sval);
                return T_ERR();
            }
        } else {
            Node *ixl = ast_kid(el, 0);
            int k = ast_count(ixl);
            check_indices(ixl, c, el->sval);
            if (k > s->type.ndim) {
                if (s->type.ndim == 0)
                    ERROR_AT("E19", el->line, el->col,
                             "'%s' has type '%s' and is not an array, so it cannot be subscripted",
                             el->sval, ti_text(&s->type));
                else
                    ERROR_AT("E18", el->line, el->col,
                             "'%s' has %d dimension(s) but %d subscript(s) were written",
                             el->sval, s->type.ndim, k);
                return T_ERR();
            }
            if (k > 0 && k < s->type.ndim && !last)
                WARN_AT("W08", el->line, el->col,
                        "'%s' is subscripted %d time(s) but has %d dimension(s); "
                        "the result is still an array", el->sval, k, s->type.ndim);
            cur = type_index(&s->type, k);
        }

        cur_class = (cur.ndim == 0 && !is_prim(cur.base) && strcmp(cur.base, "void"))
                    ? st_class(cur.base) : NULL;

        if (last) {
            if (as_lvalue) {
                if (is_call) {
                    ERROR_AT("E23", el->line, el->col,
                             "the target of an assignment must be a variable, not a call");
                    return T_ERR();
                }
            }
            if (as_stmt && !is_call)
                ERROR_AT("E22", el->line, el->col,
                         "'%s' is a variable; a statement of this form must be a call",
                         el->sval);
        }
    }
    strncpy(ch->etype, ti_text(&cur), AST_TYPE - 1);
    ch->etype[AST_TYPE - 1] = '\0';
    return cur;
}

/* Type of an expression (DFS postorder) */
static TypeInfo check_expr(Node *e, Ctx *c)
{
    if (!e) return T_ERR();
    TypeInfo r;

    switch (e->kind) {
    case N_INTLIT:   r = T_INT(); break;
    case N_FLOATLIT: r = ti_make("float", 0); break;
    case N_CHAIN:    r = check_chain(e, c, 0, 0); break;

    case N_ADDOP:
    case N_MULTOP: {
        TypeInfo a = check_expr(ast_kid(e, 0), c);
        TypeInfo b = check_expr(ast_kid(e, 1), c);
        int logical = !strcmp(e->sval, "and") || !strcmp(e->sval, "or");
        if (is_error_t(&a) || is_error_t(&b)) { r = T_ERR(); break; }

        if (logical) {
            if (!is_num(&a) || !is_num(&b) ||
                strcmp(a.base, "integer") || strcmp(b.base, "integer")) {
                ERROR_AT("E16", e->line, e->col,
                         "operator '%s' needs integer operands but was given '%s' and '%s'",
                         e->sval, ti_text(&a), ti_text(&b));
                r = T_ERR(); break;
            }
            r = T_INT(); break;
        }
        if (!is_num(&a) || !is_num(&b)) {
            ERROR_AT("E15", e->line, e->col,
                     "operator '%s' cannot be applied to '%s' and '%s'",
                     e->sval, ti_text(&a), ti_text(&b));
            r = T_ERR(); break;
        }
        if (strcmp(a.base, b.base) != 0)
            WARN_AT("W03", e->line, e->col,
                    "mixed arithmetic: '%s' %s '%s'; the integer operand is widened to float",
                    ti_text(&a), e->sval, ti_text(&b));
        r = type_max(&a, &b);
        break;
    }

    case N_RELOP: {
        TypeInfo a = check_expr(ast_kid(e, 0), c);
        TypeInfo b = check_expr(ast_kid(e, 1), c);
        if (is_error_t(&a) || is_error_t(&b)) { r = T_ERR(); break; }
        if (!is_num(&a) || !is_num(&b)) {
            ERROR_AT("E15", e->line, e->col,
                     "operator '%s' cannot compare '%s' with '%s'",
                     e->sval, ti_text(&a), ti_text(&b));
            r = T_ERR(); break;
        }
        if (strcmp(a.base, b.base) != 0)
            WARN_AT("W03", e->line, e->col,
                    "comparison of '%s' with '%s' widens the integer operand to float",
                    ti_text(&a), ti_text(&b));
        r = T_INT();
        break;
    }

    case N_NOT: {
        TypeInfo a = check_expr(ast_kid(e, 0), c);
        if (is_error_t(&a)) { r = T_ERR(); break; }
        if (!is_num(&a) || strcmp(a.base, "integer")) {
            ERROR_AT("E16", e->line, e->col,
                     "operator 'not' needs an integer operand but was given '%s'", ti_text(&a));
            r = T_ERR(); break;
        }
        r = T_INT();
        break;
    }

    case N_SIGN: {
        TypeInfo a = check_expr(ast_kid(e, 0), c);
        if (is_error_t(&a)) { r = T_ERR(); break; }
        if (!is_num(&a)) {
            ERROR_AT("E15", e->line, e->col,
                     "unary '%s' cannot be applied to '%s'", e->sval, ti_text(&a));
            r = T_ERR(); break;
        }
        r = a;
        break;
    }

    default:
        r = T_ERR();
        break;
    }

    strncpy(e->etype, ti_text(&r), AST_TYPE - 1);
    e->etype[AST_TYPE - 1] = '\0';
    return r;
}

/* Check a statement list */
static void check_stmt_list(Node *list, Ctx *c)
{
    int returned_at = 0;
    for (int i = 0; i < ast_count(list); i++) {
        Node *s = list->kid[i];
        if (!s) continue;
        if (returned_at && s->line)
            WARN_AT("W09", s->line, s->col,
                    "this statement can never be reached; the block already returned at line %d",
                    returned_at);
        check_stmt(s, c);
        if (s->kind == N_RETURN && !returned_at) returned_at = s->line;
    }
}

/* Check one statement */
static void check_stmt(Node *s, Ctx *c)
{
    if (!s) return;
    switch (s->kind) {

    case N_BLOCK:
        check_stmt_list(ast_kid(s, 0), c);
        break;

    case N_ASSIGN: {
        TypeInfo l = check_chain(ast_kid(s, 0), c, 1, 0);
        TypeInfo r = check_expr(ast_kid(s, 1), c);
        int ok = assign_ok(&l, &r);
        if (ok == 0)
            ERROR_AT("E14", s->line, s->col,
                     "cannot assign a value of type '%s' to a target of type '%s'",
                     ti_text(&r), ti_text(&l));
        else if (ok == 2)
            WARN_AT("W03", s->line, s->col,
                    "assignment widens 'integer' to 'float'");
        else if (l.ndim > 0)
            WARN_AT("W10", s->line, s->col,
                    "whole-array assignment of '%s'; every element is copied",
                    ti_text(&l));
        break;
    }

    case N_IF:
        check_expr(ast_kid(s, 0), c);
        check_stmt(ast_kid(s, 1), c);
        check_stmt(ast_kid(s, 2), c);
        break;

    case N_WHILE:
        check_expr(ast_kid(s, 0), c);
        check_stmt(ast_kid(s, 1), c);
        break;

    case N_READ: {
        TypeInfo t = check_chain(ast_kid(s, 0), c, 1, 0);
        if (!is_error_t(&t) && !is_num(&t))
            ERROR_AT("E29", s->line, s->col,
                     "read() needs a variable of type integer or float, not '%s'", ti_text(&t));
        break;
    }

    case N_WRITE: {
        TypeInfo t = check_expr(ast_kid(s, 0), c);
        if (!is_error_t(&t) && !is_num(&t))
            ERROR_AT("E30", s->line, s->col,
                     "write() can only print an integer or a float, not '%s'", ti_text(&t));
        break;
    }

    case N_RETURN: {
        TypeInfo t = check_expr(ast_kid(s, 0), c);
        c->saw_return = 1;
        if (c->is_main) {
            WARN_AT("W11", s->line, s->col,
                    "'main' has no declared return type; the returned value is discarded");
            break;
        }
        if (!strcmp(c->func->type.base, "void")) {
            ERROR_AT("E27", s->line, s->col,
                     "function '%s' is declared void but returns a value of type '%s'",
                     c->func->name, ti_text(&t));
            break;
        }
        int ok = assign_ok(&c->func->type, &t);
        if (ok == 0)
            ERROR_AT("E27", s->line, s->col,
                     "function '%s' returns '%s' but this return yields '%s'",
                     c->func->name, ti_text(&c->func->type), ti_text(&t));
        else if (ok == 2)
            WARN_AT("W03", s->line, s->col,
                    "returned value is widened from 'integer' to 'float'");
        break;
    }

    case N_CALL_STMT:
        check_chain(ast_kid(s, 0), c, 0, 1);
        break;

    default:
        break;
    }
}

/* Check a function body */
static void check_body(Node *body, Symbol *fn, SymTable *class_ctx, int is_main)
{
    Ctx c;
    c.scope      = fn->scope;
    c.class_ctx  = class_ctx;
    c.func       = fn;
    c.saw_return = 0;
    c.is_main    = is_main;

    check_stmt_list(ast_kid(body, 1), &c);

    if (!is_main && strcmp(fn->type.base, "void") != 0 &&
        !is_error_t(&fn->type) && !c.saw_return)
        ERROR_AT("E28", fn->def_line, fn->def_col,
                 "function '%s' must return '%s' but its body has no return statement",
                 fn->name, ti_text(&fn->type));
}

/* Pass 2: check every function body */
static void sem_pass2(Node *root)
{
    phase = PH_TYPE;
    G = st_global();

    Node *funcs = ast_kid(root, 1);
    for (int i = 0; i < ast_count(funcs); i++) {
        Node *f = funcs->kid[i];
        Node *body = ast_kid(f, 2);
        if (!f || !body) continue;

        if (f->sval2[0]) {
            SymTable *ct = st_class(f->sval2);
            Symbol *fn = ct ? st_local(ct, f->sval) : NULL;
            if (!fn || fn->kind != SK_FUNCTION || fn->def_line != f->line) continue;
            check_body(body, fn, ct, 0);
        } else {
            Symbol *fn = st_local(G, f->sval);
            if (!fn || fn->kind != SK_FUNCTION || fn->def_line != f->line) continue;
            check_body(body, fn, NULL, 0);
        }
    }

    Symbol *ms = st_local(G, "main");
    if (ms) check_body(ast_kid(ast_kid(root, 2), 0), ms, NULL, 1);
}

/* Warn about unused declarations */
static void sem_warnings(void)
{
    phase = PH_TYPE;

    for (Symbol *s = G->first; s; s = s->next) {
        if (s->kind == SK_CLASS) {
            if (!s->used)
                WARN_AT("W04", s->line, s->col,
                        "class '%s' is declared but never used as a type", s->name);
            for (Symbol *m = s->scope->first; m; m = m->next) {
                if (m->kind == SK_VARIABLE && !m->used)
                    WARN_AT("W01", m->line, m->col,
                            "data member '%s::%s' is declared but never used",
                            s->name, m->name);
                if (m->kind == SK_FUNCTION && m->defined && !m->used)
                    WARN_AT("W05", m->line, m->col,
                            "member function '%s::%s' is never called", s->name, m->name);
                if (m->scope)
                    for (Symbol *v = m->scope->first; v; v = v->next)
                        if ((v->kind == SK_VARIABLE || v->kind == SK_PARAM) && !v->used)
                            WARN_AT("W01", v->line, v->col,
                                    "%s '%s' of '%s::%s' is declared but never used",
                                    v->kind == SK_PARAM ? "parameter" : "local variable",
                                    v->name, s->name, m->name);
            }
            continue;
        }
        if (s->kind == SK_FUNCTION && !s->used)
            WARN_AT("W05", s->line, s->col,
                    "function '%s' is defined but never called", s->name);
        if (s->scope)
            for (Symbol *v = s->scope->first; v; v = v->next)
                if ((v->kind == SK_VARIABLE || v->kind == SK_PARAM) && !v->used)
                    WARN_AT("W01", v->line, v->col,
                            "%s '%s' of '%s' is declared but never used",
                            v->kind == SK_PARAM ? "parameter" : "local variable",
                            v->name, s->name);
    }
}

/* Run the semantic analyser */
void sem_analyse(Node *root)
{
    if (!root) return;
    sem_pass1(root);
    sem_link();
    sem_pass2(root);
    sem_warnings();
}
