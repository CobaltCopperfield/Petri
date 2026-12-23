#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "codegen.h"

FuncIR *ir_first = NULL;
static FuncIR *ir_last = NULL;
static FuncIR *F;
static int     cur_line;

/* Small operand constructors */
static Opd o_none(void)     { Opd o; memset(&o, 0, sizeof o); return o; }
static Opd o_int(long v)    { Opd o = o_none(); o.kind = OK_INT; o.ival = v; return o; }
static Opd o_flt(double v)  { Opd o = o_none(); o.kind = OK_FLT; o.fval = v; return o; }
static Opd o_var(Symbol *s) { Opd o = o_none(); o.kind = OK_VAR; o.sym = s; return o; }
static Opd o_label(int n)   { Opd o = o_none(); o.kind = OK_LABEL; o.ival = n; return o; }

/* newTemp() */
Opd opd_temp(FuncIR *f, VType typ)
{
    if (f->nt == f->capt) {
        f->capt = f->capt ? f->capt * 2 : 32;
        f->t = realloc(f->t, f->capt * sizeof(Temp));
    }
    Temp *t = &f->t[f->nt++];
    memset(t, 0, sizeof *t);
    t->id  = f->nt;
    t->typ = typ;
    Opd o = o_none();
    o.kind = OK_TEMP;
    o.ival = t->id;
    return o;
}

/* Machine type of an operand */
VType opd_type(FuncIR *f, const Opd *o)
{
    switch (o->kind) {
    case OK_FLT:  return T_FLT;
    case OK_TEMP: return f->t[o->ival - 1].typ;
    case OK_VAR:
        if (o->sym->by_ref || !mem_is_scalar(&o->sym->type)) return T_ADDR;
        return mem_is_float(&o->sym->type) ? T_FLT : T_INT;
    default:      return T_INT;
    }
}

/* newTemp / newLabel */
static Opd new_temp(VType typ) { return opd_temp(F, typ); }
static int new_label(void)     { return ++F->nlabels; }

/* Append one quadruple */
static Quad *gen(QOp op, VType typ, Opd res, Opd a, Opd b)
{
    if (F->nq == F->capq) {
        F->capq = F->capq ? F->capq * 2 : 64;
        F->q = realloc(F->q, F->capq * sizeof(Quad));
    }
    Quad *q = &F->q[F->nq++];
    memset(q, 0, sizeof *q);
    q->op = op; q->typ = typ; q->res = res; q->a = a; q->b = b;
    q->line = cur_line;
    return q;
}

/* Expression result */
typedef struct { Opd o; TypeInfo t; } Val;

/* L-value of an access chain */
typedef enum {
    LV_NONE,
    LV_VAR,
    LV_LOC,
    LV_PTR,
    LV_VAL
} LvKind;

typedef struct {
    LvKind   kind;
    Opd      base;
    Opd      idx;
    long     off;
    TypeInfo t;
    Opd      bound;
} LVal;

/* Object type */
static int is_class_t(const TypeInfo *t)
{
    return t->ndim == 0 && strcmp(t->base, "integer") && strcmp(t->base, "float")
           && strcmp(t->base, "void");
}

/* Machine type of a source type */
static VType vtype_of(const TypeInfo *t)
{
    if (!mem_is_scalar(t)) return T_ADDR;
    return mem_is_float(t) ? T_FLT : T_INT;
}

/* Type after k subscripts */
static TypeInfo type_index(const TypeInfo *t, int k)
{
    TypeInfo r = *t;
    if (k > r.ndim) k = r.ndim;
    for (int i = 0; i + k < r.ndim; i++) r.dim[i] = r.dim[i + k];
    r.ndim -= k;
    return r;
}

/* Byte offset of an LV_LOC as one operand */
static Opd loc_offset(LVal *lv)
{
    if (lv->idx.kind == OK_NONE) return o_int(lv->off);
    if (lv->off == 0) return lv->idx;
    Opd t = new_temp(T_INT);
    gen(Q_ADD, T_INT, t, lv->idx, o_int(lv->off));
    return t;
}

/* Address of an LV_PTR */
static Opd ptr_address(LVal *lv)
{
    if (lv->off == 0) return lv->base;
    Opd t = new_temp(T_ADDR);
    gen(Q_ADD, T_ADDR, t, lv->base, o_int(lv->off));
    return t;
}

/* Address of an l-value */
static Opd lv_addr(LVal *lv)
{
    if (lv->kind == LV_PTR) return ptr_address(lv);
    Opd t = new_temp(T_ADDR);
    gen(Q_ADDR, T_ADDR, t, lv->base, o_none());
    if (lv->kind == LV_LOC) {
        Opd off = loc_offset(lv);
        if (!(off.kind == OK_INT && off.ival == 0)) {
            Opd t2 = new_temp(T_ADDR);
            gen(Q_ADD, T_ADDR, t2, t, off);
            t = t2;
        }
    }
    return t;
}

