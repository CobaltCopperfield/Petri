#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "codegen.h"

/* Registers */
enum { RC_INT, RC_FLT };
/* One register */
typedef struct { const char *r64, *r32; int cls, callee_saved; } Reg;
static const Reg REG[] = {
    { "%rbx", "%ebx",  RC_INT, 1 }, { "%r12", "%r12d", RC_INT, 1 },
    { "%r13", "%r13d", RC_INT, 1 }, { "%r14", "%r14d", RC_INT, 1 },
    { "%r15", "%r15d", RC_INT, 1 }, { "%r8",  "%r8d",  RC_INT, 0 },
    { "%r9",  "%r9d",  RC_INT, 0 }, { "%r10", "%r10d", RC_INT, 0 },
    { "%r11", "%r11d", RC_INT, 0 },
    { "%xmm2", "%xmm2", RC_FLT, 0 }, { "%xmm3", "%xmm3", RC_FLT, 0 },
    { "%xmm4", "%xmm4", RC_FLT, 0 }, { "%xmm5", "%xmm5", RC_FLT, 0 },
    { "%xmm6", "%xmm6", RC_FLT, 0 }, { "%xmm7", "%xmm7", RC_FLT, 0 },
};
#define NREG ((int)(sizeof REG / sizeof REG[0]))
#define BIT(r) (1u << (r))

/* Address descriptor of a name */
typedef struct {
    Opd      opd;
    VType    typ;
    int      is_var;
    int      offset;
    int      inmem;
    unsigned regs;
    int      nextuse;
} Name;

static FuncIR *F;
static FILE   *o;
static FILE   *out;
static Name   *nm;  static int nnm;
static int     fidx;
static int     uniq;
static unsigned used_callee;
static Symbol *save_slot[NREG];

static double *fpool; static int nfpool, capfpool;

/* Float constant pool (.LF<k>) */
static int fconst(double v)
{
    for (int i = 0; i < nfpool; i++) if (!memcmp(&fpool[i], &v, sizeof v)) return i;
    if (nfpool == capfpool) {
        capfpool = capfpool ? capfpool * 2 : 32;
        fpool = realloc(fpool, capfpool * sizeof *fpool);
    }
    fpool[nfpool] = v;
    return nfpool++;
}

#define E(...) fprintf(o, __VA_ARGS__)

/* Index of an operand in nm[] (-1 = none) */
static int name_of(const Opd *x)
{
    if (x->kind == OK_TEMP) {
        for (int i = 0; i < nnm; i++)
            if (nm[i].opd.kind == OK_TEMP && nm[i].opd.ival == x->ival) return i;
    } else if (x->kind == OK_VAR && (x->sym->by_ref || mem_is_scalar(&x->sym->type))) {
        for (int i = 0; i < nnm; i++)
            if (nm[i].opd.kind == OK_VAR && nm[i].opd.sym == x->sym) return i;
    }
    return -1;
}

/* Add a name */
static void add_name(const Opd *x)
{
    if (x->kind != OK_TEMP && x->kind != OK_VAR) return;
    if (x->kind == OK_VAR && !(x->sym->by_ref || mem_is_scalar(&x->sym->type))) return;
    if (name_of(x) >= 0) return;
    nm = realloc(nm, (nnm + 1) * sizeof(Name));
    Name *n = &nm[nnm++];
    memset(n, 0, sizeof *n);
    n->opd = *x;
    n->typ = opd_type(F, x);
    n->is_var = x->kind == OK_VAR;
    n->offset = x->kind == OK_VAR ? x->sym->offset : F->t[x->ival - 1].slot->offset;
    n->inmem = 1;
    n->nextuse = -1;
}

/* Register class for a machine type */
static int cls_of(VType t) { return t == T_FLT ? RC_FLT : RC_INT; }

/* Register name for a type */
static const char *rname(int r, VType t)
{
    if (REG[r].cls == RC_FLT) return REG[r].r64;
    return t == T_INT ? REG[r].r32 : REG[r].r64;
}

/* Memory location of a name: offset(%rbp) */
static const char *mem(int n)
{
    static char b[4][32]; static int k = 0; k = (k + 1) % 4;
    snprintf(b[k], 32, "%d(%%rbp)", nm[n].offset);
    return b[k];
}

/* Move instruction for a type */
static const char *mov_of(VType t) { return t == T_FLT ? "movsd" : (t == T_INT ? "movl" : "movq"); }

/* Register descriptor of r is empty */
static int reg_empty(int r)
{
    for (int i = 0; i < nnm; i++) if (nm[i].regs & BIT(r)) return 0;
    return 1;
}

/* Remove r from every address descriptor */
static void forget_reg(int r)
{
    for (int i = 0; i < nnm; i++) nm[i].regs &= ~BIT(r);
}

