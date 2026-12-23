#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "semantic.h"

const char *TYPE_ERROR = "<error>";

static SymTable *global = NULL;
static SymTable *created_first = NULL, *created_last = NULL;

static IdEntry *id_bucket[ID_BUCKETS];
static IdEntry *id_head = NULL, *id_tail = NULL;

/* PJW hash */
static unsigned hashpjw(const char *s)
{
    unsigned h = 0, g;
    for (const char *p = s; *p != '\0'; p++) {
        h = (h << 4) + (unsigned char)*p;
        if ((g = h & 0xf0000000u) != 0) {
            h ^= g >> 24;
            h ^= g;
        }
    }
    return h % ID_BUCKETS;
}

/* Insert or find an identifier */
IdEntry *install_id(const char *lexeme, int line, int col)
{
    unsigned b = hashpjw(lexeme);
    for (IdEntry *e = id_bucket[b]; e; e = e->chain)
        if (strcmp(e->lex, lexeme) == 0) { e->count++; return e; }

    IdEntry *e = (IdEntry *)calloc(1, sizeof(IdEntry));
    if (!e) { fprintf(stderr, "out of memory building the identifier table\n"); exit(4); }
    strncpy(e->lex, lexeme, sizeof e->lex - 1);
    e->first_line = line;
    e->first_col  = col;
    e->count      = 1;
    e->chain      = id_bucket[b];
    id_bucket[b]  = e;
    if (id_tail) id_tail->next = e; else id_head = e;
    id_tail = e;
    return e;
}

/* First identifier */
IdEntry *id_first(void) { return id_head; }

/* Link a declaration to its identifier entry */
void st_bind_id(Symbol *s, IdEntry *e)
{
    if (!s || !e) return;
    s->id = e;
    Symbol **p = &e->decls;
    while (*p) p = &(*p)->id_next;
    *p = s;
}

/* Unlink a declaration from its identifier */
static void st_unbind_id(Symbol *s)
{
    if (!s->id) return;
    for (Symbol **p = &s->id->decls; *p; p = &(*p)->id_next)
        if (*p == s) { *p = s->id_next; break; }
    s->id = NULL;
}

/* Global table */
SymTable *st_global(void)
{
    if (!global) global = st_new("global", "global", NULL);
    return global;
}

/* New scope table */
SymTable *st_new(const char *name, const char *kind, SymTable *parent)
{
    SymTable *t = (SymTable *)calloc(1, sizeof(SymTable));
    if (!t) { fprintf(stderr, "out of memory building the symbol table\n"); exit(4); }
    strncpy(t->name, name, SCOPE_NAME - 1);
    strncpy(t->kind, kind, sizeof(t->kind) - 1);
    t->parent = parent;

    if (created_last) created_last->next_created = t; else created_first = t;
    created_last = t;
    return t;
}

/* Add a declaration to a table */
Symbol *st_add(SymTable *t, const char *name, SymKind kind,
               TypeInfo type, int line, int col)
{
    Symbol *s = (Symbol *)calloc(1, sizeof(Symbol));
    if (!s) { fprintf(stderr, "out of memory building the symbol table\n"); exit(4); }
    strncpy(s->name, name, SYM_NAME - 1);
    s->kind  = kind;
    s->type  = type;
    s->line  = line;
    s->col   = col;
    s->owner = t;

    if (t->last) t->last->next = s; else t->first = s;
    t->last = s;
    return s;
}

/* Empty a table */
void st_clear(SymTable *t)
{
    Symbol *s = t->first;
    while (s) { Symbol *ns = s->next; st_unbind_id(s); free(s); s = ns; }
    t->first = t->last = NULL;
}

/* Search one table */
Symbol *st_local(SymTable *t, const char *name)
{
    if (!t) return NULL;
    for (Symbol *s = t->first; s; s = s->next)
        if (strcmp(s->name, name) == 0) return s;
    return NULL;
}