/* Value of an l-value */
static Val lv_rvalue(LVal *lv)
{
    Val v; v.t = lv->t; v.o = o_none();
    if (lv->kind == LV_VAL || lv->kind == LV_NONE) { v.o = lv->base; return v; }
    if (!mem_is_scalar(&lv->t)) { v.o = lv_addr(lv); return v; }
    if (lv->kind == LV_VAR) { v.o = lv->base; return v; }
    VType ty = vtype_of(&lv->t);
    Opd t = new_temp(ty);
    if (lv->kind == LV_LOC) {
        Opd off = loc_offset(lv);
        gen(Q_INDEX, ty, t, lv->base, off);
    } else {
        Opd p = ptr_address(lv);
        gen(Q_DEREF, ty, t, p, o_none());
    }
    v.o = t;
    return v;
}

/* Integer to float */
static Val to_float(Val v)
{
    if (!strcmp(v.t.base, "float")) return v;
    Val r; r.t = ti_make("float", 0);
    if (v.o.kind == OK_INT) { r.o = o_flt((double)v.o.ival); return r; }
    r.o = new_temp(T_FLT);
    gen(Q_I2F, T_FLT, r.o, v.o, o_none());
    return r;
}

/* Convert to the destination type */
static Val coerce(Val v, const TypeInfo *dst)
{
    if (mem_is_float(dst) && !strcmp(v.t.base, "integer") && v.t.ndim == 0)
        return to_float(v);
    return v;
}

static Val  gen_expr(Node *e);
static LVal gen_chain(Node *ch);

/* Run-time bound passed for an a[] parameter */
static Opd arg_bound(Node *arg, const TypeInfo *at)
{
    if (at->ndim > 0 && at->dim[0] >= 0) return o_int(at->dim[0]);
    if (arg->kind == N_CHAIN && arg->nkid == 1) {
        Symbol *s = st_lookup(F->scope, arg->kid[0]->sval, NULL);
        if (s && s->bound) return o_var(s->bound);
    }
    return o_int(0);
}

static LVal gen_call(Symbol *fn, Node *args, Opd thisp, int is_member, int line)
{
    Opd   act[SYM_MAXPAR + 2];
    VType aty[SYM_MAXPAR + 2];
    int   n = 0;
    LVal r; memset(&r, 0, sizeof r);
    r.t = fn->type;

    if (is_member) { act[n] = thisp; aty[n++] = T_ADDR; }

    Symbol *buf = NULL;
    if (is_class_t(&fn->type)) {
        buf = mem_new_slot(F->scope, "<retbuf>", fn->type, mem_type_size(&fn->type));
        Opd t = new_temp(T_ADDR);
        gen(Q_ADDR, T_ADDR, t, o_var(buf), o_none());
        act[n] = t; aty[n++] = T_ADDR;
    }

    /* Evaluate all arguments first */
    for (int i = 0; i < ast_count(args) && i < fn->nparams; i++) {
        const TypeInfo *P = &fn->param[i];
        Val v = gen_expr(args->kid[i]);
        if (mem_is_scalar(P)) {
            v = coerce(v, P);
            act[n] = v.o; aty[n++] = vtype_of(P);
        } else {
            Opd a = v.o;
            if (is_class_t(P) && is_class_t(&v.t)) {
                int so = mem_suboffset(st_class(v.t.base), st_class(P->base));
                if (so > 0) {
                    Opd t = new_temp(T_ADDR);
                    gen(Q_ADD, T_ADDR, t, a, o_int(so));
                    a = t;
                }
            }
            act[n] = a; aty[n++] = T_ADDR;
            if (P->ndim > 0 && P->dim[0] < 0)
                act[n++] = arg_bound(args->kid[i], &v.t), aty[n - 1] = T_INT;
        }
    }

    cur_line = line;
    /* store actuals */
    int k = 0;
    for (Symbol *p = fn->scope ? fn->scope->first : NULL; p && k < n; p = p->next) {
        if (p->kind != SK_PARAM) continue;
        Quad *q = gen(Q_PARAM, aty[k], o_none(), act[k], o_none());
        q->n = p->offset - 16;
        k++;
    }
    VType rty = vtype_of(&fn->type);
    Opd res = o_none();
    if (mem_is_scalar(&fn->type)) res = new_temp(rty);
    Quad *q = gen(Q_CALL, rty, res, o_none(), o_none());
    strncpy(q->callee, fn->label, SCOPE_NAME - 1);
    q->nparams = n;
    q->n = fn->size;

    if (mem_is_scalar(&fn->type)) { r.kind = LV_VAL; r.base = res; }
    else if (buf) { r.kind = LV_LOC; r.base = o_var(buf); r.idx = o_none(); r.off = 0; }
    else r.kind = LV_NONE;
    return r;
}