/* Store v */
static void store(int v)
{
    int r = -1;
    for (int k = 0; k < NREG; k++) if (nm[v].regs & BIT(k)) { r = k; break; }
    if (r < 0 || nm[v].inmem) return;
    E("\t%s\t%s, %s\t\t# ST %s\n", mov_of(nm[v].typ), rname(r, nm[v].typ), mem(v),
      opd_text(&nm[v].opd));
    nm[v].inmem = 1;
}

/* Is name v still needed? */
static int needed(int v, int qi)
{
    if (nm[v].is_var) return 1;
    return nm[v].nextuse >= qi;
}

static const Quad *cur_q;
static void advance_uses(void)
{
    if (!cur_q) return;
    const Quad *q = cur_q;
    int y = name_of(&q->a), z = name_of(&q->b), x = name_of(&q->res);
    if (y >= 0) nm[y].nextuse = q->nu_a;
    if (z >= 0) nm[z].nextuse = q->nu_b;
    if (x >= 0) nm[x].nextuse = q->nu_res;
    cur_q = NULL;
}

/* Spill cost of a register */
static int spill_cost(int r, int x, int qi)
{
    int cost = 0;
    for (int v = 0; v < nnm; v++) {
        if (!(nm[v].regs & BIT(r)) || v == x) continue;
        if (nm[v].inmem || (nm[v].regs & ~BIT(r))) continue;
        if (!needed(v, qi)) continue;
        cost++;
    }
    return cost;
}

/* Free a register */
static void free_reg(int r, int x, int qi)
{
    for (int v = 0; v < nnm; v++) {
        if (!(nm[v].regs & BIT(r)) || v == x) continue;
        if (!nm[v].inmem && !(nm[v].regs & ~BIT(r)) && needed(v, qi)) store(v);
    }
    forget_reg(r);
}

/* getReg */
static int get_reg(int cls, unsigned locked, int x, int qi)
{
    for (int r = 0; r < NREG; r++)
        if (REG[r].cls == cls && !(locked & BIT(r)) && reg_empty(r)) {
            if (REG[r].callee_saved) used_callee |= BIT(r);
            return r;
        }
    int best = -1, bestc = 1 << 30;
    for (int r = 0; r < NREG; r++) {
        if (REG[r].cls != cls || (locked & BIT(r))) continue;
        int c = spill_cost(r, x, qi);
        if (c < bestc) { bestc = c; best = r; }
    }
    free_reg(best, x, qi);
    if (REG[best].callee_saved) used_callee |= BIT(best);
    return best;
}

/* Load operand y into a register */
static int load(const Opd *y, unsigned *locked, int qi)
{
    int v = name_of(y);
    VType t = y->kind == OK_FLT ? T_FLT : (v >= 0 ? nm[v].typ : T_INT);
    if (v >= 0) {
        for (int r = 0; r < NREG; r++)
            if ((nm[v].regs & BIT(r)) && REG[r].cls == cls_of(t)) { *locked |= BIT(r); return r; }
    }
    int r = get_reg(cls_of(t), *locked, -1, qi);
    *locked |= BIT(r);
    if (y->kind == OK_INT)      E("\tmovl\t$%ld, %s\n", y->ival, rname(r, T_INT));
    else if (y->kind == OK_FLT) E("\tmovsd\t.LF%d(%%rip), %s\n", fconst(y->fval), rname(r, T_FLT));
    else {
        E("\t%s\t%s, %s\t\t# LD %s\n", mov_of(t), mem(v), rname(r, t), opd_text(y));
        nm[v].regs |= BIT(r);
    }
    return r;
}

/* Set the result register */
static void set_result(int x, int r)
{
    forget_reg(r);
    nm[x].regs = BIT(r);
    nm[x].inmem = 0;
}

/* Choose the result register */
static int result_reg(int x, int prefer, unsigned locked, int qi)
{
    advance_uses();
    VType t = nm[x].typ;
    if (prefer >= 0 && REG[prefer].cls == cls_of(t)) {
        int ok = 1;
        for (int v = 0; v < nnm && ok; v++) {
            if (!(nm[v].regs & BIT(prefer)) || v == x) continue;
            int dead = nm[v].nextuse < 0 && (!nm[v].is_var || nm[v].inmem ||
                                              (nm[v].regs & ~BIT(prefer)));
            if (!dead) ok = 0;
        }
        if (ok) { forget_reg(prefer); return prefer; }
    }
    return get_reg(cls_of(t), locked, x, qi);
}

/* Integer operand text */
static const char *isrc(const Opd *y, unsigned *locked, int qi, VType t)
{
    static char b[4][32]; static int k = 0; k = (k + 1) % 4;
    if (y->kind == OK_INT) { snprintf(b[k], 32, "$%ld", y->ival); return b[k]; }
    int r = load(y, locked, qi);
    snprintf(b[k], 32, "%s", rname(r, t));
    return b[k];
}

