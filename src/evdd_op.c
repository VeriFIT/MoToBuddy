/**
 * @file evdd_op.c
 * @brief EVDD operator implementations and computed tables.
 *
 * Counterpart of mtbdd_apply_* and mtbdd_operation in mtbdd.c
 * and mtbdd_operator_init in bddop.c. Shannon split on LEVEL; compose
 * incoming weights; leaf op is the value algebra.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bdd.h"
#include "evdd_kernel.h"
#include "evdd_op.h"
#include "prime.h"

extern int bdd_error(int);
extern unsigned int bdderrorcount; /* kernel.h */

static EvddCache evdd_applycache; /* evdd_apply */
static EvddCache evdd_opcache;    /* evdd_mul and evdd_add */

/* EvddCacheData.kind */
enum {
    EVDD_OP_APPLY,
    EVDD_OP_MUL,
    EVDD_OP_ADD
};

static int evdd_op_running = 0;

/* -------------------------------------------------------------------------
 * EvddCache table plumbing (same idea as BddCache_*; own entry type)
 * ---------------------------------------------------------------------- */

int EvddCache_init(EvddCache *cache, int size)
{
    size = bdd_prime_gte(size);
    cache->table = (EvddCacheData *)calloc((size_t)size, sizeof(EvddCacheData));
    if (cache->table == NULL)
        return bdd_error(BDD_MEMORY);

    cache->tablesize = size;
    cache->current_generation = 1; /* 0-filled entries are invalid */
    return 0;
}

void EvddCache_done(EvddCache *cache)
{
    free(cache->table);
    cache->table = NULL;
    cache->tablesize = 0;
    cache->current_generation = 0;
}

int EvddCache_resize(EvddCache *cache, int newsize)
{
    EvddCacheData *table;

    newsize = bdd_prime_gte(newsize);
    table = (EvddCacheData *)calloc((size_t)newsize, sizeof(EvddCacheData));
    if (table == NULL)
        return bdd_error(BDD_MEMORY); /* the old table stays in use */

    free(cache->table);
    cache->table = table;
    cache->tablesize = newsize;
    cache->current_generation = 1;
    return 0;
}

void EvddCache_reset(EvddCache *cache)
{
    if (cache->table == NULL)
        return;
    cache->current_generation++;
    if (cache->current_generation == 0) {
        /* Wrapped; invalidate by clearing (rare). */
        memset(cache->table, 0, (size_t)cache->tablesize * sizeof(EvddCacheData));
        cache->current_generation = 1;
    }
}

/** Slot for a key, and whether it already holds that key's result. */
static EvddCacheData *evdd_cache_find(EvddCache *cache, int kind, EVDD a,
                                      EVDD b, size_t op, size_t param,
                                      int *hit)
{
    unsigned long long h1 = op, h2 = param;
    unsigned int extra =
        HASH5((unsigned)h1, (unsigned)(h1 >> 32), (unsigned)h2,
              (unsigned)(h2 >> 32), (unsigned)kind);
    unsigned int hash = HASH5((unsigned)a.node, (unsigned)b.node, extra,
                              (unsigned)a.w, (unsigned)b.w);
    EvddCacheData *entry = EvddCache_lookup(cache, hash);

    *hit = EvddCache_is_valid(cache, entry) && entry->kind == kind &&
           entry->a_node == a.node && entry->a_w == a.w &&
           entry->b_node == b.node && entry->b_w == b.w && entry->op == op &&
           entry->param == param;
    return entry;
}

static EVDD evdd_cache_result(const EvddCacheData *entry)
{
    EVDD res;
    res.node = entry->res_node;
    res.w = entry->res_w;
    return res;
}

static void evdd_cache_put(EvddCache *cache, EvddCacheData *entry, int kind,
                           EVDD a, EVDD b, size_t op, size_t param, EVDD res)
{
    EvddCache_store(entry, cache, a.node, a.w, b.node, b.w, op, res.node,
                    res.w);
    entry->kind = kind;
    entry->param = param;
}