/* Array subscripts (row-major) */
static LVal gen_index(LVal lv, Node *ixl, const char *name, int line, int col)
{
    int k = ast_count(ixl);
    if (k == 0) return lv;
    TypeInfo t = lv.t;
    long esz = mem_elem_size(&t);

    for (int i = 0; i < k; i++) {
        long w = esz;
        for (int j = i + 1; j < t.ndim; j++) {
            if (t.dim[j] < 0) {
                sem_diag(SEV_ERROR, PH_CODEGEN, "E32", line, col,
                         "'%s' has an unspecified inner bound '[]' (dimension %d), "
                         "so the address of an element cannot be computed", name, j + 1);
                w = 0;
                break;
            }
            w *= t.dim[j];
        }
        Node *ie = ixl->kid[i];
        Val v = gen_expr(ie);
        cur_line = ie->line ? ie->line : line;
        int bound = t.dim[i];
        /* bound of a[] is checked at run time */
        Opd rbound = (i == 0 && bound < 0) ? lv.bound : o_none();

        if (v.o.kind == OK_INT && rbound.kind == OK_NONE &&
            (bound < 0 || (v.o.ival >= 0 && v.o.ival < bound))) {
            lv.off += v.o.ival * w;
            continue;
        }
        if (v.o.kind == OK_INT && bound >= 0)
            sem_diag(SEV_WARNING, PH_CODEGEN, "W12", ie->line, ie->col,
                     "subscript %ld of '%s' is outside 0..%d; the program will stop "
                     "with a range error here", v.o.ival, name, bound - 1);
        if (bound >= 0) {
            Quad *q = gen(Q_CHECK, T_INT, o_none(), v.o, o_none());
            q->n = bound;
        } else if (rbound.kind != OK_NONE) {
            gen(Q_CHECK, T_INT, o_none(), v.o, rbound);
        }
        Opd s = v.o;
        if (w != 1) {
            s = new_temp(T_INT);
            gen(Q_MUL, T_INT, s, v.o, o_int(w));
        }
        if (lv.kind == LV_LOC) {
            if (lv.idx.kind == OK_NONE) lv.idx = s;
            else {
                Opd t2 = new_temp(T_INT);
                gen(Q_ADD, T_INT, t2, lv.idx, s);
                lv.idx = t2;
            }
        } else {
            Opd p = new_temp(T_ADDR);
            gen(Q_ADD, T_ADDR, p, lv.base, s);
            lv.base = p;
        }
    }
    lv.t = type_index(&t, k);
    lv.bound = o_none();
    return lv;
}

/* Code for an access chain */
static LVal gen_chain(Node *ch)
{
    LVal lv; memset(&lv, 0, sizeof lv);
    SymTable *cur_class = NULL;

    for (int i = 0; i < ast_count(ch); i++) {
        Node *el = ch->kid[i];
        int is_call = (el->kind == N_ELEM_CALL);
        SymTable *found_in = NULL;
        Symbol *s;
        cur_line = el->line;

        if (i == 0) {
            s = st_lookup(F->scope, el->sval, &found_in);
            if (!s) return lv;
            int member = found_in && !strcmp(found_in->kind, "class");
            Symbol *self = st_local(F->scope, "<this>");
            if (is_call) {
                Opd thisp = o_none();
                if (member) {
                    thisp = o_var(self);
                    int so = mem_suboffset(F->class_ctx, found_in);
                    if (so > 0) {
                        Opd t = new_temp(T_ADDR);
                        gen(Q_ADD, T_ADDR, t, thisp, o_int(so));
                        thisp = t;
                    }
                }
                lv = gen_call(s, ast_kid(el, 0), thisp, member, el->line);
            } else if (member) {
                lv.kind = LV_PTR;
                lv.base = o_var(self);
                lv.off  = mem_suboffset(F->class_ctx, found_in) + s->offset;
                lv.t    = s->type;
            } else if (s->kind == SK_PARAM && s->by_ref) {
                lv.kind = LV_PTR;
                lv.base = o_var(s);
                lv.off  = 0;
                lv.t    = s->type;
                if (s->bound) lv.bound = o_var(s->bound);
            } else if (mem_is_scalar(&s->type)) {
                lv.kind = LV_VAR;
                lv.base = o_var(s);
                lv.t    = s->type;
            } else {
                lv.kind = LV_LOC;
                lv.base = o_var(s);
                lv.idx  = o_none();
                lv.off  = 0;
                lv.t    = s->type;
            }
        } else {
            s = st_member(cur_class, el->sval, &found_in);
            if (!s) return lv;
            long so = mem_suboffset(cur_class, found_in);
            if (is_call) {
                LVal obj = lv; obj.off += so;
                Opd thisp = lv_addr(&obj);
                lv = gen_call(s, ast_kid(el, 0), thisp, 1, el->line);
            } else {
                lv.off += so + s->offset;
                lv.t = s->type;
            }
        }
        if (!is_call) lv = gen_index(lv, ast_kid(el, 0), el->sval, el->line, el->col);
        cur_class = is_class_t(&lv.t) ? st_class(lv.t.base) : NULL;
    }
    return lv;
}