/* Look up a name in enclosing scopes */
Symbol *st_lookup(SymTable *t, const char *name, SymTable **found_in)
{
    for (SymTable *p = t; p; p = p->parent) {
        Symbol *s;
        if (strcmp(p->kind, "class") == 0)
            s = st_member(p, name, found_in);
        else if ((s = st_local(p, name)) && found_in)
            *found_in = p;
        if (s) return s;
    }
    return NULL;
}

/* Find a class member (BFS over base classes) */
Symbol *st_member(SymTable *classtab, const char *name, SymTable **found_in)
{
    SymTable *queue[SYM_MAXCLASS];
    int head = 0, tail = 0;
    if (!classtab) return NULL;
    queue[tail++] = classtab;

    while (head < tail) {
        SymTable *c = queue[head++];
        Symbol *s = st_local(c, name);
        if (s) { if (found_in) *found_in = c; return s; }

        for (int i = 0; i < c->ninh; i++) {
            SymTable *b = c->inh[i];
            int seen = 0;
            for (int k = 0; k < tail; k++) if (queue[k] == b) seen = 1;
            if (b && !seen && tail < SYM_MAXCLASS) queue[tail++] = b;
        }
    }
    return NULL;
}

/* Is target a base class of 'from'? (BFS) */
int st_reaches(SymTable *from, SymTable *target)
{
    SymTable *queue[SYM_MAXCLASS];
    int head = 0, tail = 0;
    if (!from || !target) return 0;

    for (int i = 0; i < from->ninh; i++)
        if (from->inh[i] && tail < SYM_MAXCLASS) queue[tail++] = from->inh[i];

    while (head < tail) {
        SymTable *c = queue[head++];
        if (c == target) return 1;
        for (int i = 0; i < c->ninh; i++) {
            SymTable *b = c->inh[i];
            int seen = 0;
            for (int k = 0; k < tail; k++) if (queue[k] == b) seen = 1;
            if (b && !seen && tail < SYM_MAXCLASS) queue[tail++] = b;
        }
    }
    return 0;
}

/* The table of a declared class, or NULL */
SymTable *st_class(const char *name)
{
    Symbol *s = st_local(st_global(), name);
    if (s && s->kind == SK_CLASS) return s->scope;
    return NULL;
}

/* New type */
TypeInfo ti_make(const char *base, int ndim)
{
    TypeInfo t;
    memset(&t, 0, sizeof t);
    strncpy(t.base, base ? base : TYPE_ERROR, SYM_NAME - 1);
    t.ndim = ndim;
    for (int i = 0; i < SYM_MAXDIM; i++) t.dim[i] = -1;
    return t;
}

/* Same base type and same number of dimensions */
int ti_same(const TypeInfo *a, const TypeInfo *b)
{
    return strcmp(a->base, b->base) == 0 && a->ndim == b->ndim;
}

/* Type as text, e.g. float[10] */
const char *ti_text(const TypeInfo *t)
{
    static char buf[4][TYPE_TEXT];
    static int  turn = 0;
    turn = (turn + 1) % 4;
    char *out = buf[turn];

    int n = snprintf(out, TYPE_TEXT, "%s", t->base);
    for (int i = 0; i < t->ndim && n < TYPE_TEXT; i++) {
        if (t->dim[i] >= 0) n += snprintf(out + n, TYPE_TEXT - n, "[%d]", t->dim[i]);
        else                n += snprintf(out + n, TYPE_TEXT - n, "[]");
    }
    return out;
}

/* Kind words of the identifier-table section */
static const char *kind_text(SymKind k)
{
    switch (k) {
    case SK_CLASS:    return "class";
    case SK_FUNCTION: return "function";
    case SK_VARIABLE: return "variable";
    case SK_PARAM:    return "parameter";
    case SK_MAIN:     return "main";
    case SK_TEMP:     return "tempvar";
    }
    return "?";
}

/* Kind words of the scoped tables */
static const char *table_kind(SymKind k)
{
    switch (k) {
    case SK_CLASS:    return "class";
    case SK_FUNCTION: return "func";
    case SK_MAIN:     return "func";
    case SK_VARIABLE: return "var";
    case SK_PARAM:    return "param";
    case SK_TEMP:     return "tempvar";
    }
    return "?";
}

