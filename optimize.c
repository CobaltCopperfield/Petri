#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "codegen.h"

/* Quads that end a block (leader rule 3) */
static int is_jump(QOp op) { return op == Q_GOTO || op == Q_IFFALSE || op == Q_RETURN; }

/* Index of the LABEL quad of a label */
static int label_quad(FuncIR *f, long label)
{
    for (int i = 0; i < f->nq; i++)
        if (f->q[i].op == Q_LABEL && f->q[i].a.ival == label) return i;
    return -1;
}

/* Block that contains a quad */
static int block_of(FuncIR *f, int quad)
{
    for (int i = 0; i < f->nb; i++)
        if (quad >= f->b[i].first && quad <= f->b[i].last) return i;
    return -1;
}

/* Find basic blocks and flow-graph edges */
void opt_blocks(FuncIR *f)
{
    free(f->b);
    f->b = NULL; f->nb = 0;
    if (f->nq == 0) return;

    char *leader = calloc(f->nq + 1, 1);
    leader[0] = 1;
    for (int i = 0; i < f->nq; i++) {
        if (f->q[i].op == Q_LABEL) leader[i] = 1;
        if (is_jump(f->q[i].op) && i + 1 < f->nq) leader[i + 1] = 1;
    }
    f->b = calloc(f->nq, sizeof(Block));
    for (int i = 0; i < f->nq; i++) {
        if (leader[i]) {
            f->b[f->nb].first = i;
            f->b[f->nb].nsucc = 0;
            f->nb++;
        }
        f->b[f->nb - 1].last = i;
    }
    free(leader);

    for (int k = 0; k < f->nb; k++) {
        Block *b = &f->b[k];
        Quad *last = &f->q[b->last];
        if (last->op == Q_GOTO || last->op == Q_IFFALSE) {
            long lab = last->op == Q_GOTO ? last->a.ival : last->res.ival;
            int t = block_of(f, label_quad(f, lab));
            if (t >= 0) b->succ[b->nsucc++] = t;
        }
        if (last->op != Q_GOTO && last->op != Q_RETURN && k + 1 < f->nb)
            b->succ[b->nsucc++] = k + 1;
    }
}

static Symbol **vsyms; static int nvsyms, capvsyms;

/* Number of a program variable */
static int var_index(Symbol *s)
{
    for (int i = 0; i < nvsyms; i++) if (vsyms[i] == s) return i;
    if (nvsyms == capvsyms) {
        capvsyms = capvsyms ? capvsyms * 2 : 64;
        vsyms = realloc(vsyms, capvsyms * sizeof *vsyms);
    }
    vsyms[nvsyms] = s;
    return nvsyms++;
}

/* Is the operand a name? */
static int is_name(const Opd *o)
{
    if (o->kind == OK_TEMP) return 1;
    if (o->kind != OK_VAR) return 0;
    return o->sym->by_ref || mem_is_scalar(&o->sym->type);
}

/* Operands a quadruple writes and reads */
static int defines_res(QOp op)
{
    return op != Q_INDEXSTORE && op != Q_STORE && op != Q_MEMCPY && op != Q_IFFALSE &&
           op != Q_LABEL && op != Q_GOTO && op != Q_CHECK && op != Q_PARAM &&
           op != Q_RETURN && op != Q_READ && op != Q_WRITE;
}
static int uses_res(QOp op) { return op == Q_STORE || op == Q_MEMCPY; }
static int uses_a(QOp op)   { return op != Q_LABEL && op != Q_GOTO && op != Q_CALL && op != Q_ADDR; }

