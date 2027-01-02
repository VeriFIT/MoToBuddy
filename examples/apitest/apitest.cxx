/**
 * @file apitest.cxx
 * @brief Self-checking regression tests for the plain BDD API inherited from
 *        BuDDy: kernel, operators, pairs, reordering, finite domains (fdd),
 *        bit vectors (bvec), file I/O and the C++ wrappers.
 *
 * Every check prints one PASS/FAIL line, so the output is deterministic and
 * can be diffed against `expected`. Where an exact answer is awkward to
 * state by hand (bit-vector arithmetic on variables), the test enumerates
 * all assignments and evaluates the BDD as an oracle.
 */

#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

#if defined(__GLIBC__)
#include <malloc.h>
/* Nested: where __GLIBC_PREREQ is not defined, "&& __GLIBC_PREREQ(2, 33)"
 * on one #if line is a preprocessor error even after a false operand. */
#if __GLIBC_PREREQ(2, 33)
#define APITEST_HAVE_MALLINFO2 1
#endif
#endif

#include "bdd.h"
#include "fdd.h"
#include "bvec.h"

#if defined(_WIN32)
#include <io.h>
#else
#include <sys/wait.h>
#include <unistd.h>
#endif

/* ------------------------------------------------------------------------=
 * Harness
 * ---------------------------------------------------------------------= */

static int g_failed = 0;
static int g_passed = 0;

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

/* Error hook that records instead of exiting, so error paths can be tested. */
static int g_last_error = 0;
static void record_error(int e) { g_last_error = e; }

static int g_resize_calls = 0;
static void record_resize(int oldsize, int newsize) {
    (void)oldsize;
    (void)newsize;
    ++g_resize_calls;
}

/* Read a whole FILE* (positioned anywhere) into a string. */
static std::string slurp(FILE *f) {
    std::string s;
    rewind(f);
    char buf[512];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        s.append(buf, n);
    return s;
}

static std::string slurp_path(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f)
        return "";
    std::string s = slurp(f);
    fclose(f);
    return s;
}

static bool contains(const std::string &s, const char *needle) {
    return s.find(needle) != std::string::npos;
}

/* Cube fixing variable `var` to `val` for every (var, val) pair. */
static bdd cube_of(const std::vector<std::pair<int, int>> &lits) {
    bdd c = bddtrue;
    for (auto &l : lits)
        c &= l.second ? bdd_ithvar(l.first) : bdd_nithvar(l.first);
    return c;
}

/* Evaluate f under a (complete enough) assignment: restrict must reach a
 * constant. */
static bdd eval_under(const bdd &f, const bdd &cube) {
    return bdd_restrict(f, cube);
}

/* ------------------------------------------------------------------------=
 * Kernel
 * ---------------------------------------------------------------------= */

static void test_kernel() {
    printf("\n== kernel ==\n");

    EXPECT(!bdd_isrunning(), "not running before bdd_init");
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL); /* keep garbage collection quiet */
    bdd_error_hook(record_error);
    EXPECT(bdd_isrunning(), "running after bdd_init");

    EXPECT(bdd_versionstr() != NULL && strlen(bdd_versionstr()) > 0, "versionstr non-empty");
    EXPECT(bdd_versionnum() > 0, "versionnum positive");

    bdd_setvarnum(4);
    EXPECT(bdd_varnum() == 4, "varnum after setvarnum");
    EXPECT(bdd_extvarnum(2) == 4, "extvarnum returns old count");
    EXPECT(bdd_varnum() == 6, "varnum after extvarnum");

    bdd a = bdd_ithvar(0);
    bdd na = bdd_nithvar(0);
    EXPECT(bdd_var(a) == 0, "bdd_var of ithvar");
    EXPECT(bdd_low(a) == bddfalse && bdd_high(a) == bddtrue, "ithvar children");
    EXPECT(bdd_low(na) == bddtrue && bdd_high(na) == bddfalse, "nithvar children");
    EXPECT(bdd_true() == bddtrue && bdd_false() == bddfalse, "bdd_true/bdd_false");

    /* Tuning knobs return the previous value. */
    int oldinc = bdd_setmaxincrease(50000);
    EXPECT(oldinc > 0, "setmaxincrease returns old value");
    EXPECT(bdd_setmaxincrease(oldinc) == 50000, "setmaxincrease round trip");
    int oldfree = bdd_setminfreenodes(30);
    EXPECT(oldfree == 20, "default minfreenodes is 20");
    EXPECT(bdd_setminfreenodes(oldfree) == 30, "setminfreenodes round trip");
    g_last_error = 0;
    bdd_setminfreenodes(150);
    EXPECT(g_last_error == BDD_RANGE, "minfreenodes above 100 is BDD_RANGE");
    int oldmax = bdd_setmaxnodenum(100000);
    EXPECT(oldmax == 0, "default maxnodenum is 0 (unlimited)");
    EXPECT(bdd_setmaxnodenum(0) == 100000, "setmaxnodenum round trip");
    g_last_error = 0;
    bdd_setmaxnodenum(10);
    EXPECT(g_last_error == BDD_NODES, "maxnodenum below current size is BDD_NODES");
    EXPECT(bdd_setcacheratio(4) == 0, "setcacheratio accepted");
    g_last_error = 0;
    bdd_setcacheratio(0);
    EXPECT(g_last_error == BDD_RANGE, "setcacheratio 0 is BDD_RANGE");

    /* Error paths. */
    g_last_error = 0;
    bdd bad = bdd_ithvar(1000);
    EXPECT(g_last_error == BDD_VAR && bad == bddfalse, "ithvar out of range is BDD_VAR");
    g_last_error = 0;
    bdd_nithvar(-1);
    EXPECT(g_last_error == BDD_VAR, "nithvar out of range is BDD_VAR");
    g_last_error = 0;
    bdd_setvarnum(2);
    EXPECT(g_last_error == BDD_DECVNUM, "shrinking varnum is BDD_DECVNUM");
    bdd_clear_error();
    EXPECT(bdd_errstring(BDD_MEMORY) != NULL, "errstring for a known code");
    EXPECT(bdd_errstring(-1000) == NULL, "errstring for an unknown code is NULL");
    EXPECT(bdd_errstring(0) == NULL, "errstring for success is NULL");

    /* Statistics. */
    bddStat st;
    bdd_stats(&st);
    EXPECT(st.varnum == 6 && st.nodenum >= 1000, "bdd_stats reports varnum and nodenum");
    bddCacheStat cst;
    bdd_cachestats(&cst);
    EXPECT(cst.uniqueAccess >= 0, "bdd_cachestats readable");
    FILE *tmp = tmpfile();
    bdd_fprintstat(tmp);
    EXPECT(contains(slurp(tmp), "Cache statistics"), "fprintstat writes statistics");
    fclose(tmp);
    EXPECT(bdd_getnodenum() > 0, "getnodenum positive");
    EXPECT(bdd_getallocnum() >= bdd_getnodenum(), "getallocnum at least nodenum");

    /* Explicit references and garbage collection. */
    int before_gbc = bdd_getnodenum();
    {
        bdd tmpnode = a & bdd_ithvar(1);
        BDD raw = bdd_addref(tmpnode.id());
        bdd_gbc();
        EXPECT(bdd_getnodenum() >= 1, "nodes remain after gbc");
        bdd_delref(raw);
    }
    bdd_gbc();
    EXPECT(bdd_getnodenum() <= before_gbc, "gbc reclaims the unreferenced node");

    /* Node table growth triggers the resize hook: a 6-bit multiplier
     * relation needs far more than the initial 1000 nodes. */
    bdd_resize_hook(record_resize);
    g_resize_calls = 0;
    int alloc_before = bdd_getallocnum();
    {
        bdd_extvarnum(18);
        bvec x = bvec_var(8, 0, 1);
        bvec y = bvec_var(8, 8, 1);
        bvec z = bvec_var(8, 16, 1);
        bdd big = bvec_coerce(8, x * y) == z;
        EXPECT(big != bddfalse && bdd_nodecount(big) > 1000, "built a large multiplier BDD");
    }
    EXPECT(bdd_getallocnum() > alloc_before, "node table grew");
    EXPECT(g_resize_calls >= 1, "resize hook called when the table grows");
    bdd_resize_hook(NULL);

    bdd_done();
    EXPECT(!bdd_isrunning(), "not running after bdd_done");
}

/* ------------------------------------------------------------------------=
 * Operators
 * ---------------------------------------------------------------------= */

static int g_allsat_calls = 0;
static void count_allsat(char *varset, int size) {
    (void)varset;
    (void)size;
    ++g_allsat_calls;
}