/* Store changed variables at block end */
static void block_exit_stores(void)
{
    for (int v = 0; v < nnm; v++)
        if (nm[v].is_var && !nm[v].inmem && nm[v].regs) store(v);
}

/* Block entry */
static void block_entry(void)
{
    for (int v = 0; v < nnm; v++) { nm[v].regs = 0; nm[v].inmem = 1; nm[v].nextuse = -1; }
}

/* Save caller-saved registers */
static void save_caller_saved(int qi)
{
    for (int r = 0; r < NREG; r++) {
        if (REG[r].callee_saved) continue;
        for (int v = 0; v < nnm; v++) {
            if (!(nm[v].regs & BIT(r))) continue;
            unsigned safe = 0;
            for (int s = 0; s < NREG; s++) if (REG[s].callee_saved) safe |= BIT(s);
            if (!nm[v].inmem && !(nm[v].regs & safe) && needed(v, qi)) store(v);
        }
    }
}

/* Forget caller-saved registers */
static void forget_caller_saved(void)
{
    for (int r = 0; r < NREG; r++) if (!REG[r].callee_saved) forget_reg(r);
}

/* Run-time error call */
static void fail(const char *msg, int line)
{
    E("\tleaq\t%s(%%rip), %%rdi\n\tmovl\t$%d, %%esi\n\tcall\trt_error\n", msg, line);
}

/* Condition code for a relop */
static const char *cc(QOp op, int flt, int negate)
{
    static const char *ti[][2] = { {"e","ne"}, {"ne","e"}, {"l","ge"}, {"g","le"}, {"le","g"}, {"ge","l"} };
    static const char *tf[][2] = { {"e","ne"}, {"ne","e"}, {"b","ae"}, {"a","be"}, {"be","a"}, {"ae","b"} };
    return flt ? tf[op - Q_EQ][negate] : ti[op - Q_EQ][negate];
}

/* Compare y with z, setting the flags */
static void compare(const Opd *y, const Opd *z, int flt, unsigned *locked, int qi)
{
    if (flt) {
        int ry = load(y, locked, qi);
        if (z->kind == OK_FLT) E("\tucomisd\t.LF%d(%%rip), %s\n", fconst(z->fval), rname(ry, T_FLT));
        else { int rz = load(z, locked, qi); E("\tucomisd\t%s, %s\n", rname(rz, T_FLT), rname(ry, T_FLT)); }
        return;
    }
    const char *a;
    if (y->kind == OK_INT) { E("\tmovl\t$%ld, %%eax\n", y->ival); a = "%eax"; }
    else a = rname(load(y, locked, qi), T_INT);
    const char *b = isrc(z, locked, qi, T_INT);
    E("\tcmpl\t%s, %s\n", b, a);
}

/* Load an offset into %rax */
static void offset_to_rax(const Opd *i, unsigned *locked, int qi)
{
    if (i->kind == OK_INT) { E("\tmovq\t$%ld, %%rax\n", i->ival); return; }
    int r = load(i, locked, qi);
    if (nm[name_of(i)].typ == T_INT) E("\tmovslq\t%s, %%rax\n", rname(r, T_INT));
    else                             E("\tmovq\t%s, %%rax\n", rname(r, T_ADDR));
}

static int param_area;

