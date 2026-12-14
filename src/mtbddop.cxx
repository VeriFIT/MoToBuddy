/**
 * @file mtbddop.cxx
 * @author Filip Novak
 *
 * Implementation of MTBDD traversal, lockstep, and swap operations.
 *
 * Results of traverse_to and lockstep_to are memoized in one persistent
 * global cache, mtbdd_cache_mosf, keyed on the operand node(s), the parent
 * level(s) where they affect virtual nodes, and the op id (see "Operation
 * identity" in mtbddop.h). The table lives from bdd_init to bdd_done, so a
 * nested combinator can never free a table under an outer frame; entries are
 * invalidated by the generation bump on garbage collection and resize.
 *
 * Rule: never keep a BddCacheData pointer across a recursive call or an
 * action call. bdd_makenode may run a GC or resize the table, so look the
 * entry up again before storing.
 */

#include "mtbddop.h"

#include <assert.h>
#include <limits.h>
#include <algorithm>
#include <string>
#include <unordered_map>
#include <vector>
#include "prime.h"
#include "cache.h"

/* -------------------------------------------------------------------------
 * Operation identity
 * ---------------------------------------------------------------------- */

namespace {

struct KeyHash {
    std::size_t operator()(const std::vector<int>& v) const noexcept {
        std::size_t h = v.size();
        for (int x : v)
            h ^= (std::size_t)(unsigned)x + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        return h;
    }
};

std::unordered_map<std::vector<int>, int, KeyHash>& struct_ids() {
    static std::unordered_map<std::vector<int>, int, KeyHash> m;
    return m;
}

std::unordered_map<std::string, int>& string_ids() {
    static std::unordered_map<std::string, int> m;
    return m;
}

/* Interned ids are positive and never reused, so a stale cache entry can
   never match a different op. Per-call ids are negative. */
int next_interned_id = 1;
int next_call_id     = -1;
int active_call_ids  = 0;

int new_interned_id() {
    assert(next_interned_id < INT_MAX && "op id space exhausted");
    return next_interned_id++;
}

/* Cache id of one combinator call. An identified op uses its structural id,
   so its results persist across calls. An unidentified op gets a fresh
   negative id per call: memoized within the call only, as nothing is known
   about its children. When the negative range runs out, it restarts once
   no such call is active (and resets the cache); until then those calls
   run uncached, which is slower but still correct. */
struct CallId {
    int  id    = MTBDD_OPID_NONE;
    bool owned = false;

    explicit CallId(int structural_id) {
        if (structural_id != MTBDD_OPID_NONE) {
            id = structural_id;
            return;
        }
        if (next_call_id == INT_MIN) {
            if (active_call_ids != 0)
                return;
            next_call_id = -1;
            BddCache_reset(&mtbdd_cache_mosf);
        }
        id    = next_call_id--;
        owned = true;
        ++active_call_ids;
    }
    ~CallId() {
        if (owned)
            --active_call_ids;
    }
    CallId(const CallId&)            = delete;
    CallId& operator=(const CallId&) = delete;
};

/* Parent-level slot of a cache key. The result depends on the parent level
   only when the node is virtualized with a one-sided descent (L or R): then
   the virtual node sits at parent_level + 1, capped at the target. Every
   parent level >= target gives the same result, so they share one key. */
const int PLV_ANY = -2; /* real parent levels are >= -1 */

inline int key_parent_level(BDD node, int parent_level,
                            int target_level, Branch pref) {
    bool virt = ISCONST(node) || (int)LEVEL(node) > target_level;
    if (!virt || !(pref == Branch::L || pref == Branch::R))
        return PLV_ANY;
    return std::min(parent_level, target_level);
}

} // namespace

int mtbdd_opid_intern(int kind,
                      std::initializer_list<int> params,
                      std::initializer_list<int> children) {
    std::vector<int> key;
    key.reserve(2 + params.size() + children.size());
    key.push_back(kind);
    key.push_back((int)params.size());
    key.insert(key.end(), params.begin(), params.end());
    for (int c : children) {
        if (c == MTBDD_OPID_NONE)
            return MTBDD_OPID_NONE;
        key.push_back(c);
    }
    auto& m  = struct_ids();
    auto  it = m.find(key);
    if (it != m.end())
        return it->second;
    int id = new_interned_id();
    m.emplace(std::move(key), id);
    return id;
}

