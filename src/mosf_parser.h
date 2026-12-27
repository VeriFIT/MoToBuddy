/**
 * @file mosf_parser.h
 * @brief MOSF v1.0 -- JSON parser that reconstructs NodeOp / BinaryNodeOp
 *        from a MOSF file using the mtbddop.h combinator API.
 * @author Filip Novak
 */

#ifndef MOSF_PARSER_H
#define MOSF_PARSER_H

#ifdef __cplusplus

#include "mtbddop.h"
#include <nlohmann/json.hpp>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace mosf {

using json = nlohmann::json;

/* -------------------------------------------------------------------------
 * Extension registry
 *
 * User-defined op types are registered here before calling parse() / load().
 * Each factory receives the full JSON op object so it can read its own
 * parameters from the same entry as built-in ops.
 *
 * node_ops   -- factories that produce a NodeOp       (BDD -> BDD)
 * binary_ops -- factories that produce a BinaryNodeOp (BDD, BDD -> BDDPair)
 *
 * A type present in binary_ops is treated as BinaryNodeOp by is_binary()
 * and by traverse_to's implicit rebuild path; a type present in node_ops is
 * treated as NodeOp. Registering the same name in both maps is undefined.
 *
 * Results of extension ops are cached (see "Operation identity" in
 * mtbddop.h), so the op id of an extension op names the registry contents
 * it was built from: every non-const access to node_ops or binary_ops gives
 * that map a new stamp, and ops built before and after never share cached
 * results. A copy gets fresh stamps, because either map may change later
 * through a reference no stamp sees; parse() and load() work on a copy, so
 * ops of two parsed files never share cached results either, and a factory
 * may change between files in any way (remapped, written through a
 * reference, or with different captured state). What cannot be checked:
 * for ops built from one registry object without a change in between (one
 * file, or direct calls of the parse_*_op functions), equal JSON must give
 * ops that compute the same function, so a factory must not depend on state
 * that changes in between, and a reference or iterator into a map must not
 * be written through after ops have been built from it (the stamp changes
 * when the reference is obtained).
 * ---------------------------------------------------------------------- */

namespace detail {
/** A stamp no registry map has had before in this process. */
inline unsigned long long next_registry_stamp() {
    static unsigned long long last = 0;
    return ++last;
}
} // namespace detail

/** Name -> factory map that records changes. It offers the usual
 *  unordered_map members; each non-const one sets a new stamp, because the
 *  caller may change the map through it. Const members keep the stamp. A
 *  copy gets a new stamp (as does a move, which copies), because a reference
 *  into either map may still change it. */
template <class Factory>
class FactoryMap {
    using Map = std::unordered_map<std::string, Factory>;
    Map map_;
    unsigned long long stamp_ = detail::next_registry_stamp();

    Map& changed() {
        stamp_ = detail::next_registry_stamp();
        return map_;
    }

public:
    FactoryMap() = default;
    FactoryMap(const FactoryMap& other) : map_(other.map_) {}
    FactoryMap& operator=(const FactoryMap& other) {
        map_   = other.map_;
        stamp_ = detail::next_registry_stamp();
        return *this;
    }

    using key_type       = std::string;
    using mapped_type    = Factory;
    using value_type     = typename Map::value_type;
    using size_type      = typename Map::size_type;
    using iterator       = typename Map::iterator;
    using const_iterator = typename Map::const_iterator;

    /** Identifies the current contents; part of the op id of extension ops. */
    unsigned long long stamp() const { return stamp_; }

    Factory& operator[](const std::string& name) { return changed()[name]; }
    Factory& at(const std::string& name) { return changed().at(name); }
    const Factory& at(const std::string& name) const { return map_.at(name); }

    iterator       find(const std::string& name) { return changed().find(name); }
    const_iterator find(const std::string& name) const { return map_.find(name); }
    size_type      count(const std::string& name) const { return map_.count(name); }

    iterator       begin() { return changed().begin(); }
    iterator       end() { return changed().end(); }
    const_iterator begin() const { return map_.begin(); }
    const_iterator end() const { return map_.end(); }
    const_iterator cbegin() const { return map_.cbegin(); }
    const_iterator cend() const { return map_.cend(); }

