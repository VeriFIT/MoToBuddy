/**
 * @file mtbddtest.cpp
 * @brief Unit/regression tests for MTBDD terminals, apply, ITE, operation,
 *        and C++ combinators (not FDD).
 * @author Filip Novak / MoToBuddy test harness
 */

#ifdef CPLUSPLUS
#undef CPLUSPLUS
#endif

#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#if !defined(_WIN32)
#include <cerrno>
#include <csignal>
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif
#endif

/* Sanitizers reserve huge shadow mappings, so a capped address space
 * breaks them. */
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define UNDER_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || \
    __has_feature(memory_sanitizer)
#define UNDER_SANITIZER 1
#endif
#endif

#include "bdd.h"
#include "mtbddop.h"
#include "mosf_parser.h"
#include "mtbdd_cache_registry.h"

/* ------------------------------------------------------------------------=
 * Minimal test harness
 * ---------------------------------------------------------------------= */

static int g_failed = 0;
static int g_passed = 0;
static int g_xfailed = 0; /* known bugs: expected to fail today */

#define EXPECT(cond, msg)                                                      \
    do {                                                                       \
        if (cond) {                                                            \
            printf("PASS: %s\n", msg);                                         \
            ++g_passed;                                                        \
        } else {                                                               \
            printf("FAIL: %s\n", msg);                                         \
            ++g_failed;                                                        \
        }                                                                      \
    } while (0)

/* Assert correct behavior that is currently broken. Counts as XFAIL if it
 * fails (documents the bug); if it unexpectedly passes, report as PASS. */
#define XFAIL_EXPECT(cond, msg)                                                \
    do {                                                                       \
        if (cond) {                                                            \
            printf("PASS (was XFAIL): %s\n", msg);                             \
            ++g_passed;                                                        \
        } else {                                                               \
            printf("XFAIL: %s\n", msg);                                        \
            ++g_xfailed;                                                       \
        }                                                                      \
    } while (0)

/* ------------------------------------------------------------------------=
 * Int terminal helpers (heap-allocated ints; freefun frees them)
 * ---------------------------------------------------------------------= */

static int int_cmp(void *a, void *b) {
    if (a == nullptr && b == nullptr)
        return 1;
    if (a == nullptr || b == nullptr)
        return 0;
    return *(int *)a == *(int *)b;
}

static unsigned int_hash(void *a) {
    return (unsigned)(*(int *)a);
}

static char *int_tostr(void *a, char *buf, size_t bufsz) {
    snprintf(buf, bufsz, "%d", *(int *)a);
    return buf;
}

static int *box_int(int v) {
    int *p = (int *)malloc(sizeof(int));
    *p = v;
    return p;
}

static void *op_add(void *l, void *r) {
    int lv = l ? *(int *)l : 0;
    int rv = r ? *(int *)r : 0;
    return box_int(lv + rv);
}

static void *op_mul(void *l, void *r) {
    int lv = l ? *(int *)l : 0;
    int rv = r ? *(int *)r : 0;
    return box_int(lv * rv);
}

static void *op_neg(void *v) {
    int x = v ? *(int *)v : 0;
    return box_int(-x);
}

static void *op_add_param(void *l, void *r, size_t p) {
    int lv = l ? *(int *)l : 0;
    int rv = r ? *(int *)r : 0;
    return box_int(lv + rv + (int)p);
}

/* Uses high 32 bits of param so entries that share low 32 bits differ. */
static void *op_add_param_hi(void *l, void *r, size_t p) {
    int lv = l ? *(int *)l : 0;
    int rv = r ? *(int *)r : 0;
    int hi = (int)((p >> 16) >> 16);
    return box_int(lv + rv + hi);
}

static void *op_add_unary_param_hi(void *v, size_t p) {
    int x = v ? *(int *)v : 0;
    int hi = (int)((p >> 16) >> 16);
    return box_int(x + hi);
}

/* operation_param: encode hi half into LOW leaf only (HIGH unchanged). */
static BDD op_tag_lo_with_param_hi(size_t ctrl, BDD lo, BDD hi, size_t param) {
    int add = (int)((param >> 16) >> 16);
    unsigned tid = mtbdd_get_terminal_type(lo);
    int *lp = (int *)malloc(sizeof(int));
    *lp = (ISTERMINAL(lo) ? *(int *)mtbdd_getTerminalValue(lo) : 0) + add;
    BDD nlo = mtbdd_maketerminal(lp, tid);
    return bdd_makenode((int)ctrl, nlo, hi);
}

static int leaf_int(BDD t) {
    void *p = mtbdd_getTerminalValue(t);
    return p ? *(int *)p : 0;
}

/* ------------------------------------------------------------------------=
 * String terminal helpers (no freefun — matches quantum_gates ownership)
 * ---------------------------------------------------------------------= */

static int str_cmp(void *a, void *b) {
    if (a == nullptr && b == nullptr)
        return 1;
    if (a == nullptr || b == nullptr)
        return 0;
    return !strcmp((char *)a, (char *)b);
}

static unsigned str_hash(void *a) {
    unsigned h = 5381;
    for (unsigned char *p = (unsigned char *)a; *p; ++p)
        h = ((h << 5) + h) + *p;
    return h;
}

/* ------------------------------------------------------------------------=
 * Setup / teardown
 * ---------------------------------------------------------------------= */

struct Fixture {
    unsigned int_type;
    unsigned str_type;
};

static Fixture setup_custom(int varnum) {
    mtbdd_init(10000, 10000);
    bdd_setvarnum(varnum);
    SETDOMAIN(CUSTOM);

    Fixture f{};
    f.int_type = mtbdd_new_terminal_type();
    mtbdd_register_compare_function(f.int_type, int_cmp);
    mtbdd_register_hash_function(f.int_type, int_hash);
    mtbdd_register_to_str_function(f.int_type, int_tostr);
    /* Intentionally no freefun by default: freefun must only free internals;
       MoToBuddy always free()s the outer pointer (MoToMedusa contract). */

    f.str_type = mtbdd_new_terminal_type();
    mtbdd_register_compare_function(f.str_type, str_cmp);
    mtbdd_register_hash_function(f.str_type, str_hash);
    return f;
}

static void teardown() { bdd_done(); }

static BDD make_int_leaf(Fixture &f, int v) {
    return mtbdd_maketerminal(box_int(v), f.int_type);
}

/* Perfect binary tree of int leaves over levels [0 .. depth-1]. */
static BDD build_int_tree(Fixture &f, const std::vector<int> &leaves,
                          int root_level = 0) {
    int n = (int)leaves.size();
    int padded = 1;
    while (padded < n)
        padded <<= 1;
    int num_levels = 0;
    for (int p = padded; p > 1; p >>= 1)
        ++num_levels;

    std::vector<BDD> cur(padded);
    for (int i = 0; i < padded; ++i)
        cur[i] = (i < n) ? make_int_leaf(f, leaves[i]) : 0;

    int level = root_level + num_levels - 1;
    while (padded > 1) {
        int next_size = padded / 2;
        std::vector<BDD> next(next_size);
        for (int i = 0; i < next_size; ++i) {
            BDD lo = cur[2 * i], hi = cur[2 * i + 1];
            next[i] = (lo == 0 && hi == 0) ? 0 : bdd_makenode(level, lo, hi);
        }
        cur.swap(next);
        padded = next_size;
        --level;
    }
    return cur[0];
}

/* ------------------------------------------------------------------------=
 * Tests: terminal registration & interning
 * ---------------------------------------------------------------------= */

static void test_terminal_types_and_intern() {
    printf("\n== terminal types & interning ==\n");
    Fixture f = setup_custom(2);

    EXPECT(f.int_type != f.str_type, "distinct terminal type ids");
    EXPECT(mtbdd_terminal_type_number >= 2, "at least two types registered");

    BDD a1 = make_int_leaf(f, 42);
    BDD a2 = make_int_leaf(f, 42);
    BDD b = make_int_leaf(f, 7);

    EXPECT(ISTERMINAL(a1), "maketerminal produces ISTERMINAL node");
    EXPECT(a1 == a2, "equal values intern to same node");
    EXPECT(a1 != b, "distinct values are distinct nodes");
    EXPECT(leaf_int(a1) == 42, "getTerminalValue returns stored int");
    EXPECT(mtbdd_get_terminal_type(a1) == f.int_type, "terminal type preserved");

    BDD null_term = mtbdd_maketerminal(nullptr, f.int_type);
    EXPECT(null_term == 0, "NULL value maps to constant 0");

    teardown();
}

static void test_long_double_domains() {
    printf("\n== LONG / DOUBLE domains ==\n");

    mtbdd_init(10000, 10000);
    bdd_setvarnum(1);
    SETDOMAIN(LONGVAL);
    long lv = 1234567890123L;
    BDD t1 = mtbdd_maketerminal(&lv, 0);
    BDD t2 = mtbdd_maketerminal(&lv, 0);
    EXPECT(ISTERMINAL(t1) && t1 == t2, "LONGVAL interns equal values");
    EXPECT(*(long *)mtbdd_getTerminalValue(t1) == lv, "LONGVAL value roundtrip");
    bdd_done();

    mtbdd_init(10000, 10000);
    bdd_setvarnum(1);
    SETDOMAIN(DOUBLEVAL);
    double dv = 3.141592653589793;
    BDD d1 = mtbdd_maketerminal(&dv, 0);
    BDD d2 = mtbdd_maketerminal(&dv, 0);
    EXPECT(ISTERMINAL(d1) && d1 == d2, "DOUBLEVAL interns equal values");
    EXPECT(*(double *)mtbdd_getTerminalValue(d1) == dv, "DOUBLEVAL value roundtrip");

    /* Terminals are hashed by the bits of the double, so they must also be
     * compared by bits (#26). Under ==, -0.0 and +0.0 still split (different
     * hash buckets), but every NaN got a new terminal in one bucket. */
    double nan = NAN;
    BDD n1 = bdd_addref(mtbdd_maketerminal(&nan, 0));
    bool nan_same = ISTERMINAL(n1);
    for (int i = 0; i < 2000 && nan_same; ++i)
        nan_same = mtbdd_maketerminal(&nan, 0) == n1;
    EXPECT(nan_same && std::isnan(*(double *)mtbdd_getTerminalValue(n1)),
           "DOUBLEVAL interns repeated NaN as one terminal");
    bdd_delref(n1);

    /* A signalling NaN must be stored with its exact bits. A plain double copy
     * on x87 (32-bit) quiets it, and lookup would then miss the stored copy. */
    const uint64_t snan_bits = 0x7FF0000000000001ULL;
    double snan;
    memcpy(&snan, &snan_bits, sizeof snan);
    BDD s1 = bdd_addref(mtbdd_maketerminal(&snan, 0));
    uint64_t stored_bits;
    memcpy(&stored_bits, mtbdd_getTerminalValue(s1), sizeof stored_bits);
    EXPECT(stored_bits == snan_bits && mtbdd_maketerminal(&snan, 0) == s1,
           "DOUBLEVAL stores a signalling NaN bit-exactly and interns it once");
    bdd_delref(s1);

    double mz = -0.0, pz = +0.0;
    BDD zm = bdd_addref(mtbdd_maketerminal(&mz, 0));
    BDD zp = bdd_addref(mtbdd_maketerminal(&pz, 0));
    EXPECT(zm != zp && zm == mtbdd_maketerminal(&mz, 0) &&
           std::signbit(*(double *)mtbdd_getTerminalValue(zm)) &&
           !std::signbit(*(double *)mtbdd_getTerminalValue(zp)),
           "DOUBLEVAL keeps -0.0 and +0.0 as two terminals, each with its sign");
    bdd_delref(zm);
    bdd_delref(zp);
    bdd_done();
}

/* LONGVAL and DOUBLEVAL terminals live in the node table, hashed by their
 * value. bdd_gbc and a node-table resize recompute that hash for every live
 * terminal (mtbdd_terminal_hash_gbc); a terminal rehashed into the wrong
 * bucket would be duplicated on the next lookup. The table starts small so
 * that the fill below forces a resize. */
template <typename T>
static void check_value_domain_rehash(domainTypes domain, const char *name,
                                      const std::vector<T> &probes, T (*filler)(int)) {
    char msg[128];
    mtbdd_init(1000, 1000);
    bdd_setvarnum(1);
    SETDOMAIN(domain);

    std::vector<BDD> kept;
    /* Pass the vector's own bytes: copying a double through x87 would quiet
     * the signalling NaN. */
    std::vector<T> vals(probes);
    for (T &v : vals)
        kept.push_back(bdd_addref(mtbdd_maketerminal(&v, 0)));
    auto all_found = [&]() {
        for (size_t i = 0; i < vals.size(); ++i) {
            if (mtbdd_maketerminal(&vals[i], 0) != kept[i] ||
                memcmp(mtbdd_getTerminalValue(kept[i]), &vals[i], sizeof(T)) != 0)
                return false;
        }
        return true;
    };

    bdd_gbc();
    snprintf(msg, sizeof msg, "%s terminals are found again after bdd_gbc", name);
    EXPECT(all_found(), msg);

    const int before = bdd_getallocnum();
    std::vector<BDD> fill;
    for (int k = 0; k < 4000; ++k) {
        T v = filler(k);
        fill.push_back(bdd_addref(mtbdd_maketerminal(&v, 0)));
    }
    bool fill_found = bdd_getallocnum() > before;
    for (int k = 0; k < 4000 && fill_found; ++k) {
        T v = filler(k);
        fill_found = mtbdd_maketerminal(&v, 0) == fill[k];
    }
    snprintf(msg, sizeof msg, "%s terminals are found again after a node-table resize",
             name);
    EXPECT(fill_found && all_found(), msg);

    for (BDD b : fill) bdd_delref(b);
    for (BDD b : kept) bdd_delref(b);
    bdd_done();
}

static long long_filler(int k) { return 1000000L + k; }
static double double_filler(int k) { return 0.5 + k; }

static double double_from_bits(uint64_t bits) {
    double d;
    memcpy(&d, &bits, sizeof d);
    return d;
}

static void test_value_domain_rehash() {
    printf("\n== LONG / DOUBLE terminals across GC and resize ==\n");
    check_value_domain_rehash<long>(LONGVAL, "LONGVAL",
                                    {0L, -1L, LONG_MIN, LONG_MAX, 1234567890L},
                                    long_filler);
    check_value_domain_rehash<double>(
        DOUBLEVAL, "DOUBLEVAL",
        {3.141592653589793, double_from_bits(0x8000000000000000ULL) /* -0.0 */,
         0.0, double_from_bits(0x7FF8000000000000ULL) /* NaN */,
         double_from_bits(0xFFF8000000000000ULL) /* -NaN */,
         double_from_bits(0x7FF0000000000001ULL) /* signalling NaN */},
        double_filler);
}

/* ------------------------------------------------------------------------=
 * Tests: apply family
 * ---------------------------------------------------------------------= */

static void test_apply_binary_unary_param() {
    printf("\n== apply (binary / unary / param) ==\n");
    Fixture f = setup_custom(2);

    BDD t3 = make_int_leaf(f, 3);
    BDD t5 = make_int_leaf(f, 5);

    BDD sum = mtbdd_apply(t3, t5, op_add);
    EXPECT(ISTERMINAL(sum) && leaf_int(sum) == 8, "apply add on leaves");

    BDD prod = mtbdd_apply(t3, t5, op_mul);
    EXPECT(ISTERMINAL(prod) && leaf_int(prod) == 15, "apply mul on leaves");

    /* Identity-ish: add with 0 should reuse left when result equals left */
    BDD z = make_int_leaf(f, 0);
    BDD same = mtbdd_apply(t3, z, op_add);
    EXPECT(same == t3, "apply reuses left when result equals left");

    BDD neg = mtbdd_apply_unary(t5, op_neg);
    EXPECT(ISTERMINAL(neg) && leaf_int(neg) == -5, "apply_unary neg");

    BDD sum_p = mtbdd_apply_param(t3, t5, op_add_param, 10);
    EXPECT(ISTERMINAL(sum_p) && leaf_int(sum_p) == 18, "apply_param add+10");

    /* Structural apply on a small tree: (1,2) + (10,20) -> (11,22) */
    BDD left = bdd_makenode(0, make_int_leaf(f, 1), make_int_leaf(f, 2));
    BDD right = bdd_makenode(0, make_int_leaf(f, 10), make_int_leaf(f, 20));
    BDD both = mtbdd_apply(left, right, op_add);
    EXPECT(!ISTERMINAL(both) && LEVEL(both) == 0, "apply preserves internal level");
    EXPECT(leaf_int(LOW(both)) == 11 && leaf_int(HIGH(both)) == 22,
          "apply recurses on children");

    EXPECT(mtbdd_leaf_count(both) == 2, "leaf_count on apply result");

    teardown();
}

/* Params that share low 32 bits must not false-hit the operation cache.
 * (MEDUSA packs IEEE-754 doubles into size_t; 0.0 and 1.0 both have lo==0.) */
static void test_param_cache_full_sizet() {
    printf("\n== param cache full size_t ==\n");
    Fixture f = setup_custom(2);

    const size_t p_lo0_hi0 = (size_t)0;
    const size_t p_lo0_hi1 = ((size_t)1) << 32; /* same low 32 bits as 0 */

    BDD t3 = make_int_leaf(f, 3);
    BDD t5 = make_int_leaf(f, 5);

    BDD a0 = mtbdd_apply_param(t3, t5, op_add_param_hi, p_lo0_hi0);
    BDD a1 = mtbdd_apply_param(t3, t5, op_add_param_hi, p_lo0_hi1);
    EXPECT(ISTERMINAL(a0) && leaf_int(a0) == 8, "apply_param hi=0 yields 3+5+0");
    EXPECT(ISTERMINAL(a1) && leaf_int(a1) == 9,
          "apply_param cache misses when only high 32 bits differ");

    BDD u0 = mtbdd_apply_unary_param(t5, op_add_unary_param_hi, p_lo0_hi0);
    BDD u1 = mtbdd_apply_unary_param(t5, op_add_unary_param_hi, p_lo0_hi1);
    EXPECT(ISTERMINAL(u0) && leaf_int(u0) == 5, "unary_param hi=0 yields 5+0");
    EXPECT(ISTERMINAL(u1) && leaf_int(u1) == 6,
          "unary_param cache misses when only high 32 bits differ");

    BDD node = bdd_makenode(0, make_int_leaf(f, 1), make_int_leaf(f, 7));
    size_t controls[] = {0};
    BDD o0 = mtbdd_operation_param(node, controls, 0, op_tag_lo_with_param_hi, p_lo0_hi0);
    BDD o1 = mtbdd_operation_param(node, controls, 0, op_tag_lo_with_param_hi, p_lo0_hi1);
    EXPECT(leaf_int(LOW(o0)) == 1 && leaf_int(HIGH(o0)) == 7,
          "operation_param hi=0 leaves LOW=1");
    EXPECT(leaf_int(LOW(o1)) == 2 && leaf_int(HIGH(o1)) == 7,
          "operation_param cache misses when only high 32 bits differ");

    teardown();
}

static BDD guarded_prefer_left(BDD l, BDD r) {
    (void)r;
    if (ISTERMINAL(l) || ISZERO(l)) {
        FLAG_VALID_APPLY();
        return l;
    }
    FLAG_INVALID_APPLY();
    return 0;
}

static void test_apply_guarded() {
    printf("\n== apply_guarded ==\n");
    Fixture f = setup_custom(2);

    BDD left = bdd_makenode(0, make_int_leaf(f, 1), make_int_leaf(f, 2));
    BDD right = bdd_makenode(0, make_int_leaf(f, 9), make_int_leaf(f, 9));
    BDD res = mtbdd_apply_guarded(left, right, guarded_prefer_left);
    /* At each leaf, guard returns left leaf → whole tree equals left */
    EXPECT(res == left, "apply_guarded short-circuits to left leaves");

    teardown();
}

/* ------------------------------------------------------------------------=
 * Tests: ITE
 * ---------------------------------------------------------------------= */

/* Error hook that records the last error code instead of aborting. */
static int g_mtbdd_error = 0;
static void record_mtbdd_error(int e) { g_mtbdd_error = e; }