/* Next-use information (backward scan) */
void opt_next_use(FuncIR *f)
{
    nvsyms = 0;
    int nt = f->nt + 1;
    int *tnu = malloc(nt * sizeof(int));
    int *vnu = NULL;

    /* Collect the program variables first */
    for (int i = 0; i < f->nq; i++) {
        Quad *q = &f->q[i];
        if (q->res.kind == OK_VAR && is_name(&q->res)) var_index(q->res.sym);
        if (q->a.kind == OK_VAR && is_name(&q->a))     var_index(q->a.sym);
        if (q->b.kind == OK_VAR && is_name(&q->b))     var_index(q->b.sym);
    }
    vnu = malloc((nvsyms + 1) * sizeof(int));

    for (int k = 0; k < f->nb; k++) {
        /* block exit */
        for (int i = 0; i < nt; i++) tnu[i] = -1;
        for (int i = 0; i < nvsyms; i++) vnu[i] = -1;

/* NU = address of the table entry of operand o */
#define SLOT(o, NU) do { if ((o).kind == OK_TEMP) NU = &tnu[(o).ival];        \
                         else NU = &vnu[var_index((o).sym)]; } while (0)

        for (int i = f->b[k].last; i >= f->b[k].first; i--) {
            Quad *q = &f->q[i];
            int *nu;
            q->nu_res = q->nu_a = q->nu_b = -1;
            /* attach next-use info */
            if (is_name(&q->res)) { SLOT(q->res, nu); q->nu_res = *nu; }
            if (is_name(&q->a))   { SLOT(q->a, nu);   q->nu_a = *nu; }
            if (is_name(&q->b))   { SLOT(q->b, nu);   q->nu_b = *nu; }
            /* x is written */
            if (defines_res(q->op) && is_name(&q->res)) { SLOT(q->res, nu); *nu = -1; }
            /* y and z are read */
            if (uses_res(q->op) && is_name(&q->res)) { SLOT(q->res, nu); *nu = i; }
            if (uses_a(q->op) && is_name(&q->a))     { SLOT(q->a, nu);   *nu = i; }
            if (is_name(&q->b))                      { SLOT(q->b, nu);   *nu = i; }
        }
#undef SLOT
    }
    free(tnu); free(vnu);
}

#define MAXIDS 8
/* One DAG node */
typedef struct {
    QOp    op;
    VType  typ;
    Opd    val;
    Symbol *base;
    int    kid[2];
    int    killed;
    Opd    rep;
    Opd    ids[MAXIDS];
    int    nids;
} DNode;

static FuncIR *F;
static DNode  *N;  static int nn, capn;
static Quad   *out; static int nout, capout;
static int    *tnode;  static Opd *talias;  static int ntmap;
static Symbol **pv; static int *pvnode; static int npv, cappv;
static FILE   *dagf;
static int     chk_node[64]; static long chk_n[64]; static int nchk;

/* Grow the temporary maps */
static void tmap_fit(long id)
{
    if (id < ntmap) return;
    int old = ntmap;
    while (ntmap <= id) ntmap = ntmap ? ntmap * 2 : 64;
    tnode  = realloc(tnode,  ntmap * sizeof *tnode);
    talias = realloc(talias, ntmap * sizeof *talias);
    for (int i = old; i < ntmap; i++) { tnode[i] = -1; memset(&talias[i], 0, sizeof *talias); }
}

/* Same operand? */
static int opd_eq(const Opd *a, const Opd *b)
{
    if (a->kind != b->kind) return 0;
    switch (a->kind) {
    case OK_INT: case OK_TEMP: case OK_LABEL: return a->ival == b->ival;
    case OK_FLT: return a->fval == b->fval;
    case OK_VAR: return a->sym == b->sym;
    default: return 1;
    }
}

/* Append a quad to the rebuilt code */
static Quad *emit(const Quad *src)
{
    if (nout == capout) {
        capout = capout ? capout * 2 : 128;
        out = realloc(out, capout * sizeof(Quad));
    }
    out[nout] = *src;
    return &out[nout++];
}

/* A fresh node with no children */
static int new_node(void)
{
    if (nn == capn) {
        capn = capn ? capn * 2 : 64;
        N = realloc(N, capn * sizeof(DNode));
    }
    memset(&N[nn], 0, sizeof(DNode));
    N[nn].kid[0] = N[nn].kid[1] = -1;
    return nn++;
}

/* Detach a name from its node */
static void id_detach(Opd id)
{
    for (int i = 0; i < nn; i++)
        for (int k = 0; k < N[i].nids; k++)
            if (opd_eq(&N[i].ids[k], &id)) {
                N[i].ids[k] = N[i].ids[--N[i].nids];
                return;
            }
}

