# MoToBuDDy

[![tests](https://github.com/VeriFIT/MoToBuddy/actions/workflows/tests.yml/badge.svg)](https://github.com/VeriFIT/MoToBuddy/actions/workflows/tests.yml)
[![coverage](https://codecov.io/gh/VeriFIT/MoToBuddy/branch/main/graph/badge.svg)](https://codecov.io/gh/VeriFIT/MoToBuddy)

A fork of the [BuDDy BDD library](https://github.com/SSoelvsten/buddy) extended with full Multi-Terminal BDD (MTBDD) support, a JSON-based gate serialization format (MOSF), and quantum gate simulation examples.

---

## Features

- Full BDD library inherited from BuDDy 2.4.0
- MTBDD support with custom terminal types (arbitrary pointer-sized leaves)
- High-level C++ combinator API for composing MTBDD tree transformations
- MOSF: a JSON serialization format for gate operations, with a streaming parser
- Quantum gate examples: CX, CCX (Toffoli), and Hadamard over alphabet MTBDDs

---

## Building

Requirements: CMake ≥ 3.12, a C++17-capable compiler, tcsh (for running tests), internet access on first configure (downloads nlohmann/json automatically).

```bash
mkdir build && cd build
cmake ..
make
```

The build system fetches [nlohmann/json](https://github.com/nlohmann/json) automatically on first configure. No manual header installation is required.

### Testing

Each example (and `tests/`) directory carries a `runtest` script and (mostly) an `expected` output. `make build` followed by `make test` runs `examples/check.sh` then `tests/check.sh`, which print PASSED/FAILED per suite and exit non-zero on any failure. Individual suites can be selected by name, e.g. `examples/check.sh mtbddtest quantum_gates` or `tests/check.sh evddtest`. CI runs the same `make test` path.

`make coverage` rebuilds with gcov instrumentation, runs the suites and writes a Cobertura report for `src/` to `coverage.xml` (needs `gcovr`). CI uploads the same report to Codecov.

---

## MTBDD Extension

The MTBDD extension adds multi-terminal BDDs on top of the BuDDy kernel. Unlike standard BDDs whose leaves are always 0 or 1, MTBDDs carry arbitrary typed values at their leaves.

### Initialisation

`bdd_init(nodes, cache)` sets up everything, so a program can mix plain BDD operations (`bdd_and`, `bdd_exist`, `bdd_satcount`, ...) with MTBDD operations.

`mtbdd_init(nodes, cache)` is a lighter variant for programs that only use MTBDD operations. It skips the six operator caches of the plain operations, each with `cache` entries of 32 bytes (or nodes/r entries after `bdd_setcacheratio(r)`): about 1.9 MB in all at `cache = 10000`.

After `mtbdd_init`, plain operations that use an operator cache must not be called. These are the BDD operators, quantifiers and counting functions, `bdd_makeset`, `bdd_load`/`bdd_fnload`, and the `fdd` and `bvec` functions built on them; `src/mtbdd.h` lists them. When such a call reaches its cache, builds with assertions enabled stop with a message, and builds that define `NDEBUG` (`Release`, `RelWithDebInfo`, `MinSizeRel`) crash. A call that a trivial operand answers at once, such as `bdd_and(x, bddtrue)`, returns without reaching it, so the check does not catch every misuse. Kernel functions that need no operator cache (variables, `bdd_makenode`, reference counting, garbage collection) work in both modes.

The mode lasts until `bdd_done()`. `mtbdd_init` fails with `BDD_RUNNING` while a session is running, like `bdd_init`. Calling library operations from inside a callback passed to an MTBDD operation is not supported (#10).

### Terminal Types

Custom terminal types are registered at runtime:

```c
unsigned leaf_id = mtbdd_new_terminal_type();
mtbdd_register_compare_function(leaf_id, my_cmp);
mtbdd_register_hash_function(leaf_id, my_hash);
mtbdd_register_to_str_function(leaf_id, my_tostr);
```

`my_cmp` and `my_hash` follow the contract on `mtbdd_terminal_compare_function_t` and `mtbdd_terminal_hash_function_t` in `src/terminal.h`: compare is reflexive, and payloads that compare equal hash equal. EVDD values use the same contract (`src/evdd_value.h`).

Each terminal is created with:

```c
BDD node = mtbdd_maketerminal((void*)my_value, leaf_id);
```

### Apply Operations

Binary operations over terminal values are applied with:

```c
BDD result = mtbdd_apply(left, right, op_function);
```

Where `op_function` has signature `void*(void*, void*)` and returns a newly allocated value.

### Combinator API (`mtbddop.h`)

A composable C++ API for building tree transformations without explicit recursion:

| Combinator | Description |
|---|---|
| `mtbdd_with_traverse_to(level, action)` | Descend to `level`, apply `action` |
| `mtbdd_with_lockstep_to(level, action)` | Descend two BDDs in lockstep to `level`, apply binary `action` |
| `mtbdd_make_swap()` | Swap LOW and HIGH children of a node |
| `mtbdd_make_swap(paramL, paramR)` | Parameterised swap exchanging values between two nodes |
| `mtbdd_get_side(Side::L / Side::R)` | Extract one child of a node |

`Branch` controls traversal direction (`L`, `R`, `LR`, `RL`, `ITSELF`) and which subtree receives the action.

#### Example -- CX gate (control above target)

```cpp
auto cx = mtbdd_with_traverse_to(
    c,
    mtbdd_with_traverse_to(t, mtbdd_make_swap()),
    Branch::LR, Branch::R   // follow HIGH at control level only
);
BDD result = cx(tree);
```

---

## MOSF -- MTBDD Operation Serialization Format

MOSF (version 1.0) is a JSON format that serializes gate operations built from the combinator API. A MOSF file is parsed into a streaming sequence of `NodeOp` values ready to apply to an MTBDD.

MOSF file format and examples can be found in doc/mosf.mosf

### Parser API

```cpp
mosf::ExtensionRegistry reg;
reg.binary_ops["plus"] = [](const json&) -> BinaryNodeOp { ... };

mosf::MOSFFile circuit = mosf::load("gate.mosf", reg);

while (circuit.has_next()) {
    mosf::Event ev = circuit.next_unrolled();
    for (size_t i = 0; i < ev.op_repeat; ++i)
        result = ev.op(result);
}
```

Results of extension ops are cached. Each op id includes a stamp of the registry, which changes whenever `node_ops` or `binary_ops` is accessed non-const, so ops built before and after a change to the registry never share cached results. A copy of a registry gets fresh stamps, and `parse()` and `load()` work on a copy, so ops of different files never share cached results. Within one file, a factory must return ops that compute the same function whenever it gets equal JSON.

`next()` emits `GROUP_BEGIN` / `GROUP_END` / `OP` events preserving group structure. `next_unrolled()` suppresses group events and folds all repeat counts into each `OP`'s `op_repeat`. Call `reset()` before switching between the two.

### Example -- CX gate MOSF file

```json
{
  "mosf_version": "1.0",
  "tree": "tree_id",
  "vars": { "c": 1, "t": 2 },
  "defs": {
    "high_swap": {
      "put_up": { "type": "get_side", "side": "R" },
      "put_in": {
        "type": "makenode",
        "low":  { "type": "get_side", "side": "L" },
        "high": { "type": "received" }
      }
    }
  },
  "ops": [
    {
      "type":   "traverse_to",
      "target": { "var": "t" },
      "action": {
        "type":   "lockstep_to",
        "target": { "var": "c" },
        "action": {
          "type":   "swap",
          "paramL": { "$ref": "high_swap" },
          "paramR": { "$ref": "high_swap" }
        }
      }
    }
  ]
}
```

---

## Quantum Gates Example (`examples/quantum_gates`)

Demonstrates CX, CCX (Toffoli), and MOSF-driven gate simulation over an alphabet MTBDD. The MTBDD encodes basis states as leaves A–Z over a perfect binary tree, with level 0 as the most significant bit (root).

### Usage

```
quantum_gates <num_letters> cx  <c> <t>
quantum_gates <num_letters> ccx <c1> <c2> <t>
quantum_gates <num_letters> <gate.mosf>
```

| Argument | Description |
|---|---|
| `num_letters` | Number of alphabet leaves (1–26); padded to next power of 2 |
| `cx` | Single-control CX gate: control `c`, target `t` |
| `ccx` | Double-control CCX gate: controls `c1`, `c2` (auto-sorted), target `t` |
| `<gate.mosf>` | Path to a MOSF file describing an arbitrary gate |

Level indices start at 0 (root). A control is active when the HIGH branch is taken at that level.

### Running

After `make`:

```bash
# CX gate: 8 letters, control=0, target=1
./build/examples/quantum_gates/quantum_gates 8 cx 0 1

# CCX gate: 8 letters, controls=0,1, target=2
./build/examples/quantum_gates/quantum_gates 8 ccx 0 1 2

# MOSF-driven gate
./build/examples/quantum_gates/quantum_gates 8 file.mosf
```

Output is a Graphviz DOT representation of the resulting MTBDD, suitable for piping into `dot -Tpng`.

```bash
./build/examples/quantum_gates/quantum_gates 8 cx 0 1 | dot -Tpng -o result.png
```

---

## Project Structure

```
src/
  bdd.h / kernel.c      -- BuDDy BDD core
  mtbdd.h / mtbdd.c     -- MTBDD terminal layer
  mtbddop.h / mtbddop.cxx -- Combinator API
  mosf_parser.h         -- MOSF JSON parser
doc/
  mosf.mosf             -- MOSF format reference and examples
examples/
  quantum_gates/        -- CX, CCX, MOSF quantum gate demo
  mtbddtest/            -- MTBDD unit tests
tests/
  evddtest/             -- EVDD unit tests (values, kernel, operations)
```

---

## License

Inherited from BuDDy. See [LICENSE.md](LICENSE.md).