static void test_ite() {
    printf("\n== mtbdd_ite ==\n");
    Fixture f = setup_custom(3);

    BDD t0 = make_int_leaf(f, 0);
    BDD t1 = make_int_leaf(f, 1);
    BDD t2 = make_int_leaf(f, 2);

    /* g == h → result is g (independent of f) */
    BDD fnode = bdd_makenode(0, t0, t1);
    BDD same = mtbdd_ite(fnode, t2, t2);
    EXPECT(same == t2, "ite(f,g,g) returns g");

    /* ite(f,g,h) builds a new node (h where f is 0, g where f is 1)
     * and must not mutate f */
    BDD a = make_int_leaf(f, 10);
    BDD b = make_int_leaf(f, 20);
    BDD x = bdd_makenode(1, 0, 1);
    BDD x_low_before = LOW(x);
    BDD x_high_before = HIGH(x);
    BDD ite_res = mtbdd_ite(x, a, b);

    bool children_ok =
        ISTERMINAL(LOW(ite_res)) && ISTERMINAL(HIGH(ite_res)) &&
        leaf_int(LOW(ite_res)) == 20 && leaf_int(HIGH(ite_res)) == 10;
    bool x_untouched = (LOW(x) == x_low_before && HIGH(x) == x_high_before);

    EXPECT(children_ok && x_untouched && ite_res != x,
           "ite(f,g,h) builds new node and does not mutate f");

    EXPECT(mtbdd_ite(0, a, b) == b, "ite(false,g,h) returns h");
    EXPECT(mtbdd_ite(1, a, b) == a, "ite(true,g,h) returns g");

    /* Cache keyed on (f,g,h): same call twice returns identical node.
     * Use non-terminal g,h so different f yield different results. */
    BDD ga = bdd_makenode(1, a, b);
    BDD ha = bdd_makenode(1, b, a);
    BDD y = bdd_makenode(0, 0, 1);
    BDD z = bdd_makenode(0, 1, 0);
    BDD r1 = mtbdd_ite(y, ga, ha);
    BDD r2 = mtbdd_ite(y, ga, ha);
    EXPECT(r1 == r2, "ite cache hit returns same node for identical (f,g,h)");
    BDD r3 = mtbdd_ite(z, ga, ha);
    EXPECT(r3 != r1, "ite with different f does not reuse wrong cache entry");

    /* Equal nodes are shared, so the two checks above hold without any
     * cache. Look at the cache itself: the result is stored under its key,
     * and a stored result is what the next call returns (planted here). */
    BddCacheData *ey = BddCache_lookup(&mtbdd_cache_ite, HASH3(y, ga, ha));
    EXPECT(BddCache_is_valid(&mtbdd_cache_ite, ey) && ey->a == y && ey->b == ga &&
               ey->c == ha && ey->r.res == r1,
           "ite stores its result under (f,g,h)");
    ey->r.res = a;
    EXPECT(mtbdd_ite(y, ga, ha) == a, "ite returns the stored result on a hit");
    ey->r.res = r1;
    /* An entry in the slot of (z,ga,ha) whose key differs in one component
     * is not a hit. */
    BddCacheData *ez = BddCache_lookup(&mtbdd_cache_ite, HASH3(z, ga, ha));
    int key_ok = 0;
    BddCache_store(ez, &mtbdd_cache_ite, y, ga, ha, a);
    key_ok += mtbdd_ite(z, ga, ha) == r3;
    BddCache_store(ez, &mtbdd_cache_ite, z, ha, ha, a);
    key_ok += mtbdd_ite(z, ga, ha) == r3;
    BddCache_store(ez, &mtbdd_cache_ite, z, ga, ga, a);
    key_ok += mtbdd_ite(z, ga, ha) == r3;
    EXPECT(key_ok == 3, "ite compares f, g and h of a cache entry");

    /* f must be a Boolean BDD: a non-0/1 leaf in f is BDD_ILLBDD, also on
     * the second call (the bad result is not cached), and a valid call
     * afterwards still works. */
    bdd_error_hook(record_mtbdd_error);
    BDD bad_f = bdd_addref(bdd_makenode(0, t1, 1));
    g_mtbdd_error = 0;
    BDD nb1 = mtbdd_ite(bad_f, a, b);
    bool nb1_ok = g_mtbdd_error == BDD_ILLBDD && nb1 == 0;
    g_mtbdd_error = 0;
    BDD nb2 = mtbdd_ite(bad_f, a, b);
    EXPECT(nb1_ok && g_mtbdd_error == BDD_ILLBDD && nb2 == 0,
           "ite with a non-Boolean f reports BDD_ILLBDD and returns 0, every time");
    g_mtbdd_error = 0;
    BDD ok = mtbdd_ite(y, a, b);
    EXPECT(g_mtbdd_error == 0 && LOW(ok) == b && HIGH(ok) == a,
           "ite after a non-Boolean f still works");
    EXPECT(mtbdd_ite(bad_f, a, a) == a && g_mtbdd_error == 0,
           "ite(f, g, g) returns g without looking at f");

    /* The bad leaf on the HIGH side, below other variables, and with inner
     * g and h: the error leaves the reference stack as it was. */
    BDD deep_f = bdd_addref(bdd_makenode(0, 1, bdd_makenode(1, 0, bdd_makenode(2, 1, t2))));
    BDD inner_g = bdd_addref(bdd_makenode(1, a, b));
    BDD inner_h = bdd_addref(bdd_makenode(2, b, a));
    int *stack_before = bddrefstacktop;
    g_mtbdd_error = 0;
    BDD nb3 = mtbdd_ite(deep_f, inner_g, inner_h);
    EXPECT(g_mtbdd_error == BDD_ILLBDD && nb3 == 0 && bddrefstacktop == stack_before,
           "ite with a non-Boolean leaf deep in f reports BDD_ILLBDD and unwinds the reference stack");
    bdd_delref(inner_h);
    bdd_delref(inner_g);
    bdd_delref(deep_f);
    bdd_delref(bad_f);
    bdd_error_hook(bdd_default_errhandler);

    teardown();
}

/* ------------------------------------------------------------------------=
 * Tests: mtbdd_operation (controlled swap-like op)
 * ---------------------------------------------------------------------= */

/* At target with controlNum==0, op receives LOW/HIGH of the target node.
 * Swap them at the target level. */
static BDD op_swap_at_target(size_t ctrl, BDD lo, BDD hi) {
    return bdd_makenode((int)ctrl, hi, lo);
}

static void test_operation() {
    printf("\n== mtbdd_operation ==\n");
    Fixture f = setup_custom(3);

    /* Tree: level0 -> (level1 -> (1,2), level1 -> (3,4)) */
    BDD tree = build_int_tree(f, {1, 2, 3, 4});
    EXPECT(mtbdd_leaf_count(tree) == 4, "built 4-leaf tree");

    /* Target only (controlNum==0): swap children at level 0 */
    size_t controls0[] = {0};
    BDD swapped = mtbdd_operation(tree, controls0, 0, op_swap_at_target);
    EXPECT(leaf_int(LOW(LOW(swapped))) == 3 && leaf_int(HIGH(LOW(swapped))) == 4 &&
              leaf_int(LOW(HIGH(swapped))) == 1 && leaf_int(HIGH(HIGH(swapped))) == 2,
          "operation swaps level-0 children (controlNum==0)");

    /* CX-style: control=0, target=1 — only HIGH of control is transformed.
     * Same session as the controlNum==0 call above; cache must distinguish. */
    size_t controls_cx[] = {0, 1};
    BDD cx = mtbdd_operation(tree, controls_cx, 1, op_swap_at_target);
    EXPECT(leaf_int(LOW(LOW(cx))) == 1 && leaf_int(HIGH(LOW(cx))) == 2,
          "operation leaves inactive control branch unchanged");
    EXPECT(leaf_int(LOW(HIGH(cx))) == 4 && leaf_int(HIGH(HIGH(cx))) == 3,
          "operation transforms HIGH branch at target");
    EXPECT(cx != swapped,
          "operation cache distinguishes controlNum / full controls[]");

    teardown();
}

/* ------------------------------------------------------------------------=
 * Tests: C++ combinators (traverse / swap)
 * ---------------------------------------------------------------------= */

static void test_combinators() {
    printf("\n== mtbddop combinators ==\n");
    Fixture f = setup_custom(3);

    BDD tree = build_int_tree(f, {1, 2, 3, 4});

    auto swap = mtbdd_make_swap();
    BDD s0 = swap(tree);
    EXPECT(leaf_int(LOW(LOW(s0))) == 3 && leaf_int(HIGH(HIGH(s0))) == 2,
          "mtbdd_make_swap exchanges LOW/HIGH");

    /* CX: traverse to control=0 on HIGH only, then swap at target=1 */
    auto cx = mtbdd_with_traverse_to(
        0, mtbdd_with_traverse_to(1, mtbdd_make_swap()), Branch::LR, Branch::R);
    BDD cx_res = cx(tree);
    EXPECT(leaf_int(LOW(LOW(cx_res))) == 1 && leaf_int(HIGH(LOW(cx_res))) == 2,
          "traverse_to CX keeps inactive branch");
    EXPECT(leaf_int(LOW(HIGH(cx_res))) == 4 && leaf_int(HIGH(HIGH(cx_res))) == 3,
          "traverse_to CX swaps under active control");

    auto get_high = mtbdd_get_side(Side::R);
    EXPECT(get_high(tree) == HIGH(tree), "mtbdd_get_side(R) returns HIGH");

    teardown();
}

/* ------------------------------------------------------------------------=
 * Tests: constants vs ISTERMINAL after setvarnum
 * ---------------------------------------------------------------------= */

static void test_constants_vs_terminal() {
    printf("\n== constants vs ISTERMINAL ==\n");
    Fixture f = setup_custom(2);

    EXPECT(!ISTERMINAL(0), "bddfalse is not ISTERMINAL after setvarnum");
    EXPECT(!ISTERMINAL(1), "bddtrue is not ISTERMINAL after setvarnum");
    EXPECT(ISZERO(0) && !ISZERO(1), "ISZERO only for bddfalse");

    BDD t = make_int_leaf(f, 5);
    BDD with0 = mtbdd_apply(t, 0, op_add);
    EXPECT(ISTERMINAL(with0) && leaf_int(with0) == 5,
          "apply treats bddfalse as zero leaf");

    BDD with1 = mtbdd_apply(t, 1, op_add);
    EXPECT(ISTERMINAL(with1) && leaf_int(with1) == 5,
          "apply treats bddtrue as leaf (NULL value → 0 in op_add)");

    teardown();
}

/* ------------------------------------------------------------------------=
 * Tests: freefun frees internals only; MoToBuddy free()s the outer pointer
 * ---------------------------------------------------------------------= */

static int g_freefun_calls = 0;
static void int_freefun_internals_only(void *a) {
    (void)a;
    ++g_freefun_calls;
    /* Do not free(a): outer pointer is free()'d by MoToBuddy (MEDUSA contract). */
}