/* Operator text -> quadruple operator */
static QOp relop_of(const char *s)
{
    if (!strcmp(s, "=="))  return Q_EQ;
    if (!strcmp(s, "<>"))  return Q_NE;
    if (!strcmp(s, "<"))   return Q_LT;
    if (!strcmp(s, ">"))   return Q_GT;
    if (!strcmp(s, "<="))  return Q_LE;
    return Q_GE;
}

/* Arithmetic operator */
static QOp arith_of(const char *s)
{
    if (!strcmp(s, "+"))   return Q_ADD;
    if (!strcmp(s, "-"))   return Q_SUB;
    if (!strcmp(s, "*"))   return Q_MUL;
    if (!strcmp(s, "/"))   return Q_DIV;
    if (!strcmp(s, "and")) return Q_AND;
    return Q_OR;
}

/* Constant helpers */
static int    is_const(const Opd *o) { return o->kind == OK_INT || o->kind == OK_FLT; }
static double cval(const Opd *o)     { return o->kind == OK_INT ? (double)o->ival : o->fval; }

/* Value of a comparison of two constants */
static int rel_fold(QOp op, double x, double y)
{
    switch (op) {
    case Q_EQ: return x == y; case Q_NE: return x != y;
    case Q_LT: return x <  y; case Q_GT: return x >  y;
    case Q_LE: return x <= y; default:   return x >= y;
    }
}

/* Code for an expression (DFS postorder) */
static Val gen_expr(Node *e)
{
    Val v; v.o = o_none(); v.t = ti_make("integer", 0);
    if (!e) return v;

    switch (e->kind) {
    case N_INTLIT:   v.o = o_int(e->ival); return v;
    case N_FLOATLIT: v.o = o_flt(e->fval); v.t = ti_make("float", 0); return v;

    case N_CHAIN: {
        LVal lv = gen_chain(e);
        return lv_rvalue(&lv);
    }

    case N_ADDOP: case N_MULTOP: {
        Val a = gen_expr(ast_kid(e, 0));
        Val b = gen_expr(ast_kid(e, 1));
        cur_line = e->line;
        QOp op = arith_of(e->sval);

        if (op == Q_AND || op == Q_OR) {
            if (a.o.kind == OK_INT && b.o.kind == OK_INT) {
                v.o = o_int(op == Q_AND ? (a.o.ival && b.o.ival) : (a.o.ival || b.o.ival));
                return v;
            }
            v.o = new_temp(T_INT);
            gen(op, T_INT, v.o, a.o, b.o);
            return v;
        }
        int flt = !strcmp(a.t.base, "float") || !strcmp(b.t.base, "float");
        if (flt) { a = to_float(a); b = to_float(b); v.t = ti_make("float", 0); }

        if (is_const(&a.o) && is_const(&b.o)) {
            if (flt) {
                double x = cval(&a.o), y = cval(&b.o), z;
                switch (op) { case Q_ADD: z = x + y; break; case Q_SUB: z = x - y; break;
                              case Q_MUL: z = x * y; break; default:    z = x / y; break; }
                if (!(op == Q_DIV && y == 0)) { v.o = o_flt(z); return v; }
            } else {
                long x = a.o.ival, y = b.o.ival, z = 0; int ok = 1;
                switch (op) { case Q_ADD: z = x + y; break; case Q_SUB: z = x - y; break;
                              case Q_MUL: z = x * y; break;
                              default: if (y) z = x / y; else ok = 0; break; }
                if (ok) { v.o = o_int((int)z); return v; }
            }
        }
        v.o = new_temp(flt ? T_FLT : T_INT);
        gen(op, flt ? T_FLT : T_INT, v.o, a.o, b.o);
        return v;
    }

    case N_RELOP: {
        Val a = gen_expr(ast_kid(e, 0));
        Val b = gen_expr(ast_kid(e, 1));
        cur_line = e->line;
        int flt = !strcmp(a.t.base, "float") || !strcmp(b.t.base, "float");
        if (flt) { a = to_float(a); b = to_float(b); }
        QOp op = relop_of(e->sval);
        if (is_const(&a.o) && is_const(&b.o)) {
            v.o = o_int(rel_fold(op, cval(&a.o), cval(&b.o)));
            return v;
        }
        v.o = new_temp(T_INT);
        gen(op, flt ? T_FLT : T_INT, v.o, a.o, b.o);
        return v;
    }

    case N_NOT: {
        Val a = gen_expr(ast_kid(e, 0));
        cur_line = e->line;
        if (a.o.kind == OK_INT) { v.o = o_int(!a.o.ival); return v; }
        v.o = new_temp(T_INT);
        gen(Q_NOT, T_INT, v.o, a.o, o_none());
        return v;
    }

    case N_SIGN: {
        Val a = gen_expr(ast_kid(e, 0));
        cur_line = e->line;
        if (!strcmp(e->sval, "+")) return a;
        if (a.o.kind == OK_INT) { a.o.ival = -a.o.ival; return a; }
        if (a.o.kind == OK_FLT) { a.o.fval = -a.o.fval; return a; }
        VType ty = !strcmp(a.t.base, "float") ? T_FLT : T_INT;
        v.t = a.t;
        v.o = new_temp(ty);
        gen(Q_MINUS, ty, v.o, a.o, o_none());
        return v;
    }

    default:
        return v;
    }
}