/* Attach a name to a node */
static void id_attach(int n, Opd id)
{
    id_detach(id);
    if (N[n].nids < MAXIDS) N[n].ids[N[n].nids++] = id;
}

/* Entry of a program variable in the var map */
static int *var_node_slot(Symbol *s, int create)
{
    for (int i = 0; i < npv; i++) if (pv[i] == s) return &pvnode[i];
    if (!create) return NULL;
    if (npv == cappv) {
        cappv = cappv ? cappv * 2 : 32;
        pv = realloc(pv, cappv * sizeof *pv);
        pvnode = realloc(pvnode, cappv * sizeof *pvnode);
    }
    pv[npv] = s; pvnode[npv] = -1;
    return &pvnode[npv++];
}

/* Node of an operand (creates its leaf) */
static int node_of(const Opd *o)
{
    if (o->kind == OK_INT || o->kind == OK_FLT) {
        for (int i = 0; i < nn; i++)
            if (N[i].op == Q_LEAF && opd_eq(&N[i].val, o)) return i;
        int n = new_node();
        N[n].op = Q_LEAF; N[n].val = *o; N[n].rep = *o;
        N[n].typ = o->kind == OK_FLT ? T_FLT : T_INT;
        return n;
    }
    if (o->kind == OK_VAR) {
        int *slot = var_node_slot(o->sym, 1);
        if (*slot >= 0) return *slot;
        int n = new_node();
        N[n].op = Q_LEAF; N[n].val = *o; N[n].rep = *o;
        N[n].typ = opd_type(F, o);
        id_attach(n, *o);
        *slot = n;
        return n;
    }
    if (o->kind == OK_TEMP) {
        tmap_fit(o->ival);
        if (tnode[o->ival] >= 0) return tnode[o->ival];
        int n = new_node();
        Opd v = talias[o->ival].kind != OK_NONE ? talias[o->ival] : *o;
        N[n].op = Q_LEAF; N[n].val = v; N[n].rep = v;
        N[n].typ = opd_type(F, o);
        id_attach(n, *o);
        tnode[o->ival] = n;
        return n;
    }
    return -1;
}

/* Representative of an operand */
static Opd rep_of(const Opd *o)
{
    if (o->kind != OK_TEMP && o->kind != OK_VAR && o->kind != OK_INT && o->kind != OK_FLT)
        return *o;
    if (o->kind == OK_VAR && !(o->sym->by_ref || mem_is_scalar(&o->sym->type)))
        return *o;
    int k = node_of(o);
    return N[k].rep;
}

/* Commutative operator? */
static int commutative(QOp op)
{
    return op == Q_ADD || op == Q_MUL || op == Q_AND || op == Q_OR || op == Q_EQ || op == Q_NE;
}

/* Reads memory? */
static int is_memread(QOp op) { return op == Q_INDEX || op == Q_DEREF; }

/* Attach a defined name to node n */
static void define(const Opd *x, int n)
{
    if (x->kind == OK_TEMP) {
        tmap_fit(x->ival);
        tnode[x->ival] = n;
        talias[x->ival] = N[n].rep;
        id_attach(n, *x);
    } else if (x->kind == OK_VAR) {
        *var_node_slot(x->sym, 1) = n;
        id_attach(n, *x);
    }
}

/* Constant helpers */
static int is_k(int n)  { return n >= 0 && N[n].op == Q_LEAF &&
                                 (N[n].val.kind == OK_INT || N[n].val.kind == OK_FLT); }
static double kval(int n) { return N[n].val.kind == OK_INT ? (double)N[n].val.ival : N[n].val.fval; }
static int is_kv(int n, double v) { return is_k(n) && kval(n) == v; }