/* -------------------------------------------------------------------------
 * Operator init / done / reset / resize
 * ---------------------------------------------------------------------- */

int evdd_operator_init(int cachesize)
{
    int err;

    if (evdd_op_running)
        return 0;
    if (cachesize < 2)
        cachesize = 2;

    if ((err = EvddCache_init(&evdd_applycache, cachesize)) < 0)
        return err;
    if ((err = EvddCache_init(&evdd_opcache, cachesize)) < 0) {
        EvddCache_done(&evdd_applycache);
        return err;
    }

    evdd_op_running = 1;
    return 0;
}

void evdd_operator_done(void)
{
    if (!evdd_op_running)
        return;
    EvddCache_done(&evdd_applycache);
    EvddCache_done(&evdd_opcache);
    evdd_op_running = 0;
}

void evdd_operator_reset(void)
{
    if (!evdd_op_running)
        return;
    EvddCache_reset(&evdd_applycache);
    EvddCache_reset(&evdd_opcache);
}

int evdd_operator_resize(int cachesize)
{
    int err;

    if (!evdd_op_running)
        return evdd_operator_init(cachesize);
    if (cachesize < 2)
        cachesize = 2;

    if ((err = EvddCache_resize(&evdd_applycache, cachesize)) < 0)
        return err;
    if ((err = EvddCache_resize(&evdd_opcache, cachesize)) < 0)
        return err;
    return 0;
}

/* -------------------------------------------------------------------------
 * Apply
 * ---------------------------------------------------------------------- */

/** Path value of a constant edge: zero weight → 0, else incoming weight. */
static evdd_value_id evdd_const_value(EVDD e)
{
    if (evdd_value_is_zero(e.w))
        return EVDD_VALUE_ZERO;
    return e.w;
}

/** Keep an edge's node alive until the matching EVDD_POPREF. */
static void evdd_keep(EVDD e)
{
    EVDD_PUSHREF(e.node);
}

/** Edge with incoming weight @p w; a zero weight always gives evdd_false. */
static EVDD evdd_edge(int node, evdd_value_id w)
{
    EVDD e;
    if (evdd_value_is_zero(w))
        return evdd_false();
    e.node = node;
    e.w = w;
    return e;
}

static EVDD evdd_edge_scale(EVDD e, evdd_value_id c)
{
    return evdd_edge(e.node, evdd_value_mul(e.w, c));
}

static EVDD evdd_edge_low(EVDD e)
{
    return evdd_edge(EVDDLOW(e.node), evdd_value_mul(e.w, EVDDWLOW(e.node)));
}

static EVDD evdd_edge_high(EVDD e)
{
    return evdd_edge(EVDDHIGH(e.node), evdd_value_mul(e.w, EVDDWHIGH(e.node)));
}

/** Cofactors at @p level < EVDD_MAXLEVEL, not below e's top level. */
static void evdd_edge_split(EVDD e, unsigned int level, EVDD *low, EVDD *high)
{
    if (EVDDLEVEL(e.node) == level) {
        *low = evdd_edge_low(e);
        *high = evdd_edge_high(e);
    } else {
        *low = *high = e;
    }
}

/** Topmost level of two edges; EVDD_MAXLEVEL if both are constant. */
static unsigned int evdd_top_level(EVDD a, EVDD b)
{
    unsigned int la = EVDDLEVEL(a.node), lb = EVDDLEVEL(b.node);
    return la < lb ? la : lb;
}

/** Common entry check: package running, @p op set, operands valid. */
static int evdd_op_check(const char *name, int has_op, EVDD a, EVDD b)
{
    if (!evddrunning) {
        bdd_error(BDD_RUNNING);
        return 0;
    }
    if (!evdd_op_running) {
        printf("Error: EVDD operators not initialized\n");
        bdd_error(BDD_RUNNING);
        return 0;
    }
    if (!has_op) {
        printf("Error: NULL operation passed to %s\n", name);
        bdd_error(BDD_OP);
        return 0;
    }
    if (a.node < 0 || a.node >= evddnodesize ||
        (EVDDISNONCONST(a.node) && EVDDISFREE(a.node)) || b.node < 0 ||
        b.node >= evddnodesize ||
        (EVDDISNONCONST(b.node) && EVDDISFREE(b.node))) {
        bdd_error(BDD_ILLBDD);
        return 0;
    }
    return 1;
}