/* Statements */
static void gen_stmt(Node *s);

/* Statements of a block, in source order */
static void gen_stmt_list(Node *list)
{
    for (int i = 0; i < ast_count(list); i++) gen_stmt(list->kid[i]);
}

/* Condition: ifFalse jump */
static void gen_cond_jump(Node *cond, int false_label)
{
    cur_line = cond->line;
    if (cond->kind == N_RELOP) {
        Val a = gen_expr(ast_kid(cond, 0));
        Val b = gen_expr(ast_kid(cond, 1));
        cur_line = cond->line;
        int flt = !strcmp(a.t.base, "float") || !strcmp(b.t.base, "float");
        if (flt) { a = to_float(a); b = to_float(b); }
        QOp op = relop_of(cond->sval);
        if (is_const(&a.o) && is_const(&b.o)) {
            if (!rel_fold(op, cval(&a.o), cval(&b.o)))
                gen(Q_GOTO, T_INT, o_none(), o_label(false_label), o_none());
            return;
        }
        Quad *q = gen(Q_IFFALSE, flt ? T_FLT : T_INT, o_label(false_label), a.o, b.o);
        q->relop = op;
    }
}

/* Whole object or array copy */
static void gen_copy(Opd dst, Val src, const TypeInfo *dt, int line, int col)
{
    Opd sp = src.o;
    long bytes = mem_type_size(dt);
    if (is_class_t(dt) && is_class_t(&src.t)) {
        int so = mem_suboffset(st_class(src.t.base), st_class(dt->base));
        if (so > 0) {
            Opd t = new_temp(T_ADDR);
            gen(Q_ADD, T_ADDR, t, sp, o_int(so));
            sp = t;
        }
    } else {
        long sb = mem_type_size(&src.t);
        if (bytes < 0 || (sb >= 0 && sb < bytes)) bytes = sb;
    }
    if (bytes < 0) {
        sem_diag(SEV_ERROR, PH_CODEGEN, "E33", line, col,
                 "array assignment between arrays whose sizes are both unknown");
        return;
    }
    if (bytes == 0) return;
    Quad *q = gen(Q_MEMCPY, T_ADDR, dst, sp, o_none());
    q->n = bytes;
}