#define TYPE_COL   26
#define ROW_TEXT   (TYPE_COL + 75)
#define MAX_DEPTH  2
#define BOX_W(d)   (ROW_TEXT + 4 + 8 * (MAX_DEPTH - (d)))

static void dump_table(FILE *f, SymTable *t, int depth);

/* Print one box line */
static void box_line(FILE *f, int depth, const char *body, char fill)
{
    int w = BOX_W(depth) - (fill == ' ' ? 4 : 0);
    for (int i = 0; i < depth; i++) fputs("|   ", f);
    if (fill == ' ') fprintf(f, "| %-*.*s |", w, w, body);
    else             for (int i = 0; i < w; i++) fputc(fill, f);
    for (int i = 0; i < depth; i++) fputs("   |", f);
    fputc('\n', f);
}

/* Print one symbol row (DFS preorder of scopes) */
static void dump_symbol(FILE *f, Symbol *s, int depth)
{
    char type[320];
    if (s->kind == SK_FUNCTION || s->kind == SK_MAIN) {
        /* function type */
        size_t k = (size_t)snprintf(type, sizeof type, "%s :", ti_text(&s->type));
        if (s->nparams == 0) snprintf(type + k, sizeof type - k, " nil");
        for (int i = 0; i < s->nparams && k < sizeof type - 2; i++)
            k += (size_t)snprintf(type + k, sizeof type - k, "%s %s", i ? "," : "",
                                  ti_text(&s->param[i]));
    } else if (s->kind == SK_CLASS) {
        snprintf(type, sizeof type, "class");
    } else {
        snprintf(type, sizeof type, "%s%s", ti_text(&s->type),
                 s->kind == SK_PARAM && s->by_ref ? " (address)" : "");
    }

    char size[16] = "", off[16] = "", at[16] = "";
    if (s->kind == SK_CLASS || s->kind == SK_VARIABLE || s->kind == SK_PARAM || s->kind == SK_TEMP)
        snprintf(size, sizeof size, "%d", s->size);
    if (s->kind == SK_VARIABLE || s->kind == SK_PARAM || s->kind == SK_TEMP)
        snprintf(off, sizeof off, "%d", s->offset);
    if (s->line) snprintf(at, sizeof at, "%d:%d", s->line, s->col);

    char note[64] = "";
    if (s->visibility[0]) strcat(note, s->visibility);
    if (s->kind == SK_FUNCTION && s->declared && !s->defined)
        strcat(note, note[0] ? " NOT defined" : "NOT defined");
    if ((s->kind == SK_VARIABLE || s->kind == SK_PARAM) && s->line && !s->used)
        strcat(note, note[0] ? " never used" : "never used");
    if (s->kind == SK_PARAM && !s->line) strcat(note, "hidden");

    /* wrap long types */
    const char *rest = type;
    int first = 1;
    while (first || *rest) {
        char part[TYPE_COL + 1];
        int len = (int)strlen(rest);
        if (len > TYPE_COL) {
            len = TYPE_COL;
            while (len > 0 && rest[len - 1] != ',') len--;
            if (len == 0) len = TYPE_COL;
        }
        snprintf(part, sizeof part, "%.*s", len, rest);
        rest += len;
        while (*rest == ' ') rest++;

        char row[256];
        if (first)
            snprintf(row, sizeof row, "%-7s | %-14.14s | %-*s | %5s | %6s | %-7s | %-18.18s",
                     table_kind(s->kind), s->name, TYPE_COL, part, size, off, at, note);
        else
            snprintf(row, sizeof row, "%-7s | %-14s |   %-*s | %5s | %6s | %-7s | %-18s",
                     "", "", TYPE_COL - 2, part, "", "", "", "");
        box_line(f, depth, row, ' ');
        first = 0;
    }

    if (s->scope) dump_table(f, s->scope, depth + 1);
}

