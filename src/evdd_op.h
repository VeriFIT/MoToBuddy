/**
 * @file evdd_op.h
 * @brief EVDD operators - apply, products and sums, gates, computed caches.
 *
 * Analogous to the apply/ITE/operation parts of mtbdd.h / mtbdd.c.
 * Cache records are EVDD-specific (edge results are (node, ValueID));
 * do not widen BddCacheData used by BDD/MTBDD.
 */

#ifndef EVDD_OP_H
#define EVDD_OP_H

#include <stddef.h>

#include "evdd.h"
#include "evdd_value.h"

#ifdef __cplusplus
extern "C" {
#endif

/* -------------------------------------------------------------------------
 * Computed-table entry / table (EVDD edges, not bare BDD ints)
 * ---------------------------------------------------------------------- */

/**
 * One cache slot. Keys are edges (node + weight); result is an edge.
 * @c kind says which operation owns the slot, @c op is its callback (0 for
 * the built-in ones) and @c param the callback's parameter. Both are kept at
 * full width, so two callbacks or parameters never share a key.
 */
typedef struct s_EvddCacheData {
    int a_node;
    evdd_value_id a_w;
    int b_node;
    evdd_value_id b_w;
    size_t op;
    size_t param;

    int res_node;
    evdd_value_id res_w;

    int kind;
    unsigned int generation;
} EvddCacheData;

typedef struct s_EvddCache {
    EvddCacheData *table;
    int tablesize;
    unsigned int current_generation;
} EvddCache;

int  EvddCache_init(EvddCache *cache, int size);
void EvddCache_done(EvddCache *cache);
int  EvddCache_resize(EvddCache *cache, int newsize);
void EvddCache_reset(EvddCache *cache);

/* Lemire range reduction (same as kernel.h / cache.h). */
#ifndef HASHRANGE
#define HASHRANGE(h, n)                                                        \
    ((unsigned int)(((unsigned long long)(unsigned int)(h) *                   \
                     (unsigned int)(n)) >>                                     \
                    32))
#endif

/* hash from HASH5 (or equivalent); HASHRANGE does no extra mixing. */
#define EvddCache_lookup(cache, hash)                                          \
    (&(cache)->table[HASHRANGE((hash), (cache)->tablesize)])

#define EvddCache_is_valid(cache, entry)                                       \
    ((entry)->generation == (cache)->current_generation)

/** Store a result on two edges and an op; leaves @c kind and @c param. */
#define EvddCache_store(entry, cache, an, aw, bn, bw, opc, rn, rw)             \
    do {                                                                       \
        (entry)->a_node = (an);                                                \
        (entry)->a_w = (aw);                                                   \
        (entry)->b_node = (bn);                                                \
        (entry)->b_w = (bw);                                                   \
        (entry)->op = (opc);                                                   \
        (entry)->res_node = (rn);                                              \
        (entry)->res_w = (rw);                                                 \
        (entry)->generation = (cache)->current_generation;                     \
    } while (0)

/* -------------------------------------------------------------------------
 * Operator lifecycle (called from evdd_init / evdd_done / evdd_gbc)
 * ---------------------------------------------------------------------- */

int  evdd_operator_init(int cachesize);
void evdd_operator_done(void);
void evdd_operator_reset(void);
int  evdd_operator_resize(int cachesize);

/**
 * Binary leaf operation for apply: combine two path values (ValueIDs).
 * Typically @c evdd_value_mul or @c evdd_value_add.
 */
typedef evdd_value_id (*evdd_apply_op)(evdd_value_id, evdd_value_id);

/**
 * Shannon apply on two EVDD edges. Folds incoming weights into child
 * edges, builds with @c evdd_makenode, caches on full edges + op.
 */
EVDD evdd_apply(EVDD a, EVDD b, evdd_apply_op op);

/* -------------------------------------------------------------------------
 * Products and sums
 *
 * Same functions as evdd_apply with evdd_value_mul / evdd_value_add, but the
 * operand weights are factored out before the cache lookup, so subdiagrams
 * that differ only by a scalar share one result. Zero, constant and equal
 * operands are answered without a walk.
 *
 * They rely on the value algebra: mul and add commute and associate, and mul
 * distributes over add. For any other pair of callbacks use evdd_apply.
 *
 * As everywhere in this package, results are unreferenced: evdd_addref what
 * you keep across another operation.
 * ---------------------------------------------------------------------- */

/** c * f. Constant time: only the incoming weight changes. */
EVDD evdd_scalar_mul(EVDD f, evdd_value_id c);
/** Pointwise a * b. */
EVDD evdd_mul(EVDD a, EVDD b);
/** Pointwise a + b. */
EVDD evdd_add(EVDD a, EVDD b);

/* -------------------------------------------------------------------------
 * Gate-style operation (cf. mtbdd_operation, mtbdd_operation_param)
 * ---------------------------------------------------------------------- */

/**
 * New subdiagram for one node at the target level, given its two cofactors.
 * Normally ends in @c evdd_makenode(level, ...). Both cofactors stay alive
 * during the call; protect your own intermediate results with
 * @c evdd_addref / @c evdd_delref (or EVDD_PUSHREF).
 *
 * Must be linear in (low, high) and depend only on its arguments: incoming
 * weights are taken out before the call and results are cached. Every gate
 * given by a 2x2 matrix is linear.
 */
typedef EVDD (*evdd_operation_op)(unsigned int level, EVDD low, EVDD high,
                                  size_t param);

/**
 * Apply @p op at level @p target of @p f wherever all controls are 1.
 *
 * Levels that @p f skips are expanded, so @p op also runs where the diagram
 * does not depend on the target. Unlike mtbdd_operation, the target is a
 * separate argument and the controls may come in any order, on either side
 * of the target.
 *
 * @param controls  @p ncontrols levels; may be NULL if @p ncontrols is 0.
 * @param param     Passed to @p op unchanged; part of the cache key.
 * @return The result, or @c evdd_false after BDD_VARSET (a repeated control,
 *         or the target among the controls) or BDD_VAR (level out of range).
 */
EVDD evdd_operation(EVDD f, unsigned int target, const unsigned int *controls,
                    int ncontrols, evdd_operation_op op, size_t param);

/* -------------------------------------------------------------------------
 * Guarded apply (cf. mtbdd_apply_guarded, mtbdd_apply_unary_guarded)
 * ---------------------------------------------------------------------- */

/**
 * Decide one pair of subdiagrams: store the result in @p res and return
 * nonzero, or return 0 to split on the topmost level. Must decide when both
 * edges are constant. Edges carry the full weight of their path, and a zero
 * edge is always @c evdd_false. Must depend only on its arguments.
 */
typedef int (*evdd_guard_op)(EVDD a, EVDD b, size_t param, EVDD *res);
/** One-operand form of @c evdd_guard_op. */
typedef int (*evdd_unary_guard_op)(EVDD f, size_t param, EVDD *res);

/**
 * Apply in which @p op can stop the recursion early. @p param is passed to
 * @p op and is part of the cache key. If @p op declines a pair of constants,
 * reports BDD_OP and takes 0 for that pair.
 */
EVDD evdd_apply_guarded(EVDD a, EVDD b, evdd_guard_op op, size_t param);
EVDD evdd_apply_unary_guarded(EVDD f, evdd_unary_guard_op op, size_t param);

/* -------------------------------------------------------------------------
 * Cubes and norm
 * ---------------------------------------------------------------------- */

/**
 * The function that is @p w where level @c levels[i] has value @c bits[i]
 * for every i, and 0 elsewhere (a basis state, or a projector's diagonal).
 * @p levels must be strictly increasing, else BDD_VARSET.
 */
EVDD evdd_cube(int n, const unsigned int *levels, const int *bits,
               evdd_value_id w);

/**
 * Sum of |f(x)|^2 over all assignments of levels 0 .. @p nlevels - 1, as a
 * value of f's type. Needs the abs_sq and add callbacks. @p f must not
 * depend on a level >= @p nlevels (BDD_VAR). A type that treats small values
 * as zero also does so for squared weights. The returned id is
 * unreferenced; evdd_value_addref it to keep it across evdd_value_gbc.
 */
evdd_value_id evdd_norm2(EVDD f, int nlevels);

#ifdef __cplusplus
}
#endif

#endif /* EVDD_OP_H */
