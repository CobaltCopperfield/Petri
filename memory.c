#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "codegen.h"

/* Integer or float scalar */
int mem_is_scalar(const TypeInfo *t)
{
    return t->ndim == 0 &&
           (!strcmp(t->base, "integer") || !strcmp(t->base, "float"));
}

/* A float scalar: lives in an SSE register */
int mem_is_float(const TypeInfo *t)
{
    return t->ndim == 0 && !strcmp(t->base, "float");
}

/* Class width and member offsets (bases first) */
int mem_class_size(SymTable *ct)
{
    if (!ct) return 0;
    if (ct->laid_out) return ct->size;
    ct->laid_out = 1;
    int offset = 0;
    for (int i = 0; i < ct->ninh; i++) {
        ct->base_off[i] = offset;
        offset += mem_class_size(ct->inh[i]);
    }
    for (Symbol *m = ct->first; m; m = m->next) {
        if (m->kind != SK_VARIABLE) continue;
        int w = mem_type_size(&m->type);
        if (w < 0) {
            sem_diag(SEV_ERROR, PH_MEMORY, "E31", m->line, m->col,
                     "data member '%s::%s' has an unspecified bound '[]', so the "
                     "width of class '%s' cannot be computed", ct->name, m->name, ct->name);
            w = 0;
        }
        m->size   = w;
        m->offset = offset;
        offset   += w;
    }
    ct->size = offset;
    return offset;
}

/* Element width */
int mem_elem_size(const TypeInfo *t)
{
    if (!strcmp(t->base, "integer")) return INT_W;
    if (!strcmp(t->base, "float"))   return FLT_W;
    return mem_class_size(st_class(t->base));
}

/* Width of a type (-1 if a bound is []) */
int mem_type_size(const TypeInfo *t)
{
    int w = mem_elem_size(t);
    for (int i = 0; i < t->ndim; i++) {
        if (t->dim[i] < 0) return -1;
        w *= t->dim[i];
    }
    return w;
}

/* Offset of a base sub-object (DFS) */
int mem_suboffset(SymTable *cls, SymTable *base)
{
    if (!cls || !base) return -1;
    if (cls == base) return 0;
    for (int i = 0; i < cls->ninh; i++) {
        int r = mem_suboffset(cls->inh[i], base);
        if (r >= 0) return cls->base_off[i] + r;
    }
    return -1;
}

/* New frame slot */
Symbol *mem_new_slot(SymTable *ftab, const char *name, TypeInfo t, int size)
{
    Symbol *s = st_add(ftab, name, SK_TEMP, t, 0, 0);
    s->size  = size;
    ftab->locals += size;
    s->offset = -ftab->locals;
    s->used = 1;
    return s;
}

/* Add a hidden parameter (<this>, <ret>) */
static Symbol *hidden_param(SymTable *ftab, const char *name, TypeInfo t)
{
    Symbol *s = st_add(ftab, name, SK_PARAM, t, 0, 0);
    if (ftab->first != s) {
        Symbol *p = ftab->first;
        while (p->next != s) p = p->next;
        p->next = NULL;
        ftab->last = p;
        s->next = ftab->first;
        ftab->first = s;
    }
    s->used = 1;
    s->by_ref = 1;
    return s;
}

/* Add <bound a> after each a[] parameter */
static void bound_params(SymTable *ftab)
{
    for (Symbol *s = ftab->first; s; s = s->next) {
        if (s->kind != SK_PARAM || s->type.ndim == 0 || s->type.dim[0] >= 0 || s->bound)
            continue;
        char name[SYM_NAME];
        snprintf(name, sizeof name, "<bound %.100s>", s->name);
        Symbol *b = st_add(ftab, name, SK_PARAM, ti_make("integer", 0), 0, 0);
        /* move it after s */
        if (s->next != b) {
            Symbol *p = s;
            while (p->next != b) p = p->next;
            p->next = NULL;
            ftab->last = p;
            b->next = s->next;
            s->next = b;
        }
        b->used = 1;
        s->bound = b;
    }
}

/* Activation record of one function */
static void frame_layout(Symbol *fn, SymTable *ftab, SymTable *class_ctx)
{
    if (!ftab) return;

    if (fn->kind == SK_MAIN)
        snprintf(fn->label, sizeof fn->label, "main");
    else if (class_ctx)
        snprintf(fn->label, sizeof fn->label, "%.120s.%.120s", class_ctx->name, fn->name);
    else
        snprintf(fn->label, sizeof fn->label, "F_%.200s", fn->name);

    bound_params(ftab);

    /* hidden parameters */
    if (fn->kind != SK_MAIN && fn->type.ndim == 0 && !mem_is_scalar(&fn->type)
        && strcmp(fn->type.base, "void"))
        hidden_param(ftab, "<ret>", fn->type);
    if (class_ctx)
        hidden_param(ftab, "<this>", ti_make(class_ctx->name, 0));

    /* after control link and return address */
    int poff = 16;
    ftab->locals = 0;
    for (Symbol *s = ftab->first; s; s = s->next) {
        if (s->kind == SK_PARAM) {
            if (!mem_is_scalar(&s->type)) s->by_ref = 1;
            s->size   = s->by_ref ? ADDR_W : mem_type_size(&s->type);
            s->offset = poff;
            poff     += s->size;
        } else if (s->kind == SK_VARIABLE) {
            int w = mem_type_size(&s->type);
            if (w < 0) {
                sem_diag(SEV_ERROR, PH_MEMORY, "E31", s->line, s->col,
                         "local array '%s' has an unspecified bound '[]'; "
                         "no storage can be reserved for it", s->name);
                w = 0;
            }
            s->size = w;
            ftab->locals += w;
            s->offset = -ftab->locals;
        }
    }
    fn->size = poff - 16;
}

/* Pass 3: storage allocation */
void mem_allocate(void)
{
    SymTable *G = st_global();

    for (Symbol *s = G->first; s; s = s->next)
        if (s->kind == SK_CLASS) s->size = mem_class_size(s->scope);

    for (Symbol *s = G->first; s; s = s->next) {
        if (s->kind == SK_CLASS) {
            for (Symbol *m = s->scope->first; m; m = m->next)
                if (m->kind == SK_FUNCTION) frame_layout(m, m->scope, s->scope);
        } else if (s->kind == SK_FUNCTION || s->kind == SK_MAIN) {
            frame_layout(s, s->scope, NULL);
        }
    }
}
