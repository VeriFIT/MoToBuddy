/**
 * @file mtbddop.h
 * @brief High-level MTBDD traversal and transformation operations.
 *
 * Provides composable NodeOp combinators for structural tree manipulation:
 * traversal, lockstep descent, swapping, and leaf-level transformations.
 *
 * Intended to be included from C++ translation units only.
 */

#ifndef MTBDDOP_H
#define MTBDDOP_H

#ifdef __cplusplus

#include "bdd.h"
extern "C" {
#include "mtbdd.h"
}

#include <functional>
#include <initializer_list>
#include <string>
#include <type_traits>
#include <utility>

/* -------------------------------------------------------------------------
 * Core types
 * ---------------------------------------------------------------------- */

using BDDPair      = std::pair<BDD, BDD>;
using NodeOp       = std::function<BDD(BDD)>;
using BinaryNodeOp = std::function<BDDPair(BDD, BDD)>;

/* -------------------------------------------------------------------------
 * Operation identity
 *
 * A std::function has no identity that can be compared or hashed, so the
 * result of a combinator could not be cached under its operation. Every op
 * built by this API therefore carries an integer id next to the callable.
 *
 * Ids of ops built from known parts are interned from their structure (kind,
 * parameters, child ids): two ops with the same structure get the same id,
 * wherever and whenever they are built, so their results can be shared in the
 * persistent global cache mtbdd_cache_mosf.
 *
 * An op built from a plain lambda or std::function has id MTBDD_OPID_NONE.
 * A combinator with such a child also has MTBDD_OPID_NONE; it still memoizes
 * within one call (under a fresh per-call id) but never across calls, because
 * nothing is known about what its child computes.
 * ---------------------------------------------------------------------- */

#define MTBDD_OPID_NONE 0

/** Kinds of structurally interned ops (first element of an intern key). */
enum MtbddOpKind {
    MTBDD_OPK_GET_SIDE = 1,
    MTBDD_OPK_SWAP_CHILDREN,
    MTBDD_OPK_SWAP_PARAMS,
    MTBDD_OPK_TRAVERSE,
    MTBDD_OPK_LOCKSTEP,
    MTBDD_OPK_MAKENODE,        /* parser: makenode over NodeOp/BinaryNodeOp children */
    MTBDD_OPK_WRAP_BINARY,     /* parser: BinaryNodeOp used as traverse action */
    MTBDD_OPK_PUTIN_RECEIVED,  /* parser: put_in "received" */
    MTBDD_OPK_PUTIN_NODE,      /* parser: NodeOp inside put_in */
    MTBDD_OPK_PUTIN_MAKENODE,  /* parser: makenode inside put_in */
    MTBDD_OPK_USER_BASE = 1000 /* first kind free for callers */
};

/**
 * @brief Interns an op structure and returns its id.
 *
 * @param kind      One of MtbddOpKind (or >= MTBDD_OPK_USER_BASE).
 * @param params    Plain parameters (levels, Branch values, ...), any int.
 * @param children  Ids of the child ops.
 * @return The id for this structure, or MTBDD_OPID_NONE if any child id is
 *         MTBDD_OPID_NONE (an op with an unidentified child is unidentified).
 */
int mtbdd_opid_intern(int kind,
                      std::initializer_list<int> params,
                      std::initializer_list<int> children);

/**
 * @brief Interns an op by a canonical string, e.g. the JSON dump of a MOSF
 *        extension op. The caller guarantees that equal strings mean ops
 *        that compute the same function.
 */
int mtbdd_opid_intern_str(const std::string& key);

namespace mtbdd_detail {
template <class F, class R, class... A>
struct invocable_r {
    template <class G>
    static auto test(int) -> std::is_convertible<
        decltype(std::declval<G&>()(std::declval<A>()...)), R>;
    template <class>
    static std::false_type test(...);
    static constexpr bool value = decltype(test<F>(0))::value;
};
}

template <class Sig> struct IdOp;

/**
 * @brief A callable plus its operation id.
 *
 * Implicitly constructible from any matching callable (id MTBDD_OPID_NONE),
 * so existing code that passes lambdas keeps working. Converting an IdOp to
 * a plain std::function drops its id.
 */
template <class R, class... A>
struct IdOp<R(A...)> {
    using Fn = std::function<R(A...)>;

    int id = MTBDD_OPID_NONE;
    Fn  fn;

    IdOp() = default;
    IdOp(int op_id, Fn f) : id(op_id), fn(std::move(f)) {}

    template <class F,
              class = typename std::enable_if<
                  !std::is_same<typename std::decay<F>::type, IdOp>::value &&
                  mtbdd_detail::invocable_r<F, R, A...>::value>::type>
    IdOp(F&& f) : fn(std::forward<F>(f)) {}