/* Translate quadruple qi */
static void gen_quad(int qi, int block_last)
{
    Quad *q = &F->q[qi];
    char text[160];
    quad_text(q, text, sizeof text);
    if (q->op != Q_LABEL) E("\t\t\t\t# (%d) %s\n", qi, text);

    int x  = name_of(&q->res), y = name_of(&q->a), z = name_of(&q->b);
    unsigned locked = 0;
    if (y >= 0) nm[y].nextuse = qi;
    if (z >= 0) nm[z].nextuse = qi;
    if (x >= 0) nm[x].nextuse = (q->op == Q_STORE || q->op == Q_MEMCPY) ? qi : q->nu_res;
    cur_q = q;

    switch (q->op) {
    case Q_ADD: case Q_SUB: case Q_MUL:
        if (q->typ == T_FLT) {
            static const char *m[] = { "addsd", "subsd", "mulsd" };
            int ry = load(&q->a, &locked, qi);
            const char *zs; char zb[32];
            if (q->b.kind == OK_FLT) { snprintf(zb, sizeof zb, ".LF%d(%%rip)", fconst(q->b.fval)); zs = zb; }
            else zs = rname(load(&q->b, &locked, qi), T_FLT);
            int rx = result_reg(x, ry, locked, qi);
            if (rx != ry) E("\tmovapd\t%s, %s\n", rname(ry, T_FLT), rname(rx, T_FLT));
            E("\t%s\t%s, %s\n", m[q->op - Q_ADD], zs, rname(rx, T_FLT));
            set_result(x, rx);
        } else if (q->typ == T_ADDR) {
            int ry = load(&q->a, &locked, qi);
            if (q->b.kind != OK_INT) offset_to_rax(&q->b, &locked, qi);
            int rx = result_reg(x, ry, locked, qi);
            if (rx != ry) E("\tmovq\t%s, %s\n", rname(ry, T_ADDR), rname(rx, T_ADDR));
            if (q->b.kind == OK_INT) E("\taddq\t$%ld, %s\n", q->b.ival, rname(rx, T_ADDR));
            else                     E("\taddq\t%%rax, %s\n", rname(rx, T_ADDR));
            set_result(x, rx);
        } else {
            static const char *m[] = { "addl", "subl", "imull" };
            int ry = -1;
            if (q->a.kind != OK_INT) ry = load(&q->a, &locked, qi);
            const char *zs = isrc(&q->b, &locked, qi, T_INT);
            int rx = result_reg(x, ry, locked, qi);
            if (ry < 0)        E("\tmovl\t$%ld, %s\n", q->a.ival, rname(rx, T_INT));
            else if (rx != ry) E("\tmovl\t%s, %s\n", rname(ry, T_INT), rname(rx, T_INT));
            E("\t%s\t%s, %s\n", m[q->op - Q_ADD], zs, rname(rx, T_INT));
            set_result(x, rx);
        }
        break;

    case Q_DIV:
        if (q->typ == T_FLT) {
            int ry = load(&q->a, &locked, qi);
            char zb[32];
            if (q->b.kind == OK_FLT) snprintf(zb, sizeof zb, ".LF%d(%%rip)", fconst(q->b.fval));
            else snprintf(zb, sizeof zb, "%s", rname(load(&q->b, &locked, qi), T_FLT));
            int rx = result_reg(x, ry, locked, qi);
            if (rx != ry) E("\tmovapd\t%s, %s\n", rname(ry, T_FLT), rname(rx, T_FLT));
            E("\tdivsd\t%s, %s\n", zb, rname(rx, T_FLT));
            set_result(x, rx);
        } else {
            const char *zs;
            if (q->b.kind == OK_INT) { E("\tmovl\t$%ld, %%ecx\n", q->b.ival); zs = "%ecx"; }
            else zs = rname(load(&q->b, &locked, qi), T_INT);
            if (!(q->b.kind == OK_INT && q->b.ival != 0)) {
                int ok = ++uniq;
                E("\ttestl\t%s, %s\n\tjne\t.Lok%d\n", zs, zs, ok);
                fail(".Lmsg_div", q->line);
                E(".Lok%d:\n", ok);
            }
            if (q->a.kind == OK_INT) E("\tmovl\t$%ld, %%eax\n", q->a.ival);
            else E("\tmovl\t%s, %%eax\n", rname(load(&q->a, &locked, qi), T_INT));
            E("\tcltd\n\tidivl\t%s\n", zs);
            int rx = result_reg(x, -1, locked, qi);
            E("\tmovl\t%%eax, %s\n", rname(rx, T_INT));
            set_result(x, rx);
        }
        break;

    case Q_AND: case Q_OR: {
        if (q->a.kind == OK_INT) E("\tmovl\t$%ld, %%eax\n", q->a.ival);
        else E("\tmovl\t%s, %%eax\n", rname(load(&q->a, &locked, qi), T_INT));
        if (q->b.kind == OK_INT) E("\tmovl\t$%ld, %%ecx\n", q->b.ival);
        else E("\tmovl\t%s, %%ecx\n", rname(load(&q->b, &locked, qi), T_INT));
        int rx = result_reg(x, -1, locked, qi);
        E("\ttestl\t%%eax, %%eax\n\tsetne\t%%al\n\ttestl\t%%ecx, %%ecx\n\tsetne\t%%cl\n");
        E("\t%s\t%%cl, %%al\n\tmovzbl\t%%al, %s\n", q->op == Q_AND ? "andb" : "orb", rname(rx, T_INT));
        set_result(x, rx);
        break;
    }

    case Q_EQ: case Q_NE: case Q_LT: case Q_GT: case Q_LE: case Q_GE: {
        int flt = q->typ == T_FLT;
        compare(&q->a, &q->b, flt, &locked, qi);
        int rx = result_reg(x, -1, locked, qi);
        E("\tset%s\t%%al\n\tmovzbl\t%%al, %s\n", cc(q->op, flt, 0), rname(rx, T_INT));
        set_result(x, rx);
        break;
    }

    case Q_MINUS:
        if (q->typ == T_FLT) {
            int ry = load(&q->a, &locked, qi);
            int rx = result_reg(x, -1, locked, qi);
            E("\tpxor\t%s, %s\n\tsubsd\t%s, %s\n", rname(rx, T_FLT), rname(rx, T_FLT),
              rname(ry, T_FLT), rname(rx, T_FLT));
            set_result(x, rx);
        } else {
            int ry = load(&q->a, &locked, qi);
            int rx = result_reg(x, ry, locked, qi);
            if (rx != ry) E("\tmovl\t%s, %s\n", rname(ry, T_INT), rname(rx, T_INT));
            E("\tnegl\t%s\n", rname(rx, T_INT));
            set_result(x, rx);
        }
        break;

    case Q_NOT: {
        int ry = load(&q->a, &locked, qi);
        E("\ttestl\t%s, %s\n", rname(ry, T_INT), rname(ry, T_INT));
        int rx = result_reg(x, -1, locked, qi);
        E("\tsete\t%%al\n\tmovzbl\t%%al, %s\n", rname(rx, T_INT));
        set_result(x, rx);
        break;
    }

    case Q_I2F: {
        const char *ys = isrc(&q->a, &locked, qi, T_INT);
        if (q->a.kind == OK_INT) { E("\tmovl\t%s, %%eax\n", ys); ys = "%eax"; }
        int rx = result_reg(x, -1, locked, qi);
        E("\tcvtsi2sdl\t%s, %s\n", ys, rname(rx, T_FLT));
        set_result(x, rx);
        break;
    }

    case Q_ASSIGN:
        if (q->a.kind == OK_INT || q->a.kind == OK_FLT) {
            int rx = get_reg(cls_of(nm[x].typ), 0, x, qi);
            if (q->a.kind == OK_INT) E("\tmovl\t$%ld, %s\n", q->a.ival, rname(rx, T_INT));
            else E("\tmovsd\t.LF%d(%%rip), %s\n", fconst(q->a.fval), rname(rx, T_FLT));
            set_result(x, rx);
        } else {
            int ry = load(&q->a, &locked, qi);
            if (x != y) {
                /* Ry now also holds x, and x is nowhere else */
                nm[x].regs = BIT(ry);
                nm[x].inmem = 0;
            }
        }
        break;

    case Q_ADDR: {
        int rx = result_reg(x, -1, 0, qi);
        E("\tleaq\t%d(%%rbp), %s\n", q->a.sym->offset, rname(rx, T_ADDR));
        set_result(x, rx);
        break;
    }

    case Q_INDEX: {
        int base = q->a.sym->offset;
        char addr[48];
        if (q->b.kind == OK_INT) snprintf(addr, sizeof addr, "%ld(%%rbp)", base + q->b.ival);
        else { offset_to_rax(&q->b, &locked, qi); snprintf(addr, sizeof addr, "%d(%%rbp,%%rax)", base); }
        int rx = result_reg(x, -1, locked, qi);
        E("\t%s\t%s, %s\n", mov_of(q->typ), addr, rname(rx, q->typ));
        set_result(x, rx);
        break;
    }

    case Q_INDEXSTORE: {
        int base = q->res.sym->offset;
        const char *vs;
        if (q->typ == T_FLT) vs = rname(load(&q->a, &locked, qi), T_FLT);
        else vs = isrc(&q->a, &locked, qi, q->typ);
        char addr[48];
        if (q->b.kind == OK_INT) snprintf(addr, sizeof addr, "%ld(%%rbp)", base + q->b.ival);
        else { offset_to_rax(&q->b, &locked, qi); snprintf(addr, sizeof addr, "%d(%%rbp,%%rax)", base); }
        E("\t%s\t%s, %s\n", mov_of(q->typ), vs, addr);
        break;
    }

    case Q_DEREF: {
        int rp = load(&q->a, &locked, qi);
        int rx = result_reg(x, rp, locked, qi);
        E("\t%s\t(%s), %s\n", mov_of(q->typ), rname(rp, T_ADDR), rname(rx, q->typ));
        set_result(x, rx);
        break;
    }

    case Q_STORE: {
        int rp = load(&q->res, &locked, qi);
        const char *vs;
        if (q->typ == T_FLT) vs = rname(load(&q->a, &locked, qi), T_FLT);
        else vs = isrc(&q->a, &locked, qi, q->typ);
        E("\t%s\t%s, (%s)\n", mov_of(q->typ), vs, rname(rp, T_ADDR));
        break;
    }

    case Q_MEMCPY: {
        int rs = load(&q->a, &locked, qi);
        int rd = load(&q->res, &locked, qi);
        E("\tmovq\t%s, %%rsi\n\tmovq\t%s, %%rdi\n\tmovl\t$%ld, %%ecx\n\trep movsb\n",
          rname(rs, T_ADDR), rname(rd, T_ADDR), q->n);
        break;
    }

    case Q_CHECK: {
        int ok = ++uniq;
        const char *is = isrc(&q->a, &locked, qi, T_INT);
        if (q->a.kind == OK_INT) { E("\tmovl\t%s, %%eax\n", is); is = "%eax"; }
        char bs[32];
        if (q->b.kind != OK_NONE) {
            int rb = load(&q->b, &locked, qi);
            snprintf(bs, sizeof bs, "%s", rname(rb, T_INT));
        } else {
            snprintf(bs, sizeof bs, "$%ld", q->n);
        }
        E("\tcmpl\t%s, %s\n\tjb\t.Lok%d\n", bs, is, ok);
        E("\tmovl\t%s, %%esi\n\tmovl\t%s, %%edx\n\tmovl\t$%d, %%edi\n\tcall\trt_range\n",
          is, bs, q->line);
        E(".Lok%d:\n", ok);
        break;
    }

    case Q_LABEL:
        E(".L%d_%ld:\n", fidx, q->a.ival);
        break;

    case Q_GOTO:
        block_exit_stores();
        E("\tjmp\t.L%d_%ld\n", fidx, q->a.ival);
        break;

    case Q_IFFALSE: {
        int flt = q->typ == T_FLT;
        compare(&q->a, &q->b, flt, &locked, qi);
        block_exit_stores();
        E("\tj%s\t.L%d_%ld\n", cc(q->relop, flt, 1), fidx, q->res.ival);
        break;
    }

    case Q_PARAM: {
        /* Calling sequence: the caller stores each actual into the callee's record */
        if (qi == 0 || F->q[qi - 1].op != Q_PARAM) {
            int k = qi;
            while (k < F->nq && F->q[k].op != Q_CALL) k++;
            param_area = (int)((F->q[k].n + 15) & ~15L);
            if (param_area) E("\tsubq\t$%d, %%rsp\n", param_area);
        }
        if (q->typ == T_FLT) {
            if (q->a.kind == OK_FLT) {
                E("\tmovsd\t.LF%d(%%rip), %%xmm0\n\tmovsd\t%%xmm0, %ld(%%rsp)\n", fconst(q->a.fval), q->n);
            } else {
                int r = load(&q->a, &locked, qi);
                E("\tmovsd\t%s, %ld(%%rsp)\n", rname(r, T_FLT), q->n);
            }
        } else {
            const char *vs = isrc(&q->a, &locked, qi, q->typ);
            E("\t%s\t%s, %ld(%%rsp)\n", mov_of(q->typ), vs, q->n);
        }
        break;
    }

    case Q_CALL: {
        int area = q->nparams ? param_area : 0;
        save_caller_saved(qi);
        E("\tcall\t%s\n", q->callee);
        if (area) E("\taddq\t$%d, %%rsp\n", area);
        forget_caller_saved();
        param_area = 0;
        if (x >= 0) {
            int rx = get_reg(cls_of(nm[x].typ), 0, x, qi);
            if (nm[x].typ == T_FLT) E("\tmovapd\t%%xmm0, %s\n", rname(rx, T_FLT));
            else E("\t%s\t%s, %s\n", mov_of(nm[x].typ), nm[x].typ == T_INT ? "%eax" : "%rax",
                   rname(rx, nm[x].typ));
            set_result(x, rx);
        }
        break;
    }

    case Q_RETURN:
        if (q->a.kind != OK_NONE) {
            if (q->typ == T_FLT) {
                if (q->a.kind == OK_FLT) E("\tmovsd\t.LF%d(%%rip), %%xmm0\n", fconst(q->a.fval));
                else E("\tmovapd\t%s, %%xmm0\n", rname(load(&q->a, &locked, qi), T_FLT));
            } else {
                const char *vs = isrc(&q->a, &locked, qi, q->typ);
                E("\t%s\t%s, %s\n", mov_of(q->typ), vs, q->typ == T_INT ? "%eax" : "%rax");
            }
        }
        E("\tjmp\t.Lret%d\n", fidx);
        break;

    case Q_READ: {
        int ok = ++uniq;
        int rp = load(&q->a, &locked, qi);
        E("\tmovq\t%s, %%rsi\n", rname(rp, T_ADDR));
        /* read() writes memory */
        for (int v = 0; v < nnm; v++) if (nm[v].is_var) store(v);
        save_caller_saved(qi);
        E("\tleaq\t%s(%%rip), %%rdi\n\txorl\t%%eax, %%eax\n\tcall\tscanf@PLT\n",
          q->typ == T_FLT ? ".Lfmt_rf" : ".Lfmt_ri");
        E("\tcmpl\t$1, %%eax\n\tje\t.Lok%d\n", ok);
        fail(".Lmsg_read", q->line);
        E(".Lok%d:\n", ok);
        forget_caller_saved();
        for (int v = 0; v < nnm; v++) if (nm[v].is_var) { nm[v].regs = 0; nm[v].inmem = 1; }
        break;
    }

    case Q_WRITE:
        if (q->typ == T_FLT) {
            if (q->a.kind == OK_FLT) E("\tmovsd\t.LF%d(%%rip), %%xmm0\n", fconst(q->a.fval));
            else E("\tmovapd\t%s, %%xmm0\n", rname(load(&q->a, &locked, qi), T_FLT));
            save_caller_saved(qi);
            E("\tleaq\t.Lfmt_wf(%%rip), %%rdi\n\tmovl\t$1, %%eax\n\tcall\tprintf@PLT\n");
        } else {
            const char *vs = isrc(&q->a, &locked, qi, T_INT);
            E("\tmovl\t%s, %%esi\n", vs);
            save_caller_saved(qi);
            E("\tleaq\t.Lfmt_wi(%%rip), %%rdi\n\txorl\t%%eax, %%eax\n\tcall\tprintf@PLT\n");
        }
        forget_caller_saved();
        break;

    default:
        break;
    }

    advance_uses();

    /* A block that does not end in a jump falls through: store at its end */
    if (qi == block_last && q->op != Q_GOTO && q->op != Q_IFFALSE && q->op != Q_RETURN)
        block_exit_stores();
}

