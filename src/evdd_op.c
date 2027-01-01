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

static EvddCache evdd_applycache; /* evdd_apply and the guarded applies */
static EvddCache evdd_opcache;    /* evdd_mul, evdd_add, evdd_operation, norm */

/* EvddCacheData.kind */
enum {
    EVDD_OP_APPLY,
    EVDD_OP_GUARDED,
    EVDD_OP_UNARY_GUARDED,
    EVDD_OP_MUL,
    EVDD_OP_ADD,
    EVDD_OP_OPERATION,
    EVDD_OP_NORM2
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
 * Level lists
 *
 * evdd_operation caches on the levels it still has to visit. Each distinct
 * list gets an id, exact rather than hashed so that two lists never share a
 * cache key. A list is a pair (first level, id of the rest); 0 is empty.
 * ---------------------------------------------------------------------- */

typedef struct {
    unsigned int key; /* level * 2 + (level is the target) */
    int rest;
    int next; /* hash chain */
} EvddLevelList;

static EvddLevelList *evdd_levels = NULL;
static int *evdd_levels_bucket = NULL;
static int evdd_levels_num = 0;  /* used entries, entry 0 included */
static int evdd_levels_size = 0; /* entries and buckets; a power of two */

static void evdd_levels_done(void)
{
    free(evdd_levels);
    free(evdd_levels_bucket);
    evdd_levels = NULL;
    evdd_levels_bucket = NULL;
    evdd_levels_num = 0;
    evdd_levels_size = 0;
}

static unsigned int evdd_levels_hash(unsigned int key, int rest)
{
    return HASHRANGE(HASH2(key, (unsigned)rest), evdd_levels_size);
}

/** Id of the list, or -1 after BDD_MEMORY (also if @p rest is -1). */
static int evdd_levels_intern(unsigned int key, int rest)
{
    unsigned int h;
    int i;

    if (rest < 0)
        return -1;
    if (evdd_levels_num >= evdd_levels_size) {
        int size = evdd_levels_size ? evdd_levels_size * 2 : 64;
        EvddLevelList *lists;
        int *bucket = (int *)calloc((size_t)size, sizeof(int));

        if (bucket == NULL)
            return bdd_error(BDD_MEMORY), -1;
        lists = (EvddLevelList *)realloc(evdd_levels,
                                         (size_t)size * sizeof(EvddLevelList));
        if (lists == NULL) {
            free(bucket);
            return bdd_error(BDD_MEMORY), -1;
        }
        free(evdd_levels_bucket);
        evdd_levels = lists;
        evdd_levels_bucket = bucket;
        evdd_levels_size = size;
        if (evdd_levels_num == 0)
            evdd_levels_num = 1;
        for (i = 1; i < evdd_levels_num; i++) {
            h = evdd_levels_hash(lists[i].key, lists[i].rest);
            lists[i].next = bucket[h];
            bucket[h] = i;
        }
    }

    h = evdd_levels_hash(key, rest);
    for (i = evdd_levels_bucket[h]; i != 0; i = evdd_levels[i].next)
        if (evdd_levels[i].key == key && evdd_levels[i].rest == rest)
            return i;

    i = evdd_levels_num++;
    evdd_levels[i].key = key;
    evdd_levels[i].rest = rest;
    evdd_levels[i].next = evdd_levels_bucket[h];
    evdd_levels_bucket[h] = i;
    return i;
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
    evdd_levels_done();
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

/* -------------------------------------------------------------------------
 * Gate-style operation
 * ---------------------------------------------------------------------- */

typedef struct {
    evdd_operation_op op;
    size_t param;
    evdd_value_id one;
    unsigned int target;
    const unsigned int *upper; /* controls above the target, increasing */
    const int *list;           /* list[i]: id of the levels from upper[i] on */
    int nupper;
    int has_lower;             /* controls below the target: */
    EVDD on;                   /*   1 where they are all 1, else 0 */
    EVDD off;                  /*   1 - on */
} EvddOperation;

static EVDD evdd_operation_rec(EVDD f, int i, const EvddOperation *o);

/** Result at a target node @p f (incoming weight one). */
static EVDD evdd_operation_target(EVDD f, const EvddOperation *o)
{
    EVDD low, high, res, keep;

    evdd_edge_split(f, o->target, &low, &high);
    evdd_keep(low);
    evdd_keep(high);
    res = o->op(o->target, low, high, o->param);
    EVDD_POPREF(2);
    if (!o->has_lower)
        return res;

    /* on * op(f) + off * f */
    evdd_keep(res);
    res = evdd_mul_rec(o->on, res, o->one);
    evdd_keep(res);
    keep = evdd_mul_rec(o->off, f, o->one);
    evdd_keep(keep);
    res = evdd_add_rec(res, keep, o->one);
    EVDD_POPREF(3);
    return res;
}

/** @p i controls above the target are already known to be 1. */
static EVDD evdd_operation_rec(EVDD f, int i, const EvddOperation *o)
{
    EvddCacheData *entry;
    EVDD res, low, high, key;
    evdd_value_id w = f.w;
    unsigned int stop = i < o->nupper ? o->upper[i] : o->target;
    unsigned int level;
    int hit;

    if (evdd_value_is_zero(w))
        return evdd_false();

    /* Linear: solve for incoming weight one, then scale. */
    f.w = o->one;
    key.node = o->list[i];
    key.w = EVDD_VALUE_ZERO;
    entry = evdd_cache_find(&evdd_opcache, EVDD_OP_OPERATION, f, key,
                            (size_t)o->op, o->param, &hit);
    if (hit)
        return evdd_edge_scale(evdd_cache_result(entry), w);

    level = EVDDLEVEL(f.node);
    if (level >= stop && i == o->nupper) {
        res = evdd_operation_target(f, o);
    } else {
        if (level > stop)
            level = stop;
        evdd_edge_split(f, level, &low, &high);
        if (level < stop) {
            low = evdd_operation_rec(low, i, o);
            evdd_keep(low);
            high = evdd_operation_rec(high, i, o);
        } else { /* a control: its low side stays as it is */
            evdd_keep(low);
            high = evdd_operation_rec(high, i + 1, o);
        }
        evdd_keep(high);
        res = evdd_makenode(level, low, high);
        EVDD_POPREF(2);
    }

    evdd_cache_put(&evdd_opcache, entry, EVDD_OP_OPERATION, f, key,
                   (size_t)o->op, o->param, res);
    return evdd_edge_scale(res, w);
}

static int evdd_level_cmp(const void *a, const void *b)
{
    unsigned int x = *(const unsigned int *)a, y = *(const unsigned int *)b;
    return (x > y) - (x < y);
}

EVDD evdd_operation(EVDD f, unsigned int target, const unsigned int *controls,
                    int ncontrols, evdd_operation_op op, size_t param)
{
    EvddOperation o;
    unsigned int *sorted;
    int *list;
    EVDD res = evdd_false();
    EvddWalk walk;
    int i, id, err = 0;

    if (!evdd_op_check("evdd_operation", op != NULL, f, f))
        return evdd_false();
    if (ncontrols < 0 || (ncontrols > 0 && controls == NULL)) {
        bdd_error(BDD_VARSET);
        return evdd_false();
    }

    sorted = (unsigned int *)malloc(((size_t)ncontrols + 1) * sizeof(*sorted));
    list = (int *)malloc(((size_t)ncontrols + 1) * sizeof(*list));
    if (sorted == NULL || list == NULL) {
        bdd_error(BDD_MEMORY);
        goto out;
    }
    if (ncontrols > 0)
        memcpy(sorted, controls, (size_t)ncontrols * sizeof(*sorted));
    qsort(sorted, (size_t)ncontrols, sizeof(*sorted), evdd_level_cmp);

    if (target >= EVDD_MAXLEVEL)
        err = BDD_VAR;
    o.nupper = 0;
    for (i = 0; i < ncontrols && !err; i++) {
        if (sorted[i] >= EVDD_MAXLEVEL)
            err = BDD_VAR;
        else if (sorted[i] == target || (i > 0 && sorted[i] == sorted[i - 1]))
            err = BDD_VARSET;
        else if (sorted[i] < target)
            o.nupper++;
    }
    if (err) {
        bdd_error(err);
        goto out;
    }
    if (evdd_value_is_zero(f.w))
        goto out;

    /* Ids of the levels still ahead, for the cache key. */
    id = 0;
    for (i = ncontrols - 1; i >= o.nupper; i--)
        id = evdd_levels_intern(sorted[i] * 2, id);
    id = evdd_levels_intern(target * 2 + 1, id);
    list[o.nupper] = id;
    for (i = o.nupper - 1; i >= 0; i--)
        list[i] = id = evdd_levels_intern(sorted[i] * 2, id);
    if (id < 0)
        goto out;

    o.op = op;
    o.param = param;
    o.one = evdd_value_unit(f.w);
    o.target = target;
    o.upper = sorted;
    o.list = list;
    o.has_lower = ncontrols > o.nupper;

    walk = evdd_walk_begin(f, f);
    if (o.has_lower) {
        EVDD one = evdd_const(o.one);

        o.on = one;
        o.off = evdd_false();
        for (i = ncontrols - 1; i >= o.nupper; i--) {
            o.on = evdd_makenode(sorted[i], evdd_false(), o.on);
            evdd_keep(o.on);
            o.off = evdd_makenode(sorted[i], one, o.off);
            evdd_keep(o.off);
        }
    }
    res = evdd_operation_rec(f, 0, &o);
    evdd_walk_end(walk);

out:
    free(sorted);
    free(list);
    return res;
}

/* -------------------------------------------------------------------------
 * Guarded apply
 * ---------------------------------------------------------------------- */

static EVDD evdd_guard_undecided(const char *name)
{
    printf("Error: %s: the operation left constants undecided\n", name);
    bdd_error(BDD_OP);
    return evdd_false();
}

static EVDD evdd_apply_guarded_rec(EVDD a, EVDD b, evdd_guard_op op,
                                   size_t param)
{
    EvddCacheData *entry;
    EVDD res, r0, r1, a0, a1, b0, b1;
    unsigned int level;
    int hit;

    if (op(a, b, param, &res))
        return evdd_edge(res.node, res.w);
    if (EVDDISCONST(a.node) && EVDDISCONST(b.node))
        return evdd_guard_undecided("evdd_apply_guarded");

    entry = evdd_cache_find(&evdd_applycache, EVDD_OP_GUARDED, a, b, (size_t)op,
                            param, &hit);
    if (hit)
        return evdd_cache_result(entry);

    level = evdd_top_level(a, b);
    evdd_edge_split(a, level, &a0, &a1);
    evdd_edge_split(b, level, &b0, &b1);
    r0 = evdd_apply_guarded_rec(a0, b0, op, param);
    evdd_keep(r0);
    r1 = evdd_apply_guarded_rec(a1, b1, op, param);
    evdd_keep(r1);
    res = evdd_makenode(level, r0, r1);
    EVDD_POPREF(2);

    evdd_cache_put(&evdd_applycache, entry, EVDD_OP_GUARDED, a, b, (size_t)op,
                   param, res);
    return res;
}

EVDD evdd_apply_guarded(EVDD a, EVDD b, evdd_guard_op op, size_t param)
{
    EvddWalk walk;
    EVDD res;

    if (!evdd_op_check("evdd_apply_guarded", op != NULL, a, b))
        return evdd_false();

    walk = evdd_walk_begin(a, b);
    res = evdd_apply_guarded_rec(evdd_edge(a.node, a.w), evdd_edge(b.node, b.w),
                                 op, param);
    evdd_walk_end(walk);
    return res;
}

static EVDD evdd_apply_unary_guarded_rec(EVDD f, evdd_unary_guard_op op,
                                         size_t param)
{
    EvddCacheData *entry;
    EVDD res, r0, r1;
    unsigned int level;
    int hit;

    if (op(f, param, &res))
        return evdd_edge(res.node, res.w);
    if (EVDDISCONST(f.node))
        return evdd_guard_undecided("evdd_apply_unary_guarded");

    entry = evdd_cache_find(&evdd_applycache, EVDD_OP_UNARY_GUARDED, f,
                            evdd_false(), (size_t)op, param, &hit);
    if (hit)
        return evdd_cache_result(entry);

    level = EVDDLEVEL(f.node);
    r0 = evdd_apply_unary_guarded_rec(evdd_edge_low(f), op, param);
    evdd_keep(r0);
    r1 = evdd_apply_unary_guarded_rec(evdd_edge_high(f), op, param);
    evdd_keep(r1);
    res = evdd_makenode(level, r0, r1);
    EVDD_POPREF(2);

    evdd_cache_put(&evdd_applycache, entry, EVDD_OP_UNARY_GUARDED, f,
                   evdd_false(), (size_t)op, param, res);
    return res;
}

EVDD evdd_apply_unary_guarded(EVDD f, evdd_unary_guard_op op, size_t param)
{
    EvddWalk walk;
    EVDD res;

    if (!evdd_op_check("evdd_apply_unary_guarded", op != NULL, f, f))
        return evdd_false();

    walk = evdd_walk_begin(f, f);
    res = evdd_apply_unary_guarded_rec(evdd_edge(f.node, f.w), op, param);
    evdd_walk_end(walk);
    return res;
}

/* -------------------------------------------------------------------------
 * Cubes and norm
 * ---------------------------------------------------------------------- */

EVDD evdd_cube(int n, const unsigned int *levels, const int *bits,
               evdd_value_id w)
{
    EVDD res = evdd_edge(EVDD_TRUE_NODE, w);
    int i;

    if (!evdd_op_check("evdd_cube", 1, res, res))
        return evdd_false();
    if (n < 0 || (n > 0 && (levels == NULL || bits == NULL))) {
        bdd_error(BDD_VARSET);
        return evdd_false();
    }
    for (i = 0; i < n; i++) {
        if (levels[i] >= EVDD_MAXLEVEL) {
            bdd_error(BDD_VAR);
            return evdd_false();
        }
        if (i > 0 && levels[i] <= levels[i - 1]) {
            bdd_error(BDD_VARSET);
            return evdd_false();
        }
    }

    /* evdd_makenode keeps its own children alive. */
    for (i = n - 1; i >= 0; i--)
        res = bits[i] ? evdd_makenode(levels[i], evdd_false(), res)
                      : evdd_makenode(levels[i], res, evdd_false());
    return res;
}

/** v * 2^k by repeated addition: k skipped levels double the sum. */
static evdd_value_id evdd_value_double(evdd_value_id v, unsigned int k)
{
    while (k-- > 0)
        v = evdd_value_add(v, v);
    return v;
}

/** Sum of |F|^2 over levels @p from .. nlevels - 1, times |f.w|^2. */
static evdd_value_id evdd_norm2_rec(EVDD f, unsigned int from,
                                    unsigned int nlevels, evdd_value_id one)
{
    EvddCacheData *entry;
    evdd_value_id sq = evdd_value_abs_sq(f.w), sum;
    unsigned int level;
    int hit;

    if (evdd_value_is_zero(sq))
        return EVDD_VALUE_ZERO;
    if (EVDDISCONST(f.node))
        return evdd_value_double(sq, nlevels - from);

    level = EVDDLEVEL(f.node);
    f.w = one;
    entry = evdd_cache_find(&evdd_opcache, EVDD_OP_NORM2, f, evdd_false(), 0,
                            nlevels, &hit);
    if (hit) {
        sum = entry->res_w;
    } else {
        sum = evdd_value_add(
            evdd_norm2_rec(evdd_edge_low(f), level + 1, nlevels, one),
            evdd_norm2_rec(evdd_edge_high(f), level + 1, nlevels, one));
        evdd_cache_put(&evdd_opcache, entry, EVDD_OP_NORM2, f, evdd_false(), 0,
                       nlevels, evdd_const(sum));
    }
    return evdd_value_double(evdd_value_mul(sq, sum), level - from);
}

/** Deepest level in the diagram, -1 for a constant. Marks what it visits. */
static int evdd_max_level(int node)
{
    int level, l, h;

    if (EVDDISCONST(node) || EVDDMARKED(node))
        return -1;
    EVDDSETMARK(node);
    level = (int)EVDDLEVEL(node);
    l = evdd_max_level(EVDDLOW(node));
    h = evdd_max_level(EVDDHIGH(node));
    if (l > level)
        level = l;
    return h > level ? h : level;
}

evdd_value_id evdd_norm2(EVDD f, int nlevels)
{
    evdd_value_id res;
    EvddWalk walk;
    int deepest;

    if (!evdd_op_check("evdd_norm2", 1, f, f))
        return EVDD_VALUE_ZERO;
    if (evdd_value_is_zero(f.w))
        return EVDD_VALUE_ZERO;

    deepest = evdd_max_level(f.node);
    evdd_unmark(f.node);
    if (nlevels < 0 || deepest >= nlevels) {
        bdd_error(BDD_VAR);
        return EVDD_VALUE_ZERO;
    }

    walk = evdd_walk_begin(f, f);
    res = evdd_norm2_rec(f, 0, (unsigned int)nlevels, evdd_value_unit(f.w));
    evdd_walk_end(walk);
    return res;
}