    template <class... Args>
    std::pair<iterator, bool> emplace(Args&&... args) {
        return changed().emplace(std::forward<Args>(args)...);
    }
    std::pair<iterator, bool> insert(const value_type& v) { return changed().insert(v); }
    size_type erase(const std::string& name) { return changed().erase(name); }
    iterator  erase(const_iterator pos) { return changed().erase(pos); }
    void      clear() { changed().clear(); }

    size_type size() const { return map_.size(); }
    bool      empty() const { return map_.empty(); }
};

struct ExtensionRegistry {
    FactoryMap<std::function<NodeOp      (const json&)>> node_ops;
    FactoryMap<std::function<BinaryNodeOp(const json&)>> binary_ops;
};

/* -------------------------------------------------------------------------
 * Event types
 * ---------------------------------------------------------------------- */

enum class EventKind {
    OP,           ///< A parsed NodeOp, ready to apply.
    GROUP_BEGIN,  ///< Entering a group -- fired once, carries repeat count.
    GROUP_END     ///< Group body done -- fired once after last op in body.
};

struct Event {
    EventKind   kind;
    Op          op;           ///< OP only; default-constructed (null) for group events

    std::string group_name;   ///< GROUP_BEGIN / GROUP_END
    std::size_t rep_total;    ///< GROUP_BEGIN: symbolic repeat count
                              ///< GROUP_END:   mirrors GROUP_BEGIN rep_total
                              ///< OP:          0 (not meaningful)
    std::size_t op_repeat;    ///< OP: symbolic repeat count (default 1)
                              ///< GROUP_BEGIN / GROUP_END: 0 (not meaningful)
};

/* -------------------------------------------------------------------------
 * Internal parser context
 * ---------------------------------------------------------------------- */