/* Code for one statement */
static void gen_stmt(Node *s)
{
    if (!s) return;
    if (s->line) cur_line = s->line;

    switch (s->kind) {
    case N_BLOCK:
        gen_stmt_list(ast_kid(s, 0));
        break;

    case N_ASSIGN: {
        LVal lv = gen_chain(ast_kid(s, 0));
        Val  r  = gen_expr(ast_kid(s, 1));
        cur_line = s->line;
        if (mem_is_scalar(&lv.t)) {
            VType ty = vtype_of(&lv.t);
            r = coerce(r, &lv.t);
            if (lv.kind == LV_VAR) {
                gen(Q_ASSIGN, ty, lv.base, r.o, o_none());
            } else if (lv.kind == LV_LOC) {
                Opd off = loc_offset(&lv);
                gen(Q_INDEXSTORE, ty, lv.base, r.o, off);
            } else {
                Opd p = ptr_address(&lv);
                gen(Q_STORE, ty, p, r.o, o_none());
            }
        } else {
            Opd dst = lv_addr(&lv);
            gen_copy(dst, r, &lv.t, s->line, s->col);
        }
        break;
    }

    case N_IF: {
        int l_else = new_label(), l_end = new_label();
        gen_cond_jump(ast_kid(s, 0), l_else);
        gen_stmt(ast_kid(s, 1));
        gen(Q_GOTO, T_INT, o_none(), o_label(l_end), o_none());
        gen(Q_LABEL, T_INT, o_none(), o_label(l_else), o_none());
        gen_stmt(ast_kid(s, 2));
        gen(Q_LABEL, T_INT, o_none(), o_label(l_end), o_none());
        break;
    }

    case N_WHILE: {
        int l_begin = new_label(), l_next = new_label();
        gen(Q_LABEL, T_INT, o_none(), o_label(l_begin), o_none());
        gen_cond_jump(ast_kid(s, 0), l_next);
        gen_stmt(ast_kid(s, 1));
        cur_line = s->line;
        gen(Q_GOTO, T_INT, o_none(), o_label(l_begin), o_none());
        gen(Q_LABEL, T_INT, o_none(), o_label(l_next), o_none());
        break;
    }

    case N_READ: {
        LVal lv = gen_chain(ast_kid(s, 0));
        cur_line = s->line;
        Opd p = lv_addr(&lv);
        gen(Q_READ, vtype_of(&lv.t), o_none(), p, o_none());
        break;
    }

    case N_WRITE: {
        Val v = gen_expr(ast_kid(s, 0));
        cur_line = s->line;
        gen(Q_WRITE, vtype_of(&v.t), o_none(), v.o, o_none());
        break;
    }

    case N_RETURN: {
        Val v = gen_expr(ast_kid(s, 0));
        cur_line = s->line;
        if (F->is_main) {
            gen(Q_RETURN, T_INT, o_none(), o_none(), o_none());
            break;
        }
        TypeInfo rt = F->fn->type;
        if (is_class_t(&rt)) {
            Opd dst = o_var(st_local(F->scope, "<ret>"));
            gen_copy(dst, v, &rt, s->line, s->col);
            gen(Q_RETURN, T_ADDR, o_none(), dst, o_none());
        } else {
            v = coerce(v, &rt);
            gen(Q_RETURN, vtype_of(&rt), o_none(), v.o, o_none());
        }
        break;
    }

    case N_CALL_STMT:
        gen_chain(ast_kid(s, 0));
        break;

    default:
        break;
    }
}

/* Translate one function */
static void gen_function(Symbol *fn, SymTable *class_ctx, Node *body, int is_main)
{
    FuncIR *f = calloc(1, sizeof *f);
    strncpy(f->label, fn->label, SCOPE_NAME - 1);
    if (class_ctx) snprintf(f->src_name, SCOPE_NAME, "%.120s::%.120s", class_ctx->name, fn->name);
    else           snprintf(f->src_name, SCOPE_NAME, "%s", fn->name);
    f->fn = fn;
    f->scope = fn->scope;
    f->class_ctx = class_ctx;
    f->is_main = is_main;
    if (ir_last) ir_last->next = f; else ir_first = f;
    ir_last = f;

    F = f;
    cur_line = fn->def_line ? fn->def_line : fn->line;
    gen_stmt_list(ast_kid(body, 1));
}

/* Pass 4: three-address code */
void tac_generate(Node *root)
{
    SymTable *G = st_global();
    Node *funcs = ast_kid(root, 1);
    for (int i = 0; i < ast_count(funcs); i++) {
        Node *f = funcs->kid[i];
        if (!f) continue;
        if (f->sval2[0]) {
            SymTable *ct = st_class(f->sval2);
            Symbol *fn = ct ? st_local(ct, f->sval) : NULL;
            if (fn) gen_function(fn, ct, ast_kid(f, 2), 0);
        } else {
            Symbol *fn = st_local(G, f->sval);
            if (fn) gen_function(fn, NULL, ast_kid(f, 2), 0);
        }
    }
    Symbol *ms = st_local(G, "main");
    if (ms) gen_function(ms, NULL, ast_kid(ast_kid(root, 2), 0), 1);

    /* count before optimisation */
    for (FuncIR *fn = ir_first; fn; fn = fn->next) fn->nq0 = fn->nq;
}

/* Operand as text */
const char *opd_text(const Opd *o)
{
    static char buf[8][160];
    static int turn = 0;
    turn = (turn + 1) % 8;
    char *b = buf[turn];
    const size_t BN = sizeof buf[0];
    switch (o->kind) {
    case OK_INT:   snprintf(b, BN, "%ld", o->ival); break;
    case OK_FLT:
        if (o->fval == (long)o->fval) snprintf(b, BN, "%.1f", o->fval);
        else                          snprintf(b, BN, "%g", o->fval);
        break;
    case OK_VAR:   snprintf(b, BN, "%s", o->sym ? o->sym->name : "?"); break;
    case OK_TEMP:  snprintf(b, BN, "t%ld", o->ival); break;
    case OK_LABEL: snprintf(b, BN, "L%ld", o->ival); break;
    default:       b[0] = '\0'; break;
    }
    return b;
}