/* Generate one function */
static void gen_function(FuncIR *f)
{
    F = f;
    nm = NULL; nnm = 0; used_callee = 0;

    /* Every temporary gets a tempvar slot in the frame */
    for (int i = 0; i < f->nt; i++) {
        int seen = 0;
        for (int k = 0; k < f->nq && !seen; k++) {
            Quad *q = &f->q[k];
            if ((q->res.kind == OK_TEMP && q->res.ival == i + 1) ||
                (q->a.kind == OK_TEMP && q->a.ival == i + 1) ||
                (q->b.kind == OK_TEMP && q->b.ival == i + 1)) seen = 1;
        }
        if (!seen) continue;
        char name[16]; snprintf(name, sizeof name, "t%d", i + 1);
        VType ty = f->t[i].typ;
        f->t[i].slot = mem_new_slot(f->scope, name,
                                    ti_make(ty == T_FLT ? "float" : ty == T_INT ? "integer" : "address", 0),
                                    ty == T_INT ? INT_W : (ty == T_FLT ? FLT_W : ADDR_W));
    }
    for (int k = 0; k < f->nq; k++) {
        add_name(&f->q[k].res); add_name(&f->q[k].a); add_name(&f->q[k].b);
    }

    /* Body into a buffer: the frame size is known only afterwards */
    char *body = NULL; size_t blen = 0;
    o = open_memstream(&body, &blen);
    for (int b = 0; b < f->nb; b++) {
        block_entry();
        /* Next use at block entry = first use inside the block */
        for (int k = f->b[b].last; k >= f->b[b].first; k--) {
            Quad *q = &f->q[k];
            int u[3] = { name_of(&q->a), name_of(&q->b),
                         (q->op == Q_STORE || q->op == Q_MEMCPY) ? name_of(&q->res) : -1 };
            for (int j = 0; j < 3; j++) if (u[j] >= 0) nm[u[j]].nextuse = k;
        }
        for (int k = f->b[b].first; k <= f->b[b].last; k++) gen_quad(k, f->b[b].last);
    }
    fclose(o);

    o = out;
    for (int r = 0; r < NREG; r++)
        if (used_callee & BIT(r)) {
            char n[24]; snprintf(n, sizeof n, "<save %s>", REG[r].r64);
            save_slot[r] = mem_new_slot(f->scope, n, ti_make("address", 0), ADDR_W);
        }
    int frame = (f->scope->locals + 15) & ~15;
    f->scope->size = frame;

    E("\n# ------------------------------------------------------------------\n");
    E("# %s   scope offset -%d, frame %d bytes, %d quadruples, %d blocks\n",
      f->src_name, f->scope->locals, frame, f->nq, f->nb);
    E("# ------------------------------------------------------------------\n");
    if (f->is_main) E("\t.globl\tmain\n");
    E("\t.type\t%s, @function\n%s:\n", f->label, f->label);
    E("\tpushq\t%%rbp\t\t\t\t# control link\n\tmovq\t%%rsp, %%rbp\n");
    if (frame) {
        E("\tsubq\t$%d, %%rsp\t\t\t# locals, temporaries, saved registers\n", frame);
        E("\tleaq\t-%d(%%rbp), %%rdi\n\tmovl\t$%d, %%ecx\n\txorl\t%%eax, %%eax\n\trep stosq\n",
          frame, frame / 8);
    }
    for (int r = 0; r < NREG; r++)
        if (used_callee & BIT(r)) E("\tmovq\t%s, %d(%%rbp)\n", REG[r].r64, save_slot[r]->offset);
    fwrite(body, 1, blen, out);
    free(body);
    E(".Lret%d:\n", fidx);
    for (int r = 0; r < NREG; r++)
        if (used_callee & BIT(r)) E("\tmovq\t%d(%%rbp), %s\n", save_slot[r]->offset, REG[r].r64);
    if (f->is_main) E("\txorl\t%%eax, %%eax\n");
    E("\tleave\n\tret\n\t.size\t%s, .-%s\n", f->label, f->label);
    free(nm);
}