static EVDD evdd_apply_rec(EVDD a, EVDD b, evdd_apply_op op)
{
    EvddCacheData *entry;
    EVDD res, r0, r1, a0, a1, b0, b1;
    unsigned int level;
    int hit;

    entry = evdd_cache_find(&evdd_applycache, EVDD_OP_APPLY, a, b, (size_t)op,
                            0, &hit);
    if (hit)
        return evdd_cache_result(entry);

    if (EVDDISCONST(a.node) && EVDDISCONST(b.node)) {
        res = evdd_edge(EVDD_TRUE_NODE,
                        op(evdd_const_value(a), evdd_const_value(b)));
    } else {
        level = evdd_top_level(a, b);
        evdd_edge_split(a, level, &a0, &a1);
        evdd_edge_split(b, level, &b0, &b1);
        r0 = evdd_apply_rec(a0, b0, op);
        evdd_keep(r0);
        r1 = evdd_apply_rec(a1, b1, op);
        evdd_keep(r1);
        res = evdd_makenode(level, r0, r1);
        EVDD_POPREF(2);
    }

    evdd_cache_put(&evdd_applycache, entry, EVDD_OP_APPLY, a, b, (size_t)op, 0,
                   res);
    return res;
}

/** State at the start of a walk. */
typedef struct {
    int refstacktop;
    unsigned int errors;
} EvddWalk;

/**
 * Every entry point that walks a diagram starts here. The operands go on the
 * reference stack: they stay alive through any collection during the walk,
 * and the non-empty stack keeps evdd_value_gbc from running while weights are
 * held in locals.
 */
static EvddWalk evdd_walk_begin(EVDD a, EVDD b)
{
    EvddWalk walk;

    walk.refstacktop = evddrefstacktop;
    walk.errors = bdderrorcount;
    evdd_keep(a);
    evdd_keep(b);
    return walk;
}

/**
 * After an error (no free node, mixed value types, ...) the walk went on with
 * FALSE in place of what failed. Drop everything it cached, or a retry would
 * return that with no error. Both tables: a callback may run other operations.
 */
static void evdd_walk_end(EvddWalk walk)
{
    evddrefstacktop = walk.refstacktop;
    if (bdderrorcount != walk.errors)
        evdd_operator_reset();
}

EVDD evdd_apply(EVDD a, EVDD b, evdd_apply_op op)
{
    EvddWalk walk;
    EVDD res;

    if (!evdd_op_check("evdd_apply", op != NULL, a, b))
        return evdd_false();

    walk = evdd_walk_begin(a, b);
    res = evdd_apply_rec(a, b, op);
    evdd_walk_end(walk);
    return res;
}

/* -------------------------------------------------------------------------
 * Products and sums
 * ---------------------------------------------------------------------- */

EVDD evdd_scalar_mul(EVDD f, evdd_value_id c)
{
    if (!evdd_op_check("evdd_scalar_mul", 1, f, f))
        return evdd_false();
    return evdd_edge_scale(f, c);
}