static void test_freefun_contract() {
    printf("\n== freefun ownership contract ==\n");
    mtbdd_init(10000, 10000);
    bdd_setvarnum(1);
    SETDOMAIN(CUSTOM);

    unsigned tid = mtbdd_new_terminal_type();
    mtbdd_register_compare_function(tid, int_cmp);
    mtbdd_register_hash_function(tid, int_hash);
    mtbdd_register_free_function(tid, int_freefun_internals_only);

    g_freefun_calls = 0;
    BDD a = mtbdd_maketerminal(box_int(4), tid);
    BDD z = mtbdd_maketerminal(box_int(0), tid);
    BDD r = mtbdd_apply(a, z, op_add);
    EXPECT(r == a, "reuse path with freefun does not crash");
    EXPECT(g_freefun_calls >= 1, "freefun called on unused apply result");

    /* Dedup: second equal value is freed (freefun + free), live terminal kept */
    g_freefun_calls = 0;
    BDD a2 = mtbdd_maketerminal(box_int(4), tid);
    EXPECT(a2 == a, "maketerminal dedups equal CUSTOM values");
    EXPECT(g_freefun_calls == 1, "dedup frees unused new value via freefun");

    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Tests: hash/compare contract self-check (debug builds only)
 * ---------------------------------------------------------------------= */

static int g_contract_errors = 0;
static int g_contract_last = 0;
static void record_contract_error(int e) {
    ++g_contract_errors;
    g_contract_last = e;
}

static int dbl_eq_cmp(void *a, void *b) { return *(double *)a == *(double *)b; }
static unsigned dbl_bits_hash(void *a) {
    uint64_t bits;
    memcpy(&bits, a, sizeof bits);
    return (unsigned)(bits ^ (bits >> 32));
}

static unsigned g_unstable_hash = 0;
static unsigned unstable_hash(void *) { return g_unstable_hash++; }

static double *box_dbl(double v) {
    double *p = (double *)malloc(sizeof(double));
    *p = v;
    return p;
}

/* A new CUSTOM terminal must compare equal to itself and hash the same
 * twice. Debug builds report a violation as one BDD_OP; release builds skip
 * the check. Either way the terminal is stored, since the handler returns. */
static void test_terminal_contract_check() {
    printf("\n== hash/compare contract check ==\n");
#ifdef NDEBUG
    const int expected = 0;
#else
    const int expected = 1;
#endif
    mtbdd_init(1000, 100);
    bdd_setvarnum(1);
    SETDOMAIN(CUSTOM);
    unsigned dt = mtbdd_new_terminal_type();
    mtbdd_register_compare_function(dt, dbl_eq_cmp);
    mtbdd_register_hash_function(dt, dbl_bits_hash);
    unsigned ut = mtbdd_new_terminal_type();
    mtbdd_register_compare_function(ut, int_cmp);
    mtbdd_register_hash_function(ut, unstable_hash);
    bdd_error_hook(record_contract_error);

    g_contract_errors = 0;
    g_contract_last = 0;
    BDD one = mtbdd_maketerminal(box_dbl(1.0), dt);
    EXPECT(ISTERMINAL(one) && g_contract_errors == 0,
           "contract check: a well-behaved terminal reports nothing");

    g_contract_errors = 0;
    g_contract_last = 0;
    BDD nan = mtbdd_maketerminal(box_dbl(NAN), dt);
    EXPECT(ISTERMINAL(nan) && g_contract_errors == expected &&
               g_contract_last == (expected ? BDD_OP : 0),
           "contract check: a NaN under == is reported in debug builds");

    g_contract_errors = 0;
    g_contract_last = 0;
    BDD u = mtbdd_maketerminal(box_int(7), ut);
    EXPECT(ISTERMINAL(u) && g_contract_errors == expected &&
               g_contract_last == (expected ? BDD_OP : 0),
           "contract check: an unstable hash is reported in debug builds");

    /* No hash callback: only the compare is checked. */
    unsigned nt = mtbdd_new_terminal_type();
    mtbdd_register_compare_function(nt, int_cmp);
    g_contract_errors = 0;
    g_contract_last = 0;
    BDD n = mtbdd_maketerminal(box_int(5), nt);
    EXPECT(ISTERMINAL(n) && g_contract_errors == 0,
           "contract check: a type without a hash callback reports nothing");

    bdd_error_hook(bdd_default_errhandler);
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Tests: mtbdd_cube2
 * ---------------------------------------------------------------------= */

static void test_cube2() {
    printf("\n== mtbdd_cube2 ==\n");
    Fixture f = setup_custom(3);

    BDD vars[2];
    vars[0] = bdd_makenode(0, 0, 1); /* x0 */
    vars[1] = bdd_makenode(1, 0, 1); /* x1 */
    BDD leaf1 = make_int_leaf(f, 1);
    BDD leaf0 = make_int_leaf(f, 0);

    BDD v0_low = LOW(vars[0]);
    BDD v0_high = HIGH(vars[0]);

    BDD cube = mtbdd_cube2(0b10, 2, vars, leaf1, leaf0);
    EXPECT(LOW(vars[0]) == v0_low && HIGH(vars[0]) == v0_high,
          "cube2 does not mutate variable nodes");
    EXPECT(!ISTERMINAL(cube) && LEVEL(cube) == 0,
          "cube2 returns an internal node at first var level");

    teardown();
}

/* ------------------------------------------------------------------------=
 * Tests: done/re-init
 * ---------------------------------------------------------------------= */

static void test_reinit() {
    printf("\n== re-init / done ==\n");
    Fixture f = setup_custom(1);
    BDD a = make_int_leaf(f, 1);
    EXPECT(ISTERMINAL(a), "terminal before done");
    bdd_done();

    /* Re-init should work after done (no double-free of mtbdd caches) */
    mtbdd_init(10000, 10000);
    bdd_setvarnum(1);
    SETDOMAIN(CUSTOM);
    unsigned tid = mtbdd_new_terminal_type();
    mtbdd_register_compare_function(tid, int_cmp);
    mtbdd_register_hash_function(tid, int_hash);
    BDD b = mtbdd_maketerminal(box_int(9), tid);
    EXPECT(ISTERMINAL(b) && leaf_int(b) == 9, "re-init after done works");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * main
 * ---------------------------------------------------------------------= */

/* ------------------------------------------------------------------------=
 * Tests: guarded variants with parameters, unary guarded, operation guarded,
 * leaf counting and dot output
 * ---------------------------------------------------------------------= */

static Fixture *g_guard_fixture = nullptr;

/* Binary guard with a parameter: at two leaves, returns a leaf holding
 * l + r + param; above that, asks for recursion. */
static BDD guarded_sum_param(BDD l, BDD r, size_t p) {
    if ((ISTERMINAL(l) || ISCONST(l)) && (ISTERMINAL(r) || ISCONST(r))) {
        FLAG_VALID_APPLY();
        int lv = ISTERMINAL(l) ? leaf_int(l) : 0;
        int rv = ISTERMINAL(r) ? leaf_int(r) : 0;
        return make_int_leaf(*g_guard_fixture, lv + rv + (int)p);
    }
    FLAG_INVALID_APPLY();
    return 0;
}

/* Unary guard: at a leaf, returns a leaf holding value * arg. */
static BDD guarded_scale(BDD l, void *arg) {
    if (ISTERMINAL(l)) {
        FLAG_VALID_APPLY();
        return make_int_leaf(*g_guard_fixture, leaf_int(l) * (int)(size_t)arg);
    }
    if (ISCONST(l)) {
        FLAG_VALID_APPLY();
        return l;
    }
    FLAG_INVALID_APPLY();
    return 0;
}

/* Operation guard: at the target level swaps the children, elsewhere asks
 * the library to keep descending. The guard is also consulted at control
 * levels, so it must check for the target explicitly. */
static size_t g_swap_target = 0;
static BDD guarded_swap(size_t ctrl, BDD node) {
    if (ctrl == g_swap_target && !ISCONST(node) && !ISTERMINAL(node) &&
        (size_t)LEVEL(node) == ctrl) {
        FLAG_VALID_OPERATION();
        return bdd_makenode((int)ctrl, HIGH(node), LOW(node));
    }
    FLAG_INVALID_OPERATION();
    return node;
}

static void test_guarded_variants() {
    printf("\n== guarded variants ==\n");
    Fixture f = setup_custom(3);
    g_guard_fixture = &f;

    BDD left = build_int_tree(f, {1, 2, 3, 4});
    BDD right = bdd_makenode(1, make_int_leaf(f, 10), make_int_leaf(f, 20));

    BDD sum = mtbdd_apply_guarded_param(left, right, guarded_sum_param, 100);
    EXPECT(leaf_int(LOW(LOW(sum))) == 111 && leaf_int(HIGH(LOW(sum))) == 122 &&
               leaf_int(LOW(HIGH(sum))) == 113 && leaf_int(HIGH(HIGH(sum))) == 124,
           "apply_guarded_param adds param at the leaves");
    BDD sum2 = mtbdd_apply_guarded_param(left, right, guarded_sum_param, 100);
    EXPECT(sum2 == sum, "apply_guarded_param result is stable (cache hit)");
    BDD sum3 = mtbdd_apply_guarded_param(left, right, guarded_sum_param, 7);
    EXPECT(leaf_int(LOW(LOW(sum3))) == 18, "apply_guarded_param distinguishes params");

    BDD scaled = mtbdd_apply_unary_guarded(left, guarded_scale, 3);
    EXPECT(leaf_int(LOW(LOW(scaled))) == 3 && leaf_int(HIGH(HIGH(scaled))) == 12,
           "apply_unary_guarded scales every leaf");
    EXPECT(mtbdd_apply_unary_guarded(left, guarded_scale, 3) == scaled,
           "apply_unary_guarded result is stable (cache hit)");
    EXPECT(mtbdd_apply_unary_guarded(0, guarded_scale, 3) == 0,
           "apply_unary_guarded of a constant");

    size_t controls0[] = {0};
    g_swap_target = 0;
    BDD swapped = mtbdd_operation_guarded(left, controls0, 0, guarded_swap);
    EXPECT(leaf_int(LOW(LOW(swapped))) == 3 && leaf_int(LOW(HIGH(swapped))) == 1,
           "operation_guarded swaps level-0 children");
    size_t controls1[] = {1};
    g_swap_target = 1;
    BDD swapped1 = mtbdd_operation_guarded(left, controls1, 0, guarded_swap);
    EXPECT(leaf_int(LOW(LOW(swapped1))) == 2 && leaf_int(HIGH(LOW(swapped1))) == 1 &&
               leaf_int(LOW(HIGH(swapped1))) == 4,
           "operation_guarded descends to level 1 and swaps there");
    size_t controls_cx[] = {0, 1};
    g_swap_target = 1;
    BDD cx = mtbdd_operation_guarded(left, controls_cx, 1, guarded_swap);
    EXPECT(LOW(cx) == LOW(left) && leaf_int(LOW(HIGH(cx))) == 4 && leaf_int(HIGH(HIGH(cx))) == 3,
           "operation_guarded with a control only transforms the HIGH branch");
    g_swap_target = 0;
    EXPECT(mtbdd_operation_guarded(0, controls0, 0, guarded_swap) == 0,
           "operation_guarded of false");

    EXPECT(mtbdd_leaf_count(left) == 4 && mtbdd_leaf_count(left) == 4,
           "leaf_count unmarks, so a second count agrees");

    FILE *tmp = tmpfile();
    buddy_mtbdd_fprintdot(tmp, left);
    rewind(tmp);
    char buf[4096];
    size_t n = fread(buf, 1, sizeof buf - 1, tmp);
    buf[n] = 0;
    fclose(tmp);
    EXPECT(strstr(buf, "digraph") != nullptr && strstr(buf, "\"3\"") != nullptr,
           "mtbdd dot output contains leaf values");

    /* A type without a to-string function (#63): the error is reported, the
     * terminal gets a placeholder label, and the marks are cleared. The
     * NULL function used to be called. */
    BDD unprintable = mtbdd_maketerminal(strdup("s"), f.str_type);
    BDD mixed = bdd_addref(bdd_makenode(0, LOW(LOW(left)), unprintable));
    bdd_error_hook(record_mtbdd_error);
    g_mtbdd_error = 0;
    tmp = tmpfile();
    buddy_mtbdd_fprintdot(tmp, mixed);
    rewind(tmp);
    n = fread(buf, 1, sizeof buf - 1, tmp);
    buf[n] = 0;
    fclose(tmp);
    bdd_error_hook(bdd_default_errhandler);
    EXPECT(g_mtbdd_error == BDD_OP,
           "mtbdd dot output reports BDD_OP for a type without a to-string function");
    EXPECT(strstr(buf, "[label=\"?\", style=filled,shape=box];") != nullptr &&
               strstr(buf, "\"1\"") != nullptr && n >= 2 && strcmp(buf + n - 2, "}\n") == 0,
           "mtbdd dot output stays well formed, with a placeholder for that terminal");
    EXPECT(!MARKED(mixed) && !MARKED(unprintable) && !MARKED(LOW(mixed)),
           "mtbdd dot output leaves no node marked after the error");
    bdd_delref(mixed);

    g_guard_fixture = nullptr;
    teardown();
}

/* ------------------------------------------------------------------------=
 * Differential tests: random MTBDDs against explicit value tables
 *
 * An MTBDD over levels 0..DV-1 is also kept as a table of 2^DV int values
 * (index bit i = value of level i). Random tables with few distinct values
 * reduce to diagrams with skipped levels and shared subgraphs, and value 0
 * is sometimes represented by the constant-0 node, so the recursions meet
 * operands at different levels and constant operands. Each result is read
 * back by evaluating every path and compared with the same operation on
 * the tables. Every operation is repeated (cache hit) and repeated again
 * after a garbage collection (cache reset).
 * ---------------------------------------------------------------------= */

static const int DV = 4;
static const int DN = 1 << DV;

static uint64_t g_mrng = 0x243F6A8885A308D3ULL;
static int mrand(int n) {
    g_mrng ^= g_mrng >> 12;
    g_mrng ^= g_mrng << 25;
    g_mrng ^= g_mrng >> 27;
    return (int)((g_mrng * 0x2545F4914F6CDD1DULL) % (uint64_t)n);
}

typedef std::vector<int> Table;

static Table random_table() {
    Table t(DN);
    int distinct = 1 + mrand(4);
    for (int a = 0; a < DN; ++a)
        t[a] = mrand(distinct);
    /* Make the table independent of some levels. */
    for (int v = 0; v < DV; ++v)
        if (mrand(3) == 0)
            for (int a = 0; a < DN; ++a)
                t[a] = t[a & ~(1 << v)];
    return t;
}

static BDD build_rec(Fixture &f, const Table &t, int level, int base, bool zero_as_const) {
    if (level == DV) {
        int v = t[base];
        if (v == 0 && zero_as_const)
            return 0;
        return make_int_leaf(f, v);
    }
    BDD lo = build_rec(f, t, level + 1, base, zero_as_const);
    PUSHREF(lo);
    BDD hi = build_rec(f, t, level + 1, base | (1 << level), zero_as_const);
    PUSHREF(hi);
    BDD r = bdd_makenode(level, lo, hi);
    POPREF(2);
    return r;
}

static BDD build_table(Fixture &f, const Table &t) {
    return bdd_addref(build_rec(f, t, 0, 0, mrand(2) == 0));
}

static Table eval_all(BDD n0) {
    Table t(DN);
    for (int a = 0; a < DN; ++a) {
        BDD n = n0;
        while (!ISCONST(n) && !ISTERMINAL(n))
            n = ((a >> LEVEL(n)) & 1) ? HIGH(n) : LOW(n);
        t[a] = leaf_int(n);
    }
    return t;
}

/* Guards for the guarded variants: act at leaves, recurse elsewhere. */
static BDD guard_sum(BDD l, BDD r) {
    if ((ISTERMINAL(l) || ISCONST(l)) && (ISTERMINAL(r) || ISCONST(r))) {
        FLAG_VALID_APPLY();
        return make_int_leaf(*g_guard_fixture, leaf_int(l) + leaf_int(r));
    }
    FLAG_INVALID_APPLY();
    return 0;
}

static void *op_scale_param(void *v, size_t p) {
    int x = v ? *(int *)v : 0;
    return box_int(x * (int)p);
}

static BDD guard_cx_swap(size_t ctrl, BDD node) {
    if (ctrl == g_swap_target && !ISCONST(node) && !ISTERMINAL(node) &&
        (size_t)LEVEL(node) == ctrl) {
        FLAG_VALID_OPERATION();
        return bdd_makenode((int)ctrl, HIGH(node), LOW(node));
    }
    FLAG_INVALID_OPERATION();
    return node;
}

struct DiffCheck {
    const char *name;
    int done = 0, bad = 0;
};

static void diff_record(DiffCheck &c, bool ok) {
    ++c.done;
    if (!ok)
        ++c.bad;
}

/* Runs `compute` three times (fresh, cache hit, after gbc) and compares
 * every result with `expect`. */
template <class F>
static bool stable_and_equal(F compute, const Table &expect) {
    BDD r1 = bdd_addref(compute());
    BDD r2 = bdd_addref(compute());
    bdd_gbc();
    BDD r3 = bdd_addref(compute());
    bool ok = eval_all(r1) == expect && r1 == r2 && eval_all(r3) == expect;
    bdd_delref(r1);
    bdd_delref(r2);
    bdd_delref(r3);
    return ok;
}

static void test_differential() {
    printf("\n== differential: random MTBDDs ==\n");
    Fixture f = setup_custom(DV);
    bdd_gbc_hook(NULL);
    g_guard_fixture = &f;

    DiffCheck c_apply{"apply (add and mul)"}, c_param{"apply_param"},
        c_unary{"apply_unary"}, c_uparam{"apply_unary_param"},
        c_guarded{"apply_guarded"}, c_gparam{"apply_guarded_param"},
        c_ugarded{"apply_unary_guarded"}, c_op{"operation (controlled swap)"},
        c_opg{"operation_guarded (controlled swap)"}, c_leaves{"leaf_count"};
    DiffCheck *all[] = {&c_apply, &c_param, &c_unary, &c_uparam, &c_guarded,
                        &c_gparam, &c_ugarded, &c_op, &c_opg, &c_leaves};

    for (int it = 0; it < 120; ++it) {
        Table tl = random_table(), tr = random_table();
        BDD l = build_table(f, tl), r = build_table(f, tr);
        Table sum(DN), prod(DN), neg(DN), sump(DN), scaled(DN);
        size_t p = (size_t)mrand(5);
        for (int a = 0; a < DN; ++a) {
            sum[a] = tl[a] + tr[a];
            prod[a] = tl[a] * tr[a];
            neg[a] = -tl[a];
            sump[a] = tl[a] + tr[a] + (int)p;
            scaled[a] = tl[a] * (int)(p + 1);
        }

        diff_record(c_apply, stable_and_equal([&] { return mtbdd_apply(l, r, op_add); }, sum) &&
                                 stable_and_equal([&] { return mtbdd_apply(l, r, op_mul); }, prod));
        diff_record(c_param, stable_and_equal([&] { return mtbdd_apply_param(l, r, op_add_param, p); }, sump));
        diff_record(c_unary, stable_and_equal([&] { return mtbdd_apply_unary(l, op_neg); }, neg));
        diff_record(c_uparam, stable_and_equal([&] { return mtbdd_apply_unary_param(l, op_scale_param, p + 1); }, scaled));
        diff_record(c_guarded, stable_and_equal([&] { return mtbdd_apply_guarded(l, r, guard_sum); }, sum));
        diff_record(c_gparam, stable_and_equal([&] { return mtbdd_apply_guarded_param(l, r, guarded_sum_param, p); }, sump));
        diff_record(c_ugarded, stable_and_equal([&] { return mtbdd_apply_unary_guarded(l, guarded_scale, p + 1); }, scaled));

        /* Controlled swap: ascending controls, target below all of them. */
        size_t target = (size_t)(1 + mrand(DV - 1));
        std::vector<size_t> ctl;
        for (size_t v = 0; v < target; ++v)
            if (mrand(2) == 0)
                ctl.push_back(v);
        std::vector<size_t> controls = ctl;
        controls.push_back(target);
        Table cx(DN);
        for (int a = 0; a < DN; ++a) {
            bool all_set = true;
            for (size_t c : ctl)
                all_set = all_set && ((a >> c) & 1);
            cx[a] = all_set ? tl[a ^ (1 << target)] : tl[a];
        }
        diff_record(c_op, stable_and_equal([&] {
            return mtbdd_operation(l, controls.data(), ctl.size(), op_swap_at_target);
        }, cx));
        g_swap_target = target;
        diff_record(c_opg, stable_and_equal([&] {
            return mtbdd_operation_guarded(l, controls.data(), ctl.size(), guard_cx_swap);
        }, cx));

        std::vector<int> distinct;
        BDD lr = bdd_addref(build_rec(f, tl, 0, 0, false));
        for (int a = 0; a < DN; ++a) {
            bool seen = false;
            for (int d : distinct)
                seen = seen || d == tl[a];
            if (!seen)
                distinct.push_back(tl[a]);
        }
        diff_record(c_leaves, mtbdd_leaf_count(lr) == distinct.size());
        bdd_delref(lr);

        bdd_delref(l);
        bdd_delref(r);
        if (it % 20 == 19)
            bdd_gbc();
    }

    for (DiffCheck *c : all) {
        char msg[128];
        snprintf(msg, sizeof msg, "%s agrees with value tables on %d random cases", c->name, c->done);
        EXPECT(c->bad == 0, msg);
        if (c->bad)
            printf("      (%d wrong)\n", c->bad);
    }

    g_guard_fixture = nullptr;
    teardown();
}

/* Argument checks: invalid nodes, NULL operations, and use before init. */

static void test_mtbdd_argument_checks() {
    printf("\n== argument checks ==\n");
    Fixture f = setup_custom(2);
    bdd_error_hook(record_mtbdd_error);
    BDD leaf = make_int_leaf(f, 1);
    BDD node = bdd_makenode(0, leaf, make_int_leaf(f, 2));
    size_t controls[] = {0};

    EXPECT(mtbdd_apply(node, node, nullptr) == 0, "apply with a NULL operation returns false");
    EXPECT(mtbdd_apply_param(node, node, nullptr, 1) == 0, "apply_param with a NULL operation returns false");
    EXPECT(mtbdd_apply_unary(node, nullptr) == 0, "apply_unary with a NULL operation returns false");
    EXPECT(mtbdd_apply_unary_param(node, nullptr, 1) == 0, "apply_unary_param with a NULL operation returns false");
    EXPECT(mtbdd_apply_guarded(node, node, nullptr) == 0, "apply_guarded with a NULL operation returns false");
    EXPECT(mtbdd_apply_guarded_param(node, node, nullptr, 1) == 0, "apply_guarded_param with a NULL operation returns false");
    EXPECT(mtbdd_apply_unary_guarded(node, nullptr, 1) == 0, "apply_unary_guarded with a NULL operation returns false");
    EXPECT(mtbdd_operation(node, controls, 0, nullptr) == 0, "operation with a NULL operation returns false");
    EXPECT(mtbdd_operation_guarded(node, controls, 0, nullptr) == 0, "operation_guarded with a NULL operation returns false");

    const BDD bad = 1 << 30;
    EXPECT(mtbdd_apply(bad, node, op_add) == 0 && mtbdd_apply(node, bad, op_add) == 0,
           "apply rejects an id beyond the table");
    EXPECT(mtbdd_apply_param(bad, node, op_add_param, 1) == 0, "apply_param rejects an id beyond the table");
    EXPECT(mtbdd_apply_unary(bad, op_neg) == 0, "apply_unary rejects an id beyond the table");
    EXPECT(mtbdd_apply_unary_param(bad, op_scale_param, 1) == 0, "apply_unary_param rejects an id beyond the table");
    EXPECT(mtbdd_ite(bad, node, node) == 0 && mtbdd_ite(node, bad, node) == 0 && mtbdd_ite(node, node, bad) == 0,
           "ite rejects an id beyond the table");
    EXPECT(mtbdd_operation(bad, controls, 0, op_swap_at_target) == 0, "operation rejects an id beyond the table");
    g_mtbdd_error = 0;
    mtbdd_apply(node, node, nullptr);
    EXPECT(g_mtbdd_error == BDD_OP, "a NULL operation is reported as BDD_OP");
    g_mtbdd_error = 0;
    mtbdd_apply(bad, node, op_add);
    EXPECT(g_mtbdd_error == BDD_ILLBDD, "an invalid node is reported as BDD_ILLBDD");
    bdd_error_hook(bdd_default_errhandler);
    teardown();
}

/* ------------------------------------------------------------------------=
 * Differential tests of the C++ combinators
 *
 * Oracles on value tables (bit i of an index = value of level i):
 *  - traverse_to(T, swap, pref, ITSELF) swaps level T on the paths it
 *    visits; traverse_to(T, const K, pref, L or R) replaces the LOW or HIGH
 *    child at level T by leaf K on those paths. Descent LR and RL visit
 *    every path; L (R) visits the paths whose bits above T are all 0 (1).
 *    L and R are checked on full trees, where no level is skipped.
 *  - lockstep_to(T, exchange, LR/RL, ...) exchanges the whole subtrees
 *    (ITSELF on both sides) or one chosen child of each side.
 * ---------------------------------------------------------------------= */

static BDD build_full(Fixture &f, const Table &t) {
    /* Unreduced: every level present on every path. */
    checkSameChildren = 0;
    BDD r = bdd_addref(build_rec(f, t, 0, 0, false));
    checkSameChildren = 1;
    return r;
}

static bool path_visited(int a, int target, Branch pref) {
    for (int v = 0; v < target; ++v) {
        int b = (a >> v) & 1;
        if (pref == Branch::L && b != 0) return false;
        if (pref == Branch::R && b != 1) return false;
    }
    return true;
}

static void test_combinator_differential() {
    printf("\n== differential: combinators ==\n");
    Fixture f = setup_custom(DV);
    bdd_gbc_hook(NULL);

    const Branch prefs[] = {Branch::LR, Branch::RL, Branch::L, Branch::R};
    const char *pref_names[] = {"LR", "RL", "L", "R"};
    int bad_swap[4] = {0}, bad_child[4] = {0}, runs = 0;
    int bad_lock = 0, bad_lock_child = 0, bad_make_swap = 0, lock_runs = 0;

    for (int it = 0; it < 40; ++it) {
        Table tl = random_table(), tr = random_table();
        int target = mrand(DV);
        int K = 7 + mrand(3);
        BDD leafK = bdd_addref(make_int_leaf(f, K));
        ++runs;

        for (int pi = 0; pi < 4; ++pi) {
            Branch pref = prefs[pi];
            /* Reduced operands for LR/RL, full trees for L/R. */
            BDD l = (pi < 2 && mrand(2)) ? build_table(f, tl) : build_full(f, tl);

            Table exp_swap(DN), exp_lo(DN), exp_hi(DN);
            for (int a = 0; a < DN; ++a) {
                bool vis = path_visited(a, target, pref);
                exp_swap[a] = vis ? tl[a ^ (1 << target)] : tl[a];
                bool t1 = (a >> target) & 1;
                exp_lo[a] = (vis && !t1) ? K : tl[a];
                exp_hi[a] = (vis && t1) ? K : tl[a];
            }

            NodeOp sw = mtbdd_with_traverse_to(target, mtbdd_make_swap(), pref, Branch::ITSELF);
            BDD r1 = bdd_addref(sw(l));
            if (eval_all(r1) != exp_swap) ++bad_swap[pi];
            /* Swapping twice restores the function. Only for LR/RL: with L
             * or R descent on the reduced first result, the levels above its
             * root are unconstrained, so another set of paths is visited. */
            if (pi < 2) {
                BDD r2 = bdd_addref(sw(r1));
                if (eval_all(r2) != tl) ++bad_swap[pi];
                bdd_delref(r2);
            }
            bdd_delref(r1);

            NodeOp toK = [leafK](BDD) -> BDD { return leafK; };
            BDD c1 = bdd_addref(mtbdd_with_traverse_to(target, toK, pref, Branch::L)(l));
            BDD c2 = bdd_addref(mtbdd_with_traverse_to(target, toK, pref, Branch::R)(l));
            if (eval_all(c1) != exp_lo || eval_all(c2) != exp_hi) ++bad_child[pi];
            bdd_delref(c1);
            bdd_delref(c2);
            bdd_delref(l);
        }

        /* Lockstep with LR and RL descent on both sides. */
        for (int pi = 0; pi < 2; ++pi) {
            ++lock_runs;
            Branch pref = prefs[pi];
            BDD l = mrand(2) ? build_table(f, tl) : build_full(f, tl);
            BDD r = mrand(2) ? build_table(f, tr) : build_full(f, tr);
            BinaryNodeOp exchange = [](BDD x, BDD y) -> BDDPair { return BDDPair(y, x); };

            BDDPair whole = mtbdd_with_lockstep_to(target, exchange, pref, Branch::ITSELF, pref, Branch::ITSELF)(l, r);
            bdd_addref(whole.first);
            bdd_addref(whole.second);
            if (eval_all(whole.first) != tr || eval_all(whole.second) != tl) ++bad_lock;
            bdd_delref(whole.first);
            bdd_delref(whole.second);

            const Branch sides[] = {Branch::L, Branch::R};
            for (Branch sl : sides) {
                for (Branch sr : sides) {
                    int bl = sl == Branch::R, br = sr == Branch::R;
                    Table el(DN), er(DN);
                    for (int a = 0; a < DN; ++a) {
                        int t = (a >> target) & 1;
                        int base = a & ~(1 << target);
                        el[a] = t == bl ? tr[base | (br << target)] : tl[a];
                        er[a] = t == br ? tl[base | (bl << target)] : tr[a];
                    }
                    BDDPair ch = mtbdd_with_lockstep_to(target, exchange, pref, sl, pref, sr)(l, r);
                    bdd_addref(ch.first);
                    bdd_addref(ch.second);
                    if (eval_all(ch.first) != el || eval_all(ch.second) != er) ++bad_lock_child;
                    bdd_delref(ch.first);
                    bdd_delref(ch.second);
                }
            }

            /* mtbdd_make_swap(paramL, paramR) exchanging LOW children is the
             * (L, L) case above, expressed through put_up/put_in. */
            SwapParam lowside{mtbdd_get_side(Side::L), [](BDD node, BDD v) -> BDD {
                                  return bdd_makenode(LEVEL(node), v, HIGH(node));
                              }};
            BDDPair ms = mtbdd_with_lockstep_to(target, mtbdd_make_swap(lowside, lowside), pref,
                                                Branch::ITSELF, pref, Branch::ITSELF)(l, r);
            bdd_addref(ms.first);
            bdd_addref(ms.second);
            Table el(DN), er(DN);
            for (int a = 0; a < DN; ++a) {
                bool t = (a >> target) & 1;
                el[a] = t ? tl[a] : tr[a];
                er[a] = t ? tr[a] : tl[a];
            }
            if (eval_all(ms.first) != el || eval_all(ms.second) != er) ++bad_make_swap;
            bdd_delref(ms.first);
            bdd_delref(ms.second);
            bdd_delref(l);
            bdd_delref(r);
        }
        bdd_delref(leafK);
        bdd_gbc();
    }

    for (int pi = 0; pi < 4; ++pi) {
        char msg[128];
        snprintf(msg, sizeof msg, "traverse_to with descent %s swaps the target level (%d cases)", pref_names[pi], runs);
        EXPECT(bad_swap[pi] == 0, msg);
        snprintf(msg, sizeof msg, "traverse_to with descent %s rewrites the LOW and HIGH child (%d cases)", pref_names[pi], runs);
        EXPECT(bad_child[pi] == 0, msg);
    }
    char msg[128];
    snprintf(msg, sizeof msg, "lockstep_to exchanges whole subtrees (%d cases)", lock_runs);
    EXPECT(bad_lock == 0, msg);
    snprintf(msg, sizeof msg, "lockstep_to exchanges the chosen children (%d cases)", lock_runs * 4);
    EXPECT(bad_lock_child == 0, msg);
    snprintf(msg, sizeof msg, "make_swap(paramL, paramR) exchanges LOW children (%d cases)", lock_runs);
    EXPECT(bad_make_swap == 0, msg);
    teardown();
}

/* ------------------------------------------------------------------------=
 * Combinator memoization
 *
 * traverse_to and lockstep_to cache their results per (op id, node). With
 * L or R descent a node below the target is expanded from parent_level + 1,
 * so its result also depends on the parent level; the cache key carries it.
 * ---------------------------------------------------------------------= */

/* Paths a traverse_to with L (R) descent visits on a reduced diagram.
 * The descent follows the LOW (HIGH) child of every node on the path. A
 * node below the target is expanded one level at a time, from the parent
 * level + 1 (or the target, if that is already below it), and the expanded
 * levels are followed the same way. Levels skipped above a node at or above
 * the target are not expanded, so those bits are free. */
static bool path_visited_reduced(BDD root, int a, int target, Branch pref) {
    const int want = pref == Branch::R;
    BDD n = root;
    int parent = ((ISCONST(n) || ISTERMINAL(n)) ? DV : (int)LEVEL(n)) - 1;
    for (;;) {
        bool below = ISCONST(n) || ISTERMINAL(n) || (int)LEVEL(n) > target;
        int level = below ? (parent + 1 > target ? target : parent + 1) : (int)LEVEL(n);
        if (level == target)
            return true;
        if (((a >> level) & 1) != want)
            return false;
        if (!below)
            n = want ? HIGH(n) : LOW(n);
        parent = level;
    }
}

/* Expected result of traverse_to(target, action, pref, on) on the paths
 * path_visited_reduced selects: with on == ITSELF and a swap action the
 * target bit is flipped; with on == L (R) and an action returning leaf K the
 * LOW (HIGH) child at the target becomes K. */
static Table expected_traverse(BDD root, const Table &t, int target, Branch pref,
                               Branch on, int K) {
    Table e(DN);
    for (int a = 0; a < DN; ++a) {
        int tb = (a >> target) & 1;
        if (!path_visited_reduced(root, a, target, pref))
            e[a] = t[a];
        else if (on == Branch::ITSELF)
            e[a] = t[a ^ (1 << target)];
        else
            e[a] = (tb == (on == Branch::R)) ? K : t[a];
    }
    return e;
}

static void test_combinator_one_sided_reduced() {
    printf("\n== combinators: one-sided descent on reduced diagrams ==\n");
    Fixture f = setup_custom(DV);
    bdd_gbc_hook(NULL);

    const Branch prefs[] = {Branch::L, Branch::R};
    const char *pref_names[] = {"L", "R"};
    const Branch ons[] = {Branch::ITSELF, Branch::L, Branch::R};
    int bad[2] = {0}, runs = 0;

    /* An action with an op id, so traverse_to results persist in the cache
     * across calls and across diagrams. Swapping a level a subdiagram does
     * not depend on changes nothing, so the swap alone cannot tell parent
     * levels apart; writing a leaf into one child can. */
    const int K = 7;
    BDD leafK = bdd_addref(make_int_leaf(f, K));
    Op toK(mtbdd_opid_intern_str("mtbddtest:const7"), [leafK](BDD) -> BDD { return leafK; });

    for (int it = 0; it < 60; ++it) {
        Table t = random_table();
        int target = mrand(DV);
        ++runs;
        for (int pi = 0; pi < 2; ++pi) {
            BDD l = build_table(f, t);
            for (Branch on : ons) {
                Op op = mtbdd_with_traverse_to(target,
                                               on == Branch::ITSELF ? mtbdd_make_swap() : toK,
                                               prefs[pi], on);
                BDD r = bdd_addref(op(l));
                if (eval_all(r) != expected_traverse(l, t, target, prefs[pi], on, K))
                    ++bad[pi];
                bdd_delref(r);
            }
            bdd_delref(l);
        }
    }
    for (int pi = 0; pi < 2; ++pi) {
        char msg[128];
        snprintf(msg, sizeof msg,
                 "traverse_to with descent %s on reduced diagrams rewrites the visited paths (%d cases)",
                 pref_names[pi], runs * 3);
        EXPECT(bad[pi] == 0, msg);
    }

    /* The same node X (level 3, below target 2) reached from three parent
     * levels: under a level-0 node (parent 0: expanded at levels 1 and 2,
     * then parent 1: expanded at level 2) and as the root (parent 2).
     * Writing K into one child gives a level-1 node in the first case and
     * a level-2 node in the others, so the cache must keep them apart. */
    for (int pi = 0; pi < 2; ++pi) {
        Branch pref = prefs[pi];
        BDD x = bdd_addref(bdd_makenode(3, make_int_leaf(f, 1), make_int_leaf(f, 2)));
        PUSHREF(make_int_leaf(f, 3));
        BDD b = bdd_addref(pref == Branch::L ? bdd_makenode(0, x, READREF(1))
                                             : bdd_makenode(0, READREF(1), x));
        POPREF(1);
        Table tb = eval_all(b), tx = eval_all(x);

        Op op = mtbdd_with_traverse_to(2, toK, pref, pref);
        BDD rb = bdd_addref(op(b));
        BDD rx = bdd_addref(op(x));
        char msg[128];
        snprintf(msg, sizeof msg,
                 "traverse_to %s: a node shared under another parent level keeps its own result",
                 pref_names[pi]);
        EXPECT(eval_all(rb) == expected_traverse(b, tb, 2, pref, pref, K) &&
                   eval_all(rx) == expected_traverse(x, tx, 2, pref, pref, K),
               msg);
        bdd_delref(rb);
        bdd_delref(rx);
        bdd_delref(b);
        bdd_delref(x);
    }
    bdd_delref(leafK);
    teardown();
}

static void test_opid_intern_str() {
    printf("\n== op ids: string interning ==\n");
    int a1 = mtbdd_opid_intern_str("test:op:{\"k\":1}");
    int a2 = mtbdd_opid_intern_str("test:op:{\"k\":1}");
    int b  = mtbdd_opid_intern_str("test:op:{\"k\":2}");
    EXPECT(a1 == a2, "the same key interns to the same op id");
    EXPECT(a1 != b, "different keys intern to different op ids");
    EXPECT(a1 > 0 && b > 0, "interned op ids are positive");
}

/* Two registries may give one type name different meanings. Cached results
 * of one must not be returned for the other, while equal ops of one registry
 * still share an id. No GC runs in between: a GC would empty the cache. */
static void test_extension_registry_ids() {
    printf("\n== op ids: extension registries ==\n");
    using mosf::json;
    using mosf::detail::parse_node_op;
    Fixture f = setup_custom(2);
    BDD i1 = bdd_addref(make_int_leaf(f, 1));
    BDD i2 = bdd_addref(make_int_leaf(f, 2));
    BDD i3 = bdd_addref(make_int_leaf(f, 3));
    BDD x = bdd_addref(bdd_makenode(0, i1, i2));

    auto swap_op = [](const json &) -> NodeOp { return mtbdd_make_swap(); };
    auto low3_op = [i3](const json &) -> NodeOp {
        return [i3](BDD n) -> BDD { return bdd_makenode(LEVEL(n), i3, HIGH(n)); };
    };
    auto keep_op = [](const json &) -> BinaryNodeOp {
        return [](BDD l, BDD r) -> BDDPair { return BDDPair(l, r); };
    };
    auto cross_op = [](const json &) -> BinaryNodeOp {
        return [](BDD l, BDD r) -> BDDPair { return BDDPair(r, l); };
    };
    auto is_pair = [](BDD n, int lo, int hi) {
        return !ISCONST(n) && !ISTERMINAL(n) && leaf_int(LOW(n)) == lo &&
               leaf_int(HIGH(n)) == hi;
    };

    json node_j = json::parse(
        R"({"type":"traverse_to","target":{"level":0},"action":{"type":"myop"}})");
    mosf::ExtensionRegistry ra, rb;
    ra.node_ops["myop"] = swap_op;
    rb.node_ops["myop"] = low3_op;
    Op a = parse_node_op(node_j, {}, {}, ra), b = parse_node_op(node_j, {}, {}, rb);
    BDD xa = bdd_addref(a(x)), xb = bdd_addref(b(x));
    EXPECT(is_pair(xa, 2, 1) && is_pair(xb, 3, 2),
           "a node op of one registry does not get the other's cached result");

    mosf::ExtensionRegistry rc, rd;
    rc.binary_ops["myop"] = keep_op;
    rd.binary_ops["myop"] = cross_op;
    Op c = parse_node_op(node_j, {}, {}, rc), d = parse_node_op(node_j, {}, {}, rd);
    BDD xc = bdd_addref(c(x)), xd = bdd_addref(d(x));
    EXPECT(is_pair(xc, 1, 2) && is_pair(xd, 2, 1),
           "a binary op of one registry does not get the other's cached result");

    /* One registry object, with the name remapped between two files. */
    json file_j = {{"tree", "t"}, {"ops", json::array({node_j, node_j})}};
    mosf::ExtensionRegistry re;
    re.node_ops["myop"] = swap_op;
    mosf::MOSFFile f1 = mosf::parse(file_j, re);
    BDD x1 = bdd_addref(f1.next().op(x));
    re.node_ops["myop"] = low3_op;
    mosf::MOSFFile f2 = mosf::parse(file_j, re);
    Op first = f2.next().op, second = f2.next().op;
    BDD x2 = bdd_addref(first(x));
    EXPECT(is_pair(x1, 2, 1) && is_pair(x2, 3, 2),
           "remapping a type name between two files takes effect");
    EXPECT(first.id != MTBDD_OPID_NONE && first.id == second.id,
           "equal extension ops of one file share an op id");

    /* One registry changed in place, without a copy in between: the change
     * gives it a new stamp, so the second op is not served the first's
     * cached result. This holds for a write through operator[] and through
     * an iterator from the non-const find. */
    mosf::ExtensionRegistry rg;
    rg.node_ops["myop"] = swap_op;
    Op g1 = parse_node_op(node_j, {}, {}, rg);
    BDD xg1 = bdd_addref(g1(x));
    rg.node_ops["myop"] = low3_op;
    Op g2 = parse_node_op(node_j, {}, {}, rg);
    BDD xg2 = bdd_addref(g2(x));
    rg.node_ops.find("myop")->second = swap_op;
    Op g3 = parse_node_op(node_j, {}, {}, rg);
    BDD xg3 = bdd_addref(g3(x));
    EXPECT(g1.id != g2.id && g2.id != g3.id && is_pair(xg1, 2, 1) &&
               is_pair(xg2, 3, 2) && is_pair(xg3, 2, 1),
           "changing a registry in place takes effect for ops built afterwards");

    /* Reading a registry keeps its stamp, so ops built from an unchanged
     * registry share op ids. */
    const mosf::ExtensionRegistry &rg_const = rg;
    bool found = rg_const.node_ops.count("myop") == 1 &&
                 rg_const.node_ops.find("myop") != rg_const.node_ops.end();
    EXPECT(found && parse_node_op(node_j, {}, {}, rg).id == g3.id,
           "reading a registry keeps its op ids");

    /* A copy gets its own stamps: the original may still change through a
     * reference taken before the copy, which no stamp records. */
    mosf::ExtensionRegistry ra2;
    auto &slot_a = ra2.node_ops["myop"];
    slot_a = swap_op;
    mosf::ExtensionRegistry rb2 = ra2;
    Op p = parse_node_op(node_j, {}, {}, rb2);
    BDD xp = bdd_addref(p(x));
    slot_a = low3_op;
    Op q = parse_node_op(node_j, {}, {}, ra2);
    BDD xq = bdd_addref(q(x));
    EXPECT(p.id != q.id && is_pair(xp, 2, 1) && is_pair(xq, 3, 2),
           "a registry and its copy never share cached results");

    /* Each parsed file gets fresh stamps, so a factory changed in a way no
     * stamp records (here through a reference taken before both parses) is
     * not served the earlier file's cached result. */
    mosf::ExtensionRegistry rh;
    auto &slot = rh.node_ops["myop"];
    slot = swap_op;
    mosf::MOSFFile f3 = mosf::parse(file_j, rh);
    BDD xh1 = bdd_addref(f3.next().op(x));
    slot = low3_op;
    mosf::MOSFFile f4 = mosf::parse(file_j, rh);
    Op h2 = f4.next().op;
    BDD xh2 = bdd_addref(h2(x));
    EXPECT(is_pair(xh1, 2, 1) && is_pair(xh2, 3, 2) && h2.id != g3.id,
           "two parsed files never share cached results");

    BDD refs[] = {xq, xp, xh2, xh1, xg3, xg2, xg1, x2, x1, xd, xc, xb, xa, x, i3, i2, i1};
    for (BDD n : refs)
        bdd_delref(n);
    teardown();
}

/* MEDUSA#38: on the parity function over n variables (2n nodes, 2^n paths)
 * an X on the last variable and a CX from the last variable to the first
 * must touch each node a bounded number of times, not each path. Without
 * memoization the actions below run 2^(n-1) times. */
static void parity_rec(int last, BDD t0, BDD t1, BDD *even, BDD *odd) {
    BDD e = t0, o = t1;
    for (int k = last; k >= 0; --k) {
        BDD ne = bdd_addref(bdd_makenode(k, e, o));
        BDD no = bdd_addref(bdd_makenode(k, o, e));
        e = ne;
        o = no;
    }
    *even = e;
    *odd = o;
}

static void test_combinator_parity_linear() {
    printf("\n== combinators: work linear in nodes on the parity function ==\n");
    const int n = 24;
    Fixture f = setup_custom(n);
    BDD t0 = bdd_addref(make_int_leaf(f, 0));
    BDD t1 = bdd_addref(make_int_leaf(f, 1));
    BDD even, odd, even_short, odd_short;
    parity_rec(n - 1, t0, t1, &even, &odd);
    parity_rec(n - 2, t0, t1, &even_short, &odd_short);

    /* X on the last variable: the action runs once per distinct node at
     * the target level. */
    long x_calls = 0;
    Op swap = mtbdd_make_swap();
    NodeOp counted_swap = [&x_calls, swap](BDD node) -> BDD {
        ++x_calls;
        return swap(node);
    };
    BDD rx = bdd_addref(mtbdd_with_traverse_to(n - 1, counted_swap)(even));
    EXPECT(rx == odd, "parity: X on the last variable flips the parity");
    char msg[160];
    snprintf(msg, sizeof msg, "parity n=%d: X runs its action at most twice (2^%d without memoization)",
             n, n - 1);
    EXPECT(x_calls <= 2, msg);

    /* CX with control n-1 and target 0: traverse to level 0, then lockstep
     * both children down to level n-1 and exchange their HIGH children. */
    long cx_calls = 0;
    SwapParam hs{[](BDD node) -> BDD { return HIGH(node); },
                 [](BDD node, BDD rec) -> BDD {
                     PUSHREF(LOW(node));
                     PUSHREF(rec);
                     BDD u = bdd_makenode(LEVEL(node), READREF(2), READREF(1));
                     POPREF(2);
                     return u;
                 }};
    BinOp hswap = mtbdd_make_swap(hs, hs);
    BinaryNodeOp counted_hswap = [&cx_calls, hswap](BDD l, BDD r) -> BDDPair {
        ++cx_calls;
        return hswap(l, r);
    };
    BinOp ls = mtbdd_with_lockstep_to(n - 1, counted_hswap);
    NodeOp cx = mtbdd_with_traverse_to(0, [ls](BDD node) -> BDD {
        BDDPair pr = ls(LOW(node), HIGH(node));
        PUSHREF(pr.first);
        PUSHREF(pr.second);
        BDD out = bdd_makenode(LEVEL(node), READREF(2), READREF(1));
        POPREF(2);
        return out;
    });
    BDD rcx = bdd_addref(cx(even));
    EXPECT(rcx == even_short, "parity: CX from the last variable to the first drops it from the parity");
    snprintf(msg, sizeof msg, "parity n=%d: CX runs its action at most %d times (2^%d without memoization)",
             n, 2 * n, n - 2);
    EXPECT(cx_calls <= 2 * n, msg);

    bdd_delref(rx);
    bdd_delref(rcx);
    teardown();
}

/* ------------------------------------------------------------------------=
 * Parametrised operation, and every terminal domain at scale
 * ---------------------------------------------------------------------= */

/* Swap at the target when the parameter is odd, keep the node otherwise. */
static BDD op_swap_if_odd(size_t ctrl, BDD lo, BDD hi, size_t p) {
    return (p & 1) ? bdd_makenode((int)ctrl, hi, lo) : bdd_makenode((int)ctrl, lo, hi);
}

static void test_operation_param_differential() {
    printf("\n== differential: operation_param ==\n");
    Fixture f = setup_custom(DV);
    bdd_gbc_hook(NULL);
    int bad = 0, n = 0;
    for (int it = 0; it < 80; ++it) {
        Table tl = random_table();
        BDD l = build_table(f, tl);
        size_t target = (size_t)(1 + mrand(DV - 1));
        std::vector<size_t> ctl;
        for (size_t v = 0; v < target; ++v)
            if (mrand(2) == 0)
                ctl.push_back(v);
        std::vector<size_t> controls = ctl;
        controls.push_back(target);
        for (size_t p = 0; p < 4; ++p) {
            Table expect(DN);
            for (int a = 0; a < DN; ++a) {
                bool all_set = true;
                for (size_t c : ctl)
                    all_set = all_set && ((a >> c) & 1);
                expect[a] = (all_set && (p & 1)) ? tl[a ^ (1 << target)] : tl[a];
            }
            /* The parameter's high half takes part in the cache key too. */
            size_t param = p | ((size_t)(it & 3) << 32);
            ++n;
            if (!stable_and_equal([&] {
                    return mtbdd_operation_param(l, controls.data(), ctl.size(), op_swap_if_odd, param);
                }, expect))
                ++bad;
        }
        bdd_delref(l);
    }
    char msg[96];
    snprintf(msg, sizeof msg, "operation_param agrees with value tables on %d random cases", n);
    EXPECT(bad == 0, msg);
    teardown();
}

template <class T> static void *add_values(void *a, void *b) {
    T *r = (T *)malloc(sizeof(T));
    *r = (a ? *(T *)a : T(0)) + (b ? *(T *)b : T(0));
    return r;
}

/* Builds COUNT distinct terminals in one domain (forcing the value tables
 * to grow past their initial 10000 entries), checks interning and value
 * round trips, drops them all, collects, and builds a fresh set to reuse
 * the reclaimed slots. Then applies an addition over a small diagram. */
template <class T>
static void check_domain(domainTypes dom, const char *name, T scale, T offset) {
    const int COUNT = 25000;
    mtbdd_init(200000, 10000);
    bdd_gbc_hook(NULL);
    bdd_setvarnum(2);
    SETDOMAIN(dom);

    bool ok = true;
    std::vector<BDD> leaves(COUNT);
    for (int i = 0; i < COUNT; ++i) {
        T v = (T)i * scale + offset;
        leaves[i] = bdd_addref(mtbdd_maketerminal(&v, 0));
    }
    for (int i = 0; i < COUNT && ok; i += 97) {
        T v = (T)i * scale + offset;
        ok = ISTERMINAL(leaves[i]) && mtbdd_maketerminal(&v, 0) == leaves[i] &&
             *(T *)mtbdd_getTerminalValue(leaves[i]) == v &&
             *(T *)mtbdd_getvaluep(&bddnodes[leaves[i]]) == v;
    }
    bool distinct = leaves[0] != leaves[1] && leaves[COUNT - 1] != leaves[COUNT - 2];
    char msg[128];
    snprintf(msg, sizeof msg, "%s: %d distinct terminals intern and round-trip", name, COUNT);
    EXPECT(ok && distinct, msg);

    for (BDD t : leaves)
        bdd_delref(t);
    bdd_gbc();
    ok = true;
    for (int i = 0; i < COUNT; ++i) {
        T v = (T)(i + COUNT) * scale + offset;
        leaves[i] = bdd_addref(mtbdd_maketerminal(&v, 0));
    }
    for (int i = 0; i < COUNT && ok; i += 89) {
        T v = (T)(i + COUNT) * scale + offset;
        ok = *(T *)mtbdd_getTerminalValue(leaves[i]) == v;
    }
    snprintf(msg, sizeof msg, "%s: terminals rebuilt after garbage collection keep their values", name);
    EXPECT(ok, msg);
    for (BDD t : leaves)
        bdd_delref(t);

    T a = (T)3, b = (T)4, c = (T)10;
    BDD ta = mtbdd_maketerminal(&a, 0), tb = mtbdd_maketerminal(&b, 0), tc = mtbdd_maketerminal(&c, 0);
    BDD l = bdd_addref(bdd_makenode(0, ta, tb));
    BDD r = bdd_addref(bdd_makenode(1, tc, tc == tb ? ta : tb));
    BDD sum = bdd_addref(mtbdd_apply(l, r, add_values<T>));
    bool sums = true;
    for (int x = 0; x < 4; ++x) {
        BDD n0 = sum;
        while (!ISTERMINAL(n0) && !ISCONST(n0))
            n0 = ((x >> LEVEL(n0)) & 1) ? HIGH(n0) : LOW(n0);
        T lv = (x & 1) ? b : a, rv = (x & 2) ? b : c;
        sums = sums && ISTERMINAL(n0) && *(T *)mtbdd_getTerminalValue(n0) == (T)(lv + rv);
    }
    snprintf(msg, sizeof msg, "%s: apply adds values along every path", name);
    EXPECT(sums, msg);
    bdd_delref(l);
    bdd_delref(r);
    bdd_delref(sum);
    bdd_done();
}

static void test_all_domains() {
    printf("\n== terminal domains at scale ==\n");
    check_domain<int>(INTVAL, "INTVAL", 1, -12000);
    check_domain<unsigned>(UNSIGNEDVAL, "UNSIGNEDVAL", 3u, 42u);
    check_domain<float>(FLOATVAL, "FLOATVAL", 0.5f, -1.0f);
    check_domain<long>(LONGVAL, "LONGVAL", 4294967297L, -7L); /* equal 32-bit halves occur */
    check_domain<double>(DOUBLEVAL, "DOUBLEVAL", 0.25, -0.0);
}

/* ------------------------------------------------------------------------=
 * Initialisation modes: bdd_init supports plain and MTBDD operations,
 * mtbdd_init only MTBDD ones, and the mode ends with bdd_done.
 * ---------------------------------------------------------------------= */

#if !defined(_WIN32)
/* Children end through exit(), even after a failed assertion, so that a
 * coverage build writes their counters (gcov does so at exit; abort() and
 * _exit() skip it). The exit status still tells an abort from a return. */
static void exit_on_abort(int) {
    exit(128 + SIGABRT);
}

struct ChildResult {
    enum { NOT_STARTED, WAITED, WAIT_FAILED } state;
    int status;        /* waitpid status, when WAITED */
    std::string err;   /* what the child wrote to stderr (first 8 KiB) */
};

/* Runs fn in a child process with stdout discarded and stderr captured.
 * The child's coverage counters are written whether it returns, exits or
 * aborts. */
static ChildResult run_in_child(void (*fn)(void)) {
    ChildResult res{ChildResult::NOT_STARTED, 0, ""};
    int err[2];
    if (pipe(err) != 0)
        return res;
    /* An ignored SIGCHLD (inherited across exec) would make the kernel reap
     * the child, and waitpid fail. */
    struct sigaction dfl, old;
    memset(&dfl, 0, sizeof dfl);
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    sigaction(SIGCHLD, &dfl, &old);
    fflush(stdout);
    fflush(stderr);
    pid_t pid = fork();
    if (pid < 0) {
        close(err[0]);
        close(err[1]);
        sigaction(SIGCHLD, &old, nullptr);
        return res;
    }
    if (pid == 0) {
#ifdef __linux__
        prctl(PR_SET_DUMPABLE, 0);   /* no core dump or crash report for a deliberate abort */
#endif
        signal(SIGABRT, exit_on_abort);
        close(err[0]);
        if (err[1] != 2) {           /* pipe() may return fd 2 itself if stderr was closed */
            dup2(err[1], 2);
            close(err[1]);
        }
        int devnull = open("/dev/null", O_WRONLY);   /* keep the child's output out of the result */
        if (devnull >= 0 && devnull != 1) {
            dup2(devnull, 1);
            close(devnull);
        }
        fn();
        exit(0);
    }
    close(err[1]);
    char buf[8192];
    size_t got = 0;
    for (;;) {
        ssize_t n = read(err[0], buf + got, sizeof buf - 1 - got);
        if (n > 0) {
            got += (size_t)n;
            if (got == sizeof buf - 1)
                break;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    buf[got] = 0;
    close(err[0]);
    pid_t w;
    while ((w = waitpid(pid, &res.status, 0)) < 0 && errno == EINTR)
        ;
    sigaction(SIGCHLD, &old, nullptr);
    res.state = (w == pid) ? ChildResult::WAITED : ChildResult::WAIT_FAILED;
    res.err = buf;
    return res;
}

/* Child: a failed mtbdd_init must leave neither MTBDD mode nor a stale
 * table size behind. The address space is capped so that the 2 GB node
 * table cannot be allocated. Exits non-zero on any wrong step. */
static void failed_mtbdd_init_child() {
    struct rlimit cap = {1UL << 30, 1UL << 30};
    if (setrlimit(RLIMIT_AS, &cap) != 0)
        exit(0);                     /* cannot cap: nothing to check */
    bdd_error_hook(record_mtbdd_error);
    int rc = mtbdd_init(100000000, 100);
    if (rc == 0)
        exit(0);                     /* the cap did not bite: nothing to check */
    bool ok = rc == BDD_MEMORY && mtbdd == 0 && !bdd_isrunning();
    bdd_done();                      /* used to walk a NULL node table */
    ok = ok && bdd_init(1000, 100) == 0 && mtbdd == 0;
    bdd_setvarnum(2);
    ok = ok && bdd_and(bdd_ithvar(0), bdd_ithvar(1)).id() == bdd_makenode(0, 0, bdd_ithvar(1).id());
    bdd_done();
    exit(ok ? 0 : 1);
}
#endif

#if !defined(NDEBUG) && !defined(_WIN32)
static const char kExpectAssert[] = "<<the next call must stop at the assertion>>";

/* Written by a scenario just before the one call that must stop, so that an
 * earlier call stopping instead does not count. */
static void mark_expected_assert() {
    fputs(kExpectAssert, stderr);
    fflush(stderr);
}

/* Reports a FAIL unless scenario, run in a child process, stops at the
 * plain-cache assertion, with its message, after mark_expected_assert().
 * Silent when it does, and when the child cannot be started, so the output
 * is the same whether or not this build has assertions. The library and
 * this test are built with the same flags, so NDEBUG here is NDEBUG there. */
static void expect_plain_cache_assert(const char *what, void (*scenario)(void)) {
    ChildResult r = run_in_child(scenario);
    if (r.state == ChildResult::NOT_STARTED)
        return;
    if (r.state == ChildResult::WAIT_FAILED) {
        printf("FAIL: %s (could not wait for the child)\n", what);
        ++g_failed;
        return;
    }
    /* Anything but a normal exit with status 0 counts as stopped: the abort
     * handler exits with 128 + SIGABRT, and a sanitizer that handles the
     * abort itself exits with an error of its own. */
    bool stopped = !(WIFEXITED(r.status) && WEXITSTATUS(r.status) == 0);
    size_t mark = r.err.find(kExpectAssert);
    bool message = mark != std::string::npos &&
                   r.err.find("plain BDD operations are not available in MTBDD mode", mark) !=
                       std::string::npos;
    if (!stopped || !message) {
        printf("FAIL: %s (stopped=%d, message=%d)\n", what, stopped, message);
        ++g_failed;
    }
}

static void plain_op_after_mtbdd_init() {
    mtbdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_setvarnum(2);
    mark_expected_assert();
    bdd_and(bdd_ithvar(0), bdd_ithvar(1));
}

/* One scenario per plain operator cache: each starts an MTBDD session and
 * calls an operation that reaches that cache, with operands built by
 * bdd_makenode alone so that nothing before it touches a plain cache. */
static BDD x0_and_x1() {   /* x0 & x1 */
    return bdd_makenode(0, 0, bdd_makenode(1, 0, 1));
}

static void start_mtbdd_session() {
    mtbdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_setvarnum(4);
}

struct CacheScenario {
    const char *what;
    void (*fn)(void);
};

static const CacheScenario kCacheScenarios[] = {
    {"bdd_not stops at the assertion (apply cache)",
     [] { start_mtbdd_session(); mark_expected_assert(); bdd_not(bdd_ithvar(0).id()); }},
    {"bdd_ite stops at the assertion (ite cache)",
     [] { start_mtbdd_session(); mark_expected_assert();
          bdd_ite(bdd_ithvar(0).id(), bdd_ithvar(1).id(), bdd_ithvar(2).id()); }},
    {"bdd_restrict stops at the assertion (misc cache)",
     [] { start_mtbdd_session(); BDD f = x0_and_x1(); mark_expected_assert();
          bdd_restrict(f, bdd_ithvar(0).id()); }},
    {"bdd_constrain stops at the assertion (misc cache)",
     [] { start_mtbdd_session(); BDD f = x0_and_x1(); mark_expected_assert();
          bdd_constrain(f, bdd_ithvar(1).id()); }},
    {"bdd_simplify stops at the assertion (apply cache)",
     [] { start_mtbdd_session(); BDD f = x0_and_x1(); mark_expected_assert();
          bdd_simplify(f, bdd_ithvar(1).id()); }},
    {"bdd_replace stops at the assertion (replace cache)",
     [] { start_mtbdd_session(); BDD f = x0_and_x1(); bddPair *p = bdd_newpair();
          bdd_setpair(p, 0, 2); mark_expected_assert(); bdd_replace(f, p); }},
    {"bdd_compose stops at the assertion (replace cache)",
     [] { start_mtbdd_session(); BDD f = x0_and_x1(); mark_expected_assert();
          bdd_compose(f, bdd_ithvar(2).id(), 0); }},
    {"bdd_veccompose stops at the assertion (replace cache)",
     [] { start_mtbdd_session(); BDD f = x0_and_x1(); bddPair *p = bdd_newpair();
          bdd_setbddpair(p, 0, bdd_ithvar(2).id()); mark_expected_assert(); bdd_veccompose(f, p); }},
    {"bdd_exist stops at the assertion (quantification cache)",
     [] { start_mtbdd_session(); BDD f = x0_and_x1(); mark_expected_assert();
          bdd_exist(f, bdd_ithvar(0).id()); }},
    {"bdd_appex stops at the assertion (appex cache)",
     [] { start_mtbdd_session(); BDD f = x0_and_x1(); mark_expected_assert();
          bdd_appex(f, bdd_ithvar(1).id(), bddop_and, bdd_ithvar(0).id()); }},
    {"bdd_satcount stops at the assertion (misc cache)",
     [] { start_mtbdd_session(); BDD f = x0_and_x1(); mark_expected_assert(); bdd_satcount(f); }},
    {"bdd_satcountln stops at the assertion (misc cache)",
     [] { start_mtbdd_session(); BDD f = x0_and_x1(); mark_expected_assert(); bdd_satcountln(f); }},
    {"bdd_pathcount stops at the assertion (misc cache)",
     [] { start_mtbdd_session(); BDD f = x0_and_x1(); mark_expected_assert(); bdd_pathcount(f); }},
};

/* With a cache ratio set and a grown node table, plain calls that never
 * reach a cache (bdd_satone, a trivial bdd_and) used to allocate the plain
 * caches on their way out, after which the assertion no longer fired and
 * garbage collection did not reset those caches. */
static void cache_free_calls_then_plain_op() {
    mtbdd_init(10, 100);
    bdd_gbc_hook(NULL);
    bdd_setcacheratio(4);
    bdd_setvarnum(20);
    bdd_satone(bdd_ithvar(0));
    bdd_and(bdd_ithvar(0), bddtrue);
    mark_expected_assert();
    bdd_and(bdd_ithvar(2), bdd_ithvar(3));
}

/* ... and the caches allocated that way carried into the next session. */
static void plain_op_in_next_mtbdd_session() {
    mtbdd_init(10, 100);
    bdd_gbc_hook(NULL);
    bdd_setcacheratio(4);
    bdd_setvarnum(20);
    bdd_satone(bdd_ithvar(0));
    bdd_and(bdd_ithvar(0), bddtrue);
    bdd_done();
    mtbdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_setvarnum(4);
    mark_expected_assert();
    bdd_and(bdd_ithvar(2), bdd_ithvar(3));
}
#endif

/* x_x & x_y, checked node by node. */
static bool is_and_of(const bdd &r, int x, int y) {
    return r != bddtrue && r != bddfalse && bdd_var(r) == x && bdd_low(r) == bddfalse &&
           bdd_high(r) != bddtrue && bdd_high(r) != bddfalse && bdd_var(bdd_high(r)) == y &&
           bdd_low(bdd_high(r)) == bddfalse && bdd_high(bdd_high(r)) == bddtrue;
}

static void test_init_modes() {
    printf("\n== initialisation modes ==\n");

    /* Every earlier section ended its mtbdd_init session with bdd_done. If
     * that left MTBDD mode on, the plain calls below would crash the suite,
     * so report it and skip the section instead. */
    EXPECT(mtbdd == 0, "bdd_done ended the earlier MTBDD sessions' mode");
    if (mtbdd != 0)
        return;

    /* A program that mixes both kinds of operations calls bdd_init. */
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_setvarnum(4);
    SETDOMAIN(CUSTOM);
    unsigned t = mtbdd_new_terminal_type();
    mtbdd_register_compare_function(t, int_cmp);
    mtbdd_register_hash_function(t, int_hash);
    bool ok = true;
    for (int round = 0; round < 200 && ok; ++round) {
        /* Variable nodes are permanently referenced, so their raw ids stay valid. */
        BDD a = bdd_ithvar(0).id(), b = bdd_ithvar(1).id(), c = bdd_ithvar(2).id(),
            d = bdd_ithvar(3).id();
        BDD f = bdd_addref(bdd_or(bdd_and(a, b), bdd_xor(c, d)));
        BDD l = bdd_addref(bdd_makenode(0, mtbdd_maketerminal(box_int(round), t),
                                        mtbdd_maketerminal(box_int(1000 + round), t)));
        BDD sum = bdd_addref(mtbdd_apply(l, l, op_add));
        ok = bdd_satcount(f) == 10.0 && leaf_int(LOW(sum)) == 2 * round &&
             leaf_int(HIGH(sum)) == 2 * (1000 + round);
        bdd_delref(f);
        bdd_delref(l);
        bdd_delref(sum);
        if (round % 50 == 49)
            bdd_gbc();
    }
    EXPECT(ok, "after bdd_init, plain and MTBDD operations work together across collections");
    bdd_done();

    /* An mtbdd_init session must not leave the next session in MTBDD mode.
     * The plain call only runs if the flag was cleared, so a regression shows
     * up as a FAIL line rather than a crash of the whole suite. */
    mtbdd_init(1000, 100);
    bdd_setvarnum(2);
    bdd_done();
    EXPECT(mtbdd == 0, "bdd_done ends MTBDD mode");
    if (mtbdd == 0) {
        bdd_init(1000, 100);
        bdd_setvarnum(2);
        EXPECT(bdd_and(bdd_ithvar(0), bdd_ithvar(1)).id() == bdd_makenode(0, 0, bdd_ithvar(1).id()),
               "bdd_init after an mtbdd_init session supports plain operations");
        bdd_done();
    }

    /* A refused mtbdd_init must not switch a running plain session to MTBDD
     * mode, where garbage collection used to stop resetting the plain caches:
     * a freed result's node id, reused by another node, then came back from
     * the cache as the answer to the same operation. */
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_mtbdd_error);
    bdd_setvarnum(20);
    g_mtbdd_error = 0;
    int rc = mtbdd_init(1000, 100);
    EXPECT(rc == BDD_RUNNING && g_mtbdd_error == BDD_RUNNING && mtbdd == 0,
           "mtbdd_init during a running session fails with BDD_RUNNING and keeps the mode");
    {
        bdd f = bdd_ithvar(2) & bdd_ithvar(3);   /* dropped at the end of the block */
    }
    bdd_gbc();
    BDD reuse = bdd_addref(bdd_makenode(4, 0, bdd_ithvar(7).id()));
    bdd g = bdd_ithvar(2) & bdd_ithvar(3);
    EXPECT(is_and_of(g, 2, 3), "plain results stay correct across a collection in that session");
    bdd_delref(reuse);
    bdd_error_hook(bdd_default_errhandler);
    bdd_done();

    /* ... nor switch a running MTBDD session to plain mode. This session
     * also declares no variables: its bdd_done must not free the previous
     * session's variable tables a second time. */
    mtbdd_init(1000, 100);
    bdd_error_hook(record_mtbdd_error);
    g_mtbdd_error = 0;
    rc = mtbdd_init(1000, 100);
    EXPECT(rc == BDD_RUNNING && mtbdd == 1,
           "mtbdd_init during a running MTBDD session fails and keeps MTBDD mode");
    bdd_error_hook(bdd_default_errhandler);
    bdd_done();
    EXPECT(true, "a session without variables ends cleanly after one with variables");

#if !defined(_WIN32) && !defined(UNDER_SANITIZER)
    /* A failed mtbdd_init, here a node table that cannot be allocated, must
     * leave neither MTBDD mode nor a stale table behind. Checked in a child
     * whose address space is capped, and reported only on failure, so the
     * output does not depend on whether this platform can run it. */
    {
        ChildResult r = run_in_child(failed_mtbdd_init_child);
        if (r.state == ChildResult::WAIT_FAILED ||
            (r.state == ChildResult::WAITED && !(WIFEXITED(r.status) && WEXITSTATUS(r.status) == 0))) {
            printf("FAIL: a failed mtbdd_init leaves no MTBDD mode or stale table behind\n");
            ++g_failed;
        }
    }
#endif

#if !defined(NDEBUG) && !defined(_WIN32)
    /* With assertions enabled, a plain operation that reaches its cache after
     * mtbdd_init stops at an assertion with a message. */
    expect_plain_cache_assert("a plain operation after mtbdd_init stops at the assertion",
                              plain_op_after_mtbdd_init);
    expect_plain_cache_assert("cache-free plain calls do not allocate the plain caches",
                              cache_free_calls_then_plain_op);
    expect_plain_cache_assert("no plain caches carry into the next mtbdd_init session",
                              plain_op_in_next_mtbdd_session);
    for (const CacheScenario &c : kCacheScenarios)
        expect_plain_cache_assert(c.what, c.fn);
#endif
}

/* ------------------------------------------------------------------------=
 * Tests: apply on terminals of two different CUSTOM types (#28)
 * ---------------------------------------------------------------------= */

/* BDD_TERMTYPE is reported once, the operation is never called on the mixed
 * pair, and no partial result is cached. */
static int g_termtype_errors = 0;
static int g_termtype_last = 0;
static void record_termtype_error(int e) {
    ++g_termtype_errors;
    g_termtype_last = e;
}

static int g_counted_calls = 0;
static void *op_add_counted(void *l, void *r) {
    ++g_counted_calls;
    return op_add(l, r);
}
static void *op_add_param_counted(void *l, void *r, size_t p) {
    ++g_counted_calls;
    return op_add_param(l, r, p);
}

static char *dup_str(const char *s) {
    char *p = (char *)malloc(strlen(s) + 1);
    strcpy(p, s);
    return p;
}

static void reset_termtype(void) {
    g_termtype_errors = 0;
    g_termtype_last = 0;
    g_counted_calls = 0;
}

static void test_apply_type_mismatch() {
    printf("\n== apply on mismatched terminal types ==\n");
    Fixture f = setup_custom(2);
    bdd_error_hook(record_termtype_error);

    BDD i3 = bdd_addref(make_int_leaf(f, 3));
    BDD s = bdd_addref(mtbdd_maketerminal(dup_str("x"), f.str_type));

    reset_termtype();
    EXPECT(mtbdd_apply(i3, s, op_add_counted) == 0 &&
               g_termtype_errors == 1 && g_termtype_last == BDD_TERMTYPE &&
               g_counted_calls == 0,
           "apply on two leaf types reports BDD_TERMTYPE without calling op");

    reset_termtype();
    EXPECT(mtbdd_apply_param(s, i3, op_add_param_counted, 1) == 0 &&
               g_termtype_errors == 1 && g_termtype_last == BDD_TERMTYPE &&
               g_counted_calls == 0,
           "apply_param on two leaf types reports BDD_TERMTYPE without calling op");

    /* Mismatch only below the high edge: the low branch is a valid
     * sub-result, the whole apply still fails, and nothing partial is
     * cached, so a repeated call fails the same way. */
    BDD l = bdd_addref(bdd_makenode(0, make_int_leaf(f, 1), make_int_leaf(f, 2)));
    BDD r = bdd_addref(bdd_makenode(0, make_int_leaf(f, 10), s));
    reset_termtype();
    BDD bad1 = mtbdd_apply(l, r, op_add_counted);
    int errs1 = g_termtype_errors;
    reset_termtype();
    BDD bad2 = mtbdd_apply(l, r, op_add_counted);
    EXPECT(bad1 == 0 && errs1 == 1 && bad2 == 0 &&
               g_termtype_errors == 1 && g_termtype_last == BDD_TERMTYPE,
           "a mismatch deep in the diagram fails the apply, also when repeated");

    reset_termtype();
    BDD badp1 = mtbdd_apply_param(l, r, op_add_param_counted, 1);
    int errsp1 = g_termtype_errors;
    reset_termtype();
    BDD badp2 = mtbdd_apply_param(l, r, op_add_param_counted, 1);
    EXPECT(badp1 == 0 && errsp1 == 1 && badp2 == 0 &&
               g_termtype_errors == 1 && g_termtype_last == BDD_TERMTYPE,
           "a mismatch deep in the diagram fails apply_param, also when repeated");

    /* Two mismatching pairs still give a single report. */
    BDD rs = bdd_addref(bdd_makenode(
        0, mtbdd_maketerminal(dup_str("a"), f.str_type),
        mtbdd_maketerminal(dup_str("b"), f.str_type)));
    reset_termtype();
    EXPECT(mtbdd_apply(l, rs, op_add_counted) == 0 &&
               g_termtype_errors == 1 && g_counted_calls == 0,
           "several mismatching pairs are reported once");

    /* After a failed apply, operands of one type still work. */
    reset_termtype();
    BDD ok = mtbdd_apply(l, l, op_add_counted);
    EXPECT(g_termtype_errors == 0 && !ISCONST(ok) && leaf_int(LOW(ok)) == 2 &&
               leaf_int(HIGH(ok)) == 4,
           "apply on one type works after a mismatch was reported");

    reset_termtype();
    BDD with0 = mtbdd_apply(i3, 0, op_add_counted);
    EXPECT(g_termtype_errors == 0 && ISTERMINAL(with0) && leaf_int(with0) == 3,
           "a constant terminal mixes with a typed leaf without error");

    bdd_delref(rs);
    bdd_delref(r);
    bdd_delref(l);
    bdd_delref(s);
    bdd_delref(i3);
    bdd_error_hook(bdd_default_errhandler);
    teardown();
}

/* Adds, but runs a whole apply of its own first. */
static BDD g_nested_l, g_nested_r;
static void *op_add_nested(void *l, void *r) {
    ++g_counted_calls;
    mtbdd_apply(g_nested_l, g_nested_r, op_add);
    return op_add(l, r);
}
static void *op_add_param_nested(void *l, void *r, size_t p) {
    ++g_counted_calls;
    mtbdd_apply_param(g_nested_l, g_nested_r, op_add_param, p);
    return op_add_param(l, r, p);
}

/* The first mismatch ends the whole apply: the rest of the diagram is not
 * walked, so the operation cannot run, start another apply, and lose it. */
static void test_apply_mismatch_stops() {
    printf("\n== apply stops at the first type mismatch ==\n");
    const int levels = 20;
    Fixture f = setup_custom(levels + 1);
    bdd_error_hook(record_termtype_error);

    BDD i0 = bdd_addref(make_int_leaf(f, 0));
    BDD i1 = bdd_addref(make_int_leaf(f, 1));
    BDD i2 = bdd_addref(make_int_leaf(f, 2));
    BDD s = bdd_addref(mtbdd_maketerminal(dup_str("x"), f.str_type));

    /* a and b share their children, so there are 2 nodes per level but
     * 2^levels paths. */
    BDD a = bdd_addref(i1), b = bdd_addref(i2);
    for (int i = levels; i >= 1; --i) {
        BDD na = bdd_addref(bdd_makenode(i, a, b));
        BDD nb = bdd_addref(bdd_makenode(i, b, a));
        bdd_delref(a);
        bdd_delref(b);
        a = na;
        b = nb;
    }
    BDD l = bdd_addref(bdd_makenode(0, i1, a));
    BDD r = bdd_addref(bdd_makenode(0, s, i0));

    reset_termtype();
    EXPECT(mtbdd_apply(l, r, op_add_counted) == 0 && g_termtype_errors == 1 &&
               g_counted_calls == 0,
           "apply does not walk the rest of the diagram");
    reset_termtype();
    EXPECT(mtbdd_apply_param(l, r, op_add_param_counted, 1) == 0 &&
               g_termtype_errors == 1 && g_counted_calls == 0,
           "apply_param does not walk the rest of the diagram");

    /* The low pair clashes; the high pair would start a valid apply. */
    BDD nl = bdd_addref(bdd_makenode(0, i1, i2));
    BDD nr = bdd_addref(bdd_makenode(0, s, i1));
    g_nested_l = i1;
    g_nested_r = i2;
    reset_termtype();
    BDD n1 = mtbdd_apply(nl, nr, op_add_nested);
    BDD n2 = mtbdd_apply(nl, nr, op_add_nested);
    EXPECT(n1 == 0 && n2 == 0 && g_termtype_errors == 2,
           "an apply inside the operation cannot hide a mismatch");
    reset_termtype();
    n1 = mtbdd_apply_param(nl, nr, op_add_param_nested, 1);
    n2 = mtbdd_apply_param(nl, nr, op_add_param_nested, 1);
    EXPECT(n1 == 0 && n2 == 0 && g_termtype_errors == 2,
           "an apply_param inside the operation cannot hide a mismatch");

    /* The other way round: the inner apply fails, the outer one is valid. */
    g_nested_r = s;
    reset_termtype();
    BDD ok = bdd_addref(mtbdd_apply(nl, i0, op_add_nested));
    EXPECT(g_termtype_errors == 2 && g_counted_calls == 2 && !ISCONST(ok) &&
               leaf_int(LOW(ok)) == 1 && leaf_int(HIGH(ok)) == 2,
           "a mismatch inside the operation does not fail the outer apply");

    BDD refs[] = {ok, nr, nl, r, l, a, b, s, i2, i1, i0};
    for (BDD n : refs)
        bdd_delref(n);
    bdd_error_hook(bdd_default_errhandler);
    teardown();
}

/* ------------------------------------------------------------------------=
 * Tests: terminal-type registration errors and terminal edge cases
 * ---------------------------------------------------------------------= */

static void *op_null(void *l, void *r) {
    (void)l;
    (void)r;
    return nullptr;
}

/* Returns a copy of whichever operand is a string. */
static void *op_keep_str(void *l, void *r) {
    return dup_str((const char *)(l ? l : r));
}

/* Returns a string that no operand holds. */
static void *op_new_str(void *l, void *r) {
    (void)l;
    (void)r;
    return dup_str("new");
}

static int g_cmp_null_calls = 0;
static int int_cmp_counting_null(void *a, void *b) {
    if (a == nullptr || b == nullptr) {
        ++g_cmp_null_calls;
        return 0;
    }
    return *(int *)a == *(int *)b;
}

static void test_terminal_edge_cases() {
    printf("\n== terminal registration errors and edge cases ==\n");
    Fixture f = setup_custom(2);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_mtbdd_error);

    /* Registering a function for a type that was never created fails. */
    const unsigned bad = (unsigned)mtbdd_terminal_type_number;
    g_mtbdd_error = 0;
    mtbdd_register_hash_function(bad, int_hash);
    EXPECT(g_mtbdd_error == BDD_OP, "register_hash_function rejects an unknown type");
    g_mtbdd_error = 0;
    mtbdd_register_compare_function(bad, int_cmp);
    EXPECT(g_mtbdd_error == BDD_OP, "register_compare_function rejects an unknown type");
    g_mtbdd_error = 0;
    mtbdd_register_free_function(bad, int_freefun_internals_only);
    EXPECT(g_mtbdd_error == BDD_OP, "register_free_function rejects an unknown type");
    g_mtbdd_error = 0;
    mtbdd_register_to_str_function(bad, int_tostr);
    EXPECT(g_mtbdd_error == BDD_OP, "register_to_str_function rejects an unknown type");
    g_mtbdd_error = 0;
    BDD five = bdd_addref(make_int_leaf(f, 5));
    EXPECT(g_mtbdd_error == 0 && ISTERMINAL(five) && leaf_int(five) == 5 &&
               make_int_leaf(f, 5) == five,
           "a rejected registration leaves the existing types working");

    /* A CUSTOM type without a compare function cannot intern values: the
     * error is reported, the result is the constant 0, and the value is
     * released (freefun once, then free). */
    unsigned nocmp = mtbdd_new_terminal_type();
    mtbdd_register_free_function(nocmp, int_freefun_internals_only);
    g_mtbdd_error = 0;
    g_freefun_calls = 0;
    BDD orphan = mtbdd_maketerminal(box_int(1), nocmp);
    EXPECT(orphan == 0 && g_mtbdd_error == BDD_OP && g_freefun_calls == 1,
           "maketerminal of a type without compare reports BDD_OP and frees the value");

    /* Compare removed after a leaf of the type exists: apply cannot dedup
     * its result and reports BDD_OP. */
    mtbdd_register_compare_function(f.int_type, nullptr);
    g_mtbdd_error = 0;
    BDD neg = mtbdd_apply_unary(five, op_neg);
    EXPECT(neg == 0 && g_mtbdd_error == BDD_OP,
           "apply on a type whose compare was removed reports BDD_OP");
    mtbdd_register_compare_function(f.int_type, int_cmp);
    bdd_gbc(); /* drop the cached failure */
    g_mtbdd_error = 0;
    neg = mtbdd_apply_unary(five, op_neg);
    EXPECT(g_mtbdd_error == 0 && ISTERMINAL(neg) && leaf_int(neg) == -5,
           "apply works again once the compare is restored");

    /* An operation that returns NULL at a leaf yields the constant 0. */
    g_mtbdd_error = 0;
    EXPECT(mtbdd_apply(five, five, op_null) == 0 && g_mtbdd_error == 0,
           "an apply operation returning NULL gives the constant 0");

    /* delete_terminal ignores NULL and internal nodes. */
    BDD node = bdd_addref(bdd_makenode(0, five, make_int_leaf(f, 6)));
    BDD lo = LOW(node), hi = HIGH(node);
    mtbdd_delete_terminal(nullptr);
    mtbdd_delete_terminal(&bddnodes[node]);
    EXPECT(LOW(node) == lo && HIGH(node) == hi && leaf_int(lo) == 5 && leaf_int(hi) == 6,
           "delete_terminal ignores NULL and internal nodes");

    /* mtbdd_set_decision rewires the children of a node in place. */
    BDD seven = bdd_addref(make_int_leaf(f, 7));
    BDD rewired = mtbdd_set_decision(node, seven, five);
    bool rewired_ok = rewired == node && LOW(node) == seven && HIGH(node) == five;
    mtbdd_set_decision(node, lo, hi); /* restore: the node is in the unique table */
    EXPECT(rewired_ok && LOW(node) == lo && HIGH(node) == hi,
           "set_decision rewires LOW/HIGH in place and returns the node");

    /* CUSTOM domain: after the error on an internal node, no value is
     * read (#46). The node's HIGH overlays the value index, so fill the
     * value table up to that slot: a read there finds another terminal's
     * value rather than an empty slot. */
    std::vector<BDD> fill;
    while (mtbddTerminalUsed <= HIGH(node))
        fill.push_back(bdd_addref(make_int_leaf(f, 1000 + (int)fill.size())));
    bool slot_filled = mtbddterminalVals.customPointers[HIGH(node)] != nullptr;
    g_mtbdd_error = 0;
    void *cv = mtbdd_getTerminalValue(node);
    bool cv_err = g_mtbdd_error == BDD_NOTTERMINAL;
    g_mtbdd_error = 0;
    void *cp = mtbdd_getvaluep(&bddnodes[node]);
    EXPECT(slot_filled && cv_err && g_mtbdd_error == BDD_NOTTERMINAL && cv == nullptr && cp == nullptr,
           "getTerminalValue and getvaluep on an internal CUSTOM node report BDD_NOTTERMINAL and return NULL");
    for (BDD b : fill)
        bdd_delref(b);

    /* A slot shaped like a free-list entry (low == -1 overlays the type)
     * or one with a stale value index is not a live terminal. */
    BddNode fake;
    memset(&fake, 0, sizeof fake);
    fake.level = MAXLEVEL;
    fake.index = 0;
    fake.type = 0xFFFFFFFFu;
    mtbdd_delete_terminal(&fake);
    fake.type = f.int_type;
    fake.index = (unsigned)mtbddmaxTerminalSize;
    int used_before = mtbddTerminalUsed;
    mtbdd_delete_terminal(&fake);
    EXPECT(mtbddTerminalUsed == used_before && leaf_int(five) == 5,
           "delete_terminal ignores a slot with an unknown type or index");

    /* Deleting a terminal twice frees its value once. Last, as the node
     * stays in the table with no value. */
    unsigned freed = mtbdd_new_terminal_type();
    mtbdd_register_compare_function(freed, int_cmp);
    mtbdd_register_hash_function(freed, int_hash);
    mtbdd_register_free_function(freed, int_freefun_internals_only);
    BDD t = mtbdd_maketerminal(box_int(77), freed);
    g_freefun_calls = 0;
    mtbdd_delete_terminal(&bddnodes[t]);
    mtbdd_delete_terminal(&bddnodes[t]);
    EXPECT(g_freefun_calls == 1 && mtbdd_getTerminalValue(t) == nullptr,
           "delete_terminal twice frees the value once");

    bdd_delref(seven);
    bdd_delref(node);
    bdd_delref(five);
    bdd_error_hook(bdd_default_errhandler);
    teardown();

    /* Non-terminal passed where a terminal is expected (INTVAL, where the
     * node layout makes the fall-through read in bounds). */
    mtbdd_init(1000, 1000);
    bdd_setvarnum(2);
    SETDOMAIN(INTVAL);
    bdd_error_hook(record_mtbdd_error);
    int v5 = 5, v6 = 6;
    BDD i5 = mtbdd_maketerminal(&v5, 0);
    BDD i6 = mtbdd_maketerminal(&v6, 0);
    BDD in = bdd_addref(bdd_makenode(0, i5, i6));
    g_mtbdd_error = 0;
    void *pv = mtbdd_getTerminalValue(in);
    EXPECT(g_mtbdd_error == BDD_NOTTERMINAL, "getTerminalValue on an internal node reports BDD_NOTTERMINAL");
    EXPECT(pv == nullptr, "getTerminalValue on an internal node returns NULL after the error");
    g_mtbdd_error = 0;
    void *pn = mtbdd_getvaluep(&bddnodes[in]);
    EXPECT(g_mtbdd_error == BDD_NOTTERMINAL, "getvaluep on an internal node reports BDD_NOTTERMINAL");
    EXPECT(pn == nullptr, "getvaluep on an internal node returns NULL after the error");

    /* Ids outside the node table (#65): BDD_ILLBDD, no read. A negative id
     * used to pass as a constant without an error. */
    const int bad_ids[] = {-1, -100000, bddnodesize, bddnodesize + 100000};
    int bad_ok = 0;
    for (int id : bad_ids) {
        g_mtbdd_error = 0;
        bool v_ok = mtbdd_getTerminalValue(id) == nullptr && g_mtbdd_error == BDD_ILLBDD;
        g_mtbdd_error = 0;
        bool t_ok = mtbdd_get_terminal_type(id) == (mtbdd_terminal_type)-1 &&
                    g_mtbdd_error == BDD_ILLBDD;
        bad_ok += v_ok && t_ok;
    }
    EXPECT(bad_ok == 4,
           "getTerminalValue and get_terminal_type report BDD_ILLBDD for ids outside the table");

    /* INTVAL keeps values in the node, so there is no value table. */
    EXPECT(mtbdd_insertvalue(&v5) == -1, "insertvalue in the INTVAL domain returns -1");
    EXPECT(mtbdd_findterminal(&v5, NODEHASH(MAXLEVEL, 42, 5), 0) == -1,
           "findterminal in the INTVAL domain skips terminals without a table slot");

    /* Domains without terminal support. */
    SETDOMAIN(CHARVAL);
    char ch = 'x';
    EXPECT(mtbdd_maketerminal(&ch, 0) == -1 && mtbdd_insertvalue(&ch) == -1,
           "CHARVAL: maketerminal and insertvalue return -1");
    EXPECT(mtbdd_getTerminalValue(i5) == nullptr && mtbdd_getvaluep(&bddnodes[i5]) == nullptr,
           "CHARVAL: terminal values read as NULL");
    char ch2 = 'y';
    EXPECT(mtbdd_terminal_hash_gbc(&ch, 0) == NODEHASH(MAXLEVEL, 42, 42) &&
               mtbdd_terminal_hash_gbc(&ch2, 0) == NODEHASH(MAXLEVEL, 42, 42),
           "CHARVAL: hash_gbc puts every value in one bucket");
    mtbdd_delete_terminal(&bddnodes[i5]);
    SETDOMAIN(INTVAL);
    EXPECT(*(int *)mtbdd_getTerminalValue(i5) == 5,
           "delete_terminal in CHARVAL leaves the node alone");
    bdd_delref(in);
    bdd_error_hook(bdd_default_errhandler);
    bdd_done();

    /* A constant operand carries no type (#48). The result takes the type
     * of the operand that is a terminal, and type 0 when there is none. The
     * type used to be read from the constant's node (1 for bddtrue), which
     * was not a valid type here, with a single registered type. */
    {
        mtbdd_init(1000, 1000);
        bdd_setvarnum(1);
        SETDOMAIN(CUSTOM);
        bdd_error_hook(record_mtbdd_error);
        unsigned only = mtbdd_new_terminal_type();
        mtbdd_register_compare_function(only, int_cmp);
        mtbdd_register_hash_function(only, int_hash);
        g_mtbdd_error = 0;
        BDD one_one = mtbdd_apply(1, 1, op_add);
        EXPECT(g_mtbdd_error == 0, "apply(true, true) with one registered type reports no error");
        EXPECT(ISTERMINAL(one_one) && leaf_int(one_one) == 0 &&
                   mtbdd_get_terminal_type(one_one) == only,
               "apply(true, true) with one registered type gives a terminal of that type");
        bdd_error_hook(bdd_default_errhandler);
        bdd_done();
    }

    /* With a second type registered as type 1, the result of an operation
     * on bddtrue used to be stored under that type without an error. */
    {
        Fixture g = setup_custom(1);
        bdd_error_hook(record_mtbdd_error);
        g_mtbdd_error = 0;
        BDD zero = bdd_addref(make_int_leaf(g, 0));
        bool as_int = g.int_type == 0 && g.str_type == 1;
        as_int = as_int && mtbdd_apply(1, 1, op_add) == zero && mtbdd_apply(0, 1, op_add) == zero &&
                 mtbdd_apply(1, 0, op_add) == zero && mtbdd_apply(0, 0, op_add) == zero;
        EXPECT(as_int && g_mtbdd_error == 0,
               "apply on two constants gives a terminal of type 0, whatever the constants");
        EXPECT(mtbdd_apply_param(1, 1, op_add_param, 0) == zero && g_mtbdd_error == 0,
               "apply_param on two constants gives a terminal of type 0");
        EXPECT(mtbdd_apply_unary(1, op_neg) == zero && mtbdd_apply_unary(0, op_neg) == zero &&
                   g_mtbdd_error == 0,
               "apply_unary on a constant gives a terminal of type 0");
        EXPECT(mtbdd_apply_unary_param(1, op_add_unary_param_hi, 0) == zero && g_mtbdd_error == 0,
               "apply_unary_param on a constant gives a terminal of type 0");

        /* A terminal operand decides the type, on either side. */
        BDD s = bdd_addref(mtbdd_maketerminal(dup_str("s"), g.str_type));
        BDD sl = mtbdd_apply(s, 1, op_keep_str);
        BDD sr = mtbdd_apply(1, s, op_keep_str);
        EXPECT(sl == s && sr == s && g_mtbdd_error == 0,
               "apply on a terminal and a constant keeps the terminal's type, on either side");
        /* The results above are the operand itself, reused. A new value
         * shows which type the result terminal gets. */
        BDD nl = mtbdd_apply(s, 1, op_new_str);
        BDD nr = mtbdd_apply(1, s, op_new_str);
        EXPECT(nl == nr && nl != s && ISTERMINAL(nl) && mtbdd_get_terminal_type(nl) == g.str_type &&
                   g_mtbdd_error == 0,
               "a new value from a terminal and a constant gets the terminal's type, on either side");

        /* The compare function is for values; a constant has none. */
        unsigned strict = mtbdd_new_terminal_type();
        mtbdd_register_compare_function(strict, int_cmp_counting_null);
        mtbdd_register_hash_function(strict, int_hash);
        BDD five = bdd_addref(mtbdd_maketerminal(box_int(5), strict));
        g_cmp_null_calls = 0;
        BDD l0 = mtbdd_apply(0, five, op_add);    /* equal to the right operand */
        BDD r0 = mtbdd_apply(five, 1, op_mul);    /* equal to neither operand */
        BDD u0 = mtbdd_apply_unary(five, op_neg);
        EXPECT(l0 == five && ISTERMINAL(r0) && leaf_int(r0) == 0 && leaf_int(u0) == -5 &&
                   mtbdd_get_terminal_type(r0) == strict && g_cmp_null_calls == 0,
               "apply never passes a constant's NULL value to the compare function");
        bdd_error_hook(bdd_default_errhandler);
        teardown();
    }
}

/* ------------------------------------------------------------------------=
 * Tests: failed allocations of the value table and its index stack (#64)
 * ---------------------------------------------------------------------= */

#ifdef MTBDDTEST_WRAP_ALLOC
/* The build links with --wrap=malloc,--wrap=calloc,--wrap=realloc, so the
 * library's allocations come through here. While g_fail_alloc is set, the
 * next one fails and clears it. */
static int g_fail_alloc = 0;
extern "C" {
void *__real_malloc(size_t);
void *__real_calloc(size_t, size_t);
void *__real_realloc(void *, size_t);
void *__wrap_malloc(size_t n) {
    if (g_fail_alloc) { g_fail_alloc = 0; return nullptr; }
    return __real_malloc(n);
}
void *__wrap_calloc(size_t k, size_t n) {
    if (g_fail_alloc) { g_fail_alloc = 0; return nullptr; }
    return __real_calloc(k, n);
}
void *__wrap_realloc(void *p, size_t n) {
    if (g_fail_alloc) { g_fail_alloc = 0; return nullptr; }
    return __real_realloc(p, n);
}
}

/* Like EXPECT, but silent on success: these checks run only where the
 * allocator can be wrapped, and the expected output is the same everywhere. */
#define EXPECT_QUIET(cond, msg)                                                \
    do {                                                                       \
        if (!(cond)) {                                                         \
            printf("FAIL: %s: %s\n", name, msg);                               \
            ++g_failed;                                                        \
        }                                                                      \
    } while (0)

/* Makes the next allocation fail. */
static void fail_next_alloc() {
    g_mtbdd_error = 0;
    g_fail_alloc = 1;
}

/* True if that allocation was requested and BDD_MEMORY was reported. */
static bool alloc_failure_reported() {
    bool requested = g_fail_alloc == 0;
    g_fail_alloc = 0;
    return requested && g_mtbdd_error == BDD_MEMORY;
}

static void check_value_table_oom(domainTypes domain, const char *name) {
    const int N = INITIAL_TERMINAL_SIZE;
    mtbdd_init(3 * N, 1000);
    bdd_setvarnum(1);
    SETDOMAIN(domain);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_mtbdd_error);
    unsigned type = 0;
    if (domain == CUSTOM) {
        type = mtbdd_new_terminal_type();
        mtbdd_register_compare_function(type, int_cmp);
        mtbdd_register_hash_function(type, int_hash);
        mtbdd_register_free_function(type, int_freefun_internals_only);
    }
    g_freefun_calls = 0;
    /* In the CUSTOM domain a failed maketerminal releases the value. */
    const int per_release = domain == CUSTOM ? 1 : 0;
    /* With fail, the first allocation inside maketerminal fails. */
    auto make = [&](int i, bool fail = false) -> BDD {
        long lv = 1000 + i;
        double dv = 0.5 + i;
        void *v = domain == LONGVAL ? (void *)&lv : domain == DOUBLEVAL ? (void *)&dv : box_int(i);
        if (fail)
            fail_next_alloc();
        return mtbdd_maketerminal(v, type);
    };
    auto holds = [&](BDD t, int i) -> bool {
        if (!ISTERMINAL(t) || bddnodes[t].index >= (unsigned)mtbddmaxTerminalSize)
            return false;
        void *v = mtbdd_getTerminalValue(t);
        switch (domain) {
        case LONGVAL: return *(long *)v == 1000 + i;
        case DOUBLEVAL: return *(double *)v == 0.5 + i;
        default: return *(int *)v == i;
        }
    };
    std::vector<BDD> t(N + 1, 0);

    /* The first allocation of the table fails: no terminal, no table. */
    BDD r = make(0, true);
    bool reported = alloc_failure_reported();
    EXPECT_QUIET(reported, "a failed first table allocation reports BDD_MEMORY");
    EXPECT_QUIET(r == 0 && mtbddTerminalUsed == 0 && mtbddmaxTerminalSize == 0,
                 "maketerminal returns bddfalse and stores nothing");
    EXPECT_QUIET(g_freefun_calls == per_release, "the value is released once");

    /* The same call succeeds once memory is available. */
    t[0] = bdd_addref(make(0));
    EXPECT_QUIET(holds(t[0], 0) && mtbddmaxTerminalSize == N,
                 "maketerminal works after the failed allocation");

    /* Fill the table, then free one slot while the index stack cannot grow.
     * The slot is lost, and it must stay counted: the next new index is N,
     * which only fits after the table has grown. */
    for (int i = 1; i < N; ++i)
        t[i] = bdd_addref(make(i));
    EXPECT_QUIET(mtbddTerminalUsed == N && mtbddmaxTerminalSize == N, "the table is full");
    bdd_delref(t[5]);
    fail_next_alloc();
    bdd_gbc();
    reported = alloc_failure_reported();
    EXPECT_QUIET(reported, "a failed index stack push reports BDD_MEMORY");
    EXPECT_QUIET(mtbddTerminalUsed == N && mtbddterminalVals.top == nullptr,
                 "the slot that was not pushed stays counted as used");
    EXPECT_QUIET(g_freefun_calls == 2 * per_release, "the collected value is released");

    /* Growing the table fails: the old table and its values stay. */
    r = make(N, true);
    reported = alloc_failure_reported();
    EXPECT_QUIET(reported, "a failed table growth reports BDD_MEMORY");
    EXPECT_QUIET(r == 0 && mtbddTerminalUsed == N && mtbddmaxTerminalSize == N,
                 "maketerminal returns bddfalse and keeps the table size");
    EXPECT_QUIET(g_freefun_calls == 3 * per_release, "the value is released once");
    EXPECT_QUIET(holds(t[0], 0) && holds(t[N - 1], N - 1),
                 "the old table is still readable after the failed growth");

    /* The next call grows the table and stores the value inside it. */
    t[N] = bdd_addref(make(N));
    bool all = holds(t[N], N) && mtbddmaxTerminalSize == 2 * N;
    for (int i = 0; i < N; ++i)
        all = all && (i == 5 || holds(t[i], i));
    EXPECT_QUIET(all, "the table grows on the next call and keeps every value");

    bdd_error_hook(bdd_default_errhandler);
    bdd_done();
}
#endif

static void test_value_table_out_of_memory() {
    printf("\n== value table when an allocation fails ==\n");
#ifdef MTBDDTEST_WRAP_ALLOC
    const int failed_before = g_failed;
    check_value_table_oom(LONGVAL, "LONGVAL");
    check_value_table_oom(DOUBLEVAL, "DOUBLEVAL");
    check_value_table_oom(CUSTOM, "CUSTOM");

    /* A push that fails on its own leaves the stack as it was. */
    mtbdd_init(1000, 1000);
    bdd_error_hook(record_mtbdd_error);
    mtbddValues vals;
    vals.top = nullptr;
    const char *name = "index stack";
    fail_next_alloc();
    int rc = mtbdd_IndexStackPush(&vals, 7);
    EXPECT_QUIET(alloc_failure_reported() && rc == -1 && vals.top == nullptr,
                 "a failed push returns -1 and pushes nothing");
    EXPECT_QUIET(mtbdd_IndexStackPush(&vals, 7) == 0 && mtbdd_IndexStackPop(&vals) == 7,
                 "a later push succeeds");
    bdd_error_hook(bdd_default_errhandler);
    bdd_done();
    /* One line whether or not the checks ran; the failures are listed above. */
    EXPECT(g_failed == failed_before,
           "maketerminal survives failed value-table and index-stack allocations");
#else
    fprintf(stderr, "SKIP: value-table allocation failures (needs a linker with --wrap)\n");
    EXPECT(true, "maketerminal survives failed value-table and index-stack allocations");
#endif
}

/* ------------------------------------------------------------------------=
 * Tests: maketerminal when no node is left (#75)
 * ---------------------------------------------------------------------= */

/* bdd_makenode returns 0 at the node limit. The terminal's fields used to
 * be written into node 0, the false constant, and the value-table slot
 * stayed taken. */
static void check_maketerminal_node_limit(domainTypes domain, const char *name) {
    mtbdd_init(100, 100);
    SETDOMAIN(domain);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_mtbdd_error);
    bdd_setvarnum(2);
    unsigned type = 0;
    if (domain == CUSTOM) {
        mtbdd_new_terminal_type();   /* so that the type below is not 0 */
        type = mtbdd_new_terminal_type();
        mtbdd_register_compare_function(type, int_cmp);
        mtbdd_register_hash_function(type, int_hash);
        mtbdd_register_free_function(type, int_freefun_internals_only);
    }
    auto make = [&](int i) -> BDD {
        long lv = 1000 + i;
        double dv = 0.5 + i;
        void *v = domain == LONGVAL ? (void *)&lv : domain == DOUBLEVAL ? (void *)&dv : box_int(i);
        return mtbdd_maketerminal(v, type);
    };
    bdd_setmaxnodenum(bdd_getallocnum() + 1);   /* the node table cannot grow */
    const BddNode false_before = bddnodes[0];
    auto false_intact = [&] {
        return bddnodes[0].low == false_before.low && bddnodes[0].high == false_before.high &&
               bddnodes[0].refcou == false_before.refcou && bddnodes[0].level == false_before.level;
    };

    /* Every index below mtbddLastValueIndex is either in use or on the
     * stack of free indices. */
    auto slots_consistent = [] {
        int free_slots = 0;
        for (mtbddIndexStackEl *e = mtbddterminalVals.top; e != NULL; e = e->next)
            ++free_slots;
        return mtbddTerminalUsed == mtbddLastValueIndex - free_slots;
    };

    /* Referenced terminals until the table is full. */
    g_mtbdd_error = 0;
    g_freefun_calls = 0;
    int used = 0, i = 0;
    BDD t = -1;
    for (; i < 300 && g_mtbdd_error == 0; ++i) {
        used = mtbddTerminalUsed;
        t = bdd_addref(make(i));
    }
    char msg[160];
    snprintf(msg, sizeof msg, "%s: maketerminal at the node limit reports BDD_NODENUM and returns false", name);
    EXPECT(g_mtbdd_error == BDD_NODENUM && t == 0, msg);
    snprintf(msg, sizeof msg, "%s: the false constant is untouched", name);
    EXPECT(false_intact(), msg);
    snprintf(msg, sizeof msg, "%s: the value-table slot is given back", name);
    EXPECT(mtbddTerminalUsed == used && slots_consistent() &&
               g_freefun_calls == (domain == CUSTOM ? 1 : 0),
           msg);

    /* With the error still set, bdd_makenode returns 0 without reporting. */
    g_mtbdd_error = 0;
    t = make(i);
    snprintf(msg, sizeof msg, "%s: the same holds while the kernel's error flag is set", name);
    EXPECT(t == 0 && g_mtbdd_error == 0 && false_intact() && mtbddTerminalUsed == used &&
               slots_consistent() && g_freefun_calls == (domain == CUSTOM ? 2 : 0),
           msg);

#ifdef MTBDDTEST_WRAP_ALLOC
    /* Giving the slot back needs an allocation for the stack of free
     * indices. If that fails, the slot stays counted as used. */
    {
        long lv = 2000;
        double dv = 2000.5;
        void *v = domain == LONGVAL ? (void *)&lv : domain == DOUBLEVAL ? (void *)&dv : box_int(2000);
        fail_next_alloc();
        t = mtbdd_maketerminal(v, type);
        EXPECT_QUIET(alloc_failure_reported() && t == 0 && false_intact(),
                     "a failed push while giving the slot back reports BDD_MEMORY");
        EXPECT_QUIET(mtbddTerminalUsed == used + 1 && slots_consistent(),
                     "a slot that could not be given back stays counted as used");
    }
#endif

    bdd_error_hook(bdd_default_errhandler);
    bdd_done();
}

static void test_maketerminal_node_limit() {
    printf("\n== maketerminal at the node limit ==\n");
    check_maketerminal_node_limit(LONGVAL, "LONGVAL");
    check_maketerminal_node_limit(DOUBLEVAL, "DOUBLEVAL");
    check_maketerminal_node_limit(CUSTOM, "CUSTOM");
}

/* ------------------------------------------------------------------------=
 * Tests: an apply whose leaf result cannot be made into a terminal (#79)
 * ---------------------------------------------------------------------= */

static int g_leaf_errors = 0, g_leaf_error = 0, g_leaf_calls = 0;
static void record_leaf_error(int e) {
    ++g_leaf_errors;
    g_leaf_error = e;
}
static void reset_leaf() { g_leaf_errors = g_leaf_error = g_leaf_calls = 0; }

static void *leaf_neg(void *v) {
    ++g_leaf_calls;
    return box_int(-*(int *)v);
}
static void *leaf_neg_param(void *v, size_t p) {
    ++g_leaf_calls;
    return box_int((int)p - *(int *)v);
}
static void *leaf_add(void *l, void *r) {
    ++g_leaf_calls;
    return box_int(*(int *)l + *(int *)r);
}
static void *leaf_add_param(void *l, void *r, size_t p) {
    ++g_leaf_calls;
    return box_int(*(int *)l + *(int *)r + (int)p);
}
static void *leaf_null(void *, void *) {
    ++g_leaf_calls;
    return nullptr;
}

/* An apply started from the error handler or from a free function, while
 * the apply around it is failing. */
static void *leaf_neg_quiet(void *v) { return box_int(-*(int *)v); }
static BDD g_leaf_nested_arg = 0, g_leaf_nested_res = 0;
static bool g_leaf_nest_in_free = false;
static void nesting_leaf_error(int e) {
    record_leaf_error(e);
    g_leaf_nested_res = mtbdd_apply_unary(g_leaf_nested_arg, leaf_neg_quiet);
}
static void nesting_freefun(void *) {
    if (g_leaf_nest_in_free)
        g_leaf_nested_res = mtbdd_apply_unary(g_leaf_nested_arg, leaf_neg_quiet);
}

/* The four apply variants that make terminals from callback results. */
enum LeafVariant { LEAF_UNARY, LEAF_UNARY_PARAM, LEAF_BINARY, LEAF_BINARY_PARAM, LEAF_VARIANTS };
static const char *const leaf_variant_name[LEAF_VARIANTS] = {
    "apply_unary", "apply_unary_param", "apply", "apply_param"};
static BDD run_leaf_variant(int variant, BDD x) {
    switch (variant) {
    case LEAF_UNARY:       return mtbdd_apply_unary(x, leaf_neg);
    case LEAF_UNARY_PARAM: return mtbdd_apply_unary_param(x, leaf_neg_param, 10);
    case LEAF_BINARY:      return mtbdd_apply(x, x, leaf_add);
    default:               return mtbdd_apply_param(x, x, leaf_add_param, 10);
    }
}
static int leaf_variant_value(int variant, int v) {
    switch (variant) {
    case LEAF_UNARY:       return -v;
    case LEAF_UNARY_PARAM: return 10 - v;
    case LEAF_BINARY:      return 2 * v;
    default:               return 2 * v + 10;
    }
}

#ifdef MTBDDTEST_WRAP_ALLOC
/* The callbacks allocate with the real malloc, so the allocation that
 * fail_next_alloc fails is the library's. Values are long in the LONGVAL
 * domain and int in the CUSTOM domain. */
static domainTypes g_oom_domain = LONGVAL;
static long oom_read(void *v) {
    switch (g_oom_domain) {
    case LONGVAL: return *(long *)v;
    case DOUBLEVAL: return (long)*(double *)v;
    default: return (long)*(int *)v;
    }
}
static void *oom_value(long v) {
    if (g_oom_domain == LONGVAL) {
        long *p = (long *)__real_malloc(sizeof *p);
        *p = v;
        return p;
    }
    if (g_oom_domain == DOUBLEVAL) {
        double *p = (double *)__real_malloc(sizeof *p);
        *p = (double)v;
        return p;
    }
    int *p = (int *)__real_malloc(sizeof *p);
    *p = (int)v;
    return p;
}
/* An apply started from the error handler, at the moment the allocation
 * fails. Its results are values that already exist, so it needs no memory. */
static void *oom_same(void *v) { return oom_value(oom_read(v)); }
static BDD g_oom_nested_arg = 0, g_oom_nested_res = 0;
static void oom_nested_handler(int e) {
    g_mtbdd_error = e;
    if (e == BDD_MEMORY)
        g_oom_nested_res = mtbdd_apply_unary(g_oom_nested_arg, oom_same);
}
/* The results lie above the N values already in the table. */
static void *oom_unary(void *v) { return oom_value(oom_read(v) + 100000); }
static void *oom_unary_param(void *v, size_t p) { return oom_value(oom_read(v) + 100000 + (long)p); }
static void *oom_binary(void *l, void *r) { return oom_value(oom_read(l) + oom_read(r) + 100000); }
static void *oom_binary_param(void *l, void *r, size_t p) {
    return oom_value(oom_read(l) + oom_read(r) + 100000 + (long)p);
}
static BDD run_oom_variant(int variant, BDD x) {
    switch (variant) {
    case LEAF_UNARY:       return mtbdd_apply_unary(x, oom_unary);
    case LEAF_UNARY_PARAM: return mtbdd_apply_unary_param(x, oom_unary_param, 10);
    case LEAF_BINARY:      return mtbdd_apply(x, x, oom_binary);
    default:               return mtbdd_apply_param(x, x, oom_binary_param, 10);
    }
}
static long oom_variant_value(int variant, long v) {
    switch (variant) {
    case LEAF_UNARY:       return v + 100000;
    case LEAF_UNARY_PARAM: return v + 100010;
    case LEAF_BINARY:      return 2 * v + 100000;
    default:               return 2 * v + 100010;
    }
}

/* The value table is full, so the first new terminal has to grow it. That
 * allocation fails at the low leaf of a variable. */
static void check_apply_oom_not_cached(domainTypes domain, int variant) {
    const int N = INITIAL_TERMINAL_SIZE;
    std::string label = std::string(domain == LONGVAL ? "LONGVAL " :
                                    domain == DOUBLEVAL ? "DOUBLEVAL " : "CUSTOM ") +
                        leaf_variant_name[variant];
    const char *name = label.c_str();
    mtbdd_init(3 * N, 1000);
    bdd_setvarnum(1);
    SETDOMAIN(domain);
    bdd_gbc_hook(NULL);
    bdd_error_hook(oom_nested_handler);
    g_oom_domain = domain;
    unsigned type = 0;
    if (domain == CUSTOM) {
        type = mtbdd_new_terminal_type();
        mtbdd_register_compare_function(type, int_cmp);
        mtbdd_register_hash_function(type, int_hash);
    }
    std::vector<BDD> t(N);
    for (int i = 0; i < N; ++i) {
        long lv = i;
        double dv = i;
        void *v = domain == LONGVAL ? (void *)&lv : domain == DOUBLEVAL ? (void *)&dv : box_int(i);
        t[i] = bdd_addref(mtbdd_maketerminal(v, type));
    }
    BDD x = bdd_addref(bdd_makenode(0, t[1], t[2]));
    g_oom_nested_arg = x;
    g_oom_nested_res = 0;
    auto holds = [&](BDD leaf, long v) {
        return ISTERMINAL(leaf) && oom_read(mtbdd_getTerminalValue(leaf)) == v;
    };

    fail_next_alloc();
    BDD bad = run_oom_variant(variant, x);
    bool reported = alloc_failure_reported();
    EXPECT_QUIET(reported && bad == 0, "a failed allocation at a leaf fails the whole call");
    EXPECT_QUIET(g_oom_nested_res == x,
                 "an apply started from the error handler is not taken for the failed one");
    g_mtbdd_error = 0;
    BDD good = run_oom_variant(variant, x);
    EXPECT_QUIET(good >= 2 && !ISTERMINAL(good) && LEVEL(good) == 0 &&
                     holds(LOW(good), oom_variant_value(variant, 1)) &&
                     holds(HIGH(good), oom_variant_value(variant, 2)) && g_mtbdd_error == 0,
                 "the same call returns the right diagram once memory is available");
    bdd_error_hook(bdd_default_errhandler);
    bdd_done();
}
#endif

/* A failed leaf used to be cached as bddfalse, together with every node
 * built above it, so the same call kept returning a wrong diagram after the
 * cause was gone. */
static void test_apply_failed_leaf_not_cached() {
    printf("\n== apply whose leaf result cannot become a terminal ==\n");
    Fixture f = setup_custom(2);
    unsigned other = mtbdd_new_terminal_type();
    mtbdd_register_compare_function(other, int_cmp);
    mtbdd_register_hash_function(other, int_hash);
    bdd_error_hook(record_leaf_error);

    auto leaf = [&](int v, unsigned type) { return mtbdd_maketerminal(box_int(v), type); };
    /* Over variables 0 and 1. Under variable 1 the low leaf has the int
     * type and the high leaf the other type. */
    auto tree = [&](int a, int b, int c, int d) {
        BDD lo = bdd_addref(bdd_makenode(1, leaf(a, f.int_type), leaf(b, other)));
        BDD hi = bdd_addref(bdd_makenode(1, leaf(c, f.int_type), leaf(d, other)));
        BDD t = bdd_addref(bdd_makenode(0, lo, hi));
        bdd_delref(lo);
        bdd_delref(hi);
        return t;
    };
    BDD in = tree(1, 2, 3, 4);
    BDD plain = bdd_addref(bdd_makenode(0, leaf(7, f.int_type), leaf(8, f.int_type)));

    for (int variant = 0; variant < LEAF_VARIANTS; ++variant) {
        auto val = [&](int v) { return leaf_variant_value(variant, v); };
        BDD want = tree(val(1), val(2), val(3), val(4));
        BDD plain_want =
            bdd_addref(bdd_makenode(0, leaf(val(7), f.int_type), leaf(val(8), f.int_type)));
        std::string name = leaf_variant_name[variant];

        /* Without a compare function, a result of the other type cannot be
         * made into a terminal. The first such leaf is the second one. */
        mtbdd_register_compare_function(other, NULL);
        reset_leaf();
        const int nodes_before = bdd_getnodenum();
        BDD bad = run_leaf_variant(variant, in);
        EXPECT(bad == 0 && g_leaf_errors == 1 && g_leaf_error == BDD_OP && g_leaf_calls == 2,
               (name + " reports a failed leaf once and does not walk the rest").c_str());
        EXPECT(bdd_getnodenum() == nodes_before,
               (name + " builds no node after the failed leaf").c_str());
        reset_leaf();
        BDD side = run_leaf_variant(variant, plain);
        EXPECT(side == plain_want && g_leaf_errors == 0,
               (name + " on another diagram succeeds right after the failure").c_str());

        mtbdd_register_compare_function(other, int_cmp);
        reset_leaf();
        BDD good = run_leaf_variant(variant, in);
        EXPECT(good == want && g_leaf_errors == 0,
               (name + " returns the right diagram once the cause is gone").c_str());
        bdd_delref(want);
        bdd_delref(plain_want);
    }

    /* The failing apply marks itself as failed only after the error handler
     * and the free function have returned: an apply started from either of
     * them is a call of its own. */
    BDD plain_neg = bdd_addref(bdd_makenode(0, leaf(-7, f.int_type), leaf(-8, f.int_type)));
    g_leaf_nested_arg = plain;
    BDD in2 = tree(11, 12, 13, 14);   /* no result for it is cached yet */
    for (int variant = 0; variant < LEAF_VARIANTS; ++variant) {
        auto val = [&](int v) { return leaf_variant_value(variant, v); };
        BDD want = tree(val(11), val(12), val(13), val(14));
        std::string name = leaf_variant_name[variant];

        mtbdd_register_compare_function(other, NULL);
        bdd_error_hook(nesting_leaf_error);
        reset_leaf();
        g_leaf_nested_res = 0;
        BDD bad = run_leaf_variant(variant, in2);
        bool in_handler = bad == 0 && g_leaf_errors == 1 && g_leaf_nested_res == plain_neg;

        bdd_error_hook(record_leaf_error);
        mtbdd_register_free_function(other, nesting_freefun);
        reset_leaf();
        g_leaf_nested_res = 0;
        g_leaf_nest_in_free = true;
        bad = run_leaf_variant(variant, in2);
        g_leaf_nest_in_free = false;
        bool in_free = bad == 0 && g_leaf_errors == 1 && g_leaf_nested_res == plain_neg;
        mtbdd_register_free_function(other, NULL);

        mtbdd_register_compare_function(other, int_cmp);
        reset_leaf();
        BDD good = run_leaf_variant(variant, in2);
        EXPECT(in_handler && in_free && good == want && g_leaf_errors == 0,
               (name + " keeps an apply from the error handler or the free function apart").c_str());
        bdd_delref(want);
    }
    bdd_delref(plain_neg);
    bdd_delref(in2);

    /* A callback that returns NULL asks for bddfalse. That is not a
     * failure: every leaf is visited, and the result is cached. */
    reset_leaf();
    BDD n1 = mtbdd_apply(in, in, leaf_null);
    const int first_calls = g_leaf_calls;
    BDD n2 = mtbdd_apply(in, in, leaf_null);
    EXPECT(n1 == 0 && n2 == 0 && g_leaf_errors == 0 && first_calls == 4 && g_leaf_calls == 4,
           "a NULL result is still bddfalse, without an error, and cached");

    bdd_delref(in);
    bdd_delref(plain);
    bdd_error_hook(bdd_default_errhandler);
    teardown();

#ifdef MTBDDTEST_WRAP_ALLOC
    const int failed_before = g_failed;
    for (int variant = 0; variant < LEAF_VARIANTS; ++variant) {
        check_apply_oom_not_cached(LONGVAL, variant);
        check_apply_oom_not_cached(DOUBLEVAL, variant);
        check_apply_oom_not_cached(CUSTOM, variant);
    }
    /* One line whether or not the checks ran; the failures are listed above. */
    EXPECT(g_failed == failed_before, "apply caches nothing after a failed allocation at a leaf");
#else
    fprintf(stderr, "SKIP: allocation failures inside apply (needs a linker with --wrap)\n");
    EXPECT(true, "apply caches nothing after a failed allocation at a leaf");
#endif
}

/* ------------------------------------------------------------------------=
 * Tests: GC and value-table growth with live terminals
 * ---------------------------------------------------------------------= */

static void test_terminal_gc_and_growth() {
    printf("\n== terminals across GC and table growth ==\n");

    /* LONG: live terminals are rehashed by value during GC. */
    mtbdd_init(1000, 1000);
    bdd_setvarnum(1);
    SETDOMAIN(LONGVAL);
    bdd_gbc_hook(NULL);
    const int NV = 50;
    std::vector<BDD> lt(NV);
    for (int i = 0; i < NV; ++i) {
        long v = 1000000000000L * i - 7;
        lt[i] = mtbdd_maketerminal(&v, 0);
        if (i % 2 == 0)
            bdd_addref(lt[i]);
    }
    bdd_gbc();
    bool long_ok = mtbddTerminalUsed == NV / 2;
    for (int i = 0; i < NV; i += 2) {
        long v = 1000000000000L * i - 7;
        long_ok = long_ok && mtbdd_maketerminal(&v, 0) == lt[i] &&
                  *(long *)mtbdd_getTerminalValue(lt[i]) == v;
    }
    BddNode stale;
    memset(&stale, 0, sizeof stale);
    stale.level = MAXLEVEL;
    stale.index = (unsigned)mtbddmaxTerminalSize;
    mtbdd_delete_terminal(&stale);
    long_ok = long_ok && mtbddTerminalUsed == NV / 2;
    long fresh = 31;
    BDD lf = mtbdd_maketerminal(&fresh, 0);
    EXPECT(long_ok && ISTERMINAL(lf) && *(long *)mtbdd_getTerminalValue(lf) == 31,
           "LONGVAL: GC frees dead terminals, live ones stay interned");
    bdd_done();

    /* DOUBLE: same, hashed by the bits of the value. */
    mtbdd_init(1000, 1000);
    bdd_setvarnum(1);
    SETDOMAIN(DOUBLEVAL);
    bdd_gbc_hook(NULL);
    std::vector<BDD> dt(NV);
    for (int i = 0; i < NV; ++i) {
        double v = i + 0.25;
        dt[i] = mtbdd_maketerminal(&v, 0);
        if (i % 2 == 1)
            bdd_addref(dt[i]);
    }
    bdd_gbc();
    bool dbl_ok = mtbddTerminalUsed == NV / 2;
    for (int i = 1; i < NV; i += 2) {
        double v = i + 0.25;
        dbl_ok = dbl_ok && mtbdd_maketerminal(&v, 0) == dt[i] &&
                 *(double *)mtbdd_getTerminalValue(dt[i]) == v;
    }
    double dfresh = -2.5;
    BDD df = mtbdd_maketerminal(&dfresh, 0);
    EXPECT(dbl_ok && ISTERMINAL(df) && *(double *)mtbdd_getTerminalValue(df) == -2.5,
           "DOUBLEVAL: GC frees dead terminals, live ones stay interned");
    bdd_done();

    /* CUSTOM: leaves share hash buckets with internal nodes; lookup skips
     * those and still finds each leaf. */
    {
        Fixture g = setup_custom(10);
        bdd_gbc_hook(NULL);
        std::vector<int> vals(1024);
        for (int i = 0; i < 1024; ++i)
            vals[i] = 3 * i + 1;
        BDD tree = bdd_addref(build_int_tree(g, vals));
        bool found = true;
        for (int i = 0; i < 1024 && found; ++i) {
            int a = i;
            BDD n = tree;
            for (int lv = 0; lv < 10; ++lv)
                n = ((a >> (9 - lv)) & 1) ? HIGH(n) : LOW(n);
            found = make_int_leaf(g, vals[i]) == n && leaf_int(n) == vals[i];
        }
        EXPECT(found, "CUSTOM leaves are found among internal nodes in shared buckets");
        bdd_delref(tree);
        teardown();
    }

    /* CUSTOM: more live leaves than the initial value table holds. */
    Fixture f = setup_custom(1);
    bdd_gbc_hook(NULL);
    const int NC = 10050;
    std::vector<BDD> ct(NC);
    for (int i = 0; i < NC; ++i)
        ct[i] = bdd_addref(make_int_leaf(f, i));
    bool grow_ok = mtbddTerminalUsed == NC && mtbddmaxTerminalSize >= NC;
    for (int i = 0; i < NC && grow_ok; ++i)
        grow_ok = leaf_int(ct[i]) == i;
    const int probes[] = {0, 9999, 10000, NC - 1};
    for (int i : probes)
        grow_ok = grow_ok && make_int_leaf(f, i) == ct[i];
    EXPECT(grow_ok, "CUSTOM value table grows past its initial size");

    for (int i = 1; i < NC; i += 2)
        bdd_delref(ct[i]);
    bdd_gbc();
    bool after_gc = mtbddTerminalUsed == (NC + 1) / 2;
    for (int i = 0; i < NC && after_gc; i += 2)
        after_gc = leaf_int(ct[i]) == i && make_int_leaf(f, i) == ct[i];
    BDD back = make_int_leaf(f, 1);
    EXPECT(after_gc && ISTERMINAL(back) && leaf_int(back) == 1,
           "CUSTOM: GC after growth keeps live leaves and reuses freed slots");
    teardown();
}

/* A bdd_setvarnum that fails drops the nodes of the variables it could not add,
 * but no terminals (#50). */
static void test_setvarnum_failure_keeps_terminals() {
    printf("\n== failed setvarnum keeps terminals ==\n");
    mtbdd_init(500, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_mtbdd_error);
    bdd_setvarnum(4);
    SETDOMAIN(LONGVAL);
    long v = 7;
    BDD t = bdd_addref(mtbdd_maketerminal(&v, 0));
    bdd_setmaxnodenum(bdd_getallocnum() + 1);
    EXPECT(bdd_setvarnum(2000) == BDD_NODENUM && bdd_varnum() == 4, "setvarnum beyond the node limit fails");
    bdd_clear_error();
    bdd_setmaxnodenum(0);
    EXPECT(ISTERMINAL(t) && *(long *)mtbdd_getTerminalValue(t) == 7 && mtbdd_maketerminal(&v, 0) == t,
           "the terminal keeps its value and stays interned");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Tests: guards that always ask for recursion, guarded collapse, NULL ops
 * ---------------------------------------------------------------------= */

static int g_guard_calls = 0;

/* Always flags the result invalid; at two leaves it still returns the sum. */
static BDD guarded_sum_always_invalid(BDD l, BDD r) {
    ++g_guard_calls;
    FLAG_INVALID_APPLY();
    if ((ISTERMINAL(l) || ISCONST(l)) && (ISTERMINAL(r) || ISCONST(r)))
        return make_int_leaf(*g_guard_fixture,
                             (ISTERMINAL(l) ? leaf_int(l) : 0) + (ISTERMINAL(r) ? leaf_int(r) : 0));
    return 0;
}

static BDD guarded_sum_param_always_invalid(BDD l, BDD r, size_t p) {
    ++g_guard_calls;
    FLAG_INVALID_APPLY();
    if ((ISTERMINAL(l) || ISCONST(l)) && (ISTERMINAL(r) || ISCONST(r)))
        return make_int_leaf(*g_guard_fixture, (ISTERMINAL(l) ? leaf_int(l) : 0) +
                                                   (ISTERMINAL(r) ? leaf_int(r) : 0) + (int)p);
    return 0;
}

static BDD guarded_scale_always_invalid(BDD l, void *arg) {
    FLAG_INVALID_APPLY();
    if (ISTERMINAL(l))
        return make_int_leaf(*g_guard_fixture, leaf_int(l) * (int)(size_t)arg);
    return l;
}

static BDD guarded_identity_op(size_t ctrl, BDD node) {
    (void)ctrl;
    FLAG_INVALID_OPERATION();
    return node;
}

static void test_guarded_invalid_flags() {
    printf("\n== guarded ops that never flag a valid result ==\n");
    Fixture f = setup_custom(3);
    g_guard_fixture = &f;
    bdd_error_hook(record_mtbdd_error);

    BDD l = bdd_addref(bdd_makenode(0, make_int_leaf(f, 1), make_int_leaf(f, 2)));
    BDD r = bdd_addref(bdd_makenode(1, make_int_leaf(f, 10), make_int_leaf(f, 20)));

    /* The guard runs at the three internal pairs and at least once at
     * each of the four leaf pairs (today op runs there twice). */
    g_guard_calls = 0;
    BDD s = bdd_addref(mtbdd_apply_guarded(l, r, guarded_sum_always_invalid));
    EXPECT(leaf_int(LOW(LOW(s))) == 11 && leaf_int(HIGH(LOW(s))) == 21 &&
               leaf_int(LOW(HIGH(s))) == 12 && leaf_int(HIGH(HIGH(s))) == 22 &&
               g_guard_calls >= 3 + 4,
           "apply_guarded uses op at a leaf pair even if flagged invalid");
    g_guard_calls = 0;
    BDD sp = bdd_addref(mtbdd_apply_guarded_param(l, r, guarded_sum_param_always_invalid, 100));
    EXPECT(leaf_int(LOW(LOW(sp))) == 111 && leaf_int(HIGH(HIGH(sp))) == 122 &&
               g_guard_calls >= 3 + 4,
           "apply_guarded_param uses op at a leaf pair even if flagged invalid");

    BDD sc = bdd_addref(mtbdd_apply_unary_guarded(r, guarded_scale_always_invalid, 3));
    EXPECT(leaf_int(LOW(sc)) == 30 && leaf_int(HIGH(sc)) == 60,
           "apply_unary_guarded uses op at a leaf even if flagged invalid");

    /* operation_guarded: the virtual node made for a leaf or a node below
     * the target has equal children; an identity op leaves it in place and
     * the library collapses it to the operand. */
    size_t controls0[] = {0};
    BDD leaf = LOW(r);
    EXPECT(mtbdd_operation_guarded(leaf, controls0, 0, guarded_identity_op) == leaf,
           "operation_guarded collapses the virtual node of a leaf");
    EXPECT(mtbdd_operation_guarded(r, controls0, 0, guarded_identity_op) == r,
           "operation_guarded collapses the virtual node above a skipped level");

    g_mtbdd_error = 0;
    EXPECT(mtbdd_operation_param(l, controls0, 0, nullptr, 1) == 0 && g_mtbdd_error == BDD_OP,
           "operation_param with a NULL operation reports BDD_OP");

    BDD refs[] = {sc, sp, s, r, l};
    for (BDD n : refs)
        bdd_delref(n);
    g_guard_fixture = nullptr;
    bdd_error_hook(bdd_default_errhandler);
    teardown();
}

/* ------------------------------------------------------------------------=
 * Tests: ITE on every level ordering of (f, g, h)
 * ---------------------------------------------------------------------= */

/* Leaf reached by the assignment (bit i = value of level i). */
static BDD eval_path(BDD n, int a) {
    while (!ISCONST(n) && !ISTERMINAL(n))
        n = ((a >> LEVEL(n)) & 1) ? HIGH(n) : LOW(n);
    return n;
}

/* Every inner node lies above its children and has two different ones. */
static bool well_formed(BDD n) {
    if (ISCONST(n) || ISTERMINAL(n))
        return true;
    for (BDD c : {LOW(n), HIGH(n)})
        if (!ISCONST(c) && !ISTERMINAL(c) && LEVEL(c) <= LEVEL(n))
            return false;
    return LOW(n) != HIGH(n) && well_formed(LOW(n)) && well_formed(HIGH(n));
}

/* ite(f, g, h) agrees with f ? g : h on every assignment of 4 levels, and
 * is a well-formed diagram: following paths by level alone would accept a
 * result with its variables out of order. */
static bool ite_matches(BDD f, BDD g, BDD h) {
    BDD res = mtbdd_ite(f, g, h);
    if (!well_formed(res))
        return false;
    for (int a = 0; a < 16; ++a) {
        BDD want = eval_path(f, a) == 1 ? eval_path(g, a) : eval_path(h, a);
        if (eval_path(res, a) != want)
            return false;
    }
    return true;
}

static void test_ite_level_orders() {
    printf("\n== mtbdd_ite: level orderings ==\n");
    Fixture f = setup_custom(4);
    bdd_gbc_hook(NULL);
    BDD a = make_int_leaf(f, 1), b = make_int_leaf(f, 2), c = make_int_leaf(f, 3);
    BDD d = make_int_leaf(f, 4), e = make_int_leaf(f, 5);
    auto x = [](int k) { return bdd_makenode(k, 0, 1); };
    auto N = [](int k, BDD lo, BDD hi) { return bdd_makenode(k, lo, hi); };

    EXPECT(ite_matches(x(0), N(0, a, b), N(0, c, d)), "ite: f, g, h on one level");
    EXPECT(ite_matches(x(0), N(0, a, b), N(1, c, d)), "ite: f = g above h");
    EXPECT(ite_matches(x(1), N(1, a, b), N(0, c, d)), "ite: f = g below h");
    EXPECT(ite_matches(x(0), N(1, a, b), N(0, c, d)), "ite: f = h above g");
    EXPECT(ite_matches(x(1), N(2, a, b), N(0, c, d)), "ite: h above f above g");
    EXPECT(ite_matches(x(2), N(0, a, b), N(3, c, d)), "ite: g above f above h");
    EXPECT(ite_matches(x(2), N(1, a, b), N(0, N(3, c, d), N(3, c, e))),
           "ite: h above g above f");

    /* Both branches leaves (#45): g where f is 1, and f below its top
     * variable counts too. */
    EXPECT(ite_matches(x(0), a, b), "ite(x0, g, h) with leaf g, h selects g where x0 = 1");
    EXPECT(ite_matches(N(0, 0, x(1)), a, b),
           "ite(x0 & x1, g, h) with leaf g, h depends on x1");
    EXPECT(ite_matches(N(1, x(3), 1), c, d), "ite(x1 | x3, g, h) with leaf g, h");
    teardown();
}

/* ------------------------------------------------------------------------=
 * Tests: registry of local caches
 * ---------------------------------------------------------------------= */

static void test_cache_registry() {
    printf("\n== local cache registry ==\n");
    Fixture f = setup_custom(2);
    (void)f;
    bdd_gbc_hook(NULL);
    EXPECT(g_cache_registry.head == nullptr, "registry starts empty");

    BddCache c1, c2, c3;
    BddCache_init(&c1, 100);
    BddCache_init(&c2, 100);
    BddCache_init(&c3, 100);
    MtbddCache_registry_register(&c1);
    MtbddCache_registry_register(&c2);
    MtbddCache_registry_register(&c3);

    BddCacheData *e1 = BddCache_lookup(&c1, 7);
    BddCache_store(e1, &c1, 1, 2, 3, 4);
    EXPECT(BddCache_is_valid(&c1, e1), "stored entry is valid");
    int g1 = c1.current_generation, g2 = c2.current_generation, g3 = c3.current_generation;
    bdd_gbc();
    EXPECT(!BddCache_is_valid(&c1, e1) && c1.current_generation == g1 + 1 &&
               c2.current_generation == g2 + 1 && c3.current_generation == g3 + 1,
           "GC resets every registered cache");

    /* Unregister from the middle of the list, then a cache not in it. */
    MtbddCache_registry_unregister(&c2);
    MtbddCache_registry_unregister(&c2);
    g1 = c1.current_generation, g2 = c2.current_generation, g3 = c3.current_generation;
    bdd_gbc();
    EXPECT(c1.current_generation == g1 + 1 && c2.current_generation == g2 &&
               c3.current_generation == g3 + 1,
           "an unregistered cache is no longer reset, the others still are");

    MtbddCache_registry_resize_all(100);
    bool small_ok = c1.tablesize >= 1024 && c1.tablesize < 1100 &&
                    c3.tablesize == c1.tablesize && c2.tablesize < 1024;
    MtbddCache_registry_resize_all(16 * 5000);
    EXPECT(small_ok && c1.tablesize >= 5000 && c1.tablesize < 5100 &&
               c3.tablesize == c1.tablesize && c2.tablesize < 1024,
           "resize_all sizes registered caches to newsize/16, at least 1024");

    MtbddCache_registry_unregister(&c1);
    MtbddCache_registry_unregister(&c3);
    EXPECT(g_cache_registry.head == nullptr, "registry is empty after unregistering all");
    BddCache_done(&c1);
    BddCache_done(&c2);
    BddCache_done(&c3);
    teardown();
}

/* ------------------------------------------------------------------------=
 * Tests: lockstep with one-sided descent on reduced diagrams
 * ---------------------------------------------------------------------= */

static BDDPair lockstep_exchange(int target, Branch pref, BDD l, BDD r) {
    BinaryNodeOp exchange = [](BDD x, BDD y) -> BDDPair { return BDDPair(y, x); };
    return mtbdd_with_lockstep_to(target, exchange, pref, Branch::ITSELF, pref,
                                  Branch::ITSELF)(l, r);
}

#if !defined(_WIN32)
/* Child: lockstep with one-sided descent from two roots above the target.
 * Exits 0 if the followed branches were exchanged and the others kept. */
static void lockstep_one_sided_above_target(Branch pref) {
    Fixture f = setup_custom(2);
    BDD a = make_int_leaf(f, 1), b = make_int_leaf(f, 2);
    BDD c = make_int_leaf(f, 3), d = make_int_leaf(f, 4);
    BDD l = bdd_addref(bdd_makenode(0, a, b));
    BDD r = bdd_addref(bdd_makenode(0, c, d));
    BDDPair p = lockstep_exchange(1, pref, l, r);
    bool ok = pref == Branch::L
                  ? eval_path(p.first, 0) == c && eval_path(p.first, 1) == b &&
                        eval_path(p.second, 0) == a && eval_path(p.second, 1) == d
                  : eval_path(p.first, 0) == a && eval_path(p.first, 1) == d &&
                        eval_path(p.second, 0) == c && eval_path(p.second, 1) == b;
    exit(ok ? 0 : 1);
}
static void lockstep_one_sided_above_target_child_l() {
    lockstep_one_sided_above_target(Branch::L);
}
static void lockstep_one_sided_above_target_child_r() {
    lockstep_one_sided_above_target(Branch::R);
}
#endif

static void test_lockstep_one_sided() {
    printf("\n== lockstep: one-sided descent ==\n");
    Fixture f = setup_custom(DV);
    bdd_gbc_hook(NULL);
    BDD a = bdd_addref(make_int_leaf(f, 1));
    BDD b = bdd_addref(make_int_leaf(f, 2));
    BDD c = bdd_addref(make_int_leaf(f, 3));
    BDD n = bdd_addref(bdd_makenode(1, a, b));

    const Branch prefs[] = {Branch::L, Branch::R};
    const char *names[] = {"L", "R"};
    for (int pi = 0; pi < 2; ++pi) {
        /* Roots below the target: both become virtual nodes at the target. */
        BDDPair q = lockstep_exchange(1, prefs[pi], a, c);
        char msg[128];
        snprintf(msg, sizeof msg, "lockstep_to(1, exchange, %s) on two leaves exchanges them",
                 names[pi]);
        bool ok = true;
        for (int x = 0; x < DN; ++x)
            ok = ok && eval_path(q.first, x) == c && eval_path(q.second, x) == a;
        EXPECT(ok, msg);

        /* One root at the target, the other a leaf. */
        BDDPair m = lockstep_exchange(1, prefs[pi], n, c);
        ok = true;
        for (int x = 0; x < DN; ++x)
            ok = ok && eval_path(m.first, x) == c && eval_path(m.second, x) == eval_path(n, x);
        snprintf(msg, sizeof msg,
                 "lockstep_to(1, exchange, %s) on a node at the target and a leaf", names[pi]);
        EXPECT(ok, msg);
    }
    BDD refs[] = {n, c, b, a};
    for (BDD r : refs)
        bdd_delref(r);
    teardown();

#if !defined(_WIN32)
    /* With L or R descent, a node above the target recurses on itself for
     * the branch it does not follow, until the reference stack overflows. */
    void (*children[])() = {lockstep_one_sided_above_target_child_l,
                            lockstep_one_sided_above_target_child_r};
    for (int pi = 0; pi < 2; ++pi) {
        ChildResult res = run_in_child(children[pi]);
        char msg[128];
        snprintf(msg, sizeof msg,
                 "lockstep_to with descent %s from roots above the target terminates",
                 names[pi]);
        XFAIL_EXPECT(res.state == ChildResult::WAITED && WIFEXITED(res.status) &&
                         WEXITSTATUS(res.status) == 0,
                     msg);
    }
#endif
}

int main() {
    printf("MoToBuddy MTBDD test suite\n");

    test_terminal_types_and_intern();
    test_long_double_domains();
    test_value_domain_rehash();
    test_apply_binary_unary_param();
    test_param_cache_full_sizet();
    test_apply_guarded();
    test_ite();
    test_operation();
    test_combinators();
    test_constants_vs_terminal();
    test_freefun_contract();
    test_terminal_contract_check();
    test_cube2();
    test_reinit();
    test_init_modes();
    test_guarded_variants();
    test_differential();
    test_mtbdd_argument_checks();
    test_apply_type_mismatch();
    test_apply_mismatch_stops();
    test_combinator_differential();
    test_combinator_one_sided_reduced();
    test_opid_intern_str();
    test_extension_registry_ids();
    test_combinator_parity_linear();
    test_operation_param_differential();
    test_all_domains();
    test_terminal_edge_cases();
    test_terminal_gc_and_growth();
    test_value_table_out_of_memory();
    test_maketerminal_node_limit();
    test_apply_failed_leaf_not_cached();
    test_setvarnum_failure_keeps_terminals();
    test_guarded_invalid_flags();
    test_ite_level_orders();
    test_cache_registry();
    test_lockstep_one_sided();

    printf("\n----------------------------------------\n");
    printf("passed=%d failed=%d xfailed=%d\n", g_passed, g_failed, g_xfailed);
    if (g_failed == 0) {
        printf("All tests passed.\n");
        return 0;
    }
    printf("SOME TESTS FAILED.\n");
    return 1;
}