    R operator()(A... a) const { return fn(a...); }
    explicit operator bool() const { return static_cast<bool>(fn); }
};

using Op      = IdOp<BDD(BDD)>;          ///< NodeOp with an id
using BinOp   = IdOp<BDDPair(BDD, BDD)>; ///< BinaryNodeOp with an id
using PutInOp = IdOp<BDD(BDD, BDD)>;     ///< SwapParam::put_in with an id

/**
 * @brief Defines how one side of a swap contributes and absorbs a value.
 *
 * @param put_up  Extract the value this side offers to the other side.
 * @param put_in  Rebuild the node given the original node and the received value.
 */
struct SwapParam {
    Op      put_up;
    PutInOp put_in;
};

/**
 * @brief Controls which branches are followed during traversal or swap.
 *
 * Used both as a descent preference (@p pref) and as an action target
 * (@p action_on) in traversal combinators.
 */
enum class Branch {
    L,      ///< LOW  branch only
    R,      ///< HIGH branch only
    LR,     ///< Both branches, LOW first (default)
    RL,     ///< Both branches, HIGH first
    ITSELF  ///< Pass the node itself to the action
};

enum class Side { L, R };

/* -------------------------------------------------------------------------
 * Primitives
 * ---------------------------------------------------------------------- */

/**
 * @brief Returns a NodeOp that extracts the LOW (Side::L) or HIGH (Side::R)
 *        child of a node.
 * 
 * @param s Side to extract
 */
Op mtbdd_get_side(Side s);

/* -------------------------------------------------------------------------
 * Traversal
 * ---------------------------------------------------------------------- */

/**
 * @brief Descends a BDD to @p target_level and applies @p action there.
 *
 * @param target_level  Level at which @p action is fired.
 * @param action        Operation applied at @p target_level.
 * @param pref          Descent strategy:
 *                        Branch::L      - follow LOW only (HIGH unchanged)
 *                        Branch::R      - follow HIGH only (LOW  unchanged)
 *                        Branch::LR     - both, LOW first (default)
 *                        Branch::RL     - both, HIGH first
 * @param action_on     What @p action receives at @p target_level:
 *                        Branch::L      - LOW child of the target node
 *                        Branch::R      - HIGH child of the target node
 *                        Branch::ITSELF - the target node itself (default)
 */
Op mtbdd_with_traverse_to(int target_level, Op action,
                          Branch pref      = Branch::LR,
                          Branch action_on = Branch::ITSELF);

/**
 * @brief Descends two BDDs in lockstep to @p target_level and applies
 *        @p action to both simultaneously.
 *
 * Each side has independent descent (@p pref_L / @p pref_R) and action-target
 * (@p action_on_L / @p action_on_R) controls, mirroring the single-tree
 * traverse_to semantics.
 * 
 * @param target_level  Level at which @p action is fired.
 * @param action        Operation applied at @p target_level, taking both sides
 *                      as input and returning a pair of new nodes.
 * @param pref_L        Descent strategy for the left BDD.
 * @param action_on_L   What the left side of @p action receives at @p target_level.
 * @param pref_R        Descent strategy for the right BDD.
 * @param action_on_R   What the right side of @p action receives at @p target_level
 * 
 * @note Both traversals are memoized in mtbdd_cache_mosf. The key is the
 *       current node(s), the parent level(s) where they matter for virtual
 *       nodes, and the op id, so results persist across calls and are shared
 *       between structurally equal ops (see "Operation identity").
 */
BinOp mtbdd_with_lockstep_to(int target_level, BinOp action,
                             Branch pref_L      = Branch::LR,
                             Branch action_on_L = Branch::ITSELF,
                             Branch pref_R      = Branch::LR,
                             Branch action_on_R = Branch::ITSELF);

/* -------------------------------------------------------------------------
 * Swap
 * ---------------------------------------------------------------------- */

/**
 * @brief Constructs a BinaryNodeOp that exchanges values between two nodes
 *        according to @p paramL and @p paramR.
 *
 * Each side uses its own SwapParam to define what it offers (put_up) and
 * how it integrates what it receives (put_in).
 * 
 * @param paramL SwapParam for the left side.
 * @param paramR SwapParam for the right side.
 */
BinOp mtbdd_make_swap(SwapParam paramL, SwapParam paramR);

/**
 * @brief Simple swap: returns a NodeOp that exchanges LOW and HIGH children.
 */
Op mtbdd_make_swap();

#endif /* __cplusplus */

#endif /* MTBDDOP_H   */

/* EOF mtbddop.h */