/* Run-time routines and data */
static void gen_runtime(void)
{
    o = out;
    E("\n# ------------------------------------------------------------------\n");
    E("# run-time support: dynamic checks report on stderr and exit with 1\n");
    E("# ------------------------------------------------------------------\n");
    E("\t.type\trt_error, @function\n");
    E("rt_error:\t\t\t\t# %%rdi = message, %%esi = source line\n");
    E("\tpushq\t%%rbp\n\tmovq\t%%rsp, %%rbp\n\tpushq\t%%rbx\n\tpushq\t%%r12\n");
    E("\tmovq\t%%rdi, %%rbx\n\tmovl\t%%esi, %%r12d\n");
    E("\txorl\t%%edi, %%edi\n\tcall\tfflush@PLT\n");
    E("\tmovl\t$2, %%edi\n\tleaq\t.Lfmt_err(%%rip), %%rsi\n\tmovl\t%%r12d, %%edx\n");
    E("\tmovq\t%%rbx, %%rcx\n\txorl\t%%eax, %%eax\n\tcall\tdprintf@PLT\n");
    E("\tmovl\t$1, %%edi\n\tcall\texit@PLT\n");
    E("\t.size\trt_error, .-rt_error\n\n");
    E("\t.type\trt_range, @function\n");
    E("rt_range:\t\t\t\t# %%edi = line, %%esi = subscript, %%edx = bound\n");
    E("\tpushq\t%%rbp\n\tmovq\t%%rsp, %%rbp\n\tpushq\t%%rbx\n\tpushq\t%%r12\n");
    E("\tpushq\t%%r13\n\tsubq\t$8, %%rsp\n");
    E("\tmovl\t%%edi, %%ebx\n\tmovl\t%%esi, %%r12d\n\tleal\t-1(%%rdx), %%r13d\n");
    E("\txorl\t%%edi, %%edi\n\tcall\tfflush@PLT\n");
    E("\tmovl\t$2, %%edi\n\tleaq\t.Lfmt_rng(%%rip), %%rsi\n\tmovl\t%%ebx, %%edx\n");
    E("\tmovl\t%%r12d, %%ecx\n\tmovl\t%%r13d, %%r8d\n\txorl\t%%eax, %%eax\n\tcall\tdprintf@PLT\n");
    E("\tmovl\t$1, %%edi\n\tcall\texit@PLT\n");
    E("\t.size\trt_range, .-rt_range\n");

    E("\n\t.section\t.rodata\n");
    E(".Lfmt_wi:\t.string\t\"%%d\\n\"\n");
    E(".Lfmt_wf:\t.string\t\"%%g\\n\"\n");
    E(".Lfmt_ri:\t.string\t\" %%d\"\n");
    E(".Lfmt_rf:\t.string\t\" %%lf\"\n");
    E(".Lfmt_err:\t.string\t\"runtime error at line %%d: %%s\\n\"\n");
    E(".Lfmt_rng:\t.string\t\"runtime error at line %%d: subscript %%d is outside the range 0..%%d\\n\"\n");
    E(".Lmsg_div:\t.string\t\"division by zero\"\n");
    E(".Lmsg_read:\t.string\t\"read() expected a number\"\n");
    if (nfpool) E("\t.align\t8\n");
    for (int i = 0; i < nfpool; i++) {
        uint64_t bits; memcpy(&bits, &fpool[i], sizeof bits);
        E(".LF%d:\t.quad\t0x%016llx\t\t# %g\n", i, (unsigned long long)bits, fpool[i]);
    }
}

/* Pass 6: write outputs/program.s */
void cg_emit(const char *path, const char *src)
{
    out = fopen(path, "w");
    if (!out) { perror(path); return; }
    o = out;
    nfpool = 0; uniq = 0;
    E("# x86-64 assembly (GNU as, AT&T syntax) generated from %s\n", src ? src : "(source)");
    E("# Each group of instructions is preceded by the quadruple it implements;\n");
    E("# LD / ST comments mark loads and stores made by the register descriptors.\n");
    E("\t.text\n");
    fidx = 0;
    for (FuncIR *f = ir_first; f; f = f->next, fidx++) gen_function(f);
    gen_runtime();
    o = out;
    E("\n\t.section\t.note.GNU-stack,\"\",@progbits\n");
    fclose(out);
    free(fpool); fpool = NULL; capfpool = 0;
}