int mtbdd_opid_intern_str(const std::string& key) {
    auto& m  = string_ids();
    auto  it = m.find(key);
    if (it != m.end())
        return it->second;
    int id = new_interned_id();
    m.emplace(key, id);
    return id;
}

/* -------------------------------------------------------------------------
 * Primitives
 * ---------------------------------------------------------------------- */

Op mtbdd_get_side(Side s) {
    return Op(mtbdd_opid_intern(MTBDD_OPK_GET_SIDE, {(int)s}, {}),
              [=](BDD node) -> BDD {
                  return s == Side::L ? LOW(node) : HIGH(node);
              });
}

/* -------------------------------------------------------------------------
 * Single-tree traversal
 * ---------------------------------------------------------------------- */

Op mtbdd_with_traverse_to(int target_level,
                          Op action,
                          Branch pref,
                          Branch action_on) {

    const int sid = mtbdd_opid_intern(MTBDD_OPK_TRAVERSE,
                                      {target_level, (int)pref, (int)action_on},
                                      {action.id});

    NodeOp fn = [=](BDD root) -> BDD {
        CallId call(sid);
        const int cid = call.id;

        auto traverse = [&](auto& self, BDD node, int parent_level) -> BDD {
          const int kplv = key_parent_level(node, parent_level,
                                            target_level, pref);

          if (cid != MTBDD_OPID_NONE) {
              BddCacheData* entry = BddCache_lookup(&mtbdd_cache_mosf,
                                                    HASH3(node, kplv, cid));
              if (BddCache_is_valid(&mtbdd_cache_mosf, entry)
                  && entry->a == (int)node
                  && entry->b == kplv
                  && entry->c == cid
                  && entry->d == -1)
                  return (BDD)entry->r.res;
          }

          BDD result = [&]() -> BDD {
            BDD working_node = node;

            if ((int)LEVEL(node) > target_level || ISCONST(node)) {
                checkSameChildren = 0;
                /* With L or R descent the virtual node fills the next
                   skipped level, but never one past the target: when the
                   starting node already lies below the target, parent_level
                   + 1 is below it too and the descent would create ever
                   deeper virtual nodes without reaching the target. */
                if (pref == Branch::LR || pref == Branch::RL ||
                    parent_level + 1 > target_level) {
                    working_node = bdd_makenode(target_level, node, node);
                } else {
                    working_node = bdd_makenode(parent_level + 1, node, node);
                }
                checkSameChildren = 1;
                PUSHREF(working_node);
            }

            BDD res;

            // --- Action at target level ---
            if ((int)LEVEL(working_node) == target_level) {
                if (action_on == Branch::L) {
                    PUSHREF(HIGH(working_node));
                    PUSHREF(action(LOW(working_node)));
                    res = bdd_makenode(LEVEL(working_node),
                                       READREF(1),
                                       READREF(2));
                    POPREF(2);
                } else if (action_on == Branch::R) {
                    PUSHREF(LOW(working_node));
                    PUSHREF(action(HIGH(working_node)));
                    res = bdd_makenode(LEVEL(working_node),
                                       READREF(2),
                                       READREF(1));
                    POPREF(2);
                } else { // Branch::ITSELF
                    res = action(working_node);
                }
                // Keep res live across virtual-node POPREF (refcount starts at 0).
                PUSHREF(res);
                if (node != working_node) {
                    BDD kept = READREF(1);
                    POPREF(2); // kept + virtual working_node
                    PUSHREF(kept);
                    res = kept;
                }
                POPREF(1);
                return res;
            }

            // --- Descent ---
            if (pref == Branch::R) {
                PUSHREF(LOW(working_node));
                PUSHREF(self(self, HIGH(working_node), (int)LEVEL(working_node)));
                res = bdd_makenode(LEVEL(working_node),
                                   READREF(2),
                                   READREF(1));
                POPREF(2);
            } else if (pref == Branch::L) {
                PUSHREF(HIGH(working_node));
                PUSHREF(self(self, LOW(working_node), (int)LEVEL(working_node)));
                res = bdd_makenode(LEVEL(working_node),
                                   READREF(1),
                                   READREF(2));
                POPREF(2);
            } else if (pref == Branch::RL) {
                PUSHREF(self(self, HIGH(working_node), (int)LEVEL(working_node)));
                PUSHREF(self(self, LOW(working_node),  (int)LEVEL(working_node)));
                res = bdd_makenode(LEVEL(working_node), READREF(1), READREF(2));
                POPREF(2);
            } else { // Branch::LR
                PUSHREF(self(self, LOW(working_node),  (int)LEVEL(working_node)));
                PUSHREF(self(self, HIGH(working_node), (int)LEVEL(working_node)));
                res = bdd_makenode(LEVEL(working_node), READREF(2), READREF(1));
                POPREF(2);
            }

            PUSHREF(res);
            if (node != working_node) {
                BDD kept = READREF(1);
                POPREF(2); // kept + virtual working_node
                PUSHREF(kept);
                res = kept;
            }
            POPREF(1);
            return res;
          }();

          if (cid != MTBDD_OPID_NONE) {
              /* look up again: the table may have been reset or resized */
              BddCacheData* entry = BddCache_lookup(&mtbdd_cache_mosf,
                                                    HASH3(node, kplv, cid));
              BddCache_store(entry, &mtbdd_cache_mosf, (int)node, kplv, cid,
                             (int)result);
          }
          return result;
        };

        int root_level = (ISTERMINAL(root) || ISCONST(root))
                         ? bdd_varnum()
                         : (int)LEVEL(root);
        return traverse(traverse, root, root_level - 1);
    };
    return Op(sid, fn);
}