/* Print the box of one scope */
static void dump_table(FILE *f, SymTable *t, int depth)
{
    char head[512];
    if (!strcmp(t->kind, "class")) {
        int n = snprintf(head, sizeof head, "table: %s   scope size: %d", t->name, t->size);
        for (int i = 0; i < t->ninh && n < (int)sizeof head; i++)
            n += snprintf(head + n, sizeof head - n, "%s %s@%d", i ? "," : "   inherits",
                          t->inh_name[i], t->base_off[i]);
    } else if (!strcmp(t->kind, "global")) {
        snprintf(head, sizeof head, "table: global   scope offset: 0");
    } else {
        snprintf(head, sizeof head, "table: %s   scope offset: %d", t->name, -t->locals);
    }
    box_line(f, depth, "", '=');
    box_line(f, depth, head, ' ');
    box_line(f, depth, "", '=');
    if (!t->first) box_line(f, depth, "  (empty)", ' ');
    for (Symbol *s = t->first; s; s = s->next) dump_symbol(f, s, depth);
    box_line(f, depth, "", '=');
}

/* Write both tiers to 'path' */
void st_dump(const char *path, const char *src)
{
    FILE *f = fopen(path, "w");
    if (!f) { perror(path); return; }

    fprintf(f, "SYMBOL TABLE FOR %s\n\n", src ? src : "(source)");

    /* Tier 0, in first-seen order */
    fprintf(f, "1. IDENTIFIER TABLE  (built by the scanner: one entry per distinct name)\n");
    fprintf(f, "   Hash table, %d chains. DECLARED AS is added by pass 1.\n\n", ID_BUCKETS);
    fprintf(f, "    %-18s %-10s %-6s %s\n", "NAME", "FIRST AT", "COUNT", "DECLARED AS");
    fprintf(f, "-------------------------------------------------------------------------------\n");
    int n = 0;
    for (IdEntry *e = id_first(); e; e = e->next, n++) {
        char at[24];
        snprintf(at, sizeof at, "%d:%d", e->first_line, e->first_col);
        fprintf(f, "    %-18s %-10s %5d  ", e->lex, at, e->count);
        if (!e->decls) fprintf(f, "-- never declared\n");
        for (Symbol *d = e->decls; d; d = d->id_next)
            fprintf(f, "%s%s in %s (%d:%d)\n",
                    d == e->decls ? "" : "                                          ",
                    kind_text(d->kind), d->owner ? d->owner->name : "?",
                    d->line, d->col);
    }
    fprintf(f, "    (%d distinct identifiers)\n\n\n", n);

    /* Scoped tables */
    fprintf(f, "2. SCOPED SYMBOL TABLES  (one table per scope: global, each class, each function)\n");
    fprintf(f, "   Built by pass 1; size and offset added by pass 3; tempvars by passes 5-6.\n");
    fprintf(f, "   Row: | kind | name | type | size | offset | line:col | notes |\n");
    fprintf(f, "   size   = width in bytes (integer 4, float 8, address 8)\n");
    fprintf(f, "   offset = class member: from the start of the object;\n");
    fprintf(f, "            param: from the frame pointer %%rbp (stored there by the caller);\n");
    fprintf(f, "            var / tempvar: from %%rbp, negative (reserved by the callee)\n");
    fprintf(f, "   scope offset of a function = -(bytes of locals + temporaries + saves)\n");
    fprintf(f, "   scope size of a class      = width of one object\n\n");

    dump_table(f, st_global(), 0);
    fclose(f);
}

/* Free all tables */
void st_reset(void)
{
    SymTable *t = created_first;
    while (t) {
        SymTable *nt = t->next_created;
        Symbol *s = t->first;
        while (s) { Symbol *ns = s->next; free(s); s = ns; }
        free(t);
        t = nt;
    }
    created_first = created_last = NULL;
    global = NULL;

    IdEntry *e = id_head;
    while (e) { IdEntry *ne = e->next; free(e); e = ne; }
    for (int b = 0; b < ID_BUCKETS; b++) id_bucket[b] = NULL;
    id_head = id_tail = NULL;
}