/* Constant folding and algebraic identities */
static int simplify(const Quad *q, int k0, int k1)
{
    Opd c; memset(&c, 0, sizeof c);
    int binary = k1 >= 0;
    if (q->op > Q_I2F) return -1;
    if (is_k(k0) && (!binary || is_k(k1))) {
        int flt_result = q->typ == T_FLT &&
            (q->op <= Q_DIV || q->op == Q_MINUS || q->op == Q_I2F);
        if (q->op == Q_I2F) flt_result = 1;
        double x = kval(k0), y = binary ? kval(k1) : 0;
        if (flt_result) {
            double r;
            switch (q->op) {
            case Q_ADD: r = x + y; break;  case Q_SUB: r = x - y; break;
            case Q_MUL: r = x * y; break;  case Q_DIV: if (y == 0) return -1; r = x / y; break;
            case Q_MINUS: r = -x; break;   default: r = x; break;
            }
            c.kind = OK_FLT; c.fval = r;
        } else {
            long r;
            if (q->typ == T_FLT) {
                switch (q->op) {
                case Q_EQ: r = x == y; break;  case Q_NE: r = x != y; break;
                case Q_LT: r = x <  y; break;  case Q_GT: r = x >  y; break;
                case Q_LE: r = x <= y; break;  default:   r = x >= y; break;
                }
            } else {
                int32_t xi = (int32_t)N[k0].val.ival, yi = binary ? (int32_t)N[k1].val.ival : 0;
                switch (q->op) {
                case Q_ADD: r = (int32_t)((uint32_t)xi + (uint32_t)yi); break;
                case Q_SUB: r = (int32_t)((uint32_t)xi - (uint32_t)yi); break;
                case Q_MUL: r = (int32_t)((uint32_t)xi * (uint32_t)yi); break;
                case Q_DIV: if (yi == 0 || (xi == INT32_MIN && yi == -1)) return -1;
                            r = xi / yi; break;
                case Q_AND: r = xi && yi; break;  case Q_OR: r = xi || yi; break;
                case Q_EQ: r = xi == yi; break;   case Q_NE: r = xi != yi; break;
                case Q_LT: r = xi <  yi; break;   case Q_GT: r = xi >  yi; break;
                case Q_LE: r = xi <= yi; break;   case Q_GE: r = xi >= yi; break;
                case Q_MINUS: r = (int32_t)(0u - (uint32_t)xi); break;
                case Q_NOT: r = xi == 0; break;
                default: return -1;
                }
            }
            c.kind = OK_INT; c.ival = r;
        }
        F->nopt_fold++;
        return node_of(&c);
    }
    if (q->typ == T_ADDR) {
        if (q->op == Q_ADD && is_kv(k1, 0)) { F->nopt_fold++; return k0; }
        return -1;
    }
    switch (q->op) {
    case Q_ADD: if (is_kv(k1, 0)) { F->nopt_fold++; return k0; }
                if (is_kv(k0, 0)) { F->nopt_fold++; return k1; } break;
    case Q_SUB: if (is_kv(k1, 0)) { F->nopt_fold++; return k0; } break;
    case Q_MUL: if (is_kv(k1, 1)) { F->nopt_fold++; return k0; }
                if (is_kv(k0, 1)) { F->nopt_fold++; return k1; } break;
    case Q_DIV: if (is_kv(k1, 1)) { F->nopt_fold++; return k0; } break;
    default: break;
    }
    return -1;
}

/* x = y op z (reuse a node: local CSE) */
static void pure_quad(Quad *q)
{
    int k0 = -1, k1 = -1;
    Symbol *base = NULL;
    if (q->op == Q_ADDR) base = q->a.sym;
    else if (q->op == Q_INDEX) { base = q->a.sym; k0 = node_of(&q->b); }
    else {
        k0 = node_of(&q->a);
        if (q->b.kind != OK_NONE) k1 = node_of(&q->b);
        int same = simplify(q, k0, k1);
        if (same >= 0) { define(&q->res, same); return; }
    }

    for (int i = 0; i < nn; i++) {
        DNode *d = &N[i];
        if (d->op != q->op || d->typ != q->typ || d->killed || d->base != base) continue;
        if ((d->kid[0] == k0 && d->kid[1] == k1) ||
            (commutative(q->op) && d->kid[0] == k1 && d->kid[1] == k0)) {
            define(&q->res, i);
            F->nopt_cse++;
            return;
        }
    }
    int n = new_node();
    N[n].op = q->op; N[n].typ = q->typ; N[n].base = base;
    N[n].kid[0] = k0; N[n].kid[1] = k1;
    N[n].rep = q->res.kind == OK_TEMP ? q->res : opd_temp(F, q->typ);
    Quad c = *q;
    c.res = N[n].rep;
    if (q->op != Q_ADDR && q->op != Q_INDEX) {
        c.a = N[k0].rep;
        if (k1 >= 0) c.b = N[k1].rep;
    } else if (q->op == Q_INDEX) c.b = N[k0].rep;
    emit(&c);
    define(&q->res, n);
}