/** (wa * A) * (wb * B) = (wa * wb) * (A * B); @p one is the type's unit. */
static EVDD evdd_mul_rec(EVDD a, EVDD b, evdd_value_id one)
{
    EvddCacheData *entry;
    EVDD res, r0, r1, a0, a1, b0, b1;
    evdd_value_id w = evdd_value_mul(a.w, b.w);
    unsigned int level;
    int hit;

    if (evdd_value_is_zero(w))
        return evdd_false();
    if (EVDDISCONST(a.node))
        return evdd_edge(b.node, w);
    if (EVDDISCONST(b.node))
        return evdd_edge(a.node, w);

    if (a.node > b.node) {
        EVDD t = a;
        a = b;
        b = t;
    }
    a.w = b.w = one;

    entry = evdd_cache_find(&evdd_opcache, EVDD_OP_MUL, a, b, 0, 0, &hit);
    if (hit)
        return evdd_edge_scale(evdd_cache_result(entry), w);

    level = evdd_top_level(a, b);
    evdd_edge_split(a, level, &a0, &a1);
    evdd_edge_split(b, level, &b0, &b1);
    r0 = evdd_mul_rec(a0, b0, one);
    evdd_keep(r0);
    r1 = evdd_mul_rec(a1, b1, one);
    evdd_keep(r1);
    res = evdd_makenode(level, r0, r1);
    EVDD_POPREF(2);

    evdd_cache_put(&evdd_opcache, entry, EVDD_OP_MUL, a, b, 0, 0, res);
    return evdd_edge_scale(res, w);
}

EVDD evdd_mul(EVDD a, EVDD b)
{
    EvddWalk walk;
    EVDD res;

    if (!evdd_op_check("evdd_mul", 1, a, b))
        return evdd_false();
    if (evdd_value_is_zero(a.w) || evdd_value_is_zero(b.w))
        return evdd_false();

    walk = evdd_walk_begin(a, b);
    res = evdd_mul_rec(a, b, evdd_value_unit(a.w));
    evdd_walk_end(walk);
    return res;
}

/** wa * A + wb * B = wa * (A + (wb / wa) * B) */
static EVDD evdd_add_rec(EVDD a, EVDD b, evdd_value_id one)
{
    EvddCacheData *entry;
    EVDD res, r0, r1, a0, a1, b0, b1;
    evdd_value_id factor = one, ratio;
    unsigned int level;
    int hit;

    if (evdd_value_is_zero(a.w))
        return evdd_value_is_zero(b.w) ? evdd_false() : b;
    if (evdd_value_is_zero(b.w))
        return a;
    if (a.node == b.node) /* two constants included */
        return evdd_edge(a.node, evdd_value_add(a.w, b.w));

    if (a.node > b.node) {
        EVDD t = a;
        a = b;
        b = t;
    }

    /* Factor out a's weight only if the ratio gives b's weight back. Integer
     * division truncates and a tiny ratio may round to zero; the sum would
     * then be wrong, so such a pair is added with its weights as they are. */
    ratio = evdd_value_div(b.w, a.w);
    if (!evdd_value_is_zero(ratio) && evdd_value_mul(a.w, ratio) == b.w) {
        factor = a.w;
        a.w = one;
        b.w = ratio;
    }

    entry = evdd_cache_find(&evdd_opcache, EVDD_OP_ADD, a, b, 0, 0, &hit);
    if (hit)
        return evdd_edge_scale(evdd_cache_result(entry), factor);

    level = evdd_top_level(a, b);
    evdd_edge_split(a, level, &a0, &a1);
    evdd_edge_split(b, level, &b0, &b1);
    r0 = evdd_add_rec(a0, b0, one);
    evdd_keep(r0);
    r1 = evdd_add_rec(a1, b1, one);
    evdd_keep(r1);
    res = evdd_makenode(level, r0, r1);
    EVDD_POPREF(2);

    evdd_cache_put(&evdd_opcache, entry, EVDD_OP_ADD, a, b, 0, 0, res);
    return evdd_edge_scale(res, factor);
}

EVDD evdd_add(EVDD a, EVDD b)
{
    EvddWalk walk;
    EVDD res;

    if (!evdd_op_check("evdd_add", 1, a, b))
        return evdd_false();

    walk = evdd_walk_begin(a, b);
    res = evdd_add_rec(a, b, evdd_value_unit_from_pair(a.w, b.w));
    evdd_walk_end(walk);
    return res;
}