namespace detail {

using DefMap = std::unordered_map<std::string, SwapParam>;
using VarMap = std::unordered_map<std::string, int>;

/* ---- helpers ------------------------------------------------------------- */

Branch parse_branch(const std::string& s) {
    if (s == "L")      return Branch::L;
    if (s == "R")      return Branch::R;
    if (s == "LR")     return Branch::LR;
    if (s == "RL")     return Branch::RL;
    if (s == "ITSELF") return Branch::ITSELF;
    throw std::runtime_error("Unknown Branch value: " + s);
}

int resolve_target(const json& j, const VarMap& vars) {
    if (j.contains("level")) return j["level"].get<int>();
    if (j.contains("var"))   return vars.at(j["var"].get<std::string>());
    throw std::runtime_error("Target must have \"level\" or \"var\"");
}

/* Id of an extension op: the registry contents, which decide what the type
 * name means, and its canonical JSON, which is all a factory sees. */
inline int extension_op_id(const ExtensionRegistry& reg, const char* tag,
                           const json& j) {
    return mtbdd_opid_intern_str("mosf:" + std::to_string(reg.node_ops.stamp()) +
                                 "." + std::to_string(reg.binary_ops.stamp()) +
                                 ":" + tag + ":" + j.dump());
}

/* ---- forward declarations ------------------------------------------------ */

Op           parse_node_op   (const json& j, const DefMap& defs, const VarMap& vars,
                               const ExtensionRegistry& reg);
BinOp        parse_binary_op (const json& j, const DefMap& defs, const VarMap& vars,
                               const ExtensionRegistry& reg);
SwapParam    parse_swap_param(const json& j, const DefMap& defs, const VarMap& vars,
                               const ExtensionRegistry& reg);

/* ---- PutInOp: BDD(BDD node, BDD received) --------------------------------
 * Separate parser for SwapParam::put_in, which has signature BDD(BDD, BDD).
 * "received" is only meaningful here -- it refers to the value sent by the
 * opposite swap side, i.e. the second argument of put_in.
 *
 * Note: Has nothing to do with the president of Russia as of 2026.
 */

PutInOp parse_put_in_op(const json& j, const DefMap& defs, const VarMap& vars,
                        const ExtensionRegistry& reg) {
    const std::string type = j.at("type").get<std::string>();

    if (type == "received") {
        return PutInOp(mtbdd_opid_intern(MTBDD_OPK_PUTIN_RECEIVED, {}, {}),
                       [](BDD /*node*/, BDD received) -> BDD {
                           return received;
                       });
    }

    if (type == "get_side") {
        Op get = mtbdd_get_side(j.at("side").get<std::string>() == "L"
                                ? Side::L : Side::R);
        return PutInOp(mtbdd_opid_intern(MTBDD_OPK_PUTIN_NODE, {}, {get.id}),
                       [get](BDD node, BDD /*received*/) -> BDD {
                           return get(node);
                       });
    }

    if (type == "makenode") {
        PutInOp low_op  = parse_put_in_op(j.at("low"),  defs, vars, reg);
        PutInOp high_op = parse_put_in_op(j.at("high"), defs, vars, reg);
        return PutInOp(mtbdd_opid_intern(MTBDD_OPK_PUTIN_MAKENODE, {},
                                         {low_op.id, high_op.id}),
                       [low_op, high_op](BDD node, BDD received) -> BDD {
                           PUSHREF(low_op (node, received));
                           PUSHREF(high_op(node, received));
                           BDD res = bdd_makenode(LEVEL(node), READREF(2), READREF(1));
                           POPREF(2);
                           return res;
                       });
    }

    // extension NodeOps may appear inside put_in, wrapping to absorb "received"
    {
        auto it = reg.node_ops.find(type);
        if (it != reg.node_ops.end()) {
            Op inner(extension_op_id(reg, "node", j), it->second(j));
            return PutInOp(mtbdd_opid_intern(MTBDD_OPK_PUTIN_NODE, {}, {inner.id}),
                           [inner](BDD node, BDD /*received*/) -> BDD {
                               return inner(node);
                           });
        }
    }

    throw std::runtime_error("Unsupported op inside put_in: " + type);
}

/* ---- SwapParam ----------------------------------------------------------- */

SwapParam parse_swap_param(const json& j, const DefMap& defs, const VarMap& vars,
                           const ExtensionRegistry& reg) {
    if (j.contains("$ref"))
        return defs.at(j["$ref"].get<std::string>());

    SwapParam sp;
    sp.put_up = parse_node_op  (j.at("put_up"), defs, vars, reg);
    sp.put_in = parse_put_in_op(j.at("put_in"), defs, vars, reg);
    return sp;
}

/* ---- dispatch ------------------------------------------------------------ */

bool is_binary(const json& j, const ExtensionRegistry& reg) {
    const std::string type = j.at("type").get<std::string>();
    if (type == "lockstep_to")                  return true;
    if (type == "swap" && j.contains("paramL")) return true;
    if (reg.binary_ops.count(type))             return true;
    return false;
}

/* ---- NodeOp parser ------------------------------------------------------- */

Op parse_node_op(const json& j, const DefMap& defs, const VarMap& vars,
                 const ExtensionRegistry& reg) {
    const std::string type = j.at("type").get<std::string>();

    // "group" is a sequencing construct, it cannot appear as an Op argument.
    if (type == "group")
        throw std::runtime_error(
            "\"group\" is a sequencing construct and cannot appear as an Op");

    if (type == "get_side") {
        return mtbdd_get_side(j.at("side").get<std::string>() == "L"
                              ? Side::L : Side::R);
    }

    /* makenode -- each child field accepts either a NodeOp or a BinaryNodeOp.
     *
     * NodeOp child:       child_op(node)           -- same as before
     * BinaryNodeOp child: child_op(LOW(node), HIGH(node))
     *                     -- allows e.g. "plus"/"minus" extension binary ops
     *                        to consume both children of the current node and
     *                        produce one new child value directly.
     */
    if (type == "makenode") {
        const json& low_j  = j.at("low");
        const json& high_j = j.at("high");

        // the first param tells the four child-kind variants apart
        if (is_binary(low_j, reg)) {
            BinOp low_bin = parse_binary_op(low_j, defs, vars, reg);
            if (is_binary(high_j, reg)) {
                // both children are BinaryNodeOps
                BinOp high_bin = parse_binary_op(high_j, defs, vars, reg);
                return Op(mtbdd_opid_intern(MTBDD_OPK_MAKENODE, {3},
                                            {low_bin.id, high_bin.id}),
                          [low_bin, high_bin](BDD node) -> BDD {
                    // each BinaryNodeOp returns a pair; the "left" result is
                    // the single computed value -- take first of each pair.
                    // Keep it referenced: the second call may run a GC.
                    PUSHREF(low_bin (LOW(node), HIGH(node)).first);
                    PUSHREF(high_bin(LOW(node), HIGH(node)).first);
                    BDD res = bdd_makenode(LEVEL(node), READREF(2), READREF(1));
                    POPREF(2);
                    return res;
                });
            } else {
                // low is BinaryNodeOp, high is NodeOp
                Op high_op = parse_node_op(high_j, defs, vars, reg);
                return Op(mtbdd_opid_intern(MTBDD_OPK_MAKENODE, {1},
                                            {low_bin.id, high_op.id}),
                          [low_bin, high_op](BDD node) -> BDD {
                    PUSHREF(low_bin(LOW(node), HIGH(node)).first);
                    PUSHREF(high_op(node));
                    BDD res = bdd_makenode(LEVEL(node), READREF(2), READREF(1));
                    POPREF(2);
                    return res;
                });
            }
        } else {
            Op low_op = parse_node_op(low_j, defs, vars, reg);
            if (is_binary(high_j, reg)) {
                // low is NodeOp, high is BinaryNodeOp
                BinOp high_bin = parse_binary_op(high_j, defs, vars, reg);
                return Op(mtbdd_opid_intern(MTBDD_OPK_MAKENODE, {2},
                                            {low_op.id, high_bin.id}),
                          [low_op, high_bin](BDD node) -> BDD {
                    PUSHREF(low_op(node));
                    PUSHREF(high_bin(LOW(node), HIGH(node)).first);
                    BDD res = bdd_makenode(LEVEL(node), READREF(2), READREF(1));
                    POPREF(2);
                    return res;
                });
            } else {
                // both children are NodeOps -- original behaviour
                Op high_op = parse_node_op(high_j, defs, vars, reg);
                return Op(mtbdd_opid_intern(MTBDD_OPK_MAKENODE, {0},
                                            {low_op.id, high_op.id}),
                          [low_op, high_op](BDD node) -> BDD {
                    PUSHREF(low_op(node));
                    PUSHREF(high_op(node));
                    BDD res = bdd_makenode(LEVEL(node), READREF(2), READREF(1));
                    POPREF(2);
                    return res;
                });
            }
        }
    }

    if (type == "swap" && !j.contains("paramL")) {
        return mtbdd_make_swap();
    }

    if (type == "traverse_to") {
        int    target    = resolve_target(j.at("target"), vars);
        Branch pref      = j.contains("pref")
                           ? parse_branch(j["pref"].get<std::string>())
                           : Branch::LR;
        Branch action_on = j.contains("action_on")
                           ? parse_branch(j["action_on"].get<std::string>())
                           : Branch::ITSELF;

        const json& action_j = j.at("action");

        if (is_binary(action_j, reg)) {
            BinOp bin = parse_binary_op(action_j, defs, vars, reg);
            Op wrapped(mtbdd_opid_intern(MTBDD_OPK_WRAP_BINARY, {}, {bin.id}),
                       [bin](BDD node) -> BDD {
                BDDPair res = bin(LOW(node), HIGH(node));
                return bdd_makenode(LEVEL(node), res.first, res.second);
            });
            return mtbdd_with_traverse_to(target, wrapped, pref, action_on);
        } else {
            Op action = parse_node_op(action_j, defs, vars, reg);
            return mtbdd_with_traverse_to(target, action, pref, action_on);
        }
    }

    // extension NodeOp
    {
        auto it = reg.node_ops.find(type);
        if (it != reg.node_ops.end())
            return Op(extension_op_id(reg, "node", j), it->second(j));
    }

    throw std::runtime_error("Unknown NodeOp type: " + type);
}

/* ---- BinaryNodeOp parser ------------------------------------------------- */

BinOp parse_binary_op(const json& j, const DefMap& defs, const VarMap& vars,
                      const ExtensionRegistry& reg) {
    const std::string type = j.at("type").get<std::string>();

    if (type == "swap") {
        SwapParam paramL = parse_swap_param(j.at("paramL"), defs, vars, reg);
        SwapParam paramR = parse_swap_param(j.at("paramR"), defs, vars, reg);
        return mtbdd_make_swap(paramL, paramR);
    }

    if (type == "lockstep_to") {
        int    target      = resolve_target(j.at("target"), vars);
        Branch pref_L      = j.contains("pref_L")
                             ? parse_branch(j["pref_L"].get<std::string>())      : Branch::LR;
        Branch action_on_L = j.contains("action_on_L")
                             ? parse_branch(j["action_on_L"].get<std::string>()) : Branch::ITSELF;
        Branch pref_R      = j.contains("pref_R")
                             ? parse_branch(j["pref_R"].get<std::string>())      : Branch::LR;
        Branch action_on_R = j.contains("action_on_R")
                             ? parse_branch(j["action_on_R"].get<std::string>()) : Branch::ITSELF;

        BinOp action = parse_binary_op(j.at("action"), defs, vars, reg);
        return mtbdd_with_lockstep_to(target, action,
                                      pref_L, action_on_L,
                                      pref_R, action_on_R);
    }

    // extension BinaryNodeOp
    {
        auto it = reg.binary_ops.find(type);
        if (it != reg.binary_ops.end())
            return BinOp(extension_op_id(reg, "binary", j), it->second(j));
    }

    throw std::runtime_error("Unknown BinaryNodeOp type: " + type);
}

/* ---- defs and vars blocks ------------------------------------------------ */

VarMap parse_vars(const json& j) {
    VarMap vars;
    if (!j.contains("vars")) return vars;
    for (const auto& item : j["vars"].items())
        vars[item.key()] = item.value().get<int>();
    return vars;
}

DefMap parse_defs(const json& j, const VarMap& vars, const ExtensionRegistry& reg) {
    DefMap defs;
    if (!j.contains("defs")) return defs;
    for (const auto& item : j["defs"].items())
        defs[item.key()] = parse_swap_param(item.value(), defs, vars, reg);
    return defs;
}

/* ---- cursor stack frame --------------------------------------------------
 *
 * rep_cur is used exclusively by next_unrolled() to track how many times
 * the current entry has been dispensed within its repeat window. It is
 * never read or written by next().
 *
 * cached_op holds the parsed op for the current entry across repeated
 * next_unrolled() calls so the same JSON is not re-parsed on every repeat.
 * Cleared when the cursor advances.
 */

struct Frame {
    const json* ops;
    std::string group_name;
    std::size_t rep_total  = 1;
    std::size_t cursor     = 0;
    std::size_t rep_cur    = 0;       ///< next_unrolled() only
    bool        began      = false;
    Op          cached_op;            ///< next_unrolled() only