/* Relational operator -> its source symbol */
static const char *relsym(QOp op)
{
    static const char *s[] = { "==", "<>", "<", ">", "<=", ">=" };
    return (op >= Q_EQ && op <= Q_GE) ? s[op - Q_EQ] : "?";
}

/* Operator names */
const char *op_name(const Quad *q)
{
    static char b[24];
    int f = q->typ == T_FLT;
    switch (q->op) {
    case Q_ADD:   return f ? "FADD"  : "ADD";
    case Q_SUB:   return f ? "FSUB"  : "SUB";
    case Q_MUL:   return f ? "FMULT" : "MULT";
    case Q_DIV:   return f ? "FDIV"  : "DIV";
    case Q_AND:   return "AND";
    case Q_OR:    return "OR";
    case Q_EQ: case Q_NE: case Q_LT: case Q_GT: case Q_LE: case Q_GE: {
        static const char *n[] = { "EQ", "NE", "LT", "GT", "LE", "GE" };
        snprintf(b, sizeof b, "%s%s", f ? "F" : "", n[q->op - Q_EQ]);
        return b;
    }
    case Q_MINUS: return f ? "FMINUS" : "MINUS";
    case Q_NOT:   return "NOT";
    case Q_I2F:   return "ITOF";
    case Q_ASSIGN: return "ASSIGN";
    case Q_ADDR:  return "ADDR";
    case Q_INDEX: return "INDEX";
    case Q_INDEXSTORE: return "INDEXSTORE";
    case Q_DEREF: return "DEREF";
    case Q_STORE: return "STORE";
    case Q_MEMCPY: return "MEMCPY";
    case Q_CHECK: return "CHECK";
    case Q_LABEL: return "LABEL";
    case Q_GOTO:  return "GOTO";
    case Q_IFFALSE:
        snprintf(b, sizeof b, "IFFALSE%s", relsym(q->relop));
        return b;
    case Q_PARAM: return "PARAM";
    case Q_CALL:  return "CALL";
    case Q_RETURN: return "RETURN";
    case Q_READ:  return "READ";
    case Q_WRITE: return "WRITE";
    default:      return "?";
    }
}

/* Three-address statement of a quadruple */
void quad_text(const Quad *q, char *b, size_t n)
{
    const char *fl = q->typ == T_FLT ? "f" : "";
    switch (q->op) {
    case Q_ADD: case Q_SUB: case Q_MUL: case Q_DIV: case Q_AND: case Q_OR: {
        static const char *s[] = { "+", "-", "*", "/", "and", "or" };
        snprintf(b, n, "%s = %s %s%s %s", opd_text(&q->res), opd_text(&q->a),
                 s[q->op - Q_ADD], fl, opd_text(&q->b));
        break;
    }
    case Q_EQ: case Q_NE: case Q_LT: case Q_GT: case Q_LE: case Q_GE:
        snprintf(b, n, "%s = %s %s%s %s", opd_text(&q->res), opd_text(&q->a),
                 relsym(q->op), fl, opd_text(&q->b));
        break;
    case Q_MINUS: snprintf(b, n, "%s = minus%s %s", opd_text(&q->res), fl, opd_text(&q->a)); break;
    case Q_NOT:   snprintf(b, n, "%s = not %s", opd_text(&q->res), opd_text(&q->a)); break;
    case Q_I2F:   snprintf(b, n, "%s = inttofloat %s", opd_text(&q->res), opd_text(&q->a)); break;
    case Q_ASSIGN: snprintf(b, n, "%s = %s", opd_text(&q->res), opd_text(&q->a)); break;
    case Q_ADDR:  snprintf(b, n, "%s = &%s", opd_text(&q->res), opd_text(&q->a)); break;
    case Q_INDEX: snprintf(b, n, "%s = %s[%s]", opd_text(&q->res), opd_text(&q->a), opd_text(&q->b)); break;
    case Q_INDEXSTORE:
        snprintf(b, n, "%s[%s] = %s", opd_text(&q->res), opd_text(&q->b), opd_text(&q->a));
        break;
    case Q_DEREF: snprintf(b, n, "%s = *%s", opd_text(&q->res), opd_text(&q->a)); break;
    case Q_STORE: snprintf(b, n, "*%s = %s", opd_text(&q->res), opd_text(&q->a)); break;
    case Q_MEMCPY:
        snprintf(b, n, "copy %ld bytes *%s = *%s", q->n, opd_text(&q->res), opd_text(&q->a));
        break;
    case Q_CHECK:
        if (q->b.kind != OK_NONE)
            snprintf(b, n, "check 0 <= %s < %s", opd_text(&q->a), opd_text(&q->b));
        else
            snprintf(b, n, "check 0 <= %s < %ld", opd_text(&q->a), q->n);
        break;
    case Q_LABEL: snprintf(b, n, "%s:", opd_text(&q->a)); break;
    case Q_GOTO:  snprintf(b, n, "goto %s", opd_text(&q->a)); break;
    case Q_IFFALSE:
        snprintf(b, n, "ifFalse %s %s%s %s goto %s", opd_text(&q->a), relsym(q->relop), fl,
                 opd_text(&q->b), opd_text(&q->res));
        break;
    case Q_PARAM: snprintf(b, n, "param %s", opd_text(&q->a)); break;
    case Q_CALL:
        if (q->res.kind != OK_NONE)
            snprintf(b, n, "%s = call %s, %d", opd_text(&q->res), q->callee, q->nparams);
        else
            snprintf(b, n, "call %s, %d", q->callee, q->nparams);
        break;
    case Q_RETURN:
        if (q->a.kind != OK_NONE) snprintf(b, n, "return %s", opd_text(&q->a));
        else                      snprintf(b, n, "return");
        break;
    case Q_READ:  snprintf(b, n, "read%s *%s", fl, opd_text(&q->a)); break;
    case Q_WRITE: snprintf(b, n, "write%s %s", fl, opd_text(&q->a)); break;
    default:      b[0] = '\0'; break;
    }
}