/* Kill nodes after a store */
static void kill_memory(Symbol *only_base)
{
    for (int i = 0; i < nn; i++) {
        if (!is_memread(N[i].op)) continue;
        if (only_base && N[i].op == Q_INDEX && N[i].base != only_base) continue;
        N[i].killed = 1;
    }
}

/* Write changed variables back */
static void flush(Opd *keep1, Opd *keep2)
{
    /* Save a variable's old value if still needed */
    for (int i = 0; i < npv; i++) {
        Symbol *v = pv[i];
        int n = pvnode[i];
        if (n < 0 || (N[n].op == Q_LEAF && N[n].val.kind == OK_VAR && N[n].val.sym == v))
            continue;
        Opd old; memset(&old, 0, sizeof old); old.kind = OK_VAR; old.sym = v;
        int needed = 0;
        for (int j = 0; j < npv; j++) {
            int m = pvnode[j];
            if (j != i && m >= 0 && opd_eq(&N[m].rep, &old)) needed = 1;
        }
        if (keep1 && opd_eq(keep1, &old)) needed = 1;
        if (keep2 && opd_eq(keep2, &old)) needed = 1;
        if (!needed) continue;
        Opd t = opd_temp(F, opd_type(F, &old));
        Quad c; memset(&c, 0, sizeof c);
        c.op = Q_ASSIGN; c.typ = opd_type(F, &old); c.res = t; c.a = old;
        emit(&c);
        for (int j = 0; j < npv; j++) {
            int m = pvnode[j];
            if (m >= 0 && opd_eq(&N[m].rep, &old)) N[m].rep = t;
        }
        if (keep1 && opd_eq(keep1, &old)) *keep1 = t;
        if (keep2 && opd_eq(keep2, &old)) *keep2 = t;
    }
    for (int i = 0; i < npv; i++) {
        Symbol *v = pv[i];
        int n = pvnode[i];
        if (n < 0) continue;
        Opd x; memset(&x, 0, sizeof x); x.kind = OK_VAR; x.sym = v;
        if (opd_eq(&N[n].rep, &x)) continue;
        Quad c; memset(&c, 0, sizeof c);
        c.op = Q_ASSIGN; c.typ = opd_type(F, &x); c.res = x; c.a = N[n].rep;
        emit(&c);
    }
}

/* Text of a node for dag.txt */
static const char *node_text(int i, char *b, size_t n)
{
    DNode *d = &N[i];
    if (d->op == Q_LEAF) {
        if (d->val.kind == OK_INT || d->val.kind == OK_FLT)
            snprintf(b, n, "leaf %s", opd_text(&d->val));
        else
            snprintf(b, n, "leaf %s0", opd_text(&d->val));
        return b;
    }
    Quad tmp; memset(&tmp, 0, sizeof tmp); tmp.op = d->op; tmp.typ = d->typ;
    char k[200] = "";
    if (d->op == Q_ADDR) snprintf(k, sizeof k, "%s", d->base->name);
    else if (d->op == Q_INDEX) snprintf(k, sizeof k, "%s, [%d]", d->base->name, d->kid[0]);
    else if (d->kid[1] >= 0) snprintf(k, sizeof k, "[%d], [%d]", d->kid[0], d->kid[1]);
    else snprintf(k, sizeof k, "[%d]", d->kid[0]);
    snprintf(b, n, "%-6s (%s)%s", op_name(&tmp), k, d->killed ? "  killed" : "");
    return b;
}