    bool body_done() const { return cursor >= ops->size(); }
};

} // namespace detail

/* -------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------- */

struct MOSFFile {
    std::string                tree;
    detail::VarMap             vars;
    detail::DefMap             defs;
    ExtensionRegistry          reg;    ///< extension registry threaded into parsers
    json                       ops;    ///< raw top-level ops array
    std::vector<detail::Frame> stack;
    std::vector<std::size_t>   unroll_multipliers; ///< mirrors stack; next_unrolled() only

    void _init() {
        stack.clear();
        unroll_multipliers.clear();
        detail::Frame root;
        root.ops       = &ops;
        root.rep_total = 1;
        stack.push_back(root);
        unroll_multipliers.push_back(1); ///< root multiplier is 1
    }

    /* has_next() pops both stacks in sync so that next_unrolled() never
     * encounters a stale unroll_multipliers entry after exhausted frames
     * are silently drained here. */
    bool has_next() {
        while (!stack.empty() && stack.back().body_done()) {
            stack.pop_back();
            if (!unroll_multipliers.empty())
                unroll_multipliers.pop_back();
        }
        return !stack.empty();
    }

    /**
     * @brief Return the next event.
     *
     * EventKind::GROUP_BEGIN -- fired once when a group is entered;
     *                           rep_total carries the symbolic repeat count.
     * EventKind::GROUP_END   -- fired once when the group body is ended;
     *                           body is executed exactly once regardless of
     *                           rep_total (symbolic model).
     * EventKind::OP          -- a parsed NodeOp ready to apply;
     *                           op_repeat carries the symbolic repeat count;
     *                           rep_total is 0 (not meaningful for OP events).
     *
     * Do NOT mix with next_unrolled() on the same MOSFFile without reset().
     */
    Event next() {
        while (true) {
            detail::Frame& f = stack.back();

            // emit GROUP_BEGIN once on entry (skip root frame)
            if (stack.size() > 1 && !f.began) {
                f.began = true;
                return Event{ EventKind::GROUP_BEGIN, {},
                              f.group_name, f.rep_total, /*op_repeat=*/0 };
            }

            // body done -- emit GROUP_END, pop frame
            if (f.body_done()) {
                Event end = Event{ EventKind::GROUP_END, {},
                                   f.group_name, f.rep_total, /*op_repeat=*/0 };
                stack.pop_back();
                return end;
            }

            const json& entry = (*f.ops)[f.cursor];
            const std::string type = entry.at("type").get<std::string>();

            // group entry -- push child frame, loop to emit GROUP_BEGIN
            if (type == "group") {
                f.cursor++;
                detail::Frame child;
                child.ops        = &entry.at("ops");
                child.group_name = entry.value("name", "");
                child.rep_total  = entry.value("repeat", std::size_t(1));
                stack.push_back(child);
                continue;
            }

            // plain op -- symbolic repeat surfaced in op_repeat
            std::size_t op_repeat = entry.value("repeat", std::size_t(1));
            Op op = detail::parse_node_op(entry, defs, vars, reg);
            f.cursor++;

            return Event{ EventKind::OP, op, /*group_name=*/"",
                          /*rep_total=*/0, op_repeat };
        }
    }