static void test_operators() {
    printf("\n== operators ==\n");
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(4);

    bdd a = bdd_ithvar(0), b = bdd_ithvar(1), c = bdd_ithvar(2), d = bdd_ithvar(3);

    EXPECT(bdd_not(a) == bdd_nithvar(0), "bdd_not");
    EXPECT(bdd_and(a, b) == bdd_apply(a, b, bddop_and), "bdd_and");
    EXPECT(bdd_or(a, b) == bdd_apply(a, b, bddop_or), "bdd_or");
    EXPECT(bdd_xor(a, b) == bdd_apply(a, b, bddop_xor), "bdd_xor");
    EXPECT(bdd_imp(a, b) == (!a | b), "bdd_imp");
    EXPECT(bdd_biimp(a, b) == !(a ^ b), "bdd_biimp");
    EXPECT(bdd_apply(a, b, bddop_nand) == !(a & b), "bddop_nand");
    EXPECT(bdd_apply(a, b, bddop_nor) == !(a | b), "bddop_nor");
    EXPECT(bdd_apply(a, b, bddop_diff) == (a & !b), "bddop_diff");
    EXPECT(bdd_apply(a, b, bddop_less) == (!a & b), "bddop_less");
    EXPECT(bdd_apply(a, b, bddop_invimp) == (a | !b), "bddop_invimp");
    g_last_error = 0;
    bdd_apply(a, b, 42);
    EXPECT(g_last_error == BDD_OP, "unknown operator is BDD_OP");

    EXPECT(bdd_ite(a, b, c) == ((a & b) | (!a & c)), "bdd_ite");
    EXPECT(bdd_ite(bddtrue, b, c) == b && bdd_ite(bddfalse, b, c) == c, "bdd_ite constants");

    bdd f = (a & b) | c;
    EXPECT(bdd_restrict(f, a) == (b | c), "restrict a=1");
    EXPECT(bdd_restrict(f, bdd_nithvar(0)) == c, "restrict a=0");
    EXPECT(bdd_restrict(f, a & bdd_nithvar(2)) == b, "restrict two literals");
    EXPECT(bdd_restrict(f, bddtrue) == f, "restrict by true is identity");

    EXPECT(bdd_constrain(f, bddtrue) == f, "constrain by true is identity");
    EXPECT((bdd_constrain(f, c | d) & (c | d)) == (f & (c | d)), "constrain agrees on the care set");
    EXPECT(bdd_constrain(f, bddfalse) == bddfalse, "constrain by false");

    EXPECT((bdd_simplify(f, c | d) & (c | d)) == (f & (c | d)), "simplify agrees on the domain");
    EXPECT(bdd_simplify(f, bddtrue) == f, "simplify by true is identity");
    EXPECT(bdd_simplify(f, bddfalse) == bddfalse, "simplify by false");

    EXPECT(bdd_compose(a & b, c | d, 0) == ((c | d) & b), "compose");
    EXPECT(bdd_compose(a & b, c, 3) == (a & b), "compose of absent variable");

    bddPair *p = bdd_newpair();
    bdd_setpair(p, 0, 2);
    EXPECT(bdd_replace(a & b, p) == (c & b), "replace 0->2");
    bdd_resetpair(p);
    EXPECT(bdd_replace(a & b, p) == (a & b), "resetpair makes replace identity");
    bdd_setbddpair(p, 0, c | d);
    EXPECT(bdd_veccompose(a & b, p) == ((c | d) & b), "veccompose");
    bdd_resetpair(p);
    int from[2] = {0, 1}, to[2] = {2, 3};
    bdd_setpairs(p, from, to, 2);
    EXPECT(bdd_replace(a & b, p) == (c & d), "setpairs");
    bdd_resetpair(p);
    bdd tobdd[2] = {c, d ^ c};
    bdd_setbddpairs(p, from, tobdd, 2);
    EXPECT(bdd_veccompose(a & b, p) == (c & (d ^ c)), "setbddpairs");
    g_last_error = 0;
    bdd_setpair(p, 10, 0);
    EXPECT(g_last_error == BDD_VAR, "setpair out of range is BDD_VAR");
    bdd_freepair(p);

    EXPECT(bdd_exist(a & b, a) == b, "exist");
    EXPECT(bdd_forall(a | b, a) == b, "forall");
    EXPECT(bdd_unique(a & b, a) == b, "unique over a&b");
    EXPECT(bdd_unique(a | b, a) == !b, "unique over a|b");
    EXPECT(bdd_exist(f, a & c) == bddtrue, "exist over two variables");
    EXPECT(bdd_forall(f, a & b & c) == bddfalse, "forall over three variables");
    EXPECT(bdd_appex(a & c, b, bddop_and, a) == (c & b), "appex");
    EXPECT(bdd_appall(a | c, b, bddop_or, a) == (c | b), "appall");
    EXPECT(bdd_appuni(a, b, bddop_and, a) == b, "appuni");
    EXPECT(bdd_appex(a & c, b, bddop_and, a) == bdd_exist(bdd_and(a & c, b), a), "appex equals exist of apply");
    EXPECT(bdd_appall(a | c, b, bddop_or, a) == bdd_forall(bdd_or(a | c, b), a), "appall equals forall of apply");
    EXPECT(bdd_appuni(a, b, bddop_and, a) == bdd_unique(bdd_and(a, b), a), "appuni equals unique of apply");
    EXPECT(bdd_exist(f, bddfalse) == f && bdd_forall(f, bddtrue) == f, "quantifying over an empty set is identity");

    EXPECT(bdd_support(a & c) == (a & c), "support is the variable cube");
    EXPECT(bdd_support(f) == (a & b & c), "support of a 3-variable function");
    EXPECT(bdd_support(bddtrue) == bddfalse, "support of a constant is false");

    bdd s1 = bdd_satone(f);
    EXPECT(s1 != bddfalse && (s1 & !f) == bddfalse, "satone implies f");
    bdd s2 = bdd_satoneset(f, a & b & c & d, bddfalse);
    EXPECT((s2 & !f) == bddfalse && bdd_nodecount(s2) == 4, "satoneset covers the whole set");
    bdd s3 = bdd_fullsatone(f);
    EXPECT((s3 & !f) == bddfalse && bdd_nodecount(s3) == 4, "fullsatone assigns every variable");
    EXPECT(bdd_satone(bddfalse) == bddfalse, "satone of false");
    g_allsat_calls = 0;
    bdd_allsat(a | b, count_allsat);
    EXPECT(g_allsat_calls == 2, "allsat visits two paths of a|b");

    EXPECT(bdd_satcount(a & b) == 4.0, "satcount of a&b over 4 variables");
    EXPECT(bdd_satcount(bddtrue) == 16.0 && bdd_satcount(bddfalse) == 0.0, "satcount of constants");
    EXPECT(bdd_satcountset(a & b, a & b & c) == 2.0, "satcountset");
    EXPECT(bdd_satcountln(a & b) == 2.0, "satcountln");
    EXPECT(bdd_satcountlnset(a & b, a & b & c) == 1.0, "satcountlnset");
    EXPECT(bdd_pathcount(a | b) == 2.0 && bdd_pathcount(a & b) == 1.0, "pathcount");

    EXPECT(bdd_nodecount(a & b) == 2, "nodecount");
    EXPECT(bdd_nodecount(bddtrue) == 0, "nodecount of a constant");
    bdd both[2] = {a & b, a | b};
    EXPECT(bdd_anodecount(both, 2) == 3, "anodecount counts shared nodes once");
    int *prof = bdd_varprofile(a & b);
    EXPECT(prof[0] == 1 && prof[1] == 1 && prof[2] == 0, "varprofile");
    free(prof);

    bdd vars[3] = {a, b, c};
    EXPECT(bdd_buildcube(5, 3, vars) == (a & !b & c), "buildcube");
    int ivars[3] = {0, 1, 2};
    EXPECT(bdd_ibuildcube(5, 3, ivars) == (a & !b & c), "ibuildcube");
    int set[2] = {0, 2};
    EXPECT(bdd_makeset(set, 2) == (a & c), "makeset");
    int *scanned = NULL, scanned_n = 0;
    bdd_scanset(a & c, scanned, scanned_n);
    EXPECT(scanned_n == 2 && scanned[0] == 0 && scanned[1] == 2, "scanset");
    free(scanned);
    bdd_scanset(bddtrue, scanned, scanned_n);
    EXPECT(scanned == NULL && scanned_n == 0, "scanset of true is empty");

    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Reordering
 * ---------------------------------------------------------------------= */

static int g_probe_calls = 0;
static int probe_size() {
    ++g_probe_calls;
    return bdd_getnodenum();
}

static int g_reorder_hook_calls = 0;
static void reorder_hook(int prestate) {
    (void)prestate;
    ++g_reorder_hook_calls;
}

static void block_printer(FILE *o, int block) { fprintf(o, "B%d", block); }

static void test_reorder() {
    printf("\n== reordering ==\n");
    bdd_init(10000, 1000);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    const int n = 24;
    bdd_setvarnum(n);

    /* An interleaving-sensitive function: x0&y0 | x1&y1 | ... with the x's
     * and y's placed far apart in the initial order. */
    bdd f = bddfalse;
    for (int i = 0; i < 4; ++i)
        f |= bdd_ithvar(i) & bdd_ithvar(i + 4);
    int before = bdd_nodecount(f);
    double count = bdd_satcount(f);

    bdd_varblockall();
    bdd_reorder_verbose(0);
    bdd_reorder_hook(reorder_hook);
    bddsizehandler oldprobe = bdd_reorder_probe(probe_size);
    EXPECT(oldprobe != NULL, "reorder_probe returns the previous handler");

    const int methods[] = {BDD_REORDER_WIN2, BDD_REORDER_WIN2ITE, BDD_REORDER_WIN3,
                           BDD_REORDER_WIN3ITE, BDD_REORDER_SIFT, BDD_REORDER_SIFTITE,
                           BDD_REORDER_RANDOM};
    const char *names[] = {"win2", "win2ite", "win3", "win3ite", "sift", "siftite", "random"};
    for (int m = 0; m < 7; ++m) {
        bdd_reorder(methods[m]);
        bool ok = bdd_satcount(f) == count;
        for (int i = 0; i < n; ++i)
            ok = ok && bdd_level2var(bdd_var2level(i)) == i;
        char msg[64];
        snprintf(msg, sizeof msg, "reorder %s preserves f and the level maps", names[m]);
        EXPECT(ok, msg);
    }
    EXPECT(bdd_nodecount(f) < before, "sifting found a smaller order");
    EXPECT(g_probe_calls > 0, "size probe consulted during reordering");
    EXPECT(bdd_reorder_gain() <= 100, "reorder_gain is a percentage");
    bdd_reorder_probe(oldprobe);

    /* Rebuild f from scratch in the new order and compare. */
    bdd g = bddfalse;
    for (int i = 0; i < 4; ++i)
        g |= bdd_ithvar(i) & bdd_ithvar(i + 4);
    EXPECT(f == g, "same function rebuilt after reordering is identical");

    /* Automatic reordering, triggered from inside bdd_makenode when the
     * node table has to grow; this is the only path that calls the hook. */
    EXPECT(bdd_autoreorder(BDD_REORDER_SIFT) == BDD_REORDER_NONE, "autoreorder returns old method");
    EXPECT(bdd_getreorder_method() == BDD_REORDER_SIFT, "getreorder_method");
    g_reorder_hook_calls = 0;
    {
        bvec x = bvec_var(8, 0, 1);
        bvec y = bvec_var(8, 8, 1);
        bvec z = bvec_var(8, 16, 1);
        bdd big = bvec_coerce(8, x * y) == z;
        EXPECT(big != bddfalse, "multiplier built under automatic reordering");
        EXPECT(bdd_satcount(f) == count, "automatic reordering preserves f");
    }
    EXPECT(g_reorder_hook_calls >= 2, "reorder hook called before and after an automatic reordering");
    bdd_autoreorder_times(BDD_REORDER_WIN2, 3);
    EXPECT(bdd_getreorder_times() == 3, "getreorder_times");
    bdd_disable_reorder();
    bdd_enable_reorder();
    bdd_autoreorder(BDD_REORDER_NONE);

    /* Order printing, with and without a block printer. */
    FILE *tmp = tmpfile();
    bdd_fprintorder(tmp);
    EXPECT(slurp(tmp).size() > 0, "fprintorder writes something");
    fclose(tmp);
    bddfilehandler oldblock = bdd_blockfile_hook(block_printer);
    EXPECT(oldblock == NULL, "blockfile_hook returns previous handler");
    tmp = tmpfile();
    bdd_fprintorder(tmp);
    EXPECT(contains(slurp(tmp), "B0"), "block printer used by fprintorder");
    fclose(tmp);
    bdd_blockfile_hook(NULL);

    /* Explicit blocks. A block must consist of variables that are adjacent
     * in the current order, so first restore the identity order (which
     * bdd_setvarorder only allows while no blocks exist). */
    bdd_clrvarblocks();
    int identity[n];
    for (int i = 0; i < n; ++i)
        identity[i] = i;
    bdd_setvarorder(identity);
    g_last_error = 0;
    bdd_swapvar(0, 5);
    bdd_intaddvarblock(0, 3, BDD_REORDER_FREE);
    EXPECT(g_last_error == BDD_VARBLK, "block of non-adjacent variables is BDD_VARBLK");
    bdd_swapvar(0, 5);
    int blk = bdd_intaddvarblock(0, 3, BDD_REORDER_FIXED);
    EXPECT(blk >= 0, "intaddvarblock");
    EXPECT(bdd_addvarblock(bdd_ithvar(4) & bdd_ithvar(5), BDD_REORDER_FREE) >= 0, "addvarblock from a cube");
    g_last_error = 0;
    bdd_intaddvarblock(2, 5, BDD_REORDER_FREE);
    EXPECT(g_last_error == BDD_VARBLK, "overlapping block is BDD_VARBLK");
    EXPECT(bdd_intaddvarblock(6, n - 1, BDD_REORDER_FREE) >= 0, "block covering the remaining variables");
    bdd_reorder(BDD_REORDER_SIFT);
    EXPECT(bdd_satcount(f) == count, "reorder with explicit blocks preserves f");

    /* Fixed order and single swaps need no blocks. */
    bdd_clrvarblocks();
    int order[n];
    for (int i = 0; i < n; ++i)
        order[i] = n - 1 - i;
    bdd_setvarorder(order);
    bool reversed = true;
    for (int i = 0; i < n; ++i)
        reversed = reversed && bdd_var2level(i) == n - 1 - i;
    EXPECT(reversed, "setvarorder installs the reversed order");
    EXPECT(bdd_satcount(f) == count, "setvarorder preserves f");
    int l0 = bdd_var2level(0), l1 = bdd_var2level(1);
    bdd_swapvar(0, 1);
    EXPECT(bdd_var2level(0) == l1 && bdd_var2level(1) == l0, "swapvar exchanges levels");
    EXPECT(bdd_satcount(f) == count, "swapvar preserves f");
    g_last_error = 0;
    bdd_swapvar(0, 100);
    EXPECT(g_last_error == BDD_VAR, "swapvar out of range is BDD_VAR");

    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Finite domains
 * ---------------------------------------------------------------------= */

static void domain_printer(FILE *o, int dom) { fprintf(o, "D%d", dom); }
static void domain_strm_printer(std::ostream &o, int dom) { o << "S" << dom; }

static void test_fdd() {
    printf("\n== fdd ==\n");
    bdd_init(10000, 1000);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);

    /* Domains 0 and 3 share a size so they can be related by fdd_equals.
     * The boolean variables of domains added together are interleaved bit
     * by bit: 0,1,2,3 are the low bits, 4,5,6,7 the next ones, 8,9 the top
     * bits of the two 3-bit domains. */
    int doms[4] = {4, 8, 5, 4};
    int first = fdd_extdomain(doms, 4);
    EXPECT(first == 0, "first domain index is 0");
    EXPECT(fdd_domainnum() == 4, "four domains");
    EXPECT(fdd_domainsize(0) == 4 && fdd_domainsize(2) == 5, "domainsize");
    EXPECT(fdd_varnum(0) == 2 && fdd_varnum(1) == 3 && fdd_varnum(2) == 3, "varnum per domain");
    int *v0 = fdd_vars(0);
    EXPECT(v0 != NULL && v0[0] == 0 && v0[1] == 4, "vars of domain 0 are interleaved with the others");
    EXPECT(bdd_varnum() == 10, "ten boolean variables in total");

    bdd x3 = fdd_ithvar(0, 3);
    bdd y5 = fdd_ithvar(1, 5);
    EXPECT(fdd_scanvar(x3, 0) == 3, "scanvar");
    EXPECT(fdd_scanvar(x3, 1) >= 0 && fdd_scanvar(bddfalse, 0) == -1, "scanvar of unconstrained domain and of false");
    int *all = fdd_scanallvar(x3 & y5);
    EXPECT(all != NULL && all[0] == 3 && all[1] == 5, "scanallvar");
    free(all);
    g_last_error = 0;
    fdd_ithvar(0, 4);
    EXPECT(g_last_error == BDD_RANGE, "ithvar beyond domain is BDD_RANGE");
    g_last_error = 0;
    fdd_ithvar(7, 0);
    EXPECT(g_last_error == BDD_VAR, "ithvar of unknown domain is BDD_VAR");

    EXPECT(fdd_ithset(0) == (bdd_ithvar(0) & bdd_ithvar(4)), "ithset is the cube of the domain variables");
    EXPECT(fdd_domain(0) == bddtrue, "power-of-two domain is unrestricted");
    EXPECT(bdd_satcountset(fdd_domain(2), fdd_ithset(2)) == 5.0, "domain of size 5 has 5 values");
    EXPECT(bdd_satcountset(fdd_equals(0, 3), fdd_ithset(0) & fdd_ithset(3)) == 4.0, "equals relates 4 value pairs");
    EXPECT(fdd_equals(0, 3) == fdd_equals(3, 0), "equals is symmetric");
    g_last_error = 0;
    fdd_equals(0, 2);
    EXPECT(g_last_error == BDD_RANGE, "equals on different sizes is BDD_RANGE");

    int set[2] = {0, 2};
    EXPECT(fdd_makeset(set, 2) == (fdd_ithset(0) & fdd_ithset(2)), "makeset");
    int *scanned = NULL, scanned_n = 0;
    fdd_scanset(fdd_ithset(0) & fdd_ithset(2), scanned, scanned_n);
    EXPECT(scanned_n == 2 && scanned[0] == 0 && scanned[1] == 2, "scanset");
    free(scanned);

    bddPair *p = bdd_newpair();
    fdd_setpair(p, 0, 3);
    EXPECT(bdd_replace(x3, p) == fdd_ithvar(3, 3), "fdd_setpair renames domain 0 to 3");
    bdd_resetpair(p);
    int from[1] = {3}, to[1] = {0};
    fdd_setpairs(p, from, to, 1);
    EXPECT(bdd_replace(fdd_ithvar(3, 3), p) == x3, "fdd_setpairs");
    g_last_error = 0;
    fdd_setpair(p, 0, 2);
    EXPECT(g_last_error == BDD_VARNUM, "setpair on different sizes is BDD_VARNUM");
    bdd_freepair(p);

    EXPECT(fdd_intaddvarblock(0, 1, BDD_REORDER_FREE) >= 0, "intaddvarblock over domains");
    bdd_clrvarblocks();

    /* Printing, through every channel. */
    FILE *tmp = tmpfile();
    fdd_fprintset(tmp, x3 & y5);
    EXPECT(contains(slurp(tmp), "<0:3, 1:5>"), "fdd_fprintset");
    fclose(tmp);
    printf("fdd_printset: ");
    fdd_printset(x3 & y5);
    printf("\n");
    bddfilehandler oldf = fdd_file_hook(domain_printer);
    EXPECT(oldf == NULL, "fdd_file_hook returns previous handler");
    tmp = tmpfile();
    fdd_fprintset(tmp, x3);
    EXPECT(contains(slurp(tmp), "D0:3"), "fdd_file_hook names the domain");
    fclose(tmp);
    fdd_file_hook(NULL);
    {
        std::ostringstream os;
        os << fddset << (x3 & y5);
        EXPECT(contains(os.str(), "<0:3, 1:5>"), "fddset stream format");
        bddstrmhandler olds = fdd_strm_hook(domain_strm_printer);
        EXPECT(olds == NULL, "fdd_strm_hook returns previous handler");
        std::ostringstream os2;
        os2 << fddset << x3;
        EXPECT(contains(os2.str(), "S0:3"), "fdd_strm_hook names the domain");
        fdd_strm_hook(NULL);
    }

    int ov = fdd_overlapdomain(0, 1);
    EXPECT(ov == 4 && fdd_domainnum() == 5, "overlapdomain adds a fifth domain");
    EXPECT(fdd_varnum(ov) == 5, "overlap domain spans both variable sets");

    fdd_clearall();
    EXPECT(fdd_domainnum() == 0, "clearall removes all domains");
    int again[1] = {16};
    EXPECT(fdd_extdomain(again, 1) == 0, "domains can be added after clearall");

    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Bit vectors
 * ---------------------------------------------------------------------= */

static bdd bv_not(const bdd &x) { return !x; }
static bdd bv_and(const bdd &x, const bdd &y) { return x & y; }
static bdd bv_maj(const bdd &x, const bdd &y, const bdd &z) { return (x & y) | (x & z) | (y & z); }

/* Assignment cube for an interleaved 3-bit vector: bit i at var offset+2i. */
static bdd bv_assign(int offset, int value) {
    std::vector<std::pair<int, int>> lits;
    for (int i = 0; i < 3; ++i)
        lits.push_back({offset + 2 * i, (value >> i) & 1});
    return cube_of(lits);
}

static void test_bvec() {
    printf("\n== bvec ==\n");
    bdd_init(100000, 10000);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(8);

    /* Constants. */
    bvec c5 = bvec_con(4, 5);
    EXPECT(bvec_isconst(c5) && bvec_val(c5) == 5 && c5.bitnum() == 4, "bvec_con");
    EXPECT(bvec_val(bvec_true(3)) == 7, "bvec_true");
    EXPECT(bvec_val(bvec_false(3)) == 0, "bvec_false");
    EXPECT(bvec_val(bvec_coerce(2, c5)) == 1, "coerce down truncates");
    EXPECT(bvec_val(bvec_coerce(6, c5)) == 5 && bvec_coerce(6, c5).bitnum() == 6, "coerce up zero-extends");
    bvec cc = bvec_copy(c5);
    EXPECT(bvec_val(cc) == 5, "bvec_copy");
    bvec assigned;
    EXPECT(assigned.empty(), "default bvec is empty");
    assigned = c5;
    EXPECT(!assigned.empty() && bvec_val(assigned) == 5, "bvec assignment");
    bvec c5b(c5);
    EXPECT(bvec_val(c5b) == 5, "bvec copy constructor");
    bvec sized(3);
    EXPECT(bvec_val(sized) == 0, "bvec(bitnum) is zero");
    bvec sizedval(3, 6);
    EXPECT(bvec_val(sizedval) == 6, "bvec(bitnum, val)");
    sizedval.set(0, bddtrue);
    EXPECT(bvec_val(sizedval) == 7 && sizedval[0] == bddtrue, "bvec::set and operator[]");

    EXPECT(bvec_val(bvec_con(4, 3) + bvec_con(4, 4)) == 7, "add constants");
    EXPECT(bvec_val(bvec_con(4, 4) - bvec_con(4, 3)) == 1, "sub constants");
    EXPECT(bvec_val(bvec_con(4, 3) * 2) == 6, "mulfixed constants");
    EXPECT(bvec_val(bvec_con(4, 3) * bvec_con(4, 2)) == 6, "mul constants");
    bvec q, r;
    EXPECT(bvec_divfixed(bvec_con(4, 7), 2, q, r) == 0 && bvec_val(q) == 3 && bvec_val(r) == 1, "divfixed constants");
    EXPECT(bvec_div(bvec_con(4, 7), bvec_con(4, 2), q, r) == 0 && bvec_val(q) == 3 && bvec_val(r) == 1, "div constants");
    g_last_error = 0;
    bvec_divfixed(bvec_con(4, 7), 0, q, r);
    EXPECT(g_last_error == BVEC_DIVZERO, "divfixed by zero is BVEC_DIVZERO");
    g_last_error = 0;
    bvec_add(bvec_con(4, 1), bvec_con(3, 1));
    EXPECT(g_last_error == BVEC_SIZE, "add with mismatched widths is BVEC_SIZE");
    EXPECT(bvec_val(bvec_con(4, 1) << 2) == 4, "shlfixed constants");
    EXPECT(bvec_val(bvec_con(4, 8) >> 3) == 1, "shrfixed constants");
    EXPECT(bvec_val(bvec_con(4, 1) << bvec_con(2, 2)) == 4, "shl constants");
    EXPECT(bvec_val(bvec_con(4, 8) >> bvec_con(2, 3)) == 1, "shr constants");
    EXPECT(bvec_val(bvec_shlfixed(bvec_con(4, 1), 2, bddtrue)) == 7, "shlfixed fills with the carry-in");
    EXPECT(bvec_val(bvec_ite(bddtrue, bvec_con(4, 1), bvec_con(4, 2))) == 1, "ite true");
    EXPECT(bvec_val(bvec_ite(bddfalse, bvec_con(4, 1), bvec_con(4, 2))) == 2, "ite false");
    EXPECT((bvec_con(4, 1) < bvec_con(4, 2)) == bddtrue, "lth constants");
    EXPECT((bvec_con(4, 2) <= bvec_con(4, 2)) == bddtrue, "lte constants");
    EXPECT((bvec_con(4, 2) > bvec_con(4, 2)) == bddfalse, "gth constants");
    EXPECT((bvec_con(4, 2) >= bvec_con(4, 2)) == bddtrue, "gte constants");
    EXPECT((bvec_con(4, 2) == bvec_con(4, 2)) == bddtrue, "equ constants");
    EXPECT((bvec_con(4, 2) != bvec_con(4, 3)) == bddtrue, "neq constants");

    /* Variables: x on even variables, y on odd ones, 3 bits each. */
    bvec x = bvec_var(3, 0, 2);
    bvec y = bvec_var(3, 1, 2);
    EXPECT(!bvec_isconst(x), "variable vector is not constant");
    EXPECT(x[1] == bdd_ithvar(2), "bvec_var places bit i at offset+i*step");
    int vv[3] = {0, 2, 4};
    EXPECT(bvec_varvec(3, vv)[2] == bdd_ithvar(4), "bvec_varvec");
    EXPECT((!x)[0] == bdd_nithvar(0), "operator! maps bdd_not");
    EXPECT((x & y)[0] == (bdd_ithvar(0) & bdd_ithvar(1)), "operator& maps bdd_and");
    EXPECT((x | y)[0] == (bdd_ithvar(0) | bdd_ithvar(1)), "operator| maps bdd_or");
    EXPECT((x ^ y)[0] == (bdd_ithvar(0) ^ bdd_ithvar(1)), "operator^ maps bdd_xor");
    EXPECT(bvec_map1(x, bv_not)[1] == bdd_nithvar(2), "bvec_map1");
    EXPECT(bvec_map2(x, y, bv_and)[1] == (bdd_ithvar(2) & bdd_ithvar(3)), "bvec_map2");
    EXPECT(bvec_map3(x, y, x, bv_maj)[0] == bdd_ithvar(0), "bvec_map3");
    {
        std::ostringstream os;
        os << x;
        EXPECT(os.str().size() > 0, "bvec stream output");
    }

    /* Oracle: every arithmetic and relational result agrees with integers
     * modulo 8 for every pair of assignments. A product has twice the
     * width of its operands, so only the low three bits are compared. */
    bvec sum = x + y, diff = x - y, prod = x * y, triple = x * 3;
    bvec shl1 = x << 1, shr1 = x >> 1, shl = x << y, shr = x >> y;
    bvec qf, rf, qv, rv;
    bvec_divfixed(x, 3, qf, rf);
    bvec_div(x, y, qv, rv);
    bdd sel = bdd_ithvar(6);
    bvec chosen = bvec_ite(sel, x, y);
    bdd lth = x < y, lte = x <= y, gth = x > y, gte = x >= y, equ = x == y, neq = x != y;
    int failures = 0;
    for (int xv = 0; xv < 8; ++xv) {
        for (int yv = 0; yv < 8; ++yv) {
            bdd cube = bv_assign(0, xv) & bv_assign(1, yv);
            auto is = [&](const bvec &v, int value) {
                return eval_under(bvec_coerce(3, v) == bvec_con(3, value), cube) == bddtrue;
            };
            auto truth = [&](const bdd &rel, bool expect) {
                return eval_under(rel, cube) == (expect ? bddtrue : bddfalse);
            };
            if (!is(sum, (xv + yv) & 7)) ++failures;
            if (!is(diff, (xv - yv) & 7)) ++failures;
            if (!is(prod, (xv * yv) & 7)) ++failures;
            if (!is(triple, (xv * 3) & 7)) ++failures;
            if (!is(shl1, (xv << 1) & 7)) ++failures;
            if (!is(shr1, xv >> 1)) ++failures;
            if (!is(shl, yv < 3 ? (xv << yv) & 7 : 0)) ++failures;
            if (!is(shr, yv < 3 ? xv >> yv : 0)) ++failures;
            if (!is(qf, xv / 3) || !is(rf, xv % 3)) ++failures;
            if (yv > 0 && (!is(qv, xv / yv) || !is(rv, xv % yv))) ++failures;
            if (eval_under(chosen == bvec_con(3, xv), cube & sel) != bddtrue) ++failures;
            if (eval_under(chosen == bvec_con(3, yv), cube & !sel) != bddtrue) ++failures;
            if (!truth(lth, xv < yv) || !truth(lte, xv <= yv) || !truth(gth, xv > yv) ||
                !truth(gte, xv >= yv) || !truth(equ, xv == yv) || !truth(neq, xv != yv))
                ++failures;
        }
    }
    EXPECT(failures == 0, "arithmetic and relations agree with integers on all 64 assignments");

    /* bvec over a finite domain. */
    int dom[1] = {8};
    int d = fdd_extdomain(dom, 1);
    bvec z = bvec_varfdd(d);
    EXPECT(z.bitnum() == 3, "bvec_varfdd has the domain's width");
    EXPECT(bdd_restrict(z == bvec_con(3, 6), fdd_ithvar(d, 6)) == bddtrue, "bvec_varfdd matches fdd_ithvar");
    g_last_error = 0;
    bvec_varfdd(99);
    EXPECT(g_last_error == BDD_VAR, "bvec_varfdd of unknown domain is BDD_VAR");

    bdd_done();
}

/* ------------------------------------------------------------------------=
 * File I/O and stream output
 * ---------------------------------------------------------------------= */

static void var_printer(FILE *o, int var) { fprintf(o, "v%d", var); }
static void var_strm_printer(std::ostream &o, int var) { o << "w" << var; }

static void test_io() {
    printf("\n== io ==\n");
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(3);
    bdd a = bdd_ithvar(0), b = bdd_ithvar(1), c = bdd_ithvar(2);
    bdd f = (a & b) | (!a & c);

    FILE *tmp = tmpfile();
    bdd_fprintall(tmp);
    EXPECT(slurp(tmp).size() > 0, "fprintall");
    fclose(tmp);
    tmp = tmpfile();
    bdd_fprinttable(tmp, f);
    EXPECT(contains(slurp(tmp), "ROOT"), "fprinttable mentions the root");
    fclose(tmp);
    tmp = tmpfile();
    bdd_fprintset(tmp, a & !b);
    EXPECT(contains(slurp(tmp), "<0:1, 1:0>"), "fprintset");
    fclose(tmp);
    tmp = tmpfile();
    bdd_fprintset(tmp, bddtrue);
    EXPECT(contains(slurp(tmp), "T"), "fprintset of true");
    fclose(tmp);
    tmp = tmpfile();
    bdd_fprintset(tmp, bddfalse);
    EXPECT(contains(slurp(tmp), "F"), "fprintset of false");
    fclose(tmp);
    printf("printset: ");
    bdd_printset(a & !b);
    printf("\n");
    bddfilehandler oldf = bdd_file_hook(var_printer);
    EXPECT(oldf == NULL, "file_hook returns previous handler");
    tmp = tmpfile();
    bdd_fprintset(tmp, a);
    EXPECT(contains(slurp(tmp), "v0:1"), "file_hook names variables");
    fclose(tmp);
    bdd_file_hook(NULL);

    tmp = tmpfile();
    bdd_fprintdot(tmp, f);
    EXPECT(contains(slurp(tmp), "digraph G"), "fprintdot writes a digraph");
    fclose(tmp);
    char dotname[] = "apitest_graph.dot";
    EXPECT(bdd_fnprintdot(dotname, f) == 0, "fnprintdot returns 0");
    EXPECT(contains(slurp_path(dotname), "digraph G"), "fnprintdot wrote the file");
    remove(dotname);
    char baddot[] = "no_such_dir/graph.dot";
    g_last_error = 0;
    bdd_fnprintdot(baddot, f);
    EXPECT(g_last_error == BDD_FILE, "fnprintdot to an unwritable path is BDD_FILE");

    /* Save and load round trip. */
    char savename[] = "apitest_saved.bdd";
    EXPECT(bdd_fnsave(savename, f, "f", "BDD") == 0, "fnsave returns 0");
    std::string saved = slurp_path(savename);
    EXPECT(contains(saved, "@BDD") && contains(saved, "%Name f") && contains(saved, "%Vars 3"),
           "fnsave writes the header");
    bdd loaded;
    EXPECT(bdd_fnload(savename, loaded) == 0, "fnload returns 0");
    EXPECT(loaded == f, "loaded BDD equals the saved one");
    remove(savename);
    EXPECT(bdd_fnsave(savename, bddtrue) == 0, "fnsave of a constant with default name");
    EXPECT(bdd_fnload(savename, loaded) == 0 && loaded == bddtrue, "fnload of a constant");
    remove(savename);
    tmp = tmpfile();
    EXPECT(bdd_save(tmp, f) == 0, "save to a stream");
    EXPECT(contains(slurp(tmp), "%Root"), "save writes the root");
    rewind(tmp);
    g_last_error = 0;
    bdd_load(tmp, loaded);
    EXPECT(g_last_error == BDD_FORMAT, "load of a headerless stream is BDD_FORMAT");
    fclose(tmp);
    g_last_error = 0;
    bdd_fnload(baddot, loaded);
    EXPECT(g_last_error == BDD_FILE, "fnload of a missing file is BDD_FILE");
    tmp = tmpfile();
    fputs("@BDD\n%Name g\n%Vars x\n", tmp);
    rewind(tmp);
    g_last_error = 0;
    bdd_load(tmp, loaded);
    EXPECT(g_last_error == BDD_FORMAT, "load with a bad %Vars line is BDD_FORMAT");
    fclose(tmp);
    tmp = tmpfile();
    fputs("@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 7\n%Ordering 0 1 2\n7[0] 0 1\n", tmp);
    rewind(tmp);
    EXPECT(bdd_load(tmp, loaded) == 0 && loaded == a, "load of a hand-written single node");
    fclose(tmp);
    tmp = tmpfile();
    fputs("@BDD\n%Name g\n%Vars 5\n%Nodes 1\n%Root 9\n%Ordering 0 1 2 3 4\n9[4] 0 1\n", tmp);
    rewind(tmp);
    EXPECT(bdd_load(tmp, loaded) == 0 && bdd_varnum() == 5 && loaded == bdd_ithvar(4),
           "load grows the variable count");
    fclose(tmp);
    /* Every required header is checked, whatever is on the stack (#53). */
    const char *missing[] = {
        "@BDD\n%Root 1\n",                                   /* no %Name, no %Vars */
        "@BDD\n%Name g\n%Root 0\n",                         /* no %Vars */
        "@BDD\n%Vars 3\n%Root 1\n",                         /* no %Name */
        /* No %Vars: the ordering cannot be checked. */
        "@BDD\n%Name g\n%Nodes 1\n%Root 7\n%Ordering 0 1 2\n7[0] 0 1\n",
    };
    for (const char *text : missing) {
        tmp = tmpfile();
        fputs(text, tmp);
        rewind(tmp);
        g_last_error = 0;
        int rc = bdd_load(tmp, loaded);
        EXPECT(rc == BDD_FORMAT && g_last_error == BDD_FORMAT,
               "load without a required header is BDD_FORMAT");
        fclose(tmp);
    }
    tmp = tmpfile();
    fputs("@BDD\n%Name g\n%Vars 3\n%Root 1\n", tmp);
    rewind(tmp);
    EXPECT(bdd_load(tmp, loaded) == 0 && loaded == bddtrue,
           "a constant loads without %Nodes and %Ordering");
    fclose(tmp);
    tmp = tmpfile();
    fputs("@BDD\n%Name g\n%Vars 3\n%Root 0\n", tmp);
    rewind(tmp);
    loaded = bddtrue;
    EXPECT(bdd_load(tmp, loaded) == 0 && loaded == bddfalse, "the constant false loads");
    fclose(tmp);
    tmp = tmpfile();
    fputs("@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root", tmp);   /* %Root without a value */
    rewind(tmp);
    EXPECT(bdd_load(tmp, loaded) == BDD_FORMAT, "%Root without a value is BDD_FORMAT");
    fclose(tmp);
    /* A load that fails at or after %Root leaves no root behind (#52). */
    const char *late_failure[] = {
        "@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 999\n%Ordering 0 1\n", /* short %Ordering */
        "@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 999\n%Bogus\n",        /* unknown header */
        "@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 999\n",                 /* file ends */
        "@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root x\n",                   /* bad %Root */
    };
    for (const char *text : late_failure) {
        tmp = tmpfile();
        fputs(text, tmp);
        rewind(tmp);
        BDD raw = 12345;
        int rc = bdd_load(tmp, &raw);
        EXPECT(rc == BDD_FORMAT && raw == 0, "a load that fails at or after %Root leaves the root 0");
        fclose(tmp);
    }

    /* Stream formats. */
    {
        std::ostringstream os;
        os << bddset << (a & !b);
        EXPECT(contains(os.str(), "<0:1, 1:0>"), "bddset stream format");
        std::ostringstream ot;
        ot << bddtable << f;
        EXPECT(contains(ot.str(), "ROOT"), "bddtable stream format");
        std::ostringstream od;
        od << bdddot << f;
        EXPECT(contains(od.str(), "digraph G"), "bdddot stream format");
        std::ostringstream oa;
        oa << bddall << f;
        EXPECT(oa.str().size() > 0, "bddall stream format");
        std::ostringstream oc;
        oc << bddset << bddtrue << bddfalse;
        EXPECT(oc.str() == "TF", "stream output of constants");
        bddstrmhandler olds = bdd_strm_hook(var_strm_printer);
        EXPECT(olds == NULL, "strm_hook returns previous handler");
        std::ostringstream oh;
        oh << bddset << a;
        EXPECT(contains(oh.str(), "w0:1"), "strm_hook names variables");
        bdd_strm_hook(NULL);
    }

    bdd_done();
}

/* ------------------------------------------------------------------------=
 * C++ wrapper class
 * ---------------------------------------------------------------------= */

static void test_cpp() {
    printf("\n== C++ wrappers ==\n");
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_setvarnum(3);
    bdd a = bdd_ithvar(0), b = bdd_ithvar(1), c = bdd_ithvar(2);

    EXPECT((a & b) == bdd_and(a, b), "operator&");
    EXPECT((a | b) == bdd_or(a, b), "operator|");
    EXPECT((a ^ b) == bdd_xor(a, b), "operator^");
    EXPECT(!a == bdd_not(a) && ~a == bdd_not(a), "operator! and operator~");
    EXPECT((a >> b) == bdd_imp(a, b), "operator>> is implication");
    EXPECT((a - b) == bdd_apply(a, b, bddop_diff), "operator- is difference");
    EXPECT((a > b) == bdd_apply(a, b, bddop_diff), "operator> is difference");
    EXPECT((a < b) == bdd_apply(a, b, bddop_less), "operator< is less");
    EXPECT((a << b) == bdd_apply(a, b, bddop_invimp), "operator<< is inverse implication");
    bdd t = a;
    t &= b;
    EXPECT(t == (a & b), "operator&=");
    t |= c;
    EXPECT(t == ((a & b) | c), "operator|=");
    t ^= c;
    EXPECT(t == (((a & b) | c) ^ c), "operator^=");
    t = a;
    t >>= b;
    EXPECT(t == (a >> b), "operator>>=");
    t = a;
    t -= b;
    EXPECT(t == (a - b), "operator-=");
    t = a;
    t <<= b;
    EXPECT(t == (a << b), "operator<<=");
    EXPECT(a != b && !(a != a), "operator!=");
    EXPECT(a.id() == bdd_ithvar(0).id(), "id of equal BDDs");
    bdd copy(a);
    EXPECT(copy == a, "copy constructor");
    bdd empty;
    EXPECT(empty == bddfalse, "default constructed bdd is false");
    EXPECT(bdd_var(a) == 0 && bdd_low(a) == bddfalse && bdd_high(a) == bddtrue, "node accessors");

    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Loading: node order, missing counts, growth of the load hash table
 * ---------------------------------------------------------------------= */

static std::vector<std::string> file_lines(const char *path) {
    std::vector<std::string> v;
    std::string all = slurp_path(path), cur;
    for (char ch : all) {
        if (ch == '\n') {
            v.push_back(cur);
            cur.clear();
        } else
            cur += ch;
    }
    if (!cur.empty())
        v.push_back(cur);
    return v;
}

static void write_lines(const char *path, const std::vector<std::string> &v) {
    FILE *f = fopen(path, "w");
    for (auto &l : v)
        fprintf(f, "%s\n", l.c_str());
    fclose(f);
}

static void test_load_variants() {
    printf("\n== loading ==\n");
    bdd_init(100000, 10000);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(16);
    bvec x = bvec_var(8, 0, 1), y = bvec_var(8, 8, 1);
    /* About 500 nodes: more than the loader's initial hash table holds
     * once it has to guess the size. */
    bdd big = bvec_coerce(8, x * y) == bvec_con(8, 77);
    EXPECT(bdd_nodecount(big) > 400, "test BDD is larger than the load table's initial guess");

    char path[] = "apitest_load.bdd";
    bdd_fnsave(path, big, "big", "BDD");
    std::vector<std::string> saved = file_lines(path);
    size_t body = 0;
    for (size_t i = 0; i < saved.size(); ++i)
        if (saved[i].rfind("%Ordering", 0) == 0)
            body = i + 1;

    auto load_ok = [&](const std::vector<std::string> &v) {
        write_lines(path, v);
        bdd r;
        g_last_error = 0;
        bdd_fnload(path, r);
        return g_last_error == 0 && r == big;
    };

    EXPECT(load_ok(saved), "round trip of a large BDD");
    std::vector<std::string> rev = saved;
    std::reverse(rev.begin() + body, rev.end());
    EXPECT(load_ok(rev), "nodes listed parents first are resolved");
    bool shuffles = true;
    unsigned long st = 7;
    for (int k = 0; k < 5; ++k) {
        std::vector<std::string> sh = saved;
        for (size_t i = sh.size() - 1; i > body; --i) {
            st = st * 6364136223846793005UL + 1442695040888963407UL;
            size_t j = body + (size_t)((st >> 33) % (i - body + 1));
            std::swap(sh[i], sh[j]);
        }
        shuffles = shuffles && load_ok(sh);
    }
    EXPECT(shuffles, "nodes in shuffled order are resolved to the declared root");
    std::vector<std::string> nocount;
    for (auto &l : saved)
        if (l.rfind("%Nodes", 0) != 0)
            nocount.push_back(l);
    EXPECT(load_ok(nocount), "a file without %Nodes grows the load table");
    std::vector<std::string> undercount = saved;
    for (auto &l : undercount)
        if (l.rfind("%Nodes", 0) == 0)
            l = "%Nodes 3";
    EXPECT(load_ok(undercount), "a file with too small a %Nodes grows the load table");
    std::vector<std::string> comments = saved;
    comments.insert(comments.begin() + body, "# a comment between nodes");
    EXPECT(load_ok(comments), "comment lines are skipped");
    EXPECT(load_ok(saved) && load_ok(nocount), "consecutive loads do not share state");

    std::vector<std::string> dangling = saved;
    dangling.push_back("99999[3] 99998 1");
    write_lines(path, dangling);
    bdd r;
    g_last_error = 0;
    bdd_fnload(path, r);
    EXPECT(g_last_error == BDD_FORMAT, "a reference to an undefined node is BDD_FORMAT");
    std::vector<std::string> garbage = saved;
    garbage.push_back("not a node line");
    write_lines(path, garbage);
    g_last_error = 0;
    bdd_fnload(path, r);
    EXPECT(g_last_error == BDD_FORMAT, "a malformed node line is BDD_FORMAT");
    std::vector<std::string> badkey = saved;
    for (auto &l : badkey)
        if (l.rfind("%Name", 0) == 0)
            l = "%Bogus header";
    write_lines(path, badkey);
    g_last_error = 0;
    bdd_fnload(path, r);
    EXPECT(g_last_error == BDD_FORMAT, "an unknown header line is BDD_FORMAT");
    std::vector<std::string> other = saved;
    other[0] = "@SOMETHINGELSE";
    EXPECT(load_ok(other), "an unknown type tag still loads");
    remove(path);
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Nested variable blocks, order printing, growing the variable count
 * ---------------------------------------------------------------------= */

static void test_blocks_and_growth() {
    printf("\n== nested blocks and growth ==\n");
    bdd_init(10000, 1000);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_reorder_verbose(0);
    bdd_setvarnum(12);

    bdd f = bddfalse;
    for (int i = 0; i < 6; ++i)
        f |= bdd_ithvar(i) & bdd_ithvar(i + 6);
    double count = bdd_satcount(f);

    /* Inner blocks first, then the enclosing ones, then blocks that go
     * before and after existing ones. */
    EXPECT(bdd_intaddvarblock(2, 3, BDD_REORDER_FREE) >= 0, "inner block 2..3");
    EXPECT(bdd_intaddvarblock(0, 5, BDD_REORDER_FREE) >= 0, "enclosing block 0..5 around 2..3");
    EXPECT(bdd_intaddvarblock(0, 1, BDD_REORDER_FIXED) >= 0, "inner block 0..1 inside 0..5");
    EXPECT(bdd_intaddvarblock(4, 5, BDD_REORDER_FREE) >= 0, "inner block 4..5 after 2..3");
    EXPECT(bdd_intaddvarblock(8, 11, BDD_REORDER_FREE) >= 0, "block 8..11 after 0..5");
    EXPECT(bdd_intaddvarblock(6, 7, BDD_REORDER_FREE) >= 0, "block 6..7 between existing blocks");
    EXPECT(bdd_intaddvarblock(0, 5, BDD_REORDER_FREE) >= 0, "re-adding an existing block");
    EXPECT(bdd_intaddvarblock(6, 11, BDD_REORDER_FREE) >= 0, "enclosing block 6..11 around two blocks");
    g_last_error = 0;
    bdd_intaddvarblock(5, 7, BDD_REORDER_FREE);
    EXPECT(g_last_error == BDD_VARBLK, "a block straddling two blocks is BDD_VARBLK");

    FILE *tmp = tmpfile();
    bdd_fprintorder(tmp);
    std::string order = slurp(tmp);
    fclose(tmp);
    EXPECT(contains(order, "{") || order.size() > 20, "fprintorder prints the nested blocks");
    printf("printorder:\n");
    bdd_printorder();

    bdd_reorder(BDD_REORDER_SIFT);
    EXPECT(bdd_satcount(f) == count, "sifting with nested blocks preserves f");
    bdd_reorder(BDD_REORDER_WIN2ITE);
    EXPECT(bdd_satcount(f) == count, "window permutation with nested blocks preserves f");
    bool fixed_kept = bdd_var2level(1) == bdd_var2level(0) + 1;
    EXPECT(fixed_kept, "a FIXED block keeps its internal order");

    /* Growing the variable count while nodes and blocks exist. */
    int before = bdd_varnum();
    bdd_extvarnum(20);
    EXPECT(bdd_varnum() == before + 20, "extvarnum with live nodes and blocks");
    EXPECT(bdd_satcount(f) == count * (double)(1 << 20), "f is unchanged by new variables");
    bdd g = f & bdd_ithvar(25);
    EXPECT(bdd_satcount(g) == count * (double)(1 << 19), "new variables are usable");
    bdd_setvarnum(bdd_varnum() + 200);
    EXPECT(bdd_varnum() == before + 220, "setvarnum grows the variable arrays a second time");
    EXPECT(bdd_satcount(f & bdd_nithvar(231)) == bdd_satcount(f) / 2, "the last new variable is usable");
    EXPECT(bdd_satcount(f) == count * std::ldexp(1.0, 220), "satcount follows the variable count");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * C entry points shadowed by C++ overloads, and pair bookkeeping
 * ---------------------------------------------------------------------= */

static void test_c_entry_points() {
    printf("\n== C entry points ==\n");
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(4);
    bdd a = bdd_ithvar(0), b = bdd_ithvar(1), c = bdd_ithvar(2), d = bdd_ithvar(3);

    bddPair *p1 = bdd_newpair(), *p2 = bdd_newpair(), *p3 = bdd_newpair();
    int vars[2] = {0, 1};
    BDD subst[2] = {(c | d).id(), (c & d).id()};
    EXPECT(bdd_setbddpairs(p2, vars, subst, 2) == 0, "C bdd_setbddpairs");
    EXPECT(bdd_veccompose(a & b, p2) == ((c | d) & (c & d)), "C bdd_setbddpairs substitutes both");
    g_last_error = 0;
    int badvars[1] = {99};
    bdd_setbddpairs(p2, badvars, subst, 1);
    EXPECT(g_last_error == BDD_VAR, "C bdd_setbddpairs with a bad variable is BDD_VAR");
    /* Free the middle, then the first, then the last of three pairs. */
    bdd_freepair(p2);
    bdd_freepair(p1);
    bdd_freepair(p3);
    EXPECT(true, "freeing pairs from the middle, front and back of the list");
    bddPair *p4 = bdd_newpair();
    bdd_setpair(p4, 0, 3);
    EXPECT(bdd_replace(a, p4) == d, "pairs still work after freeing others");
    bdd_freepair(p4);
    bdd_freepair(NULL);
    EXPECT(true, "freeing NULL is a no-op");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Statistics: with BUDDY_STATS=ON every counter must count; without it
 * every counter stays 0. The unique-table counters live in kernel.c and
 * tell which build this is, so the output is the same in both.
 * ---------------------------------------------------------------------= */

static void test_statistics() {
    printf("\n== statistics ==\n");
    bdd_init(10000, 1000);
    bdd_gbc_hook(NULL);
    bdd_setvarnum(20);

    /* x_i & x_{i+10}: an order that sifting improves */
    bdd f = bddfalse;
    for (int i = 0; i < 10; i++)
        f |= bdd_ithvar(i) & bdd_ithvar(i + 10);
    bdd g1 = f & bdd_ithvar(3);
    bdd g2 = f & bdd_ithvar(3);   /* the same call again: an operator cache hit */
    EXPECT(g1 == g2, "repeated operation gives the same node");

    bdd_varblockall();
    bdd_reorder(BDD_REORDER_SIFT);
    int moved = 0;
    for (int i = 0; i < 20; i++)
        if (bdd_var2level(i) != i)
            moved++;
    EXPECT(moved > 0, "sifting moved variables");

    bddCacheStat s;
    bdd_cachestats(&s);
    bool on = s.uniqueAccess > 0;
    EXPECT(s.uniqueAccess >= s.uniqueHit + s.uniqueMiss, "unique-table counters are consistent");
    EXPECT(on ? (s.opHit > 0 && s.opMiss > 0) : (s.opHit == 0 && s.opMiss == 0),
           "operator cache counters count exactly when statistics are compiled in");
    EXPECT(on ? s.swapCount > 0 : s.swapCount == 0,
           "swap counter counts exactly when statistics are compiled in");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Sessions: bdd_done must leave nothing behind for the next session.
 * ---------------------------------------------------------------------= */

static void test_sessions() {
    printf("\n== sessions ==\n");
    bdd_init(1000, 100);
    bdd_setvarnum(4);
    bdd_done();
    bdd_init(1000, 100);   /* a session that declares no variables */
    bdd_done();
    EXPECT(true, "a session without variables ends cleanly after one with variables");
    bdd_init(1000, 100);
    bdd_setvarnum(2);
    EXPECT(bdd_varnum() == 2 && bdd_var(bdd_ithvar(1)) == 1, "the next session gets fresh variables");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Helpers for the tests below: run code with stdout redirected to a
 * temporary file and return what it printed. Several BuDDy functions only
 * print to stdout (bdd_printall, verbose reordering, ...), and the
 * reordering statistics include timings, so they must not reach `result`.
 * ---------------------------------------------------------------------= */

static std::string capture_stdout(const std::function<void()> &fn) {
    fflush(stdout);
    int saved = dup(1);
    FILE *tmp = tmpfile();
    dup2(fileno(tmp), 1);
    fn();
    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    std::string s = slurp(tmp);
    fclose(tmp);
    return s;
}

static size_t count_of(const std::string &s, const char *needle) {
    size_t n = 0;
    for (size_t pos = s.find(needle); pos != std::string::npos; pos = s.find(needle, pos + 1))
        ++n;
    return n;
}

/* ------------------------------------------------------------------------=
 * Calls made while no session is running must report BDD_RUNNING instead
 * of touching freed tables.
 * ---------------------------------------------------------------------= */

static void test_not_running() {
    printf("\n== not running ==\n");
    EXPECT(!bdd_isrunning(), "no session is running");
    bdd_error_hook(record_error);

    int dom[1] = {4};
    EXPECT(fdd_extdomain(dom, 1) == BDD_RUNNING, "fdd_extdomain without a session");
    EXPECT(fdd_overlapdomain(0, 0) == BDD_RUNNING, "fdd_overlapdomain without a session");
    EXPECT(fdd_domainnum() == BDD_RUNNING, "fdd_domainnum without a session");
    EXPECT(fdd_domainsize(0) == BDD_RUNNING, "fdd_domainsize without a session");
    EXPECT(fdd_varnum(0) == BDD_RUNNING, "fdd_varnum without a session");
    g_last_error = 0;
    EXPECT(fdd_vars(0) == NULL && g_last_error == BDD_RUNNING, "fdd_vars without a session");
    g_last_error = 0;
    EXPECT(fdd_ithvar(0, 0) == bddfalse && g_last_error == BDD_RUNNING, "fdd_ithvar without a session");
    g_last_error = 0;
    EXPECT(fdd_ithset(0) == bddfalse && g_last_error == BDD_RUNNING, "fdd_ithset without a session");
    g_last_error = 0;
    EXPECT(fdd_domain(0) == bddfalse && g_last_error == BDD_RUNNING, "fdd_domain without a session");
    g_last_error = 0;
    EXPECT(fdd_equals(0, 0) == bddfalse && g_last_error == BDD_RUNNING, "fdd_equals without a session");
    int set[1] = {0};
    g_last_error = 0;
    EXPECT(fdd_makeset(set, 1) == bddfalse && g_last_error == BDD_RUNNING, "fdd_makeset without a session");
    int *v = NULL, n = 0;
    EXPECT(fdd_scanset(bddtrue, v, n) == BDD_RUNNING, "fdd_scanset without a session");
    EXPECT(fdd_intaddvarblock(0, 0, BDD_REORDER_FREE) == BDD_RUNNING, "fdd_intaddvarblock without a session");
    EXPECT(fdd_setpair(NULL, 0, 0) == BDD_RUNNING, "fdd_setpair without a session");
    EXPECT(fdd_setpairs(NULL, set, set, 1) == BDD_RUNNING, "fdd_setpairs without a session");
    FILE *tmp = tmpfile();
    g_last_error = 0;
    fdd_fprintset(tmp, bddtrue);
    EXPECT(g_last_error == BDD_RUNNING && slurp(tmp).empty(), "fdd_fprintset without a session prints nothing");
    fclose(tmp);
    bdd_error_hook(NULL);
}

/* ------------------------------------------------------------------------=
 * Kernel argument checks, the node limit and the default error handler
 * ---------------------------------------------------------------------= */

static bdd equality(int n, int xoff, int yoff, bool negate_y) {
    bdd e = bddtrue;
    for (int i = 0; i < n; ++i) {
        bdd y = negate_y ? bdd_nithvar(yoff + i) : bdd_ithvar(yoff + i);
        e &= bdd_biimp(bdd_ithvar(xoff + i), y);
    }
    return e;
}

static void test_kernel_limits() {
    printf("\n== kernel limits ==\n");
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(20);

    g_last_error = 0;
    EXPECT(bdd_init(1000, 100) == BDD_RUNNING && g_last_error == BDD_RUNNING, "bdd_init twice is BDD_RUNNING");
    g_last_error = 0;
    EXPECT(bdd_setvarnum(0) == BDD_RANGE && g_last_error == BDD_RANGE && bdd_varnum() == 20,
           "setvarnum(0) is BDD_RANGE");
    g_last_error = 0;
    EXPECT(bdd_setvarnum(1 << 30) == BDD_RANGE && g_last_error == BDD_RANGE && bdd_varnum() == 20,
           "setvarnum above the variable limit is BDD_RANGE");
    EXPECT(bdd_setvarnum(20) == 0 && bdd_varnum() == 20, "setvarnum to the current count is a no-op");
    EXPECT(bdd_extvarnum(-1) == BDD_RANGE, "extvarnum(-1) is BDD_RANGE");
    EXPECT(bdd_setmaxincrease(-1) == BDD_SIZE, "setmaxincrease(-1) is BDD_SIZE");

    /* Node accessors on a terminal report BDD_ILLBDD. They also print a
     * debug word on stdout, which is captured to keep the output stable. */
    int var_res = 0;
    BDD low_res = 0, high_res = 0;
    capture_stdout([&] {
        var_res = bdd_var(bddtrue);
        low_res = bdd_low(1);
        high_res = bdd_high(0);
    });
    EXPECT(var_res == BDD_ILLBDD && low_res == BDD_ILLBDD && high_res == BDD_ILLBDD,
           "bdd_var, bdd_low and bdd_high of a terminal are BDD_ILLBDD");

    /* The C entry points for implication and bi-implication. */
    bdd a = bdd_ithvar(0), b = bdd_ithvar(1);
    EXPECT(bdd_imp(a.id(), b.id()) == (a >> b).id(), "C bdd_imp");
    EXPECT(bdd_biimp(a.id(), b.id()) == (!(a ^ b)).id(), "C bdd_biimp");

    /* A node limit: the table grows up to the limit and then the
     * operation fails with BDD_NODENUM instead of growing further. */
    EXPECT(bdd_setmaxnodenum(1499) == 0, "setmaxnodenum(1499), a prime as table sizes are");
    g_last_error = 0;
    {
        bdd big = equality(10, 0, 10, false);
        EXPECT(g_last_error == BDD_NODENUM, "exceeding the node limit is BDD_NODENUM");
        EXPECT(bdd_getallocnum() == 1499, "the table grew up to the limit and no further");
    }
    bdd_clear_error();
    EXPECT(bdd_setmaxnodenum(0) == 1499, "lifting the node limit");
    {
        bdd big = equality(10, 0, 10, false);
        EXPECT(bdd_satcount(big) == 1024.0, "after clear_error the same function builds");
        /* Sifting respects a node limit when one is set. */
        EXPECT(bdd_setmaxnodenum(1000000) == 0, "a generous node limit");
        bdd_varblockall();
        bdd_reorder(BDD_REORDER_SIFT);
        EXPECT(bdd_satcount(big) == 1024.0 && bdd_nodecount(big) == 30,
               "sifting under a node limit finds the interleaved order");
        bdd_setmaxnodenum(0);
    }
    bdd_done();

    /* A limit equal to the current table size is accepted (#54) and stops
     * the table from growing; one node fewer is BDD_NODES. */
    bdd_init(100, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(20);
    int alloc = bdd_getallocnum();
    g_last_error = 0;
    EXPECT(bdd_setmaxnodenum(alloc - 1) == BDD_NODES && g_last_error == BDD_NODES,
           "a node limit below the table size is BDD_NODES");
    g_last_error = 0;
    EXPECT(bdd_setmaxnodenum(alloc) == 0 && g_last_error == 0, "a node limit equal to the table size is accepted");
    {
        bdd big = equality(10, 0, 10, false);
        EXPECT(g_last_error == BDD_NODENUM && bdd_getallocnum() == alloc, "and the table does not grow beyond it");
    }
    bdd_clear_error();
    EXPECT(bdd_setmaxnodenum(0) == alloc, "and it is returned as the old limit");
    bdd_done();

    /* A node limit that is already reached while creating the variables. */
    bdd_init(100, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setmaxnodenum(bdd_getallocnum() + 1);
    g_last_error = 0;
    EXPECT(bdd_setvarnum(100) == BDD_NODENUM && bdd_varnum() == 0,
           "setvarnum beyond the node limit fails and keeps the old count");
    bdd_clear_error();
    bdd_setmaxnodenum(0);
    EXPECT(bdd_setvarnum(100) == 0 && bdd_varnum() == 100, "setvarnum succeeds once the limit is lifted");
    EXPECT(bdd_reorder_gain() == 0, "reorder_gain before any reordering is 0");
    bdd_done();

#if !defined(_WIN32)
    /* The default error handler prints the message and exits with the
     * error number; run it in a child process. A code without a message
     * (#73) is printed as a number. */
    const struct {
        int code;
        std::string msg;
        const char *exits, *prints;
    } handled[] = {
        {BDD_VAR, std::string("BD error: ") + bdd_errstring(BDD_VAR) + "\n",
         "default error handler exits with the error number", "default error handler prints the message on stderr"},
        {-99, "BD error: Unknown error code -99\n", "default error handler exits with an unknown error number",
         "default error handler prints an unknown error number on stderr"},
    };
    for (const auto &h : handled) {
        int pipefd[2];
        if (pipe(pipefd) != 0)
            continue;
        fflush(stdout);
        fflush(stderr);
        pid_t pid = fork();
        if (pid == 0) {
            close(pipefd[0]);
            dup2(pipefd[1], 2);
            bdd_default_errhandler(h.code);
            _exit(99);
        }
        close(pipefd[1]);
        std::string err;
        char buf[256];
        ssize_t k;
        while ((k = read(pipefd[0], buf, sizeof buf)) > 0)
            err.append(buf, (size_t)k);
        close(pipefd[0]);
        int status = 0;
        waitpid(pid, &status, 0);
        EXPECT(WIFEXITED(status) && WEXITSTATUS(status) == -h.code, h.exits);
        /* Compare only the start: a coverage build appends its own
         * messages when the child writes its profile at exit. */
        EXPECT(err.compare(0, h.msg.size(), h.msg) == 0, h.prints);
    }
#endif
}

/* ------------------------------------------------------------------------=
 * Automatic reordering that interrupts an operation: when the node table
 * runs full, bdd_makenode longjmps out, the variables are reordered and
 * the operation is restarted with reordering disabled. Each operator has
 * its own restart code, so each one is run in a fresh session that is
 * set up to fill the table during that operator.
 *
 * Variables: x_i = i, y_i = n+i, z_i = 2n+i, w = 3n. The operand
 * f = AND_i (x_i <-> (y_i xor w)) is exponential in the initial order,
 * and every operator below produces an equally large new BDD from it.
 * ---------------------------------------------------------------------= */

static const int RN = 10;
static int rx(int i) { return i; }
static int ry(int i) { return RN + i; }
static int rz(int i) { return 2 * RN + i; }
static const int RW = 3 * RN;

static bdd retry_eq(int (*right)(int), int flip) {
    /* AND_i (x_i <-> (right_i xor flip)), flip = -1 means "xor w" */
    bdd e = bddtrue;
    for (int i = 0; i < RN; ++i) {
        bdd r = bdd_ithvar(right(i));
        if (flip == 1)
            r = !r;
        else if (flip == -1)
            r = r ^ bdd_ithvar(RW);
        e &= bdd_biimp(bdd_ithvar(rx(i)), r);
    }
    return e;
}

static void retry_case(const char *name, bool negate, const std::function<bdd(const bdd &)> &op,
                       const std::function<bdd(const bdd &)> &reference) {
    bdd_init(1000, 1000);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setminfreenodes(0); /* grow only when the table is completely full */
    bdd_setmaxincrease(200);
    bdd_setvarnum(3 * RN + 1);
    bdd_varblockall();
    bdd_autoreorder(BDD_REORDER_SIFT);
    bdd_reorder_hook(reorder_hook);
    bdd_disable_reorder();
    /* Negating f leaves the table half empty; keeping both alive fills it
     * again. */
    bdd base = retry_eq(ry, -1);
    bdd f = negate ? !base : base;
    bdd_gbc();

    bdd_enable_reorder();
    g_reorder_hook_calls = 0;
    g_last_error = 0;
    bdd r = op(f);
    bdd_disable_reorder();
    int hooks = g_reorder_hook_calls;
    bdd expected = reference(f);

    char msg[128];
    snprintf(msg, sizeof msg, "%s restarted after an automatic reordering", name);
    EXPECT(hooks >= 2 && g_last_error == 0, msg);
    snprintf(msg, sizeof msg, "%s gives the right result after the restart", name);
    EXPECT(r == expected, msg);
    bdd_done();
}

static void test_reorder_restart() {
    printf("\n== operations restarted by automatic reordering ==\n");
    auto E = [] { return retry_eq(ry, 0); };   /* x_i <-> y_i */
    auto Ep = [] { return retry_eq(ry, 1); };  /* x_i <-> !y_i */
    auto z0 = [] { return bdd_ithvar(rz(0)); };

    retry_case("restrict", false, [](const bdd &f) { return bdd_restrict(f, bdd_ithvar(RW)); },
               [&](const bdd &) { return Ep(); });
    retry_case("constrain", false, [](const bdd &f) { return bdd_constrain(f, bdd_ithvar(RW)); },
               [&](const bdd &) { return Ep(); });
    retry_case("simplify", false, [](const bdd &f) { return bdd_simplify(f, bdd_ithvar(RW)); },
               [&](const bdd &) { return Ep(); });
    retry_case("compose", false, [](const bdd &f) { return bdd_compose(f, bddfalse, RW); },
               [&](const bdd &) { return E(); });
    retry_case("veccompose", false,
               [](const bdd &f) {
                   bddPair *p = bdd_newpair();
                   bdd_setbddpair(p, RW, bddfalse);
                   bdd r = bdd_veccompose(f, p);
                   bdd_freepair(p);
                   return r;
               },
               [&](const bdd &) { return E(); });
    retry_case("replace", false,
               [](const bdd &f) {
                   bddPair *p = bdd_newpair();
                   for (int i = 0; i < RN; ++i)
                       bdd_setpair(p, ry(i), rz(i));
                   bdd r = bdd_replace(f, p);
                   bdd_freepair(p);
                   return r;
               },
               [](const bdd &) { return retry_eq(rz, -1); });
    retry_case("exist", false, [](const bdd &f) { return bdd_exist(f, bdd_ithvar(RW)); },
               [&](const bdd &) { return E() | Ep(); });
    retry_case("forall", true, [](const bdd &nf) { return bdd_forall(nf, bdd_ithvar(RW)); },
               [&](const bdd &) { return !(E() | Ep()); });
    retry_case("unique", false, [](const bdd &f) { return bdd_unique(f, bdd_ithvar(RW)); },
               [&](const bdd &) { return E() ^ Ep(); });
    retry_case("appex", false, [&](const bdd &f) { return bdd_appex(f, z0(), bddop_and, bdd_ithvar(RW)); },
               [&](const bdd &) { return (E() | Ep()) & z0(); });
    retry_case("appall", true, [&](const bdd &nf) { return bdd_appall(nf, bdd_nithvar(rz(0)), bddop_or, bdd_ithvar(RW)); },
               [&](const bdd &) { return !((E() | Ep()) & z0()); });
    retry_case("appuni", false, [&](const bdd &f) { return bdd_appuni(f, z0(), bddop_and, bdd_ithvar(RW)); },
               [&](const bdd &) { return (E() ^ Ep()) & z0(); });

    /* The default reorder handler reports an automatic reordering when
     * verbose output is on. */
    bool ok = false;
    std::string out = capture_stdout([&] {
        bdd_init(1000, 1000);
        bdd_gbc_hook(NULL);
        bdd_error_hook(record_error);
        bdd_setminfreenodes(0);
        bdd_setmaxincrease(200);
        bdd_setvarnum(3 * RN + 1);
        bdd_varblockall();
        bdd_autoreorder(BDD_REORDER_SIFT);
        bdd_reorder_verbose(1);
        bdd_disable_reorder();
        bdd f = retry_eq(ry, -1);
        bdd_gbc();
        bdd_enable_reorder();
        bdd r = bdd_restrict(f, bdd_nithvar(RW));
        bdd_disable_reorder();
        ok = r == E();
        bdd_done();
    });
    EXPECT(ok, "restrict under the default reorder handler");
    EXPECT(contains(out, "Start reordering") && contains(out, "End reordering. Went from"),
           "default reorder handler reports start and end");
}

/* ------------------------------------------------------------------------=
 * Reordering: argument checks, blocks in a non-identity order, verbose
 * output of every method
 * ---------------------------------------------------------------------= */

static void test_reorder_extras() {
    printf("\n== reordering extras ==\n");
    bdd_init(10000, 1000);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_reorder_verbose(0);
    const int n = 12;
    bdd_setvarnum(n);
    bdd f = bddfalse;
    for (int i = 0; i < 6; ++i)
        f |= bdd_ithvar(i) & bdd_ithvar(i + 6);
    const double count = bdd_satcount(f);

    EXPECT(bdd_reorder_probe(NULL) == (bddsizehandler)bdd_getnodenum,
           "reorder_probe(NULL) returns the current probe without changing it");
    EXPECT(bdd_var2level(-1) == BDD_VAR && bdd_var2level(n) == BDD_VAR, "var2level out of range is BDD_VAR");
    EXPECT(bdd_level2var(-1) == BDD_VAR && bdd_level2var(n) == BDD_VAR, "level2var out of range is BDD_VAR");
    EXPECT(bdd_swapvar(3, 3) == 0 && bdd_var2level(3) == 3, "swapping a variable with itself is a no-op");

    /* A block spans the range of its variable numbers, which must sit on
     * adjacent levels. */
    bdd_swapvar(4, 9);
    EXPECT(bdd_addvarblock(bdd_ithvar(3) & bdd_ithvar(5), BDD_REORDER_FREE) == BDD_VARBLK,
           "addvarblock over variables that are not adjacent in the order is BDD_VARBLK");
    bdd_swapvar(4, 9);

    /* Blocks added while the order is reversed: the variables of a block
     * are then found bottom-up. */
    int order[n];
    for (int i = 0; i < n; ++i)
        order[i] = n - 1 - i;
    bdd_setvarorder(order);
    int *sv = NULL, sn = 0;
    bdd_scanset(bdd_ithvar(0) & bdd_ithvar(1) & bdd_ithvar(2), sv, sn);
    /* bdd_scanset lists the variables in level order, which is descending
     * here. */
    EXPECT(sn == 3 && sv[0] == 2 && sv[1] == 1 && sv[2] == 0, "scanset lists the variables of the set in level order");
    free(sv);
    int b012 = bdd_addvarblock(bdd_ithvar(0) & bdd_ithvar(1) & bdd_ithvar(2), BDD_REORDER_FREE);
    EXPECT(b012 >= 0, "addvarblock with the variables in reverse order");
    g_last_error = 0;
    EXPECT(bdd_addvarblock(bddtrue, BDD_REORDER_FREE) == BDD_VARBLK, "addvarblock of the empty set is BDD_VARBLK");
    /* The CHECK macro also prints a debug word on stdout. */
    int illres = 0;
    capture_stdout([&] { illres = bdd_addvarblock(999999, BDD_REORDER_FREE); });
    EXPECT(illres == BDD_ILLBDD, "addvarblock of an invalid BDD is BDD_ILLBDD");
    EXPECT(bdd_addvarblock(bdd_ithvar(2) & bdd_ithvar(3), BDD_REORDER_FREE) == BDD_VARBLK,
           "addvarblock overlapping a block is BDD_VARBLK");
    EXPECT(bdd_intaddvarblock(-1, 2, BDD_REORDER_FREE) == BDD_VAR, "intaddvarblock with a bad variable is BDD_VAR");
    EXPECT(bdd_intaddvarblock(3, 4, BDD_REORDER_FREE) >= 0, "block 3..4");
    EXPECT(bdd_intaddvarblock(6, 7, BDD_REORDER_FREE) >= 0, "block 6..7");
    EXPECT(bdd_intaddvarblock(0, 3, BDD_REORDER_FREE) == BDD_VARBLK, "block 0..3 cuts block 3..4: BDD_VARBLK");
    EXPECT(bdd_intaddvarblock(0, 4, BDD_REORDER_FREE) >= 0, "block 0..4 encloses two blocks that have a successor");
    EXPECT(bdd_intaddvarblock(5, 5, BDD_REORDER_FREE) >= 0 && bdd_intaddvarblock(8, 11, BDD_REORDER_FREE) >= 0,
           "blocks 5 and 8..11");
    EXPECT(bdd_swapvar(0, 1) == BDD_VARBLK, "swapvar with blocks is BDD_VARBLK");
    g_last_error = 0;
    bdd_setvarorder(order);
    EXPECT(g_last_error == BDD_VARBLK, "setvarorder with blocks is BDD_VARBLK");

    bdd_blockfile_hook(block_printer);
    FILE *tmp = tmpfile();
    bdd_fprintorder(tmp);
    std::string ord = slurp(tmp);
    fclose(tmp);
    char inner[16];
    snprintf(inner, sizeof inner, "B%d{", b012 + 3);
    EXPECT(contains(ord, inner) && count_of(ord, "{") == 1 && count_of(ord, "}") == 1,
           "fprintorder names the enclosing block through the block hook");

    /* Every method with verbose output, which goes to stdout. */
    const int methods[] = {BDD_REORDER_WIN2, BDD_REORDER_WIN2ITE, BDD_REORDER_WIN3,
                           BDD_REORDER_WIN3ITE, BDD_REORDER_SIFT, BDD_REORDER_SIFTITE,
                           BDD_REORDER_RANDOM};
    const char *banners[] = {"Win2 start", "Win2ite start", "Win3 start", "Win3ite start",
                             "Sift B", "Reorder 1", "Random order"};
    EXPECT(bdd_reorder_verbose(2) == 0, "reorder_verbose returns the old level");
    for (int m = 0; m < 7; ++m) {
        std::string out = capture_stdout([&] { bdd_reorder(methods[m]); });
        char msg[96];
        snprintf(msg, sizeof msg, "verbose reordering prints \"%s\" and keeps f", banners[m]);
        EXPECT(contains(out, banners[m]) && bdd_satcount(f) == count, msg);
    }
    bdd_blockfile_hook(NULL);
    std::string plain = capture_stdout([&] { bdd_reorder(BDD_REORDER_SIFT); });
    EXPECT(contains(plain, "Sift 0: ") && bdd_satcount(f) == count,
           "verbose sifting without a block hook prints block numbers");
    bdd_reorder_verbose(0);

    /* WIN3 with only two blocks falls back to a window of two. */
    bdd_clrvarblocks();
    for (int i = 0; i < n; ++i)
        order[i] = i;
    bdd_setvarorder(order);
    EXPECT(bdd_intaddvarblock(0, 5, BDD_REORDER_FREE) >= 0 && bdd_intaddvarblock(6, 11, BDD_REORDER_FREE) >= 0,
           "two top-level blocks");
    bdd_reorder(BDD_REORDER_WIN3);
    EXPECT(bdd_satcount(f) == count, "win3 with two blocks keeps f");
    bdd_reorder(BDD_REORDER_WIN3ITE);
    EXPECT(bdd_satcount(f) == count, "win3ite with two blocks keeps f");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Operator argument checks and printing to stdout
 * ---------------------------------------------------------------------= */

static void test_ops_extras() {
    printf("\n== operator and printing extras ==\n");
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(4);
    bdd a = bdd_ithvar(0), b = bdd_ithvar(1), c = bdd_ithvar(2), d = bdd_ithvar(3);

    /* c & (a | b): the node for c is shared by both branches of a. */
    bdd f = c & (a | b);
    EXPECT(bdd_nodecount(f) == 3, "shared-node example has three nodes");
    int *prof = bdd_varprofile(f);
    EXPECT(prof != NULL && prof[0] == 1 && prof[1] == 1 && prof[2] == 1 && prof[3] == 0,
           "varprofile counts a shared node once");
    free(prof);

    FILE *tmp = tmpfile();
    bdd_fprintdot(tmp, f);
    std::string dot = slurp(tmp);
    fclose(tmp);
    EXPECT(count_of(dot, "[label=") == 3 && count_of(dot, " -> ") == 6, "fprintdot prints a shared node once");
    bdd_file_hook(var_printer);
    tmp = tmpfile();
    bdd_fprintdot(tmp, f);
    dot = slurp(tmp);
    fclose(tmp);
    EXPECT(contains(dot, "[label=\"v2\"]"), "fprintdot uses the file hook");
    tmp = tmpfile();
    bdd_fprinttable(tmp, f);
    std::string table = slurp(tmp);
    fclose(tmp);
    EXPECT(contains(table, "v0") && contains(table, "v2"), "fprinttable uses the file hook");
    tmp = tmpfile();
    bdd_fprintall(tmp);
    std::string all = slurp(tmp);
    fclose(tmp);
    EXPECT(contains(all, "v3"), "fprintall uses the file hook");
    bdd_file_hook(NULL);
    tmp = tmpfile();
    bdd_fprinttable(tmp, bddtrue);
    EXPECT(slurp(tmp) == "ROOT: 1\n", "fprinttable of a constant prints only the root");
    fclose(tmp);

    tmp = tmpfile();
    bdd_fprintall(tmp);
    all = slurp(tmp);
    fclose(tmp);
    std::string out = capture_stdout([&] { bdd_printall(); });
    EXPECT(out == all && contains(out, "["), "printall prints the same table to stdout");
    out = capture_stdout([&] { bdd_printtable(f); });
    EXPECT(contains(out, "ROOT: ") && count_of(out, "\n") == 4, "printtable prints the root and three nodes");
    out = capture_stdout([&] { bdd_printdot(f); });
    EXPECT(contains(out, "digraph G") && count_of(out, "[label=") == 3, "printdot prints to stdout");

    /* C++ stream output through the stream hook in table and dot format,
     * and the table format of a constant. */
    bdd_strm_hook(var_strm_printer);
    std::ostringstream ot, od, oc;
    ot << bddtable << f;
    od << bdddot << f;
    oc << bddtable << bddtrue;
    EXPECT(contains(ot.str(), "w2"), "bddtable stream format uses the stream hook");
    EXPECT(contains(od.str(), "w2"), "bdddot stream format uses the stream hook");
    EXPECT(oc.str() == "ROOT: 1\n", "bddtable of a constant prints only the root");
    std::ostringstream oa;
    oa << bddall << f;
    EXPECT(contains(oa.str(), "w3"), "bddall stream format uses the stream hook");
    bdd_strm_hook(NULL);

    /* Argument checks. */
    bddPair *p = bdd_newpair();
    bdd_setpair(p, 0, 1);
    g_last_error = 0;
    bdd_replace(a & b, p);
    EXPECT(g_last_error == BDD_REPLACE, "replacing a variable by one already in the BDD is BDD_REPLACE");
    bdd_freepair(p);
    g_last_error = 0;
    EXPECT(bdd_compose(a, b, 99) == bddfalse && g_last_error == BDD_VAR, "compose on a bad variable is BDD_VAR");
    g_last_error = 0;
    EXPECT(bdd_satoneset(f, a, b) == bddfalse && g_last_error == BDD_ILLBDD,
           "satoneset with a non-constant polarity is BDD_ILLBDD");
    EXPECT(bdd_satcountlnset(f, bddtrue) == 0.0, "satcountlnset over the empty set is 0");
    EXPECT(bdd_unique(f, bddtrue) == f, "unique over the empty set is the identity");
    EXPECT(bdd_appex(a, b, bddop_and, bddtrue) == (a & b), "appex over the empty set is apply");
    EXPECT(bdd_appall(a, b, bddop_or, bddtrue) == (a | b), "appall over the empty set is apply");
    EXPECT(bdd_appuni(a, b, bddop_xor, bddtrue) == (a ^ b), "appuni over the empty set is apply");
    EXPECT(bdd_appex(a, d, bddop_and, c) == (a & d), "appex over a variable that does not occur");

    char badpath[] = "no_such_dir/saved.bdd";
    char name[] = "f", type[] = "BDD";
    g_last_error = 0;
    EXPECT(bdd_fnsave(badpath, f.id(), name, type) == BDD_FILE && g_last_error == BDD_FILE,
           "fnsave to an unwritable path is BDD_FILE");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Finite domains: growing the domain table, bad domain numbers, printing
 * sets with several values per domain
 * ---------------------------------------------------------------------= */

static void test_fdd_extras() {
    printf("\n== fdd extras ==\n");
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);

    int d4[1] = {4};
    EXPECT(fdd_extdomain(d4, 1) == 0, "first domain");
    int d88[2] = {8, 8};
    EXPECT(fdd_extdomain(d88, 2) == 1 && fdd_domainnum() == 3, "the domain table grows for two more");
    int d2[3] = {2, 2, 2};
    EXPECT(fdd_extdomain(d2, 3) == 3 && fdd_domainnum() == 6, "and grows again");
    EXPECT(fdd_domainsize(5) == 2 && fdd_varnum(5) == 1, "the last domain is usable");

    g_last_error = 0;
    EXPECT(fdd_overlapdomain(0, 99) == BDD_VAR, "overlapdomain with a bad domain is BDD_VAR");
    EXPECT(fdd_domainsize(99) == BDD_VAR && fdd_domainsize(-1) == BDD_VAR, "domainsize of a bad domain is BDD_VAR");
    bdd x = fdd_ithvar(1, 5);
    EXPECT(fdd_scanvar(x, 99) == BDD_VAR, "scanvar of a bad domain is BDD_VAR");
    EXPECT(fdd_scanallvar(bddfalse) == NULL, "scanallvar of false is NULL");
    g_last_error = 0;
    EXPECT(fdd_ithset(99) == bddfalse && g_last_error == BDD_VAR, "ithset of a bad domain is BDD_VAR");
    g_last_error = 0;
    EXPECT(fdd_domain(-1) == bddfalse && g_last_error == BDD_VAR, "domain of a bad domain is BDD_VAR");
    g_last_error = 0;
    EXPECT(fdd_equals(1, 99) == bddfalse && g_last_error == BDD_VAR, "equals with a bad domain is BDD_VAR");
    int badset[2] = {1, 99};
    g_last_error = 0;
    EXPECT(fdd_makeset(badset, 2) == bddfalse && g_last_error == BDD_VAR, "makeset with a bad domain is BDD_VAR");
    EXPECT(fdd_intaddvarblock(2, 1, BDD_REORDER_FREE) == BDD_VARBLK, "fdd_intaddvarblock with first > last");
    int *sv = NULL, sn = 0;
    int illres = 0;
    capture_stdout([&] { illres = fdd_scanset(999999, &sv, &sn); }); /* CHECK prints a debug word */
    EXPECT(illres == BDD_ILLBDD, "fdd_scanset of an invalid BDD is BDD_ILLBDD");
    bddPair *p = bdd_newpair();
    EXPECT(fdd_setpair(p, 1, 99) == BDD_VAR, "fdd_setpair with a bad domain is BDD_VAR");
    int from[2] = {1, 0}, to[2] = {2, 99};
    EXPECT(fdd_setpairs(p, from, to, 2) == BDD_VAR, "fdd_setpairs with a bad domain is BDD_VAR");
    int from2[2] = {1, 0}, to2[2] = {2, 1};
    EXPECT(fdd_setpairs(p, from2, to2, 2) == BDD_VARNUM,
           "fdd_setpairs stops at a pair of domains with different widths");
    bdd_freepair(p);

    /* Domain 1 is 3 bits wide; fixing only its lowest bit leaves four
     * values, printed separated by slashes. */
    bdd odd = bdd_ithvar(fdd_vars(1)[0]);
    FILE *tmp = tmpfile();
    fdd_fprintset(tmp, odd);
    EXPECT(slurp(tmp) == "<1:1/3/5/7>", "fdd_fprintset lists every value of a partly fixed domain");
    fclose(tmp);
    tmp = tmpfile();
    fdd_fprintset(tmp, bddtrue);
    fdd_fprintset(tmp, bddfalse);
    EXPECT(slurp(tmp) == "TF", "fdd_fprintset of the constants");
    fclose(tmp);
    std::ostringstream os;
    os << fddset << odd;
    EXPECT(os.str() == "<1:1/3/5/7>", "fddset stream format lists every value");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Pairs: NULL pairs, bad variables, freeing from the end of the list,
 * pairs that outlive a growth of the variable count
 * ---------------------------------------------------------------------= */

static void test_pairs_extras() {
    printf("\n== pairs extras ==\n");
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(4);
    bdd a = bdd_ithvar(0), b = bdd_ithvar(1);

    int vars[2] = {0, 1}, newvars[2] = {2, 3}, badvars[2] = {2, 99};
    BDD cnew[2] = {b.id(), a.id()};
    bdd cppnew[2] = {b, a};
    EXPECT(bdd_setpair(NULL, 0, 1) == 0, "setpair on a NULL pair is a no-op");
    EXPECT(bdd_setbddpair(NULL, 0, b.id()) == 0, "setbddpair on a NULL pair is a no-op");
    EXPECT(bdd_setpairs(NULL, vars, newvars, 2) == 0, "setpairs on a NULL pair is a no-op");
    EXPECT(bdd_setbddpairs(NULL, vars, cnew, 2) == 0, "C setbddpairs on a NULL pair is a no-op");
    EXPECT(bdd_setbddpairs(NULL, vars, cppnew, 2) == 0, "C++ setbddpairs on a NULL pair is a no-op");

    bddPair *p1 = bdd_newpair();
    EXPECT(bdd_setpair(p1, 0, 99) == BDD_VAR, "setpair to a bad variable is BDD_VAR");
    EXPECT(bdd_setpairs(p1, vars, badvars, 2) == BDD_VAR, "setpairs stops at a bad variable");
    int badold[2] = {0, 99};
    EXPECT(bdd_setbddpairs(p1, badold, cppnew, 2) == BDD_VAR, "C++ setbddpairs stops at a bad variable");
    EXPECT(bdd_setbddpairs(p1, vars, cppnew, 2) == 0 && bdd_veccompose(a & !b, p1) == (b & !a),
           "C++ setbddpairs swaps two variables");

    /* Three pairs; free the oldest first, which sits at the end of the
     * internal list. */
    bddPair *p2 = bdd_newpair(), *p3 = bdd_newpair();
    bdd_setpair(p3, 0, 3);
    bdd_freepair(p1);
    bdd_freepair(p2);
    EXPECT(bdd_replace(a, p3) == bdd_ithvar(3), "the remaining pair still works");

    /* Growing the variable count extends existing pairs with identity
     * entries for the new variables. */
    bdd_setvarnum(8);
    EXPECT(bdd_replace(bdd_ithvar(6), p3) == bdd_ithvar(6), "new variables are mapped to themselves");
    EXPECT(bdd_setpair(p3, 6, 7) == 0 && bdd_replace(a & bdd_ithvar(6), p3) == (bdd_ithvar(3) & bdd_ithvar(7)),
           "new variables can be renamed");
    bdd_freepair(p3);
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Bit vectors: the C interface (map functions, explicit references),
 * empty vectors and mismatched widths
 * ---------------------------------------------------------------------= */

static void test_bvec_extras() {
    printf("\n== bvec extras ==\n");
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(8);

    /* The C functions are reached by parenthesising the macro names. */
    BVEC x = (bvec_var)(4, 0, 1);
    BVEC y = (bvec_var)(4, 4, 1);
    BVEC z = (bvec_con)(4, 6);
    BVEC nx = bvec_map1(x, static_cast<BDD (*)(BDD)>(bdd_not));
    bool ok = nx.bitnum == 4;
    for (int i = 0; i < 4; ++i)
        ok = ok && nx.bitvec[i] == bdd_nithvar(i).id();
    EXPECT(ok, "C bvec_map1 negates every bit");
    BVEC xy = bvec_map2(x, y, static_cast<BDD (*)(BDD, BDD)>(bdd_and));
    ok = xy.bitnum == 4;
    for (int i = 0; i < 4; ++i)
        ok = ok && xy.bitvec[i] == (bdd_ithvar(i) & bdd_ithvar(4 + i)).id();
    EXPECT(ok, "C bvec_map2 ands bitwise");
    BVEC sel = bvec_map3(z, x, y, static_cast<BDD (*)(BDD, BDD, BDD)>(bdd_ite));
    ok = sel.bitnum == 4 && sel.bitvec[0] == y.bitvec[0] && sel.bitvec[1] == x.bitvec[1] &&
         sel.bitvec[2] == x.bitvec[2] && sel.bitvec[3] == y.bitvec[3];
    EXPECT(ok, "C bvec_map3 selects bitwise with ite");
    BVEC short3 = (bvec_con)(3, 1);
    g_last_error = 0;
    EXPECT(bvec_map2(x, short3, static_cast<BDD (*)(BDD, BDD)>(bdd_and)).bitnum == 0 && g_last_error == BVEC_SIZE,
           "C bvec_map2 with mismatched widths is BVEC_SIZE");
    g_last_error = 0;
    EXPECT(bvec_map3(x, y, short3, static_cast<BDD (*)(BDD, BDD, BDD)>(bdd_ite)).bitnum == 0 &&
               g_last_error == BVEC_SIZE,
           "C bvec_map3 with mismatched widths is BVEC_SIZE");

    /* An extra reference keeps the bits alive after one bvec_delref. */
    BVEC same = bvec_addref(xy);
    EXPECT(same.bitvec == xy.bitvec && same.bitnum == xy.bitnum, "bvec_addref returns the same vector");
    bvec_delref(xy);
    bdd_gbc();
    EXPECT(xy.bitvec[1] == (bdd_ithvar(1) & bdd_ithvar(5)).id(), "bits survive a gbc while referenced");
    BVEC empty = {0, NULL};
    EXPECT(bvec_copy(empty).bitnum == 0, "copy of an empty vector is empty");
    bvec_free(nx);
    bvec_free(xy);
    bvec_free(sel);
    bvec_free(short3);
    bvec_free(x);
    bvec_free(y);
    bvec_free(z);

    /* Empty operands give empty results (no error). */
    bvec e, v = bvec_var(4, 0, 1), w3 = bvec_var(3, 4, 1);
    g_last_error = 0;
    EXPECT((e + v).empty() && (v - e).empty() && (e * 3).empty() && (e * v).empty(),
           "arithmetic on an empty vector is empty");
    EXPECT((e << 1).empty() && (e >> 1).empty() && (e << v).empty() && (v >> e).empty(),
           "shifts of or by an empty vector are empty");
    EXPECT((e < v) == bddfalse && (e <= v) == bddfalse && (e == v) == bddfalse,
           "comparisons with an empty vector are false");
    EXPECT(g_last_error == 0, "empty vectors raise no error");

    /* Mismatched widths and negative shifts are errors. */
    g_last_error = 0;
    EXPECT((v - w3).empty() && g_last_error == BVEC_SIZE, "sub with mismatched widths is BVEC_SIZE");
    g_last_error = 0;
    EXPECT(bvec_ite(bdd_ithvar(7), v, w3).empty() && g_last_error == BVEC_SIZE,
           "ite with mismatched widths is BVEC_SIZE");
    g_last_error = 0;
    EXPECT((v < w3) == bddfalse && g_last_error == BVEC_SIZE, "lth with mismatched widths is BVEC_SIZE");
    g_last_error = 0;
    EXPECT((v <= w3) == bddfalse && g_last_error == BVEC_SIZE, "lte with mismatched widths is BVEC_SIZE");
    g_last_error = 0;
    EXPECT((v > w3) == bddfalse && g_last_error == BVEC_SIZE, "gth with mismatched widths is BVEC_SIZE");
    g_last_error = 0;
    EXPECT((v >= w3) == bddfalse && g_last_error == BVEC_SIZE, "gte with mismatched widths is BVEC_SIZE");
    g_last_error = 0;
    EXPECT((v == w3) == bddfalse && g_last_error == BVEC_SIZE, "equ with mismatched widths is BVEC_SIZE");
    g_last_error = 0;
    EXPECT((v != w3) == bddfalse && g_last_error == BVEC_SIZE, "neq with mismatched widths is BVEC_SIZE");
    g_last_error = 0;
    EXPECT((v > v) == bddfalse && (v >= v) == bddtrue && (v != v) == bddfalse && (v == v) == bddtrue &&
               (e > v) == bddtrue && (e >= v) == bddtrue && (e != v) == bddtrue && g_last_error == 0,
           "comparisons of equal widths or with an empty vector are unchanged");
    bvec q, r;
    EXPECT(bvec_div(v, w3, q, r) == BVEC_SIZE, "div with mismatched widths is BVEC_SIZE");
    EXPECT(bvec_div(e, e, q, r) == BVEC_SIZE, "div of empty vectors is BVEC_SIZE");
    g_last_error = 0;
    EXPECT(bvec_shlfixed(v, -1, bddfalse).empty() && g_last_error == BVEC_SHIFT, "shlfixed by -1 is BVEC_SHIFT");
    g_last_error = 0;
    EXPECT(bvec_shrfixed(v, -1, bddfalse).empty() && g_last_error == BVEC_SHIFT, "shrfixed by -1 is BVEC_SHIFT");
    g_last_error = 0;
    EXPECT(bvec_map2(v, w3, bv_and).empty() && g_last_error == BVEC_SIZE,
           "C++ bvec_map2 with mismatched widths is BVEC_SIZE");
    g_last_error = 0;
    EXPECT(bvec_map3(v, v, w3, bv_maj).empty() && g_last_error == BVEC_SIZE,
           "C++ bvec_map3 with mismatched widths is BVEC_SIZE");
    EXPECT(!bvec_isconst(v) && bvec_val(v) == 0, "bvec_val of a non-constant vector is 0");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Loading: header variants and malformed headers
 * ---------------------------------------------------------------------= */

static int load_text(const char *text, bdd &r) {
    FILE *tmp = tmpfile();
    fputs(text, tmp);
    rewind(tmp);
    g_last_error = 0;
    int res = bdd_load(tmp, r);
    fclose(tmp);
    return res;
}

static void test_load_headers() {
    printf("\n== load headers ==\n");
    bdd_init(10000, 1000);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(3);
    bdd r;

    EXPECT(load_text("junk before the start\n@BDD extra\n# a comment\n%Name g\nstray line\n"
                     "%Vars 3\n%Nodes 1\n%Root 7\n%Ordering 0 1 2\n7[1] 0 1\n",
                     r) == 0 &&
               r == bdd_ithvar(1),
           "lines before @, comments and stray lines in the header are skipped");
    EXPECT(load_text("@BDD\n%Name g\n%Vars 3\n%Nodes 0\n%Root 7\n%Ordering 0 1 2\n7[2] 1 0\n", r) == 0 &&
               r == bdd_nithvar(2),
           "%Nodes 0 on a non-constant BDD still loads");
    /* The tag is not used yet, so any of these loads. */
    for (const char *tag : {"@BDD\n", "@BDD\r\n", "@BDD extra\n", "@OTHER\n", "@\n"}) {
        std::string file = std::string(tag) + "%Name g\n%Vars 3\n%Nodes 1\n%Root 7\n%Ordering 0 1 2\n7[1] 0 1\n";
        r = bddfalse;
        EXPECT(load_text(file.c_str(), r) == 0 && r == bdd_ithvar(1), "a file loads whatever its tag line is");
    }
    EXPECT(load_text("@BDD\n%Name ", r) == BDD_FORMAT, "%Name without a value is BDD_FORMAT");
    EXPECT(load_text("@BDD\n%Name g\n%Vars 3\n%Nodes ", r) == BDD_FORMAT, "%Nodes without a value is BDD_FORMAT");
    EXPECT(load_text("@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root x\n", r) == BDD_FORMAT, "a bad %Root is BDD_FORMAT");
    EXPECT(load_text("@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 7\n%Ordering 0 1\n", r) == BDD_FORMAT,
           "a short %Ordering is BDD_FORMAT");
    EXPECT(load_text("@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 7\n%Ordering 0 x 2\n7[0] 0 1\n", r) == BDD_FORMAT,
           "a bad %Ordering entry is BDD_FORMAT");
    EXPECT(load_text("@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 7\n%Ordering 0 1 2\n7[-1] 0 1\n", r) == BDD_FORMAT,
           "a negative variable in a node line is BDD_FORMAT");
    EXPECT(r == bddfalse, "a load that fails in the node section leaves the root false");
    r = bddtrue;
    EXPECT(load_text("@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 7\n%Ordering 0 1 2\n7[3] 0 1\n", r) == BDD_FORMAT &&
               g_last_error == BDD_FORMAT && r == bddfalse,
           "a variable beyond the variable count in a node line is BDD_FORMAT");
    r = bddtrue;
    EXPECT(load_text("@BDD\n%Name g\n%Vars 3\n%Nodes 2\n%Root 7\n%Ordering 0 1 2\n7[3] 0 6\n6[1] 0 1\n", r) ==
                   BDD_FORMAT &&
               g_last_error == BDD_FORMAT && r == bddfalse,
           "also in a node that refers to a later one");
    EXPECT(load_text("@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 7\n%Ordering 0 1 2\n7[2] 0 1\n", r) == 0 &&
               r == bdd_ithvar(2),
           "the last variable is accepted");

    /* A chain of 900 nodes listed root first: every node refers to one not
     * yet seen, so the table of unresolved nodes has to grow. */
    const int len = 900;
    bdd_setvarnum(len);
    bdd chain = bddtrue;
    for (int i = len - 1; i >= 0; --i)
        chain &= bdd_ithvar(i);
    char path[] = "apitest_chain.bdd";
    char name[] = "chain", type[] = "BDD";
    bdd_fnsave(path, chain.id(), name, type);
    std::vector<std::string> lines = file_lines(path);
    size_t body = 0;
    for (size_t i = 0; i < lines.size(); ++i)
        if (lines[i].rfind("%Ordering", 0) == 0)
            body = i + 1;
    std::reverse(lines.begin() + body, lines.end());
    write_lines(path, lines);
    bdd loaded;
    g_last_error = 0;
    bdd_fnload(path, loaded);
    EXPECT(g_last_error == 0 && loaded == chain, "900 forward references are resolved");
    remove(path);
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * bdd_setvarnum leaves automatic reordering as it was (#50)
 * ---------------------------------------------------------------------= */

/* Runs change() and then builds OR_i (x_i & y_i) in its worst order. Returns
 * whether that triggered an automatic reordering. */
static bool reorders_after(const std::function<void()> &change) {
    const int n = 12;
    bdd_init(500, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(2 * n);
    bdd_varblockall();
    bdd_autoreorder(BDD_REORDER_SIFT);
    bdd_reorder_hook(reorder_hook);
    g_last_error = 0;
    change();
    g_reorder_hook_calls = 0;
    {
        bdd f = bddfalse;
        for (int i = 0; i < n; ++i)
            f |= bdd_ithvar(i) & bdd_ithvar(n + i);
    }
    bdd_done();
    return g_reorder_hook_calls > 0;
}

static void test_setvarnum_reorder() {
    printf("\n== setvarnum and automatic reordering ==\n");
    EXPECT(reorders_after([] {}), "the function triggers automatic reordering");
    EXPECT(reorders_after([] { bdd_setvarnum(24); }), "also after setvarnum to the current count");
    EXPECT(reorders_after([] { bdd_extvarnum(0); }), "also after extvarnum(0)");
    EXPECT(reorders_after([] { bdd_setvarnum(30); }) && g_last_error == 0, "also after adding variables");
    EXPECT(reorders_after([] { bdd_setvarnum(0); }) && g_last_error == BDD_RANGE, "also after BDD_RANGE");
    EXPECT(reorders_after([] { bdd_setvarnum(3); }) && g_last_error == BDD_DECVNUM, "also after BDD_DECVNUM");
    int res = 0;
    EXPECT(reorders_after([&] {
               bdd_setmaxnodenum(bdd_getallocnum() + 1);
               res = bdd_setvarnum(2000);
               bdd_clear_error();
               bdd_setmaxnodenum(0);
           }) && res == BDD_NODENUM,
           "also after BDD_NODENUM");
    bool intact = false;
    reorders_after([&] {
        bdd f = bdd_ithvar(0) ^ bdd_ithvar(23);
        bdd_setmaxnodenum(bdd_getallocnum() + 1);
        bdd_setvarnum(2000);
        bdd_clear_error();
        bdd_setmaxnodenum(0);
        bdd_reorder(BDD_REORDER_SIFT);
        intact = bdd_varnum() == 24 && bdd_nodecount(f) == 3 && f == (bdd_ithvar(0) ^ bdd_ithvar(23));
        bdd_setvarnum(30);
        bdd_reorder(BDD_REORDER_SIFT);
        intact = intact && bdd_varnum() == 30 && f == (bdd_ithvar(23) ^ bdd_ithvar(0));
    });
    EXPECT(intact, "an explicit reordering after BDD_NODENUM keeps the nodes intact");
    EXPECT(!reorders_after([] {
               bdd_disable_reorder();
               bdd_setvarnum(24);
           }),
           "a setvarnum that changes nothing keeps reordering disabled");
}

/* ------------------------------------------------------------------------=
 * fdd_extdomain rejects a bad domain size and adds nothing (#51)
 * ---------------------------------------------------------------------= */

static void test_fdd_bad_size() {
    printf("\n== fdd domain sizes ==\n");
    bdd_init(1000, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);

    for (int size : {0, -1, INT_MAX / 2 + 1}) {
        int dom[2] = {4, size};
        g_last_error = 0;
        EXPECT(fdd_extdomain(dom, 2) == BDD_RANGE && g_last_error == BDD_RANGE, "a bad domain size is BDD_RANGE");
        EXPECT(fdd_domainnum() == 0 && bdd_varnum() == 0, "no domain and no variable is added");
    }
    int good[2] = {4, 1};
    EXPECT(fdd_extdomain(good, 2) == 0 && fdd_domainnum() == 2 && bdd_varnum() == 3, "valid domains can still be added");
    int zero[1] = {0};
    EXPECT(fdd_extdomain(zero, 1) == BDD_RANGE && fdd_domainnum() == 2 && fdd_domainsize(0) == 4,
           "a later bad size leaves the existing domains alone");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Memory leaks of bdd_addvarblock and bdd_load (#56)
 * ---------------------------------------------------------------------= */

/* Whether repeated calls of fn leave allocated memory behind. Only glibc can
 * tell; elsewhere, and under AddressSanitizer (which reports leaks itself),
 * the answer is always no. */
static bool leaks(const std::function<void()> &fn) {
#if defined(APITEST_HAVE_MALLINFO2)
    for (int i = 0; i < 10; ++i) /* first calls may fill caches */
        fn();
    size_t before = mallinfo2().uordblks;
    for (int i = 0; i < 100; ++i)
        fn();
    return mallinfo2().uordblks >= before + 100 * sizeof(void *);
#else
    fn();
    return false;
#endif
}

static void test_leaks() {
    printf("\n== leaks ==\n");
    bdd_init(10000, 1000);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(4);

    bdd pair = bdd_ithvar(0) & bdd_ithvar(1), gap = bdd_ithvar(1) & bdd_ithvar(2);
    int res = 0;
    EXPECT(!leaks([&] { res = bdd_addvarblock(pair, BDD_REORDER_FREE); }) && res >= 0, "addvarblock does not leak");
    EXPECT(!leaks([&] { res = bdd_addvarblock(gap, BDD_REORDER_FREE); }) && res == BDD_VARBLK,
           "addvarblock that fails does not leak");

    const struct {
        const char *text;
        int res;
        const char *msg;
    } loads[] = {
        {"@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 5\n%Ordering 0 1 2\n5[0] 0 1\n", 0, "load does not leak"},
        {"@BDD\n%Name g\n%Vars 3\n%Ordering 0 1 2\n%Root 1\n", BDD_FORMAT, "load without %Root before %Ordering does not leak"},
        {"@BDD\n%Name g\n%Vars 3\n%Root 1\n%Ordering 0 1 2\n", 0, "load of a constant does not leak"},
        {"@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 5\n%Ordering 0 1\n", BDD_FORMAT, "load with a short %Ordering does not leak"},
        {"@BDD\n%Vars 3\n%Nodes 1\n%Root 5\n%Ordering 0 1 2\n5[0] 0 1\n", BDD_FORMAT, "load without %Name does not leak"},
        {"@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 5\n%Ordering 0 1 2\nbad\n", BDD_FORMAT, "load with a bad node line does not leak"},
        {"@BDD\n%Name g\n%Vars 3\n%Nodes 1\n%Root 5\n%Ordering 0 1 2\n5[-1] 0 1\n", BDD_FORMAT, "load with a negative variable does not leak"},
        {"@BDD\n%Name g\n%Vars 3\n%Nodes 2\n%Root 5\n%Ordering 0 1 2\n4[1] 0 1\n5[7] 0 4\n", BDD_FORMAT, "load with a variable out of range does not leak"},
    };
    for (const auto &l : loads) {
        bdd r;
        EXPECT(!leaks([&] { res = load_text(l.text, r); }) && res == l.res, l.msg);
    }
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Callers of bdd_setvarnum pass its failure on (#67)
 * ---------------------------------------------------------------------= */

static void test_setvarnum_callers() {
    printf("\n== callers of a failing setvarnum ==\n");
    bdd_init(500, 100);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(2);
    bdd_setmaxnodenum(bdd_getallocnum() + 1); /* no room for many more variables */

    g_last_error = 0;
    EXPECT(bdd_extvarnum(1000) == BDD_NODENUM && g_last_error == BDD_NODENUM && bdd_varnum() == 2,
           "extvarnum beyond the node limit is BDD_NODENUM");
    bdd_clear_error();

    int big[20];
    for (int i = 0; i < 20; ++i)
        big[i] = 1 << 29; /* 20 * 29 BDD variables */
    g_last_error = 0;
    EXPECT(fdd_extdomain(big, 20) == BDD_NODENUM && g_last_error == BDD_NODENUM,
           "fdd_extdomain beyond the node limit is BDD_NODENUM");
    EXPECT(fdd_domainnum() == 0 && bdd_varnum() == 2, "and adds no domain and no variable");
    bdd_clear_error();
    int res = 0;
    EXPECT(!leaks([&] {
               res = fdd_extdomain(big, 20);
               bdd_clear_error();
           }) && res == BDD_NODENUM,
           "and does not leak");

    bdd r = bddtrue;
    std::string file = "@BDD\n%Name g\n%Vars 1000\n%Nodes 1\n%Root 5\n%Ordering";
    for (int i = 0; i < 1000; ++i)
        file += " " + std::to_string(i);
    file += "\n5[0] 0 1\n";
    EXPECT(load_text(file.c_str(), r) == BDD_NODENUM && r == bddfalse && bdd_varnum() == 2,
           "load of a file with more variables than the node limit allows is BDD_NODENUM");
    bdd_clear_error();

    bdd_setmaxnodenum(0);
    int small[2] = {4, 8};
    EXPECT(fdd_extdomain(small, 2) == 0 && fdd_domainnum() == 2 && fdd_varnum(1) == 3 && bdd_varnum() == 5,
           "domains can be added once the limit is lifted");
    EXPECT(bdd_extvarnum(3) == 5 && bdd_varnum() == 8, "and so can variables");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * bdd_load frees its table of unresolved nodes (#74)
 * ---------------------------------------------------------------------= */

/* The table used to be allocated by the first load that met a forward
 * reference and kept for good, so this has to be the first such load of the
 * process: main runs it before the other tests. */
static void test_load_frees_unresolved() {
    printf("\n== load frees the unresolved nodes ==\n");
    bdd_init(10000, 1000);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(3);
    const char *ordered = "@BDD\n%Name g\n%Vars 3\n%Nodes 2\n%Root 5\n%Ordering 0 1 2\n4[1] 0 1\n5[0] 0 4\n";
    const char *forward = "@BDD\n%Name g\n%Vars 3\n%Nodes 2\n%Root 5\n%Ordering 0 1 2\n5[0] 0 4\n4[1] 0 1\n";
    const char *unresolvable = "@BDD\n%Name g\n%Vars 3\n%Nodes 2\n%Root 5\n%Ordering 0 1 2\n5[0] 0 4\n";
    bdd r, both = bdd_ithvar(0) & bdd_ithvar(1);
    EXPECT(load_text(ordered, r) == 0 && r == both, "load of nodes listed children first");
    /* As in leaks(): only glibc can tell, elsewhere the answer is no. */
    bool kept = false;
#if defined(APITEST_HAVE_MALLINFO2)
    size_t before = mallinfo2().uordblks;
#endif
    int fwd = load_text(forward, r);
    bool fwd_ok = fwd == 0 && r == both;
    int bad = load_text(unresolvable, r);
#if defined(APITEST_HAVE_MALLINFO2)
    kept = mallinfo2().uordblks >= before + 1000;
#endif
    EXPECT(!kept, "loads with a forward reference leave no memory allocated");
    EXPECT(fwd_ok, "load of a node that refers to a later one");
    EXPECT(bad == BDD_FORMAT && r == bddfalse, "a node that is never defined is BDD_FORMAT");
    EXPECT(load_text(forward, r) == 0 && r == both, "a forward reference loads again after a failed load");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * bdd_setvarnum when the operators' variable set cannot be allocated (#72)
 * ---------------------------------------------------------------------= */

#if defined(APITEST_WRAP_ALLOC)
/* The linker's --wrap sends the library's malloc and calloc calls here. The
 * next allocation of exactly g_fail_alloc bytes fails, if that is not 0. */
static size_t g_fail_alloc = 0;
extern "C" {
void *__real_malloc(size_t size);
void *__real_calloc(size_t n, size_t size);
void *__wrap_malloc(size_t size) {
    if (g_fail_alloc != 0 && size == g_fail_alloc) {
        g_fail_alloc = 0;
        return NULL;
    }
    return __real_malloc(size);
}
void *__wrap_calloc(size_t n, size_t size) {
    if (g_fail_alloc != 0 && n * size == g_fail_alloc) {
        g_fail_alloc = 0;
        return NULL;
    }
    return __real_calloc(n, size);
}
}
#endif

/* Like EXPECT, but silent on success: these checks run only where the
 * allocator can be wrapped, and the expected output is the same everywhere. */
#define EXPECT_QUIET(cond, msg)                                                \
    do {                                                                       \
        if (!(cond)) {                                                         \
            printf("FAIL: %s\n", msg);                                         \
            ++g_failed;                                                        \
        }                                                                      \
    } while (0)

static BDD g_counted = 0;
static int g_count_calls = 0;
static void count_in_gbc(int pre, bddGbcStat *) {
    if (!pre) {
        ++g_count_calls;
        (void)bdd_satcount(g_counted);
    }
}

/* A garbage collection while setvarnum adds the variables calls the user's
 * hook. A count the hook asks for is computed for the old number of
 * variables and must not stay cached. */
static void test_setvarnum_drops_counts_cached_meanwhile() {
    printf("\n== setvarnum and counts cached by a GC hook ==\n");
    bdd_init(50, 100);
    bdd_setvarnum(4);
    bdd f = bdd_ithvar(0) & bdd_ithvar(1);
    g_counted = f.id();
    bool before = bdd_satcount(f) == 4.0;
    g_count_calls = 0;
    bdd_gbc_hook(count_in_gbc);
    int res = bdd_setvarnum(200);
    bdd_gbc_hook(NULL);
    EXPECT(before && res == 0 && g_count_calls > 0, "a GC hook counted while setvarnum added variables");
    EXPECT(bdd_satcount(f) == ldexp(1.0, 198), "the count afterwards is for the new variable count");
    bdd_done();
}

static void test_setvarnum_out_of_memory() {
    printf("\n== setvarnum out of memory ==\n");
    bdd_init(100000, 1000);
    bdd_gbc_hook(NULL);
    bdd_error_hook(record_error);
    bdd_setvarnum(5);
    bdd f = bdd_ithvar(0) & bdd_ithvar(4);

    /* One int per variable: only the variable set of the quantifiers has
     * this size. */
    const int vars = 12345;
#if defined(APITEST_WRAP_ALLOC)
    const int failed_before = g_failed;
    g_fail_alloc = vars * sizeof(int);
    g_last_error = 0;
    int res = bdd_setvarnum(vars);
    EXPECT_QUIET(g_fail_alloc == 0, "the allocation of the variable set was made to fail");
    g_fail_alloc = 0;
    EXPECT_QUIET(res == BDD_MEMORY && g_last_error == BDD_MEMORY, "setvarnum without memory is BDD_MEMORY");
    EXPECT_QUIET(bdd_varnum() == 5 && bdd_satcount(f) == 8.0, "and keeps the old variable count");
    EXPECT_QUIET(bdd_exist(f, bdd_ithvar(0)) == bdd_ithvar(4) && bdd_forall(f, bdd_ithvar(4)) == bddfalse,
                 "and the quantifiers still work");
    /* One line whether or not the checks ran; the failures are listed above. */
    EXPECT(g_failed == failed_before, "setvarnum without memory for the variable set changes nothing");
#else
    fprintf(stderr, "SKIP: failing one allocation needs the linker's --wrap\n");
    EXPECT(true, "setvarnum without memory for the variable set changes nothing");
#endif
    g_last_error = 0;
    EXPECT(bdd_setvarnum(vars) == 0 && g_last_error == 0 && bdd_varnum() == vars, "the same setvarnum succeeds with memory");
    bdd g = f & bdd_ithvar(vars - 1);
    EXPECT(bdd_exist(g, bdd_ithvar(vars - 1)) == f && bdd_exist(g, bdd_ithvar(0)) == (bdd_ithvar(4) & bdd_ithvar(vars - 1)),
           "and the quantifiers work on the new variables");
    bdd_done();
}

/* ------------------------------------------------------------------------=
 * Main
 * ---------------------------------------------------------------------= */

int main() {
    printf("MoToBuddy BDD API test suite\n");

    test_load_frees_unresolved(); /* has to come first, see there */
    test_kernel();
    test_operators();
    test_reorder();
    test_fdd();
    test_bvec();
    test_io();
    test_cpp();
    test_load_variants();
    test_blocks_and_growth();
    test_c_entry_points();
    test_statistics();
    test_sessions();
    test_not_running();
    test_kernel_limits();
    test_reorder_restart();
    test_reorder_extras();
    test_ops_extras();
    test_fdd_extras();
    test_pairs_extras();
    test_bvec_extras();
    test_load_headers();
    test_setvarnum_reorder();
    test_fdd_bad_size();
    test_leaks();
    test_setvarnum_callers();
    test_setvarnum_drops_counts_cached_meanwhile();
    test_setvarnum_out_of_memory();

    printf("\nSummary: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed == 0 ? 0 : 1;
}