/* Print the DAG */
static void print_dag(int blk, int seg)
{
    if (!dagf || nn == 0) return;
    int interior = 0;
    for (int i = 0; i < nn; i++) if (N[i].op != Q_LEAF) interior++;
    if (!interior) return;
    fprintf(dagf, "    DAG of B%d", blk);
    if (seg) fprintf(dagf, " (after the call/read, segment %d)", seg + 1);
    fprintf(dagf, ":\n");
    for (int i = 0; i < nn; i++) {
        char b[160];
        char id[16]; snprintf(id, sizeof id, "[%d]", i);
        fprintf(dagf, "      %-5s %-28s", id, node_text(i, b, sizeof b));
        if (N[i].nids) {
            fprintf(dagf, " ids:");
            for (int k = 0; k < N[i].nids; k++) fprintf(dagf, " %s", opd_text(&N[i].ids[k]));
        }
        fprintf(dagf, "\n");
    }
}

/* Start a new DAG after a call or read */
static void reset_dag(int blk, int *seg)
{
    print_dag(blk, *seg);
    (*seg)++;
    tmap_fit(F->nt);
    for (int i = 1; i <= F->nt; i++)
        if (tnode[i] >= 0) { talias[i] = N[tnode[i]].rep; tnode[i] = -1; }
    nn = 0;
    npv = 0;
    nchk = 0;
}

/* Dead-code elimination (backward scan) */
static void dead_code(int from)
{
    int nt = F->nt + 1;
    char *needed = calloc(nt, 1);
    char *keep = malloc(nout - from + 1);
    for (int i = nout - 1; i >= from; i--) {
        Quad *q = &out[i];
        int pure = (q->op <= Q_I2F || q->op == Q_ADDR || q->op == Q_INDEX || q->op == Q_DEREF ||
                    (q->op == Q_ASSIGN && q->res.kind == OK_TEMP));
        int k = 1;
        if (pure && q->res.kind == OK_TEMP && !needed[q->res.ival]) k = 0;
        keep[i - from] = k;
        if (!k) { F->nopt_dead++; continue; }
        if (q->a.kind == OK_TEMP) needed[q->a.ival] = 1;
        if (q->b.kind == OK_TEMP) needed[q->b.ival] = 1;
        if (uses_res(q->op) && q->res.kind == OK_TEMP) needed[q->res.ival] = 1;
    }
    int w = from;
    for (int i = from; i < nout; i++) if (keep[i - from]) out[w++] = out[i];
    nout = w;
    free(needed); free(keep);
}