/* -------------------------------------------------------------------------
 * Lockstep over two trees
 * ---------------------------------------------------------------------- */

BinOp mtbdd_with_lockstep_to(int target_level,
                             BinOp action,
                             Branch pref_L,
                             Branch action_on_L,
                             Branch pref_R,
                             Branch action_on_R) {
    const int sid = mtbdd_opid_intern(MTBDD_OPK_LOCKSTEP,
                                      {target_level,
                                       (int)pref_L, (int)action_on_L,
                                       (int)pref_R, (int)action_on_R},
                                      {action.id});

    std::function<BDDPair(BDD, BDD)> fn =
        [=](BDD L_root, BDD R_root) -> BDDPair {

        CallId call(sid);
        const int cid = call.id;
        /* Both parent-level slots lie in [PLV_ANY, target_level]; pack them
           into the d field. Keys that do not fit an int are not cached. */
        const long long plv_base = (long long)target_level - PLV_ANY + 1;

        auto virt_node = [&](BDD node, int parent_lv, Branch pref) -> BDD {
            if (!ISCONST(node) && (int)LEVEL(node) <= target_level)
                return node;
            /* Never past the target (see mtbdd_with_traverse_to). */
            int virt_lv = (pref == Branch::LR || pref == Branch::RL ||
                           parent_lv + 1 > target_level)
                          ? target_level
                          : parent_lv + 1;
            checkSameChildren = 0;
            BDD w = bdd_makenode(virt_lv, node, node);
            checkSameChildren = 1;
            return w;
        };

        auto lockstep = [&](auto& self,
                            BDD L, BDD R,
                            int parent_lv_L,
                            int parent_lv_R) -> BDDPair {
          const long long packed =
              (long long)(key_parent_level(L, parent_lv_L, target_level, pref_L) - PLV_ANY) * plv_base
              + (key_parent_level(R, parent_lv_R, target_level, pref_R) - PLV_ANY);
          const bool cached = cid != MTBDD_OPID_NONE && packed <= INT_MAX;
          const int  kplv   = (int)packed;

          if (cached) {
              BddCacheData* entry = BddCache_lookup(&mtbdd_cache_mosf,
                                                    HASH4(L, R, cid, kplv));
              if (BddCache_is_valid(&mtbdd_cache_mosf, entry)
                  && entry->a == (int)L
                  && entry->b == (int)R
                  && entry->c == cid
                  && entry->d == kplv)
                  return BDDPair((BDD)entry->r.res, (BDD)entry->r2);
          }

          BDDPair result = [&]() -> BDDPair {
            // --- Virtualize ---
            BDD wL = (ISCONST(L) || (int)LEVEL(L) > target_level)
                     ? virt_node(L, parent_lv_L, pref_L)
                     : L;
            bool virt_L = (wL != L);
            if (virt_L) PUSHREF(wL);

            BDD wR = (ISCONST(R) || (int)LEVEL(R) > target_level)
                     ? virt_node(R, parent_lv_R, pref_R)
                     : R;
            bool virt_R = (wR != R);
            if (virt_R) PUSHREF(wR);

            BDDPair res;

            if ((int)LEVEL(wL) == target_level &&
                (int)LEVEL(wR) == target_level) {

                if (action_on_L == Branch::ITSELF &&
                    action_on_R == Branch::ITSELF) {
                    res = action(wL, wR);
                } else {
                    BDD in_L = (action_on_L == Branch::L) ? LOW(wL)
                              : (action_on_L == Branch::R) ? HIGH(wL)
                              : wL;
                    BDD in_R = (action_on_R == Branch::L) ? LOW(wR)
                            : (action_on_R == Branch::R) ? HIGH(wR)
                            : wR;

                    auto out_pair = action(in_L, in_R);
                    PUSHREF(out_pair.first);
                    PUSHREF(out_pair.second);

                    BDD new_wL = wL;
                    BDD new_wR = wR;

                    if (action_on_L == Branch::L) {
                        new_wL = bdd_makenode(target_level,
                                              READREF(2),
                                              HIGH(wL));
                    } else if (action_on_L == Branch::R) {
                        new_wL = bdd_makenode(target_level,
                                              LOW(wL),
                                              READREF(2));
                    }

                    PUSHREF(new_wL);

                    if (action_on_R == Branch::L) {
                        new_wR = bdd_makenode(target_level,
                                              READREF(2),
                                              HIGH(wR));
                    } else if (action_on_R == Branch::R) {
                        new_wR = bdd_makenode(target_level,
                                              LOW(wR),
                                              READREF(2));
                    }

                    PUSHREF(new_wR);
                    new_wL = READREF(2);
                    new_wR = READREF(1);
                    POPREF(4);
                    res = BDDPair(new_wL, new_wR);
                }
            }
            else if (LEVEL(wL) == LEVEL(wR)) {
                int lv = LEVEL(wL);

                BDD lo_L = (pref_L == Branch::R) ? wL : LOW(wL);
                BDD hi_L = (pref_L == Branch::L) ? wL : HIGH(wL);
                BDD lo_R = (pref_R == Branch::R) ? wR : LOW(wR);
                BDD hi_R = (pref_R == Branch::L) ? wR : HIGH(wR);

                auto lo = self(self, lo_L, lo_R, lv, lv);
                PUSHREF(lo.first);
                PUSHREF(lo.second);
                auto hi = self(self, hi_L, hi_R, lv, lv);

                PUSHREF(hi.first);
                PUSHREF(hi.second);
                BDD out_L = bdd_makenode(lv, READREF(4), READREF(2));
                PUSHREF(out_L);
                BDD out_R = bdd_makenode(lv, READREF(4), READREF(2));
                out_L = READREF(1);
                POPREF(5);
                res = BDDPair(out_L, out_R);
            }
            else if (LEVEL(wL) < LEVEL(wR)) {
                int lv = LEVEL(wL);

                BDD lo_L = (pref_L == Branch::R) ? wL : LOW(wL);
                BDD hi_L = (pref_L == Branch::L) ? wL : HIGH(wL);

                auto lo = self(self, lo_L, R, lv, parent_lv_R);
                PUSHREF(lo.first);
                PUSHREF(lo.second);
                auto hi = self(self, hi_L, R, lv, parent_lv_R);

                PUSHREF(hi.first);
                PUSHREF(hi.second);
                BDD out_L = bdd_makenode(lv, READREF(4), READREF(2));
                PUSHREF(out_L);
                BDD out_R = bdd_makenode(lv, READREF(4), READREF(2));
                out_L = READREF(1);
                POPREF(5);
                res = BDDPair(out_L, out_R);
            }
            else {
                int lv = LEVEL(wR);

                BDD lo_R = (pref_R == Branch::R) ? wR : LOW(wR);
                BDD hi_R = (pref_R == Branch::L) ? wR : HIGH(wR);

                auto lo = self(self, L, lo_R, parent_lv_L, lv);
                PUSHREF(lo.first);
                PUSHREF(lo.second);
                auto hi = self(self, L, hi_R, parent_lv_L, lv);

                PUSHREF(hi.first);
                PUSHREF(hi.second);
                BDD out_L = bdd_makenode(lv, READREF(4), READREF(2));
                PUSHREF(out_L);
                BDD out_R = bdd_makenode(lv, READREF(4), READREF(2));
                out_L = READREF(1);
                POPREF(5);
                res = BDDPair(out_L, out_R);
            }

            // Lift results above virt slots before discarding virt nodes.
            {
                PUSHREF(res.first);
                PUSHREF(res.second);
                BDD r1 = READREF(2);
                BDD r2 = READREF(1);
                POPREF(2);
                if (virt_R) POPREF(1);
                if (virt_L) POPREF(1);
                PUSHREF(r1);
                PUSHREF(r2);
                res = BDDPair(r1, r2);
            }

            POPREF(2);
            return res;
          }();

          if (cached) {
              /* look up again: the table may have been reset or resized */
              BddCacheData* entry = BddCache_lookup(&mtbdd_cache_mosf,
                                                    HASH4(L, R, cid, kplv));
              BddCache_store_pair(entry, &mtbdd_cache_mosf, (int)L, (int)R,
                                  cid, kplv,
                                  (int)result.first, (int)result.second);
          }
          return result;
        };

        auto root_level = [](BDD n) -> int {
            return (ISTERMINAL(n) || ISCONST(n))
                   ? bdd_varnum() : (int)LEVEL(n);
        };
        return lockstep(lockstep,
                        L_root, R_root,
                        root_level(L_root) - 1,
                        root_level(R_root) - 1);
    };

    return BinOp(sid, fn);
}