/* Quadruple table: op | arg1 | arg2 | result */
static void print_quads(FILE *f, const Quad *q, int nq)
{
    fprintf(f, "   %4s  %-4s  %-11s %-10s %-10s %-10s  %s\n",
            "#", "line", "op", "arg1", "arg2", "result", "three-address code");
    for (int i = 0; i < nq; i++) {
        char text[160];
        quad_text(&q[i], text, sizeof text);
        const Quad *x = &q[i];
        char a1[300] = "", a2[300] = "", r[300] = "";
        switch (x->op) {
        case Q_INDEXSTORE:
        case Q_STORE: case Q_MEMCPY:
            snprintf(a1, sizeof a1, "%s", opd_text(&x->a));
            snprintf(a2, sizeof a2, "%s", x->op == Q_MEMCPY ? "" : opd_text(&x->b));
            if (x->op == Q_MEMCPY) snprintf(a2, sizeof a2, "%ld", x->n);
            snprintf(r, sizeof r, "%s", opd_text(&x->res));
            break;
        case Q_CHECK:
            snprintf(a1, sizeof a1, "%s", opd_text(&x->a));
            if (x->b.kind != OK_NONE) snprintf(a2, sizeof a2, "%s", opd_text(&x->b));
            else                      snprintf(a2, sizeof a2, "%ld", x->n);
            break;
        case Q_LABEL: case Q_GOTO:
            snprintf(r, sizeof r, "%s", opd_text(&x->a));
            break;
        case Q_CALL:
            snprintf(a1, sizeof a1, "%s", x->callee);
            snprintf(a2, sizeof a2, "%d", x->nparams);
            snprintf(r, sizeof r, "%s", opd_text(&x->res));
            break;
        default:
            snprintf(a1, sizeof a1, "%s", opd_text(&x->a));
            snprintf(a2, sizeof a2, "%s", opd_text(&x->b));
            snprintf(r, sizeof r, "%s", opd_text(&x->res));
            break;
        }
        fprintf(f, "   (%2d)  %-4d  %-11s %-10.10s %-10.10s %-10.10s  %s\n",
                i, x->line, op_name(x), a1, a2, r, text);
    }
}

/* Write outputs/code.3ac */
void tac_dump(const char *path, const char *src)
{
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); return; }
    fprintf(f, "THREE-ADDRESS CODE (QUADRUPLES) FOR %s\n", src ? src : "(source)");
    fprintf(f, "Pass 4 output, before optimisation (the optimised code is in dag.txt).\n");
    fprintf(f, "  t<n> = temporary   L<n> = label   a[i] = location i bytes after a\n");
    fprintf(f, "  &a = address of a  *p = location whose address is in p   f = float operation\n\n");
    for (FuncIR *fn = ir_first; fn; fn = fn->next) {
        fprintf(f, "function %s   (label %s, %d quadruples, %d temporaries)\n",
                fn->src_name, fn->label, fn->nq, fn->nt);
        print_quads(f, fn->q, fn->nq);
        fprintf(f, "\n");
    }
    fclose(f);
}

/* Free every FuncIR */
void tac_free(void)
{
    FuncIR *f = ir_first;
    while (f) {
        FuncIR *n = f->next;
        free(f->q); free(f->t); free(f->b); free(f);
        f = n;
    }
    ir_first = ir_last = NULL;
}