/* DAG of one block (forward scan) */
static void dag_block(int blk)
{
    Block *b = &F->b[blk];
    int from = nout, seg = 0;
    nn = 0; npv = 0; nchk = 0;
    tmap_fit(F->nt);
    for (int i = 1; i <= F->nt; i++) { tnode[i] = -1; talias[i].kind = OK_NONE; }

    for (int i = b->first; i <= b->last; i++) {
        Quad q = F->q[i];
        switch (q.op) {
        case Q_ADD: case Q_SUB: case Q_MUL: case Q_DIV: case Q_AND: case Q_OR:
        case Q_EQ: case Q_NE: case Q_LT: case Q_GT: case Q_LE: case Q_GE:
        case Q_MINUS: case Q_NOT: case Q_I2F:
        case Q_ADDR: case Q_INDEX: case Q_DEREF:
            pure_quad(&q);
            break;

        case Q_ASSIGN:
            define(&q.res, node_of(&q.a));
            break;

        case Q_CHECK: {
            int k = node_of(&q.a), dup = 0;
            /* bound key */
            long key = q.n;
            if (q.b.kind != OK_NONE) { int kb = node_of(&q.b); key = -(long)kb - 1; q.b = N[kb].rep; }
            for (int c = 0; c < nchk; c++) if (chk_node[c] == k && chk_n[c] == key) dup = 1;
            if (dup) { F->nopt_cse++; break; }
            if (nchk < 64) { chk_node[nchk] = k; chk_n[nchk] = key; nchk++; }
            q.a = N[k].rep;
            emit(&q);
            break;
        }

        case Q_WRITE: case Q_PARAM:
            q.a = rep_of(&q.a);
            emit(&q);
            break;

        case Q_RETURN:
            if (q.a.kind != OK_NONE) q.a = rep_of(&q.a);
            emit(&q);
            break;

        case Q_STORE:
            q.res = rep_of(&q.res); q.a = rep_of(&q.a);
            emit(&q);
            kill_memory(NULL);
            break;

        case Q_INDEXSTORE:
            q.a = rep_of(&q.a); q.b = rep_of(&q.b);
            emit(&q);
            kill_memory(q.res.sym);
            for (int k = 0; k < nn; k++) if (N[k].op == Q_DEREF) N[k].killed = 1;
            break;

        case Q_MEMCPY:
            q.res = rep_of(&q.res); q.a = rep_of(&q.a);
            emit(&q);
            kill_memory(NULL);
            break;

        case Q_READ:
            q.a = rep_of(&q.a);
            flush(&q.a, NULL);
            emit(&q);
            reset_dag(blk, &seg);
            break;

        case Q_CALL:
            flush(NULL, NULL);
            emit(&q);
            reset_dag(blk, &seg);
            break;

        case Q_LABEL:
            emit(&q);
            break;

        case Q_GOTO:
            flush(NULL, NULL);
            emit(&q);
            break;

        case Q_IFFALSE:
            q.a = rep_of(&q.a); q.b = rep_of(&q.b);
            flush(&q.a, &q.b);
            emit(&q);
            break;

        default:
            emit(&q);
            break;
        }
    }
    Quad *last = &F->q[b->last];
    if (!is_jump(last->op)) flush(NULL, NULL);
    print_dag(blk, seg);
    dead_code(from);

    if (dagf) {
        fprintf(dagf, "    optimised code of B%d:\n", blk);
        for (int i = from; i < nout; i++) {
            char t[160];
            quad_text(&out[i], t, sizeof t);
            fprintf(dagf, "      %s\n", t);
        }
    }
}

/* Pass 5: basic blocks and DAGs */
void opt_dag(const char *path, const char *src)
{
    dagf = path ? fopen(path, "w") : NULL;
    if (dagf) {
        fprintf(dagf, "BASIC BLOCKS, FLOW GRAPH AND DAGs FOR %s\n", src ? src : "(source)");
        fprintf(dagf, "Pass 5: basic blocks and DAGs. For each block: its quadruples, its\n");
        fprintf(dagf, "successors in the flow graph, the DAG ([k] = node k, leaf x0 = initial\n");
        fprintf(dagf, "value of x, ids = names attached to the node) and the code rebuilt\n");
        fprintf(dagf, "from the DAG after common-subexpression and dead-code elimination.\n\n");
    }
    for (FuncIR *f = ir_first; f; f = f->next) {
        F = f;
        opt_blocks(f);
        nout = 0;
        if (dagf) fprintf(dagf, "function %s  (%d quadruples, %d basic blocks)\n",
                          f->src_name, f->nq, f->nb);
        for (int k = 0; k < f->nb; k++) {
            if (dagf) {
                Block *b = &f->b[k];
                fprintf(dagf, "  B%d  quadruples (%d)..(%d)  successors:", k, b->first, b->last);
                if (!b->nsucc) fprintf(dagf, " exit");
                for (int s = 0; s < b->nsucc; s++) fprintf(dagf, " B%d", b->succ[s]);
                fprintf(dagf, "\n");
            }
            dag_block(k);
        }
        free(f->q);
        f->q = malloc((nout ? nout : 1) * sizeof(Quad));
        if (nout) memcpy(f->q, out, nout * sizeof(Quad));
        f->nq = f->capq = nout;
        opt_blocks(f);
        opt_next_use(f);
        if (dagf) fprintf(dagf, "  summary: %d -> %d quadruples; %d common subexpressions, "
                                "%d folded/simplified, %d dead quadruples removed\n\n",
                          f->nq0, f->nq, f->nopt_cse, f->nopt_fold, f->nopt_dead);
    }
    free(tnode); free(talias); tnode = NULL; talias = NULL; ntmap = 0;
    if (dagf) fclose(dagf);
    free(out); out = NULL; nout = capout = 0;
    free(N); N = NULL; nn = capn = 0;
}