/* -------------------------------------------------------------------------
 * Swap combinators
 * ---------------------------------------------------------------------- */

BinOp mtbdd_make_swap(SwapParam paramL, SwapParam paramR) {
    const int sid = mtbdd_opid_intern(MTBDD_OPK_SWAP_PARAMS, {},
                                      {paramL.put_up.id, paramL.put_in.id,
                                       paramR.put_up.id, paramR.put_in.id});
    return BinOp(sid, [=](BDD L, BDD R) -> BDDPair {
        BDD offer_L = paramL.put_up(L);
        BDD offer_R = paramR.put_up(R);
        PUSHREF(offer_L);
        PUSHREF(offer_R);

        PUSHREF(paramL.put_in(L, offer_R));
        BDD new_R = paramR.put_in(R, offer_L);
        PUSHREF(new_R);
        BDD new_L = READREF(2);
        new_R = READREF(1);
        POPREF(4);

        return BDDPair(new_L, new_R);
    });
}

Op mtbdd_make_swap() {
    return Op(mtbdd_opid_intern(MTBDD_OPK_SWAP_CHILDREN, {}, {}),
              [](BDD node) -> BDD {
                  PUSHREF(HIGH(node));
                  PUSHREF(LOW(node));
                  BDD res = bdd_makenode(LEVEL(node), READREF(2), READREF(1));
                  POPREF(2);
                  return res;
              });
}

/* EOF mtbddop.cxx */