    /**
     * @brief Return the next event, with groups fully unrolled.
     *
     * GROUP_BEGIN and GROUP_END events are never emitted.
     * op_repeat on each OP event is the product of all ancestor group
     * repeat counts multiplied by the entry's own repeat count, so the
     * caller applies the op that many times without tracking group structure.
     *
     * The parsed NodeOp is cached across repeated calls for the same entry
     * so the JSON is parsed exactly once per entry regardless of op_repeat.
     *
     * Do NOT mix with next() on the same MOSFFile without reset().
     */
    Event next_unrolled() {
        while (true) {
            detail::Frame& f = stack.back();

            // body done -- pop frame and its multiplier, continue in parent
            if (f.body_done()) {
                stack.pop_back();
                unroll_multipliers.pop_back();
                if (stack.empty())
                    throw std::runtime_error("next_unrolled() called past end");
                continue;
            }

            const json& entry = (*f.ops)[f.cursor];
            const std::string type = entry.at("type").get<std::string>();

            // group entry -- push frame and compound multiplier
            if (type == "group") {
                f.cursor++;
                detail::Frame child;
                child.ops        = &entry.at("ops");
                child.group_name = entry.value("name", "");
                child.rep_total  = entry.value("repeat", std::size_t(1));
                stack.push_back(child);
                unroll_multipliers.push_back(
                    unroll_multipliers.back() * child.rep_total);
                continue;
            }

            // plain op -- parse once, cache across the repeat window
            std::size_t op_repeat = entry.value("repeat", std::size_t(1));
            std::size_t total     = unroll_multipliers.back() * op_repeat;

            if (!f.cached_op)
                f.cached_op = detail::parse_node_op(entry, defs, vars, reg);

            Op op = f.cached_op;

            f.rep_cur++;
            if (f.rep_cur >= total) {
                f.rep_cur   = 0;
                f.cached_op = Op();
                f.cursor++;
            }

            return Event{ EventKind::OP, op, /*group_name=*/"",
                          /*rep_total=*/0, total };
        }
    }

    void reset() { _init(); }
};

MOSFFile parse(const json& j, const ExtensionRegistry& reg = {}) {
    MOSFFile f;
    f.tree = j.at("tree").get<std::string>();
    f.reg  = reg;   /* a copy, with fresh stamps: files never share results */
    f.vars = detail::parse_vars(j);
    f.defs = detail::parse_defs(j, f.vars, f.reg);
    f.ops  = j.at("ops");
    f._init();
    return f;
}

MOSFFile load(const std::string& path, const ExtensionRegistry& reg = {}) {
    std::ifstream file(path);
    if (!file.is_open())
        throw std::runtime_error("Cannot open MOSF file: " + path);
    json j;
    file >> j;
    return parse(j, reg);
}

} // namespace mosf

#endif /* __cplusplus */
#endif /* MOSF_PARSER_H */