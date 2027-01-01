/**
 * @file evddtest.cpp
 * @brief Unit tests for the EVDD value layer, kernel and operations.
 *
 * Spec for test-driven implementation of src/evdd_value.c. Run:
 *   ./evddtest
 * A test is done when it prints PASS. Mixed-type and freeze errors use a
 * non-exiting bdd_error_hook so the suite can keep going.
 */

#ifdef CPLUSPLUS
#undef CPLUSPLUS
#endif

#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "bdd.h"
#include "evdd.h"
#include "evdd_kernel.h"
#include "evdd_op.h"
extern "C" {
#include "cache.h"
}
#include "evdd_value.h"

/* ------------------------------------------------------------------------=
 * Harness (same idea as mtbddtest.cpp)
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

static int g_last_error = 0;
static int g_error_count = 0;
static int g_freefun_calls = 0;

static void test_errhandler(int e) {
    g_last_error = e;
    ++g_error_count;
}

static void reset_errors(void) {
    g_last_error = 0;
    g_error_count = 0;
}

static int nearly(double a, double b) { return std::fabs(a - b) < 1e-9; }

/* ------------------------------------------------------------------------=
 * Int payloads
 * ---------------------------------------------------------------------= */

static int *box_int(int v) {
    int *p = (int *)malloc(sizeof(int));
    *p = v;
    return p;
}

static int int_val(void *p) { return p ? *(int *)p : 0; }

static unsigned int_hash(void *a) { return (unsigned)int_val(a); }

static int int_cmp(void *a, void *b) { return int_val(a) == int_val(b); }

static void int_free_internals(void *a) {
    (void)a;
    ++g_freefun_calls;
}

static char *int_tostr(void *a, char *buf, size_t n) {
    snprintf(buf, n, "%d", int_val(a));
    return buf;
}

static void *int_mul(void *a, void *b) { return box_int(int_val(a) * int_val(b)); }
static void *int_div(void *a, void *b) { return box_int(int_val(a) / int_val(b)); }
static void *int_add(void *a, void *b) { return box_int(int_val(a) + int_val(b)); }
static void *int_sub(void *a, void *b) { return box_int(int_val(a) - int_val(b)); }
static int int_is_zero(void *a) { return int_val(a) == 0; }
static int int_is_one(void *a) { return int_val(a) == 1; }
static int int_abs_cmp(void *a, void *b) {
    int aa = std::abs(int_val(a));
    int bb = std::abs(int_val(b));
    return (aa > bb) - (aa < bb);
}
static void *int_abs_sq(void *a) {
    int v = int_val(a);
    return box_int(v * v);
}

/* ------------------------------------------------------------------------=
 * Double payloads
 * ---------------------------------------------------------------------= */

static double *box_dbl(double v) {
    double *p = (double *)malloc(sizeof(double));
    *p = v;
    return p;
}

static double dbl_val(void *p) { return p ? *(double *)p : 0.0; }

static unsigned dbl_hash(void *a) {
    double v = dbl_val(a);
    unsigned h;
    memcpy(&h, &v, sizeof(h));
    return h;
}

static int dbl_cmp(void *a, void *b) { return dbl_val(a) == dbl_val(b); }

static char *dbl_tostr(void *a, char *buf, size_t n) {
    snprintf(buf, n, "%g", dbl_val(a));
    return buf;
}

static void *dbl_mul(void *a, void *b) { return box_dbl(dbl_val(a) * dbl_val(b)); }
static void *dbl_div(void *a, void *b) { return box_dbl(dbl_val(a) / dbl_val(b)); }
static void *dbl_add(void *a, void *b) { return box_dbl(dbl_val(a) + dbl_val(b)); }
static void *dbl_sub(void *a, void *b) { return box_dbl(dbl_val(a) - dbl_val(b)); }
static int dbl_is_zero(void *a) { return dbl_val(a) == 0.0; }
static int dbl_is_one(void *a) { return dbl_val(a) == 1.0; }
static int dbl_abs_cmp(void *a, void *b) {
    double aa = std::fabs(dbl_val(a));
    double bb = std::fabs(dbl_val(b));
    return (aa > bb) - (aa < bb);
}
static void *dbl_abs_sq(void *a) {
    double v = dbl_val(a);
    return box_dbl(v * v);
}
static void *dbl_sqrt(void *a) { return box_dbl(std::sqrt(dbl_val(a))); }

/* ------------------------------------------------------------------------=
 * Custom normalize: always factor the high edge when it is nonzero.
 * ---------------------------------------------------------------------= */

static evddNormResult high_unit_norm(evdd_value_id w_low, evdd_value_id w_high) {
    evddNormResult r;
    if (evdd_value_is_zero(w_high)) {
        r.w_low = w_low;
        r.w_high = w_high;
        r.incoming = evdd_value_unit_from_pair(w_low, w_high);
        return r;
    }
    r.incoming = w_high;
    r.w_low = evdd_value_div(w_low, w_high);
    r.w_high = evdd_value_unit(w_high);
    return r;
}

/* ------------------------------------------------------------------------=
 * Setup / teardown
 * ---------------------------------------------------------------------= */

static evdd_value_type register_int_type(void) {
    evdd_value_type t = evdd_new_value_type();
    evdd_register_hash_function(t, int_hash);
    evdd_register_compare_function(t, int_cmp);
    evdd_register_free_function(t, int_free_internals);
    evdd_register_to_str_function(t, int_tostr);
    evdd_register_mul_function(t, int_mul);
    evdd_register_div_function(t, int_div);
    evdd_register_add_function(t, int_add);
    evdd_register_sub_function(t, int_sub);
    evdd_register_is_zero_function(t, int_is_zero);
    evdd_register_is_one_function(t, int_is_one);
    evdd_register_abs_cmp_function(t, int_abs_cmp);
    evdd_register_abs_sq_function(t, int_abs_sq);
    return t;
}

static evdd_value_type register_dbl_type(void) {
    evdd_value_type t = evdd_new_value_type();
    evdd_register_hash_function(t, dbl_hash);
    evdd_register_compare_function(t, dbl_cmp);
    evdd_register_free_function(t, int_free_internals);
    evdd_register_to_str_function(t, dbl_tostr);
    evdd_register_mul_function(t, dbl_mul);
    evdd_register_div_function(t, dbl_div);
    evdd_register_add_function(t, dbl_add);
    evdd_register_sub_function(t, dbl_sub);
    evdd_register_is_zero_function(t, dbl_is_zero);
    evdd_register_is_one_function(t, dbl_is_one);
    evdd_register_abs_cmp_function(t, dbl_abs_cmp);
    evdd_register_abs_sq_function(t, dbl_abs_sq);
    evdd_register_sqrt_function(t, dbl_sqrt);
    return t;
}

static evdd_value_id intern_int(evdd_value_type t, int v) {
    return evdd_value_intern(box_int(v), t);
}

static evdd_value_id intern_dbl(evdd_value_type t, double v) {
    return evdd_value_intern(box_dbl(v), t);
}

static evdd_value_id one_int(evdd_value_type t) { return intern_int(t, 1); }
static evdd_value_id one_dbl(evdd_value_type t) { return intern_dbl(t, 1.0); }
static EVDD unit_const_int(evdd_value_type t) { return evdd_const(one_int(t)); }
static EVDD unit_const_dbl(evdd_value_type t) { return evdd_const(one_dbl(t)); }

static int get_int(evdd_value_id id) {
    if (id == EVDD_VALUE_ZERO)
        return 0;
    return int_val(evdd_value_get(id));
}

static double get_dbl(evdd_value_id id) {
    if (id == EVDD_VALUE_ZERO)
        return 0.0;
    return dbl_val(evdd_value_get(id));
}

static void teardown_values(void) {
    evdd_value_done();
    evdd_value_types_done();
}

/* ------------------------------------------------------------------------=
 * Tests
 * ---------------------------------------------------------------------= */

static void test_type_registry(void) {
    printf("\n== type registry ==\n");

    EXPECT(evdd_value_type_number == 0 && evdd_value_functions_list == NULL,
           "registry starts empty");

    evdd_value_type t0 = evdd_new_value_type();
    evdd_value_type t1 = evdd_new_value_type();
    EXPECT(t0 == 0 && t1 == 1 && t0 != t1, "new types are 0, 1, …");
    EXPECT(evdd_value_type_number == 2, "type_number is live count");
    EXPECT(evdd_value_type_size >= evdd_value_type_number,
           "type_size is allocated capacity");
    EXPECT(evdd_value_functions_list != NULL, "functions list allocated");

    evdd_new_value_type();
    evdd_new_value_type();
    EXPECT(evdd_value_type_number == 4, "four types registered");
    EXPECT(evdd_value_type_size >= 4, "capacity grew for fourth type");

    teardown_values();
}

static void test_register_callbacks(void) {
    printf("\n== register callbacks ==\n");
    evdd_value_type t = register_int_type();

    EXPECT(EVDDVALUEHASH(t) == int_hash, "hash registered");
    EXPECT(EVDDVALUECOMPARE(t) == int_cmp, "compare registered");
    EXPECT(EVDDVALUEFREE(t) == int_free_internals, "free registered");
    EXPECT(EVDDVALUETOSTR(t) == int_tostr, "to_str registered");
    EXPECT(EVDDVALUEMUL(t) == int_mul, "mul registered");
    EXPECT(EVDDVALUEDIV(t) == int_div, "div registered");
    EXPECT(EVDDVALUEADD(t) == int_add, "add registered");
    EXPECT(EVDDVALUESUB(t) == int_sub, "sub registered");
    EXPECT(EVDDVALUEISZERO(t) == int_is_zero, "is_zero registered");
    EXPECT(EVDDVALUEISONE(t) == int_is_one, "is_one registered");
    EXPECT(EVDDVALUEABSCMP(t) == int_abs_cmp, "abs_cmp registered");
    EXPECT(EVDDVALUEABSSQ(t) == int_abs_sq, "abs_sq registered");

    evdd_value_type d = register_dbl_type();
    EXPECT(EVDDVALUESQRT(d) == dbl_sqrt, "sqrt registered");

    reset_errors();
    evdd_register_hash_function((evdd_value_type)evdd_value_type_number, int_hash);
    EXPECT(g_error_count >= 1, "register rejects type == type_number");

    teardown_values();
}

static void test_types_done_reinit(void) {
    printf("\n== types_done / reinit ==\n");
    evdd_new_value_type();
    evdd_value_types_done();
    EXPECT(evdd_value_functions_list == NULL, "types_done frees the list");
    EXPECT(evdd_value_type_number == 0 && evdd_value_type_size == 0,
           "types_done resets counters");

    evdd_value_type t = evdd_new_value_type();
    EXPECT(t == 0 && evdd_value_type_number == 1, "new_type works after types_done");
    teardown_values();
}

static void test_intern_uniquing(void) {
    printf("\n== intern uniquing ==\n");
    (void)register_int_type(); /* type 0: get_type stub returns 0, so use type 1 */
    evdd_value_type t = register_int_type();

    evdd_value_id a1 = intern_int(t, 42);
    evdd_value_id a2 = intern_int(t, 42);
    evdd_value_id b = intern_int(t, 7);

    EXPECT(a1 != EVDD_VALUE_ZERO && get_int(a1) == 42,
           "interned payload is not bare ZERO");
    EXPECT(a1 == a2 && get_int(a2) == 42, "equal values intern to the same id");
    EXPECT(a1 != b && get_int(b) == 7, "distinct values get distinct ids");
    EXPECT(get_int(a1) == 42, "get returns stored int");
    EXPECT(evdd_value_get_type(a1) == t, "get_type preserves type");
    EXPECT(evdd_value_get_type(b) == t, "get_type on second value");

    evdd_value_id five = intern_int(t, 5);
    evdd_value_id z = evdd_value_intern(NULL, t);
    EXPECT(get_int(five) == 5 && z == EVDD_VALUE_ZERO, "NULL intern maps to ZERO");

    EXPECT(get_int(five) == 5 && intern_int(t, 0) == EVDD_VALUE_ZERO,
           "is_zero payload collapses to ZERO");
    evdd_value_id one = intern_int(t, 1);
    EXPECT(get_int(five) == 5 && one != EVDD_VALUE_ZERO && evdd_value_is_one(one),
           "is_one payload stays typed and is_one");
    EXPECT(intern_int(t, 1) == one, "typed ones uniquify");

    EXPECT(evdd_value_get(EVDD_VALUE_ZERO) == NULL, "get(ZERO) is NULL");
    EXPECT(evdd_value_get(one) != NULL, "get(typed one) is non-NULL");

    teardown_values();
}

/* Bit pattern vs a scaled integer. Equal payloads land in different buckets. */
static unsigned hash_bits(void *a)
{
    double v = dbl_val(a);
    unsigned long long u;
    memcpy(&u, &v, 8);
    return (unsigned)(u ^ (u >> 32));
}

static unsigned hash_scaled(void *a)
{
    return (unsigned)(dbl_val(a) * 1e6);
}

static int cmp_near(void *a, void *b)
{
    double d = dbl_val(a) - dbl_val(b);
    if (d < 0)
        d = -d;
    return d <= 1e-3;
}

/* Stands in for a late arithmetic change: indexing must not care. */
static void *dbl_add_as_mul(void *a, void *b)
{
    return box_dbl(dbl_val(a) + dbl_val(b));
}

/* Hash, compare, and is-zero pick the id. A change after the first stored
 * row would give one value two ids. Arithmetic callbacks stay mutable. */
static void test_intern_index_callback_freeze(void)
{
    evdd_value_id a, b, c, d, e, zid, two, three;

    printf("\n== intern index callback freeze ==\n");

    evdd_value_type t = evdd_new_value_type();
    evdd_register_hash_function(t, hash_scaled);
    evdd_register_hash_function(t, hash_bits);
    evdd_register_compare_function(t, dbl_cmp);
    evdd_register_free_function(t, int_free_internals);
    EXPECT(EVDDVALUEHASH(t) == hash_bits,
           "hash freeze: register before intern replaces the callback");
    a = intern_dbl(t, 0.5);
    reset_errors();
    evdd_register_hash_function(t, hash_scaled);
    b = intern_dbl(t, 0.5);
    EXPECT(g_error_count >= 1 && g_last_error == BDD_OP &&
               EVDDVALUEHASH(t) == hash_bits,
           "hash freeze: register after intern is rejected");
    EXPECT(a == b && a != EVDD_VALUE_ZERO,
           "hash freeze: equal value keeps the first id");

    evdd_value_type u = evdd_new_value_type();
    evdd_register_hash_function(u, hash_scaled);
    evdd_register_compare_function(u, dbl_cmp);
    evdd_register_free_function(u, int_free_internals);
    c = intern_dbl(u, 0.5);
    d = intern_dbl(u, 0.5000001);
    reset_errors();
    evdd_register_compare_function(u, cmp_near);
    e = intern_dbl(u, 0.5000001);
    EXPECT(g_error_count >= 1 && g_last_error == BDD_OP &&
               EVDDVALUECOMPARE(u) == dbl_cmp,
           "compare freeze: register after intern is rejected");
    EXPECT(c != d && e == d,
           "compare freeze: near values stay on the ids exact compare gave them");

    evdd_value_type z = evdd_new_value_type();
    evdd_register_hash_function(z, hash_bits);
    evdd_register_compare_function(z, dbl_cmp);
    evdd_register_free_function(z, int_free_internals);
    zid = intern_dbl(z, 0.0);
    reset_errors();
    evdd_register_is_zero_function(z, dbl_is_zero);
    EXPECT(g_error_count >= 1 && g_last_error == BDD_OP &&
               EVDDVALUEISZERO(z) == NULL,
           "is_zero freeze: register after intern is rejected");
    EXPECT(zid != EVDD_VALUE_ZERO && intern_dbl(z, 0.0) == zid,
           "is_zero freeze: a later zero stays on the typed id");

    evdd_value_type m = register_dbl_type();
    two = intern_dbl(m, 2.0);
    three = intern_dbl(m, 3.0);
    reset_errors();
    evdd_register_mul_function(m, dbl_add_as_mul);
    EXPECT(g_error_count == 0 && EVDDVALUEMUL(m) == dbl_add_as_mul,
           "mul stays mutable after intern");
    /* Add gives 5, mul would give 6. */
    EXPECT(nearly(get_dbl(evdd_value_mul(two, three)), 5.0),
           "mul after intern uses the new callback");

    evdd_value_done();
    evdd_register_hash_function(t, hash_scaled);
    EXPECT(EVDDVALUEHASH(t) == hash_scaled,
           "hash freeze: value_done allows a new hash");
    a = intern_dbl(t, 0.5);
    b = intern_dbl(t, 0.5);
    EXPECT(a == b, "hash freeze: the new hash still uniquifies");

    teardown_values();
}

static void test_intern_hash_index_scale(void) {
    printf("\n== intern hash index scale ==\n");
    evdd_value_type t = register_int_type();
    /* Past initial idx cap (1024) and at least one grow (2048+). */
    const int n = 20000;
    evdd_value_id *ids = (evdd_value_id *)malloc((size_t)(n + 1) * sizeof(*ids));
    int i;
    int ok_unique = 1;
    int ok_roundtrip = 1;
    int ok_rehit = 1;

    EXPECT(ids != NULL, "allocate id scratch for scale test");
    if (ids == NULL) {
        teardown_values();
        return;
    }

    EXPECT(intern_int(t, 0) == EVDD_VALUE_ZERO,
           "zero still collapses with hash index");

    for (i = 1; i <= n; i++)
        ids[i] = intern_int(t, i);

    for (i = 1; i <= n; i++) {
        if (get_int(ids[i]) != i)
            ok_roundtrip = 0;
        if (ids[i] == EVDD_VALUE_ZERO)
            ok_unique = 0;
    }
    for (i = 1; i < n; i++) {
        if (ids[i] == ids[i + 1])
            ok_unique = 0;
    }

    EXPECT(ok_roundtrip, "all 20k payloads round-trip after index grows");
    EXPECT(ok_unique, "all 20k non-zero values got distinct ValueIDs");
    EXPECT(evddValueUsed == n, "evddValueUsed counts every non-zero intern");

    for (i = 1; i <= n; i += 97) {
        if (intern_int(t, i) != ids[i])
            ok_rehit = 0;
    }
    EXPECT(ok_rehit, "sparse re-intern hits index after multiple grows");
    EXPECT(intern_int(t, 1) == ids[1] && intern_int(t, n) == ids[n],
           "first and last re-intern hit after scale");

    free(ids);
    teardown_values();
}

static void test_intern_hash_index_grow_boundary(void) {
    printf("\n== intern hash index grow boundary ==\n");
    evdd_value_type t = register_int_type();
    /* Load factor triggers grow when 2*(cnt+1) > cap; first grow at cnt=512
     * with cap=1024. Cross 512, 1024, 2048 and re-check early ids. */
    const int checkpoints[] = {500, 512, 513, 1000, 1024, 1025, 2000, 2048, 2049};
    evdd_value_id early[3];
    int i, c;
    int ok = 1;

    early[0] = intern_int(t, 1);
    early[1] = intern_int(t, 2);
    early[2] = intern_int(t, 3);

    for (i = 4; i <= 2100; i++)
        (void)intern_int(t, i);

    for (c = 0; c < (int)(sizeof(checkpoints) / sizeof(checkpoints[0])); c++) {
        int v = checkpoints[c];
        if (get_int(intern_int(t, v)) != v)
            ok = 0;
    }
    EXPECT(ok, "values around grow thresholds still resolve");
    EXPECT(intern_int(t, 1) == early[0] && intern_int(t, 2) == early[1] &&
               intern_int(t, 3) == early[2],
           "pre-grow ids stay stable and findable after grows");
    teardown_values();
}

static unsigned const_hash(void *a) {
    (void)a;
    return 1u;
}

static unsigned low_bits_hash(void *a) {
    /* Force many values into a few start slots (stress linear probe). */
    return (unsigned)int_val(a) & 0xfu;
}

static void test_intern_hash_collision(void) {
    printf("\n== intern hash collision ==\n");
    evdd_value_type t = evdd_new_value_type();
    evdd_register_hash_function(t, const_hash);
    evdd_register_compare_function(t, int_cmp);
    evdd_register_free_function(t, int_free_internals);
    evdd_register_is_zero_function(t, int_is_zero);
    evdd_register_is_one_function(t, int_is_one);

    evdd_value_id a = intern_int(t, 10);
    evdd_value_id b = intern_int(t, 20);
    EXPECT(a != b && get_int(a) == 10 && get_int(b) == 20,
           "equal hashes still intern separately when compare differs");
    EXPECT(intern_int(t, 10) == a && intern_int(t, 20) == b,
           "collision chain re-intern finds the right payload");
    teardown_values();
}

static void test_intern_long_collision_chain(void) {
    printf("\n== intern long collision chain ==\n");
    evdd_value_type t = evdd_new_value_type();
    const int n = 800;
    evdd_value_id *ids = (evdd_value_id *)malloc((size_t)(n + 1) * sizeof(*ids));
    int i;
    int ok = 1;

    evdd_register_hash_function(t, const_hash);
    evdd_register_compare_function(t, int_cmp);
    evdd_register_free_function(t, int_free_internals);
    evdd_register_is_zero_function(t, int_is_zero);
    evdd_register_is_one_function(t, int_is_one);

    EXPECT(ids != NULL, "allocate scratch for collision-chain test");
    if (ids == NULL) {
        teardown_values();
        return;
    }

    for (i = 1; i <= n; i++)
        ids[i] = intern_int(t, i);

    for (i = 1; i <= n; i++) {
        if (intern_int(t, i) != ids[i] || get_int(ids[i]) != i)
            ok = 0;
    }
    EXPECT(ok, "800 same-hash values distinct and re-findable via probe");

    g_freefun_calls = 0;
    EXPECT(intern_int(t, n / 2) == ids[n / 2], "mid-chain dedup returns live id");
    EXPECT(g_freefun_calls == 1, "mid-chain dedup frees the unused payload");

    free(ids);
    teardown_values();
}

static void test_intern_clustered_hash(void) {
    printf("\n== intern clustered hash ==\n");
    evdd_value_type t = evdd_new_value_type();
    const int n = 4000;
    int i;
    int ok = 1;

    evdd_register_hash_function(t, low_bits_hash);
    evdd_register_compare_function(t, int_cmp);
    evdd_register_free_function(t, int_free_internals);
    evdd_register_is_zero_function(t, int_is_zero);
    evdd_register_is_one_function(t, int_is_one);

    for (i = 1; i <= n; i++)
        (void)intern_int(t, i);
    for (i = 1; i <= n; i += 16) {
        if (get_int(intern_int(t, i)) != i)
            ok = 0;
    }
    EXPECT(ok, "low-bit hash clusters still resolve after grow");
    teardown_values();
}

static void test_intern_no_hash_fallback(void) {
    printf("\n== intern no-hash linear fallback ==\n");
    evdd_value_type t = evdd_new_value_type();
    evdd_value_id a, b, a2;

    /* No hash callback: must use linear scan of evddValues. */
    evdd_register_compare_function(t, int_cmp);
    evdd_register_free_function(t, int_free_internals);
    evdd_register_is_zero_function(t, int_is_zero);
    evdd_register_is_one_function(t, int_is_one);

    a = intern_int(t, 11);
    b = intern_int(t, 22);
    a2 = intern_int(t, 11);
    EXPECT(a != EVDD_VALUE_ZERO && b != a && get_int(b) == 22,
           "no-hash interns distinct values");
    EXPECT(a2 == a && get_int(a) == 11, "no-hash re-intern dedups via linear scan");
    teardown_values();
}

static unsigned g_unstable_hash = 0;
static unsigned unstable_hash(void *) { return g_unstable_hash++; }
static void cell_int(void *p, long long *cell) { cell[0] = int_val(p); }

/* A new row must compare equal to itself and hash the same twice. Debug
 * builds report a violation as one BDD_OP; release builds skip the check.
 * Either way the row is stored, since test_errhandler returns. */
static void test_intern_contract_check(void) {
    printf("\n== intern hash/compare contract check ==\n");
#ifdef NDEBUG
    const int expected = 0;
#else
    const int expected = 1;
#endif
    (void)register_int_type(); /* keep the tested types away from type 0 */
    evdd_value_type d = register_dbl_type();
    evdd_value_type u = evdd_new_value_type();
    evdd_register_hash_function(u, unstable_hash);
    evdd_register_compare_function(u, int_cmp);
    evdd_register_free_function(u, int_free_internals);
    evdd_register_is_zero_function(u, int_is_zero);
    evdd_register_is_one_function(u, int_is_one);

    reset_errors();
    evdd_value_id one = intern_dbl(d, 2.5);
    EXPECT(one != EVDD_VALUE_ZERO && g_error_count == 0,
           "contract check: a well-behaved value reports nothing");

    reset_errors();
    evdd_value_id nan = intern_dbl(d, NAN);
    EXPECT(nan != EVDD_VALUE_ZERO && std::isnan(get_dbl(nan)) &&
               g_error_count == expected &&
               g_last_error == (expected ? BDD_OP : 0),
           "contract check: a NaN under == is reported in debug builds");

    reset_errors();
    evdd_value_id v = intern_int(u, 7);
    EXPECT(v != EVDD_VALUE_ZERO && get_int(v) == 7 &&
               g_error_count == expected &&
               g_last_error == (expected ? BDD_OP : 0),
           "contract check: an unstable hash is reported in debug builds");

    /* A cell type chooses its bucket by cell; the hash callback is still
     * checked for returning the same value twice. */
    evdd_value_type c = evdd_new_value_type();
    evdd_register_cell_function(c, cell_int, 1);
    evdd_register_hash_function(c, unstable_hash);
    evdd_register_compare_function(c, int_cmp);
    evdd_register_free_function(c, int_free_internals);
    evdd_register_is_zero_function(c, int_is_zero);
    evdd_register_is_one_function(c, int_is_one);
    reset_errors();
    v = intern_int(c, 8);
    EXPECT(v != EVDD_VALUE_ZERO && get_int(v) == 8 &&
               g_error_count == expected &&
               g_last_error == (expected ? BDD_OP : 0),
           "contract check: an unstable hash on a cell type is reported in debug builds");

    /* No compare callback: intern falls back to pointer equality, and only
     * the hash is checked. */
    evdd_value_type p = evdd_new_value_type();
    evdd_register_hash_function(p, int_hash);
    evdd_register_free_function(p, int_free_internals);
    evdd_register_is_zero_function(p, int_is_zero);
    evdd_register_is_one_function(p, int_is_one);
    reset_errors();
    v = intern_int(p, 9);
    EXPECT(v != EVDD_VALUE_ZERO && get_int(v) == 9 && g_error_count == 0,
           "contract check: a type without a compare callback reports nothing");

    reset_errors();
    teardown_values();
}

static void test_intern_two_types_index(void) {
    printf("\n== intern two types share index ==\n");
    evdd_value_type ta = register_int_type();
    evdd_value_type tb = register_int_type();
    const int n = 3000;
    evdd_value_id *ida = (evdd_value_id *)malloc((size_t)(n + 1) * sizeof(*ida));
    evdd_value_id *idb = (evdd_value_id *)malloc((size_t)(n + 1) * sizeof(*idb));
    int i;
    int ok = 1;

    EXPECT(ida != NULL && idb != NULL, "allocate scratch for two-type index test");
    if (ida == NULL || idb == NULL) {
        free(ida);
        free(idb);
        teardown_values();
        return;
    }

    for (i = 1; i <= n; i++) {
        ida[i] = intern_int(ta, i);
        idb[i] = intern_int(tb, i);
    }
    for (i = 1; i <= n; i++) {
        if (ida[i] == idb[i])
            ok = 0;
        if (intern_int(ta, i) != ida[i] || intern_int(tb, i) != idb[i])
            ok = 0;
        if (evdd_value_get_type(ida[i]) != ta || evdd_value_get_type(idb[i]) != tb)
            ok = 0;
    }
    EXPECT(ok, "same payloads on two types never alias; both index-hits");
    free(ida);
    free(idb);
    teardown_values();
}

static void test_intern_index_survives_value_done(void) {
    printf("\n== intern index cleared by value_done ==\n");
    evdd_value_type t = register_int_type();
    evdd_value_id a, b;
    int i;

    for (i = 1; i <= 1500; i++)
        (void)intern_int(t, i);
    a = intern_int(t, 42);

    evdd_value_done();
    EXPECT(evddValueUsed == 0 && evddLastValueIndex == 0,
           "value_done resets intern counters (index wiped too)");

    b = intern_int(t, 42);
    EXPECT(b != EVDD_VALUE_ZERO && get_int(b) == 42,
           "intern after value_done rebuilds index");
    EXPECT(intern_int(t, 42) == b, "re-intern after rebuild hits new index");
    (void)a; /* pre-done id is dangling; do not use */
    teardown_values();
}

static void test_intern_types_dont_alias(void) {
    printf("\n== intern types do not alias ==\n");
    evdd_value_type ta = register_int_type();
    evdd_value_type tb = register_int_type();

    evdd_value_id a = intern_int(ta, 5);
    evdd_value_id b = intern_int(tb, 5);
    EXPECT(a != b, "same payload, different type_ids, distinct ValueIDs");
    EXPECT(evdd_value_get_type(a) == ta && evdd_value_get_type(b) == tb,
           "each id keeps its type");
    teardown_values();
}

static void test_intern_dedup_freefun(void) {
    printf("\n== intern dedup / freefun ==\n");
    evdd_value_type t = register_int_type();

    g_freefun_calls = 0;
    evdd_value_id a = intern_int(t, 4);
    EXPECT(g_freefun_calls == 0, "first intern does not free the live payload");

    g_freefun_calls = 0;
    evdd_value_id a2 = intern_int(t, 4);
    EXPECT(a2 == a && get_int(a) == 4, "dedup returns the live id");
    EXPECT(g_freefun_calls == 1, "dedup calls freefun on the unused payload");

    g_freefun_calls = 0;
    evdd_value_done();
    EXPECT(g_freefun_calls >= 1, "value_done calls freefun on remaining rows");
    evdd_value_types_done();
}

static void test_value_done_resets(void) {
    printf("\n== value_done resets intern ==\n");
    evdd_value_type t = register_int_type();
    intern_int(t, 9);
    EXPECT(evddValueUsed >= 1, "intern increments evddValueUsed");
    evdd_value_done();
    EXPECT(evddValueUsed == 0, "value_done resets evddValueUsed");

    evdd_value_id a = intern_int(t, 9);
    EXPECT(a != EVDD_VALUE_ZERO && get_int(a) == 9,
           "intern works again after value_done");
    teardown_values();
}

static void test_is_zero_is_one(void) {
    printf("\n== is_zero / is_one ==\n");
    evdd_value_type t = register_int_type();

    EXPECT(evdd_value_is_zero(EVDD_VALUE_ZERO), "ZERO is zero");
    EXPECT(!evdd_value_is_one(EVDD_VALUE_ZERO), "ZERO is not one");
    evdd_value_id one = one_int(t);
    EXPECT(evdd_value_is_one(one), "typed ONE is one");
    EXPECT(!evdd_value_is_zero(one), "typed ONE is not zero");

    evdd_value_id five = intern_int(t, 5);
    EXPECT(get_int(five) == 5 && !evdd_value_is_zero(five) &&
               !evdd_value_is_one(five),
           "typed 5 is neither zero nor one");
    teardown_values();
}

static void test_algebra(void) {
    printf("\n== algebra on ids ==\n");
    evdd_value_type t = register_int_type();
    evdd_value_id two = intern_int(t, 2);
    evdd_value_id three = intern_int(t, 3);
    evdd_value_id six = intern_int(t, 6);
    EXPECT(get_int(two) == 2 && get_int(three) == 3 && get_int(six) == 6,
           "algebra operands interned");

    evdd_value_id one = one_int(t);
    EXPECT(get_int(evdd_value_mul(two, three)) == 6, "mul 2*3 interned as 6");
    EXPECT(get_int(evdd_value_mul(two, one)) == 2, "mul by ONE is identity");
    EXPECT(get_int(evdd_value_mul(one, three)) == 3, "ONE*x is x");
    EXPECT(get_int(two) == 2 &&
               evdd_value_mul(two, EVDD_VALUE_ZERO) == EVDD_VALUE_ZERO,
           "mul by ZERO absorbs");
    EXPECT(get_int(three) == 3 &&
               evdd_value_mul(EVDD_VALUE_ZERO, three) == EVDD_VALUE_ZERO,
           "ZERO*x absorbs");
    EXPECT(evdd_value_mul(EVDD_VALUE_ZERO, one) == EVDD_VALUE_ZERO,
           "ZERO*ONE is ZERO");

    EXPECT(get_int(evdd_value_add(two, three)) == 5, "add 2+3");
    EXPECT(get_int(evdd_value_add(two, EVDD_VALUE_ZERO)) == 2, "add ZERO is identity");
    EXPECT(get_int(evdd_value_add(one, three)) == 4, "add ONE+typed");
    EXPECT(get_int(evdd_value_add(one, one)) == 2, "add ONE+ONE");
    EXPECT(get_int(evdd_value_sub(six, two)) == 4, "sub 6-2");
    EXPECT(get_int(two) == 2 && evdd_value_sub(two, two) == EVDD_VALUE_ZERO,
           "sub x-x collapses to ZERO");
    EXPECT(get_int(evdd_value_sub(EVDD_VALUE_ZERO, three)) == -3, "sub ZERO-typed");
    EXPECT(evdd_value_sub(one, one) == EVDD_VALUE_ZERO, "sub ONE-ONE is ZERO");
    EXPECT(get_int(evdd_value_div(six, two)) == 3, "div 6/2");
    EXPECT(get_int(evdd_value_div(six, one)) == 6, "div by ONE is identity");
    EXPECT(get_int(two) == 2 &&
               evdd_value_div(EVDD_VALUE_ZERO, two) == EVDD_VALUE_ZERO,
           "ZERO / x is ZERO");
    EXPECT(evdd_value_is_one(evdd_value_div(one, one)), "div ONE/ONE is ONE");

    reset_errors();
    (void)evdd_value_div(two, EVDD_VALUE_ZERO);
    EXPECT(g_error_count >= 1, "div by ZERO is a hard error");

    teardown_values();
}

static void test_mixed_type_error(void) {
    printf("\n== mixed-type ops error ==\n");
    evdd_value_type ta = register_int_type();
    evdd_value_type tb = register_int_type();
    evdd_value_id a = intern_int(ta, 2);
    evdd_value_id b = intern_int(tb, 3);

    reset_errors();
    evdd_value_id r = evdd_value_mul(a, b);
    EXPECT(g_error_count >= 1, "mul mixed types is a hard error");
    EXPECT(get_int(a) == 2 && get_int(b) == 3 && get_int(r) != 6,
           "mixed mul does not intern a product");

    reset_errors();
    (void)evdd_value_add(a, b);
    EXPECT(g_error_count >= 1, "add mixed types is a hard error");

    reset_errors();
    evddNormResult n = evdd_value_normalize(a, b);
    EXPECT(g_error_count >= 1, "normalize mixed types is a hard error");
    (void)n;

    teardown_values();
}

static void test_normalize_first_nonzero(void) {
    printf("\n== normalize first-nonzero ==\n");
    evdd_value_type t = register_dbl_type();
    reset_errors();
    evdd_set_normalization(t, EVDD_NORMALIZE_FIRST_NONZERO);
    EXPECT(g_error_count == 0 &&
               evdd_value_functions_list[t].strategy_frozen &&
               evdd_value_functions_list[t].strategy ==
                   EVDD_NORMALIZE_FIRST_NONZERO,
           "first-nonzero accepted with mul/div/is_zero");
    EXPECT(EVDDVALUENORMALIZE(t) != NULL, "built-in normalizefun installed");

    evddNormResult r = evdd_value_normalize(intern_dbl(t, 3.0), intern_dbl(t, 6.0));
    EXPECT(evdd_value_is_one(r.w_low), "nonzero low becomes ONE");
    EXPECT(nearly(get_dbl(r.w_high), 2.0), "high divided by low");
    EXPECT(nearly(get_dbl(r.incoming), 3.0), "incoming is the low factor");

    r = evdd_value_normalize(EVDD_VALUE_ZERO, intern_dbl(t, 4.0));
    EXPECT(r.w_low == EVDD_VALUE_ZERO && evdd_value_is_one(r.w_high),
           "zero low: high becomes ONE");
    EXPECT(nearly(get_dbl(r.incoming), 4.0), "incoming is the high factor");

    r = evdd_value_normalize(intern_dbl(t, -2.0), intern_dbl(t, 4.0));
    EXPECT(evdd_value_is_one(r.w_low), "negative low still factors");
    EXPECT(nearly(get_dbl(r.w_high), -2.0), "high / low keeps sign");
    EXPECT(nearly(get_dbl(r.incoming), -2.0), "incoming keeps the low value");

    r = evdd_value_normalize(EVDD_VALUE_ZERO, EVDD_VALUE_ZERO);
    EXPECT(r.w_low == EVDD_VALUE_ZERO && r.w_high == EVDD_VALUE_ZERO &&
               r.incoming == EVDD_VALUE_ZERO,
           "both zero: all ZERO");

    evdd_value_normalize_function_t builtin = EVDDVALUENORMALIZE(t);
    reset_errors();
    evdd_register_normalize_function(t, high_unit_norm);
    EXPECT(g_error_count >= 1 && g_last_error == BDD_OP &&
               EVDDVALUENORMALIZE(t) == builtin,
           "normalizefun stays put once the strategy is frozen");
    r = evdd_value_normalize(intern_dbl(t, 3.0), intern_dbl(t, 6.0));
    EXPECT(evdd_value_is_one(r.w_low) && nearly(get_dbl(r.w_high), 2.0),
           "frozen strategy still divides high by low");

    teardown_values();
}

static void test_normalize_low(void) {
    printf("\n== normalize low-edge ==\n");
    evdd_value_type t = register_dbl_type();
    reset_errors();
    evdd_set_normalization(t, EVDD_NORMALIZE_LOW);
    EXPECT(g_error_count == 0 &&
               evdd_value_functions_list[t].strategy == EVDD_NORMALIZE_LOW,
           "low-edge strategy accepted");

    evddNormResult r = evdd_value_normalize(intern_dbl(t, 3.0), intern_dbl(t, 6.0));
    EXPECT(evdd_value_is_one(r.w_low) && nearly(get_dbl(r.w_high), 2.0) &&
               nearly(get_dbl(r.incoming), 3.0),
           "nonzero low: same as first-nonzero");

    r = evdd_value_normalize(EVDD_VALUE_ZERO, intern_dbl(t, 4.0));
    EXPECT(r.w_low == EVDD_VALUE_ZERO && nearly(get_dbl(r.w_high), 4.0) &&
               evdd_value_is_one(r.incoming),
           "zero low: keep high, incoming ONE (no high fallback)");

    teardown_values();
}

static void test_normalize_max_magnitude(void) {
    printf("\n== normalize max-magnitude ==\n");
    evdd_value_type t = register_dbl_type();
    evdd_set_normalization(t, EVDD_NORMALIZE_MAX_MAGNITUDE);

    evddNormResult r = evdd_value_normalize(intern_dbl(t, 3.0), intern_dbl(t, 4.0));
    EXPECT(evdd_value_is_one(r.w_high), "larger |w| edge becomes ONE");
    EXPECT(nearly(get_dbl(r.w_low), 0.75), "other edge divided by max");
    EXPECT(nearly(get_dbl(r.incoming), 4.0), "incoming is the max-magnitude value");

    r = evdd_value_normalize(intern_dbl(t, -5.0), intern_dbl(t, 3.0));
    EXPECT(evdd_value_is_one(r.w_low), "divide by the actual max-mag edge (keep sign)");
    EXPECT(nearly(get_dbl(r.w_high), -0.6), "other / -5");
    EXPECT(nearly(get_dbl(r.incoming), -5.0), "incoming is -5");

    r = evdd_value_normalize(intern_dbl(t, 3.0), intern_dbl(t, -3.0));
    EXPECT(evdd_value_is_one(r.w_low), "tie: prefer low");
    EXPECT(nearly(get_dbl(r.w_high), -1.0), "tie: high / low");
    EXPECT(nearly(get_dbl(r.incoming), 3.0), "tie: incoming is low");

    teardown_values();
}

static void test_normalize_l2(void) {
    printf("\n== normalize L2 ==\n");
    evdd_value_type t = register_dbl_type();
    evdd_set_normalization(t, EVDD_NORMALIZE_L2);

    evddNormResult r = evdd_value_normalize(intern_dbl(t, 3.0), intern_dbl(t, 4.0));
    EXPECT(nearly(get_dbl(r.w_low), 0.6) && nearly(get_dbl(r.w_high), 0.8),
           "L2 (3,4) -> (0.6, 0.8)");
    EXPECT(nearly(get_dbl(r.incoming), 5.0), "L2 incoming is the norm");
    EXPECT(nearly(get_dbl(r.w_low), 0.6) && !evdd_value_is_one(r.w_low) &&
               !evdd_value_is_one(r.w_high),
           "L2 need not produce a unit edge");

    teardown_values();
}

static void test_normalize_custom_and_freeze(void) {
    printf("\n== normalize custom + freeze ==\n");
    evdd_value_type t = register_dbl_type();
    evdd_register_normalize_function(t, high_unit_norm);
    EXPECT(EVDDVALUENORMALIZE(t) == high_unit_norm, "custom normalizefun registered");

    reset_errors();
    evdd_set_normalization(t, EVDD_NORMALIZE_CUSTOM);
    EXPECT(g_error_count == 0 &&
               evdd_value_functions_list[t].strategy == EVDD_NORMALIZE_CUSTOM &&
               evdd_value_functions_list[t].strategy_frozen,
           "CUSTOM accepted when normalizefun is set");
    EXPECT(evdd_value_functions_list[t].strategy_frozen, "CUSTOM freezes");

    evddNormResult r = evdd_value_normalize(intern_dbl(t, 3.0), intern_dbl(t, 6.0));
    EXPECT(evdd_value_is_one(r.w_high), "custom: high becomes ONE");
    EXPECT(nearly(get_dbl(r.w_low), 0.5), "custom: low / high");
    EXPECT(nearly(get_dbl(r.incoming), 6.0), "custom: incoming is high");

    reset_errors();
    evdd_set_normalization(t, EVDD_NORMALIZE_FIRST_NONZERO);
    EXPECT(g_error_count >= 1, "second set_normalization is a hard error");
    EXPECT(evdd_value_functions_list[t].strategy == EVDD_NORMALIZE_CUSTOM,
           "frozen strategy is unchanged");

    teardown_values();
}

static void test_normalize_freeze_on_first_use(void) {
    printf("\n== normalize freeze on first use ==\n");
    evdd_value_type t = register_dbl_type();

    reset_errors();
    evdd_register_normalize_function(t, high_unit_norm);
    evdd_register_normalize_function(t, high_unit_norm);
    EXPECT(g_error_count == 0 && !evdd_value_functions_list[t].strategy_frozen,
           "direct registration does not freeze before first use");

    evddNormResult r = evdd_value_normalize(intern_dbl(t, 3.0), intern_dbl(t, 6.0));
    EXPECT(evdd_value_is_one(r.w_high) && evdd_value_functions_list[t].strategy_frozen,
           "first normalize freezes a directly registered callback");

    reset_errors();
    evdd_register_normalize_function(t, NULL);
    EXPECT(g_error_count >= 1 && g_last_error == BDD_OP &&
               EVDDVALUENORMALIZE(t) == high_unit_norm,
           "register after first use is a hard error; callback unchanged");

    reset_errors();
    evdd_register_normalize_function(evdd_value_type_number, high_unit_norm);
    EXPECT(g_error_count >= 1, "register on an unknown type is a hard error");

    /* No callback: nothing runs, so nothing freezes. */
    evdd_value_type n = register_dbl_type();
    reset_errors();
    evdd_value_id lo = intern_dbl(n, 3.0), hi = intern_dbl(n, 6.0);
    r = evdd_value_normalize(lo, hi);
    EXPECT(g_error_count == 1 && g_last_error == BDD_OP && r.w_low == lo &&
               r.w_high == hi && !evdd_value_functions_list[n].strategy_frozen,
           "normalize without a callback is a hard error and does not freeze");

    teardown_values();
}

/* The freeze rejects a change of norm, not a repeat of the current one. */
static void test_normalize_freeze_repeat(void) {
    printf("\n== normalize freeze: repeated setup ==\n");
    evdd_value_type t = register_dbl_type();
    evdd_register_normalize_function(t, high_unit_norm);
    evdd_value_normalize(intern_dbl(t, 3.0), intern_dbl(t, 6.0));
    EXPECT(evdd_value_functions_list[t].strategy_frozen &&
               evdd_value_functions_list[t].strategy == EVDD_NORMALIZE_CUSTOM,
           "freeze on first use reports CUSTOM");

    reset_errors();
    evdd_set_normalization(t, EVDD_NORMALIZE_CUSTOM);
    EXPECT(g_error_count == 0 && EVDDVALUENORMALIZE(t) == high_unit_norm,
           "set CUSTOM after first use is accepted");
    evdd_register_normalize_function(t, high_unit_norm);
    EXPECT(g_error_count == 0, "registering the same callback again is accepted");

    reset_errors();
    evdd_set_normalization(t, EVDD_NORMALIZE_LOW);
    EXPECT(g_error_count == 1 && g_last_error == BDD_OP &&
               EVDDVALUENORMALIZE(t) == high_unit_norm,
           "set LOW after first use is a hard error");

    evdd_value_type b = register_dbl_type();
    evdd_set_normalization(b, EVDD_NORMALIZE_LOW);
    reset_errors();
    evdd_set_normalization(b, EVDD_NORMALIZE_LOW);
    EXPECT(g_error_count == 0, "setting the same built-in again is accepted");
    evdd_set_normalization(b, EVDD_NORMALIZE_CUSTOM);
    EXPECT(g_error_count == 1 &&
               evdd_value_functions_list[b].strategy == EVDD_NORMALIZE_LOW,
           "set CUSTOM on a frozen built-in is a hard error");

    teardown_values();
}

/* evdd_value_done drops every weight, so the next session may pick any norm. */
static void test_normalize_freeze_second_session(void) {
    printf("\n== normalize freeze: second session ==\n");
    evdd_value_type t = register_dbl_type();
    evdd_value_type b = register_dbl_type();
    evdd_register_normalize_function(t, high_unit_norm);
    evdd_set_normalization(b, EVDD_NORMALIZE_LOW);
    evdd_init(100);
    evdd_makenode(0, evdd_const(intern_dbl(t, 3.0)), evdd_const(intern_dbl(t, 6.0)));

    evdd_done();
    reset_errors();
    evdd_set_normalization(t, EVDD_NORMALIZE_LOW);
    EXPECT(g_error_count == 1, "evdd_done alone keeps the freeze");

    evdd_value_done();
    EXPECT(!evdd_value_functions_list[t].strategy_frozen &&
               !evdd_value_functions_list[b].strategy_frozen,
           "evdd_value_done lifts the freeze");

    evdd_init(100);
    reset_errors();
    evdd_register_normalize_function(t, high_unit_norm);
    EVDD e = evdd_makenode(0, evdd_const(intern_dbl(t, 3.0)),
                           evdd_const(intern_dbl(t, 6.0)));
    EXPECT(g_error_count == 0 && nearly(get_dbl(e.w), 6.0),
           "second session registers and runs the same callback");

    /* Kept from the first session: still LOW, also after freezing on use. */
    evddNormResult r = evdd_value_normalize(intern_dbl(b, 3.0), intern_dbl(b, 6.0));
    EXPECT(evdd_value_is_one(r.w_low) && evdd_value_functions_list[b].strategy_frozen &&
               evdd_value_functions_list[b].strategy == EVDD_NORMALIZE_LOW,
           "a built-in kept across sessions refreezes as itself");

    evdd_done();
    evdd_value_done();
    reset_errors();
    evdd_set_normalization(t, EVDD_NORMALIZE_LOW);
    r = evdd_value_normalize(intern_dbl(t, 3.0), intern_dbl(t, 6.0));
    EXPECT(g_error_count == 0 && evdd_value_is_one(r.w_low),
           "a new session may choose another strategy");

    teardown_values();
}

/* A built-in kept across evdd_value_done is not a custom callback, so
 * picking CUSTOM for it must fail instead of relabelling it. */
static void test_custom_needs_custom_callback(void) {
    printf("\n== set CUSTOM with a built-in installed ==\n");
    const evddNormalizeStrategy builtins[] = {
        EVDD_NORMALIZE_FIRST_NONZERO, EVDD_NORMALIZE_LOW,
        EVDD_NORMALIZE_MAX_MAGNITUDE, EVDD_NORMALIZE_L2};
    bool all_rejected = true;
    evdd_value_type b = 0;
    for (evddNormalizeStrategy s : builtins) {
        b = register_dbl_type();
        evdd_set_normalization(b, s);
        evdd_value_done();
        reset_errors();
        evdd_set_normalization(b, EVDD_NORMALIZE_CUSTOM);
        all_rejected = all_rejected && g_error_count == 1 && g_last_error == BDD_OP &&
                       evdd_value_functions_list[b].strategy == s &&
                       !evdd_value_functions_list[b].strategy_frozen;
    }
    EXPECT(all_rejected,
           "set CUSTOM with only a built-in installed is a hard error, for each built-in");

    reset_errors();
    evdd_register_normalize_function(b, high_unit_norm);
    evdd_set_normalization(b, EVDD_NORMALIZE_CUSTOM);
    EXPECT(g_error_count == 0 &&
               evdd_value_functions_list[b].strategy == EVDD_NORMALIZE_CUSTOM &&
               EVDDVALUENORMALIZE(b) == high_unit_norm,
           "set CUSTOM after registering a callback is accepted");

    teardown_values();
}

static void test_set_normalization_missing_callbacks(void) {
    printf("\n== set_normalization missing callbacks ==\n");
    evdd_value_type t = evdd_new_value_type();
    evdd_register_hash_function(t, int_hash);
    evdd_register_compare_function(t, int_cmp);

    reset_errors();
    evdd_set_normalization(t, EVDD_NORMALIZE_FIRST_NONZERO);
    EXPECT(g_error_count >= 1, "first-nonzero without mul/div/is_zero errors");
    EXPECT(!evdd_value_functions_list[t].strategy_frozen,
           "failed set does not freeze");

    evdd_value_type d = register_int_type(); /* no sqrt */
    reset_errors();
    evdd_set_normalization(d, EVDD_NORMALIZE_L2);
    EXPECT(g_error_count >= 1, "L2 without sqrt/abs_sq/add errors");
    EXPECT(!evdd_value_functions_list[d].strategy_frozen, "failed L2 does not freeze");

    evdd_value_type c = register_dbl_type();
    reset_errors();
    evdd_set_normalization(c, EVDD_NORMALIZE_CUSTOM);
    EXPECT(g_error_count >= 1, "CUSTOM without normalizefun errors");

    teardown_values();
}

static void test_two_types_two_norms(void) {
    printf("\n== two types, two norms ==\n");
    evdd_value_type ints = register_dbl_type();
    evdd_value_type dbls = register_dbl_type();
    evdd_set_normalization(ints, EVDD_NORMALIZE_FIRST_NONZERO);
    evdd_set_normalization(dbls, EVDD_NORMALIZE_L2);
    EXPECT(evdd_value_functions_list[ints].strategy == EVDD_NORMALIZE_FIRST_NONZERO &&
               evdd_value_functions_list[dbls].strategy == EVDD_NORMALIZE_L2,
           "different types may freeze different strategies");

    evddNormResult a =
        evdd_value_normalize(intern_dbl(ints, 3.0), intern_dbl(ints, 6.0));
    evddNormResult b =
        evdd_value_normalize(intern_dbl(dbls, 3.0), intern_dbl(dbls, 4.0));
    EXPECT(evdd_value_is_one(a.w_low) && nearly(get_dbl(a.w_high), 2.0),
           "int-typed diagram uses first-nonzero");
    EXPECT(nearly(get_dbl(b.w_low), 0.6) && nearly(get_dbl(b.w_high), 0.8),
           "double-typed diagram uses L2");
    teardown_values();
}

static void test_independent_of_bdd_init(void) {
    printf("\n== independent of bdd_init ==\n");
    EXPECT(!bdd_isrunning(), "bdd is not running");
    evdd_value_type t = register_int_type();
    evdd_value_id a = intern_int(t, 11);
    EXPECT(get_int(a) == 11, "intern works without bdd_init");
    teardown_values();
}

static void test_node_table_init(void) {
    printf("\n== node table init ==\n");

    EXPECT(sizeof(EvddNode) == 28, "EvddNode is 28 bytes");
    EXPECT(!evdd_isrunning() && evddnodes == NULL, "evdd starts idle");

    reset_errors();
    EXPECT(evdd_init(1000) == 0, "evdd_init succeeds");
    EXPECT(evdd_isrunning(), "evdd_isrunning after init");
    EXPECT(evddnodes != NULL && evddnodesize >= 1000, "table allocated at prime size");
    EXPECT(evddfreenum == evddnodesize - 1 && evddfreepos == 1,
           "freelist starts at 1 with size-1 free nodes");

    EXPECT(evddnodes[EVDD_TRUE_NODE].refcou == EVDD_MAXREF,
           "1-terminal is pinned MAXREF");
    EXPECT(EVDDLEVEL(EVDD_TRUE_NODE) == EVDD_MAXLEVEL,
           "1-terminal sits at MAXLEVEL");
    EXPECT(EVDDLOW(EVDD_TRUE_NODE) == EVDD_TRUE_NODE &&
               EVDDHIGH(EVDD_TRUE_NODE) == EVDD_TRUE_NODE,
           "1-terminal points to itself");
    EXPECT(EVDDISFREE(1), "first free slot has low==-1");

    EVDD z = evdd_false();
    EXPECT(z.node == EVDD_TRUE_NODE && z.w == EVDD_VALUE_ZERO,
           "evdd_false is (TRUE, ZERO)");
    evdd_value_type ti = register_int_type();
    EVDD o = evdd_const(one_int(ti));
    EXPECT(o.node == EVDD_TRUE_NODE && evdd_value_is_one(o.w),
           "evdd_const(typed 1) is (TRUE, one)");
    teardown_values();

    reset_errors();
    EXPECT(evdd_init(100) != 0 && g_error_count >= 1,
           "second evdd_init without done errors");

    evdd_done();
    EXPECT(!evdd_isrunning() && evddnodes == NULL, "evdd_done frees the table");

    EXPECT(evdd_init(64) == 0 && evdd_isrunning(), "re-init after done works");
    EXPECT(!bdd_isrunning(), "evdd_init does not start bdd");
    evdd_done();
}

static void test_makenode_raw(void) {
    printf("\n== makenode_raw ==\n");

    EXPECT(evdd_init(128) == 0, "makenode_raw: evdd_init");

    evdd_value_type ti = register_int_type();
    EVDD f = evdd_false();
    EVDD t = unit_const_int(ti);
    EVDD a = evdd_makenode_raw(0, f, t);
    EXPECT(evdd_value_is_one(a.w) && a.node >= 1, "raw returns (unit, node>=1)");
    EXPECT(EVDDLEVEL(a.node) == 0 && EVDDLOW(a.node) == EVDD_TRUE_NODE &&
               EVDDHIGH(a.node) == EVDD_TRUE_NODE,
           "raw stores level and child node ids");
    EXPECT(EVDDWLOW(a.node) == EVDD_VALUE_ZERO &&
               evdd_value_is_one(EVDDWHIGH(a.node)),
           "raw stores child edge weights on the node");

    EVDD b = evdd_makenode_raw(0, f, t);
    EXPECT(a.node == b.node && evddproduced == 1, "raw unique hit shares node");

    EVDD same = evdd_makenode_raw(3, t, t);
    EXPECT(same.node == EVDD_TRUE_NODE && evdd_value_is_one(same.w),
           "raw skip-reduces equal children to that edge");
    evdd_set_normalization(ti, EVDD_NORMALIZE_FIRST_NONZERO);
    EVDD same_e = evdd_makenode(3, t, t);
    EXPECT(same_e.node == EVDD_TRUE_NODE && evdd_value_is_one(same_e.w),
           "eager skip-reduces equal children to that edge");

    EVDD tw = t;
    tw.w = intern_int(ti, 2);
    EVDD fold = evdd_makenode_raw(1, tw, tw);
    EXPECT(fold.node == EVDD_TRUE_NODE && get_int(fold.w) == 2,
           "raw skip-reduce keeps common edge weight");
    EVDD fold_e = evdd_makenode(1, tw, tw);
    /* normalize (2,2) -> incoming 2, edges (1,1) -> skip to TRUE with w=1
       then makenode multiplies incoming => (TRUE, 2) */
    EXPECT(fold_e.node == EVDD_TRUE_NODE && get_int(fold_e.w) == 2,
           "eager skip-reduce folds normalized incoming onto edge");

    EVDD zedge = f;
    zedge.w = EVDD_VALUE_ZERO;
    EVDD skip_f = evdd_makenode_raw(2, zedge, zedge);
    EXPECT(EVDDISFALSE(skip_f),
           "raw skip-reduce to false is canonical evdd_false");

    EVDD low = f;
    EVDD high = t;
    low.w = intern_int(ti, 2);
    high.w = intern_int(ti, 4); /* 4/2=2; avoid int 3/2→1 which skip-reduces */
    EVDD r1 = evdd_makenode_raw(2, low, high);
    EVDD r2 = evdd_makenode_raw(2, low, high);
    EXPECT(r1.node == r2.node && EVDDWLOW(r1.node) == low.w &&
               EVDDWHIGH(r1.node) == high.w,
           "raw keeps unnormalized weights and uniquifies them");

    EVDD other = f;
    other.w = intern_int(ti, 5);
    EVDD r3 = evdd_makenode_raw(2, other, high);
    EXPECT(r3.node != r1.node, "different outgoing weight => different node");

    EVDD e = evdd_makenode(2, low, high);
    EXPECT(e.w == low.w && evdd_value_is_one(EVDDWLOW(e.node)) &&
               get_int(EVDDWHIGH(e.node)) == 2,
           "makenode weight-normalizes then calls raw");
    EXPECT(get_int(EVDDWHIGH(e.node)) == get_int(evdd_value_div(high.w, low.w)),
           "makenode high weight is w_high/incoming");

    /* Eager result shares with raw built on the normalized key. */
    EVDD nlow = low;
    EVDD nhigh = high;
    nlow.w = one_int(ti);
    nhigh.w = EVDDWHIGH(e.node);
    EVDD raw_norm = evdd_makenode_raw(2, nlow, nhigh);
    EXPECT(raw_norm.node == e.node, "makenode and raw agree on normalized key");

    evdd_done();
    teardown_values();
}

/** Doubles equal within 1e-12, and zero below it. */
static int tol_cmp(void *a, void *b) {
    return std::fabs(dbl_val(a) - dbl_val(b)) < 1e-12;
}
static int tol_is_zero(void *a) { return std::fabs(dbl_val(a)) < 1e-12; }
static int tol_is_one(void *a) { return std::fabs(dbl_val(a) - 1.0) < 1e-12; }

/** A weight that becomes zero must drop its child: 0 * f is one function. */
static void test_evdd_zero_weight_edge(void) {
    printf("\n== zero-weight edges ==\n");

    EXPECT(evdd_init(64) == 0, "zero edge: evdd_init");
    evdd_value_type t = evdd_new_value_type();
    evdd_register_compare_function(t, tol_cmp); /* no hash: linear search */
    evdd_register_free_function(t, int_free_internals);
    evdd_register_mul_function(t, dbl_mul);
    evdd_register_div_function(t, dbl_div);
    evdd_register_is_zero_function(t, tol_is_zero);
    evdd_register_is_one_function(t, tol_is_one);
    evdd_register_abs_cmp_function(t, dbl_abs_cmp);
    evdd_set_normalization(t, EVDD_NORMALIZE_MAX_MAGNITUDE);

    EVDD big = evdd_const(intern_dbl(t, 1000.0));
    EVDD child = evdd_makenode(1, unit_const_dbl(t),
                               evdd_const(intern_dbl(t, 0.5)));
    EVDD tiny = child;
    tiny.w = intern_dbl(t, 1e-10); /* nonzero, but 1e-10 / 1000 is zero */
    EVDD zero_child = child;
    zero_child.w = EVDD_VALUE_ZERO;

    EVDD low = evdd_makenode(0, evdd_false(), big);
    EVDD high = evdd_makenode(0, big, evdd_false());
    EVDD r = evdd_makenode(0, tiny, big);
    EXPECT(r.node == low.node && r.w == low.w,
           "zero edge: low weight normalized to zero");
    r = evdd_makenode(0, big, tiny);
    EXPECT(r.node == high.node && r.w == high.w,
           "zero edge: high weight normalized to zero");
    r = evdd_makenode(0, zero_child, big);
    EXPECT(r.node == low.node && r.w == low.w,
           "zero edge: caller passes a zero-weight child");

    EVDD unit = unit_const_dbl(t);
    EVDD raw = evdd_makenode_raw(0, zero_child, unit);
    EXPECT(raw.node == evdd_makenode_raw(0, evdd_false(), unit).node,
           "zero edge: makenode_raw drops the child too");
    EXPECT(EVDDISFALSE(evdd_makenode_raw(0, zero_child, evdd_false())),
           "zero edge: two zero edges reduce to FALSE");

    /* Raw node (1e-10 * child, 1000), normalized as a diagram. */
    r = evdd_normalize(evdd_makenode_raw(0, tiny, big));
    EXPECT(r.node == low.node, "zero edge: evdd_normalize agrees");
    EXPECT(EVDDISFALSE(evdd_normalize(zero_child)),
           "zero edge: normalizing a zero-weight root gives FALSE");

    /* The root weight and the factor pulled out of the node are both 1e-7,
     * so neither is zero, but their product is. */
    EVDD small = evdd_makenode_raw(0, evdd_const(intern_dbl(t, 1e-7)),
                                   evdd_const(intern_dbl(t, 5e-8)));
    small.w = intern_dbl(t, 1e-7);
    EXPECT(!evdd_value_is_zero(small.w) && EVDDISFALSE(evdd_normalize(small)),
           "zero edge: a root product that rounds to zero gives FALSE");

    evdd_done();
    teardown_values();
}

static void test_evdd_normalize(void) {
    printf("\n== evdd_normalize ==\n");

    EXPECT(evdd_init(128) == 0, "normalize: evdd_init");

    evdd_value_type ti = register_int_type();
    evdd_set_normalization(ti, EVDD_NORMALIZE_FIRST_NONZERO);

    EVDD f = evdd_false();
    EVDD t = unit_const_int(ti);
    EVDD cf = evdd_normalize(f);
    EVDD ct = evdd_normalize(t);
    EXPECT(EVDDISFALSE(cf), "normalize false is false");
    EXPECT(ct.node == EVDD_TRUE_NODE && evdd_value_is_one(ct.w),
           "normalize unit const is unit");

    EVDD low = f;
    EVDD high = t;
    low.w = intern_int(ti, 2);
    high.w = intern_int(ti, 4);

    EVDD raw = evdd_makenode_raw(1, low, high);
    EVDD eager = evdd_makenode(1, low, high);
    EVDD norm = evdd_normalize(raw);
    EXPECT(norm.node == eager.node && norm.w == eager.w,
           "normalize(raw) matches eager makenode (single node)");

    /* Multi-level: raw then normalize == makenode throughout. */
    EVDD mid_raw = evdd_makenode_raw(0, f, t); /* identity weights */
    EVDD up_low = mid_raw;
    EVDD up_high = t;
    up_low.w = intern_int(ti, 6);
    up_high.w = intern_int(ti, 3);
    EVDD top_raw = evdd_makenode_raw(2, up_low, up_high);

    EVDD mid_e = evdd_makenode(0, f, t);
    EVDD up_low_e = mid_e;
    EVDD up_high_e = t;
    up_low_e.w = intern_int(ti, 6);
    up_high_e.w = intern_int(ti, 3);
    EVDD top_e = evdd_makenode(2, up_low_e, up_high_e);

    EVDD top_n = evdd_normalize(top_raw);
    EXPECT(top_n.node == top_e.node && top_n.w == top_e.w,
           "normalize(raw DAG) matches eager makenode throughout");

    /* Root incoming weight scales the result factor. */
    EVDD scaled = top_raw;
    scaled.w = intern_int(ti, 5);
    EVDD scaled_n = evdd_normalize(scaled);
    EXPECT(scaled_n.node == top_n.node &&
               scaled_n.w == evdd_value_mul(intern_int(ti, 5), top_n.w),
           "normalize multiplies root incoming weight");

    /*
     * Diamond: left and right both point at the same mid. After normalize,
     * the shared child must still be one node (memo + unique table).
     *
     * Mid edges both go to the 1-terminal (zero is a weight, not a sink).
     * Weights (1,2) keep FIRST_NONZERO incoming at 1 so left's (mid,true)
     * pair does not hit integer truncation (2,1) -> (1,0).
     *
     *        top
     *       /   \
     *    left   right
     *       \   /
     *        mid
     */
    EVDD mid_l = t;
    EVDD mid_h = t;
    mid_l.w = one_int(ti);
    mid_h.w = intern_int(ti, 2);
    EVDD mid = evdd_makenode_raw(0, mid_l, mid_h);

    EVDD left_l = mid;
    EVDD left_h = t;
    left_l.w = one_int(ti);
    left_h.w = one_int(ti);
    EVDD left = evdd_makenode_raw(1, left_l, left_h);

    EVDD right_l = mid;
    EVDD right_h = f; /* (TRUE, ZERO) */
    right_l.w = one_int(ti);
    EVDD right = evdd_makenode_raw(1, right_l, right_h);

    EXPECT(EVDDLOW(left.node) == mid.node && EVDDLOW(right.node) == mid.node,
           "diamond raw: left and right share mid");

    EVDD dtop_l = left;
    EVDD dtop_r = right;
    dtop_l.w = one_int(ti);
    dtop_r.w = one_int(ti);
    EVDD diamond_raw = evdd_makenode_raw(2, dtop_l, dtop_r);

    EVDD mid_e2 = evdd_makenode(0, mid_l, mid_h);
    EVDD left_e2 = evdd_makenode(1, mid_e2, t);
    EVDD right_e2 = evdd_makenode(1, mid_e2, f);
    EVDD diamond_e = evdd_makenode(2, left_e2, right_e2);

    EVDD diamond_n = evdd_normalize(diamond_raw);
    EXPECT(diamond_n.node == diamond_e.node && diamond_n.w == diamond_e.w,
           "normalize(diamond) matches eager makenode");

    int left_n = EVDDLOW(diamond_n.node);
    int right_n = EVDDHIGH(diamond_n.node);
    EXPECT(left_n != right_n, "diamond: left and right stay distinct nodes");
    EXPECT(EVDDLOW(left_n) == EVDDLOW(right_n),
           "diamond: shared mid remains one node after normalize");
    EXPECT(EVDDLOW(left_n) == mid_e2.node,
           "diamond: shared child is the eager-normalized mid");

    evdd_done();
    teardown_values();
}

/* Full binary tree of raw nodes. Bottom edges carry distinct positive weights
 * so normalize cannot collapse the tree. Ancestors are referenced across the
 * sibling build, same as a caller that keeps the path alive. */
static EVDD normgc_build(unsigned lvl, int nvars, evdd_value_type t, int *seq)
{
    if ((int)lvl + 1 == nvars) {
        EVDD lo = evdd_const(intern_dbl(t, (double)(*seq)++));
        EVDD hi = evdd_const(intern_dbl(t, (double)(*seq)++));
        return evdd_makenode_raw(lvl, lo, hi);
    }

    EVDD lo = evdd_addref(normgc_build(lvl + 1, nvars, t, seq));
    EVDD hi = evdd_addref(normgc_build(lvl + 1, nvars, t, seq));
    lo.w = one_dbl(t);
    hi.w = one_dbl(t);
    EVDD r = evdd_makenode_raw(lvl, lo, hi);
    evdd_delref(lo);
    evdd_delref(hi);
    return r;
}

static double normgc_eval(EVDD e, unsigned x, int nvars)
{
    double w = get_dbl(e.w);
    int nd = e.node;
    int guard = 0;

    while (nd != EVDD_TRUE_NODE) {
        int bit;
        if (++guard > nvars || nd < 0 || nd >= evddnodesize || EVDDISFREE(nd))
            return -1.0;
        bit = (int)((x >> (nvars - 1 - (int)EVDDLEVEL(nd))) & 1u);
        w *= get_dbl(bit ? EVDDWHIGH(nd) : EVDDWLOW(nd));
        nd = bit ? EVDDHIGH(nd) : EVDDLOW(nd);
    }
    return w;
}

static int normgc_count(int node, unsigned char *seen)
{
    if (node == EVDD_TRUE_NODE || node < 0 || node >= evddnodesize || seen[node])
        return 0;
    seen[node] = 1;
    if (EVDDISFREE(node))
        return 0;
    return 1 + normgc_count(EVDDLOW(node), seen) +
           normgc_count(EVDDHIGH(node), seen);
}

static int normgc_levels_ok(void)
{
    int i;
    for (i = 1; i < evddnodesize; i++) {
        int c;
        if (EVDDISFREE(i))
            continue;
        c = EVDDLOW(i);
        if (c != EVDD_TRUE_NODE &&
            (c < 0 || c >= evddnodesize || EVDDISFREE(c) ||
             (unsigned)EVDDLEVEL(c) <= EVDDLEVEL(i)))
            return 0;
        c = EVDDHIGH(i);
        if (c != EVDD_TRUE_NODE &&
            (c < 0 || c >= evddnodesize || EVDDISFREE(c) ||
             (unsigned)EVDDLEVEL(c) <= EVDDLEVEL(i)))
            return 0;
    }
    return 1;
}

static void test_evdd_normalize_under_gc(void)
{
    printf("\n== evdd_normalize under GC ==\n");

    /* 6 variables: 63 raw nodes. init(80) lands on prime 83, so 19 free slots
     * remain and normalize must collect or resize before it finishes. */
    const int nvars = 6;
    const int nodes = (1 << nvars) - 1;
    int seq = 1;
    int x;
    int match = 1;
    unsigned char *seen;

    EXPECT(evdd_init(80) == 0, "normalize GC: evdd_init");

    evdd_value_type t = register_dbl_type();
    evdd_set_normalization(t, EVDD_NORMALIZE_FIRST_NONZERO);

    EVDD raw = evdd_addref(normgc_build(0, nvars, t, &seq));
    EXPECT(evddfreenum < nodes,
           "normalize GC: free list cannot hold a second copy");

    EVDD norm = evdd_normalize(raw);
    EXPECT(evddnodes[raw.node].refcou == 1,
           "normalize GC: input refcou restored");
    EXPECT(norm.node != raw.node && norm.node != EVDD_TRUE_NODE &&
               evddnodes[norm.node].refcou == 0,
           "normalize GC: result is a new unreferenced node");
    EXPECT(normgc_levels_ok(), "normalize GC: child level is below its parent");

    seen = (unsigned char *)calloc((size_t)evddnodesize, 1);
    EXPECT(seen != NULL && normgc_count(norm.node, seen) == nodes,
           "normalize GC: normalized tree keeps every node");
    free(seen);

    for (x = 0; x < (1 << nvars); x++) {
        if (!nearly(normgc_eval(raw, (unsigned)x, nvars),
                    normgc_eval(norm, (unsigned)x, nvars)))
            match = 0;
    }
    EXPECT(match, "normalize GC: raw and normalized agree on every assignment");

    evdd_delref(raw);
    evdd_done();
    teardown_values();
}

/* Bottom-level pairs (s, s/2) with a distinct s per pair: every bottom raw
 * node normalizes to the same node (1, 1/2). */
static EVDD build_shared_pairs(evdd_value_type t, unsigned level, int off, int len) {
    if (len == 2) {
        double s = 1.0 + off / 2;
        return evdd_makenode_raw(level, evdd_const(intern_dbl(t, s)),
                                 evdd_const(intern_dbl(t, s / 2)));
    }
    EVDD lo = evdd_addref(build_shared_pairs(t, level + 1, off, len / 2));
    EVDD hi = evdd_addref(build_shared_pairs(t, level + 1, off + len / 2, len / 2));
    EVDD r = evdd_makenode_raw(level, lo, hi);
    evdd_delref(lo);
    evdd_delref(hi);
    return r;
}

/* #18: more than EVDD_MAXREF memo entries share one result node. */
static void test_evdd_normalize_shared_result(void) {
    printf("\n== evdd_normalize shared result ==\n");
    teardown_values();
    EXPECT(evdd_init(1 << 13) == 0, "shared result: evdd_init");
    evdd_value_type t = register_dbl_type();
    evdd_set_normalization(t, EVDD_NORMALIZE_FIRST_NONZERO);

    /* 11 variables: 1024 bottom raw nodes, one normalized bottom node. */
    EVDD raw = evdd_addref(build_shared_pairs(t, 0, 0, 1 << 11));
    EVDD norm = evdd_normalize(raw);
    EXPECT(norm.node != EVDD_TRUE_NODE, "shared result: normalize returns a node");
    EXPECT(evddrefstacktop == 0, "shared result: reference stack unwinds");

    evdd_delref(raw);
    evdd_gbc();
    int live = 0, pinned = 0;
    for (int i = 1; i < evddnodesize; i++) {
        if (EVDDISFREE(i))
            continue;
        live++;
        if (evddnodes[i].refcou > 0)
            pinned++;
    }
    EXPECT(pinned == 0, "shared result: no node keeps a reference after normalize");
    EXPECT(live == 0, "shared result: everything is collected once the roots go");

    evdd_done();
    teardown_values();
}

static int g_gc_ret = 0;

/* Normalization callback that tries to collect values mid-operation. */
static evddNormResult gc_in_callback(evdd_value_id w_low, evdd_value_id w_high) {
    evddNormResult r;
    g_gc_ret = evdd_value_gbc();
    r.w_low = w_low;
    r.w_high = w_high;
    r.incoming = evdd_value_unit_from_pair(w_low, w_high);
    return r;
}

/* #15: evdd_value_gbc frees values no live node or reference holds. */
static void test_value_gbc(void) {
    printf("\n== value gbc ==\n");
    teardown_values();
    EXPECT(evdd_init(64) == 0, "value gbc: evdd_init");
    evdd_value_type t = register_dbl_type();
    evdd_set_normalization(t, EVDD_NORMALIZE_FIRST_NONZERO);

    /* f(0) = 2, f(1) = 6: incoming 2, weights 1 and 3. Input 6 is unused. */
    EVDD root = evdd_addref(evdd_makenode(0, evdd_const(intern_dbl(t, 2.0)),
                                          evdd_const(intern_dbl(t, 6.0))));
    evdd_value_id w_low = EVDDWLOW(root.node);
    evdd_value_id w_high = EVDDWHIGH(root.node);
    evdd_value_id w_in = root.w;
    evdd_value_id keep = evdd_value_addref(intern_dbl(t, 7.0));
    evdd_value_id drop = intern_dbl(t, 5.0);
    int used = evddValueUsed;
    int last = evddLastValueIndex;
    int frees = g_freefun_calls;

    int freed = evdd_value_gbc();
    EXPECT(freed == 2 && evddValueUsed == used - 2,
           "value gbc: frees the two values nothing holds");
    EXPECT(evdd_value_get(drop) == NULL, "value gbc: unreferenced id is freed");
    EXPECT(g_freefun_calls == frees + 2, "value gbc: payloads go through the free callback");
    EXPECT(nearly(get_dbl(w_low), 1.0) && nearly(get_dbl(w_high), 3.0),
           "value gbc: weights on a live node survive");
    EXPECT(nearly(get_dbl(w_in), 2.0), "value gbc: addref'd edge keeps its incoming weight");
    EXPECT(nearly(get_dbl(keep), 7.0), "value gbc: value_addref keeps an id");

    EXPECT(intern_dbl(t, 3.0) == w_high, "value gbc: index still finds a surviving value");
    evdd_value_id nine = intern_dbl(t, 9.0);
    evdd_value_id six = intern_dbl(t, 6.0);
    EXPECT(evddLastValueIndex == last && nine < (unsigned)last && six < (unsigned)last,
           "value gbc: new values reuse the freed slots");
    EVDD same = evdd_makenode(0, evdd_const(intern_dbl(t, 2.0)), evdd_const(six));
    EXPECT(same.node == root.node && same.w == root.w,
           "value gbc: same function gives the same node afterwards");

    evdd_delref(root);
    evdd_value_gbc();
    EXPECT(EVDDISFREE(root.node), "value gbc: node is collected after its last delref");
    EXPECT(evdd_value_get(w_low) == NULL && evdd_value_get(w_high) == NULL &&
               evdd_value_get(w_in) == NULL,
           "value gbc: its weights go with it");
    EXPECT(nearly(get_dbl(keep), 7.0), "value gbc: referenced id outlives the diagrams");
    evdd_value_delref(keep);
    evdd_value_gbc();
    EXPECT(evdd_value_get(keep) == NULL && evddValueUsed == 0,
           "value gbc: last value_delref lets the id go");

    EVDD c = evdd_addref(evdd_const(intern_dbl(t, 4.0)));
    evdd_value_gbc();
    EXPECT(nearly(get_dbl(c.w), 4.0), "value gbc: addref on a constant edge keeps its weight");
    evdd_delref(c);
    evdd_value_gbc();
    EXPECT(evdd_value_get(c.w) == NULL, "value gbc: delref on a constant edge releases it");

    evdd_value_type g = register_dbl_type();
    evdd_register_normalize_function(g, gc_in_callback);
    evdd_set_normalization(g, EVDD_NORMALIZE_CUSTOM);
    reset_errors();
    g_gc_ret = 0;
    evdd_makenode(0, evdd_const(intern_dbl(g, 2.0)), evdd_const(intern_dbl(g, 3.0)));
    EXPECT(g_gc_ret == BDD_OP && g_last_error == BDD_OP,
           "value gbc: rejected from a callback during an operation");
    EXPECT(evddrefstacktop == 0, "value gbc: reference stack is empty after makenode");

    evdd_done();
    teardown_values();
}

/* Paths of the reference stack and value collection the main tests miss. */
static void test_value_gbc_edges(void) {
    printf("\n== value gbc edge cases ==\n");
    teardown_values();

    /* No table yet, EVDD not running: nothing to sweep, nothing to mark. */
    EXPECT(evdd_value_gbc() == 0, "value gbc edges: empty table frees nothing");
    reset_errors();
    EVDD z = evdd_makenode(0, evdd_false(), evdd_false());
    EXPECT(EVDDISFALSE(z) && g_last_error == BDD_RUNNING,
           "value gbc edges: makenode before evdd_init is rejected");

    /* A type without a hash is never indexed: the index stays empty. */
    evdd_value_type plain = evdd_new_value_type();
    evdd_register_compare_function(plain, dbl_cmp);
    evdd_register_free_function(plain, int_free_internals);
    evdd_value_id kept = evdd_value_addref(intern_dbl(plain, 1.5));
    intern_dbl(plain, 2.5);
    EXPECT(evdd_value_gbc() == 1 && nearly(get_dbl(kept), 1.5),
           "value gbc edges: unindexed type collects without an index");
    EXPECT(intern_dbl(plain, 1.5) == kept, "value gbc edges: linear lookup still finds it");

    /* Bad ids are reported; ZERO is ignored; delref at zero does not wrap. */
    reset_errors();
    evdd_value_addref((evdd_value_id)100000);
    EXPECT(g_last_error == BDD_ILLBDD, "value gbc edges: addref of an unknown id is reported");
    reset_errors();
    evdd_value_delref((evdd_value_id)100000);
    EXPECT(g_last_error == BDD_ILLBDD, "value gbc edges: delref of an unknown id is reported");
    reset_errors();
    EXPECT(evdd_value_addref(EVDD_VALUE_ZERO) == EVDD_VALUE_ZERO &&
               evdd_value_delref(EVDD_VALUE_ZERO) == EVDD_VALUE_ZERO && g_error_count == 0,
           "value gbc edges: ZERO needs no reference");
    evdd_value_id loose = intern_dbl(plain, 3.5);
    evdd_value_delref(loose);
    EXPECT(evdd_value_gbc() == 1 && evdd_value_get(loose) == NULL,
           "value gbc edges: delref without addref does not keep a value");

    /* An indexed type next to surviving unindexed rows; a long free list. */
    EXPECT(evdd_init(64) == 0, "value gbc edges: evdd_init");
    evdd_value_type t = register_dbl_type();
    evdd_set_normalization(t, EVDD_NORMALIZE_FIRST_NONZERO);
    for (int i = 0; i < 100; i++)
        intern_dbl(t, 10.0 + i);
    EXPECT(evdd_value_gbc() == 100, "value gbc edges: a hundred loose values are freed");
    EXPECT(nearly(get_dbl(kept), 1.5) && intern_dbl(plain, 1.5) == kept,
           "value gbc edges: unindexed survivor is skipped by the index rebuild");
    EXPECT(intern_dbl(t, 10.0) == intern_dbl(t, 10.0), "value gbc edges: indexed type still uniquifies");

    /* Zero incoming weight returns false and unwinds the stack. */
    z = evdd_makenode(0, evdd_false(), evdd_false());
    EXPECT(EVDDISFALSE(z) && evddrefstacktop == 0,
           "value gbc edges: zero makenode unwinds the stack");

    /* apply where the second operand's top variable comes first. */
    EVDD one = evdd_const(intern_dbl(t, 1.0));
    EVDD x1 = evdd_addref(evdd_makenode(1, evdd_const(intern_dbl(t, 2.0)), one));
    EVDD x0 = evdd_addref(evdd_makenode(0, one, evdd_const(intern_dbl(t, 3.0))));
    EVDD sum = evdd_apply(x1, x0, evdd_value_add);
    /* f(x0, x1) = (x1 ? 1 : 2) + (x0 ? 3 : 1); at x0 = 1, x1 = 0: 2 + 3. */
    EVDD at = sum;
    double w = get_dbl(at.w);
    while (at.node != EVDD_TRUE_NODE) {
        int bit = EVDDLEVEL(at.node) == 0 ? 1 : 0;
        w *= get_dbl(bit ? EVDDWHIGH(at.node) : EVDDWLOW(at.node));
        at.node = bit ? EVDDHIGH(at.node) : EVDDLOW(at.node);
    }
    EXPECT(nearly(w, 5.0) && evddrefstacktop == 0,
           "value gbc edges: apply with the right operand on top");

    evdd_done();
    teardown_values();
}

static void test_evdd_refs_gbc(void) {
    printf("\n== refs / gbc ==\n");

    EXPECT(evdd_init(64) == 0, "refs_gbc: evdd_init");

    evdd_value_type ti = register_int_type();
    EVDD f = evdd_false();
    EVDD t = unit_const_int(ti);
    EVDD keep = evdd_makenode_raw(0, f, t);
    EVDD drop = evdd_makenode_raw(1, f, t);
    int drop_node = drop.node;
    int free_before;

    EXPECT(evddnodes[keep.node].refcou == 0 && evddnodes[drop_node].refcou == 0,
           "new nodes start with refcou 0");

    evdd_addref(keep);
    EXPECT(evddnodes[keep.node].refcou == 1, "addref bumps root refcou");

    EVDD still_false = evdd_addref(f);
    EXPECT(EVDDISFALSE(still_false) &&
               evddnodes[EVDD_TRUE_NODE].refcou == EVDD_MAXREF,
           "addref on false edge is a no-op (terminal stays MAXREF)");

    free_before = evddfreenum;
    evdd_gbc();
    EXPECT(EVDDISFREE(drop_node), "gbc frees unreachable node");
    EXPECT(!EVDDISFREE(keep.node) && evddnodes[keep.node].refcou == 1,
           "gbc keeps addref'd root");
    EXPECT(evddfreenum > free_before, "gbc increases freelist");

    EVDD again = evdd_makenode_raw(0, f, t);
    EXPECT(again.node == keep.node, "unique hit still works after gbc");

    evdd_delref(keep);
    EXPECT(evddnodes[keep.node].refcou == 0, "delref drops refcou to 0");
    evdd_gbc();
    EXPECT(EVDDISFREE(keep.node), "gbc frees node after last delref");

    evdd_done();
    teardown_values();
}

/** Path product at a constant edge: zero weight → 0, else w. */
static int path_value_int(EVDD e) {
    if (!EVDDISCONST(e.node))
        return -1;
    if (evdd_value_is_zero(e.w))
        return 0;
    return get_int(e.w);
}

static void test_evdd_apply(void) {
    printf("\n== evdd_apply ==\n");

    EXPECT(evdd_init(128) == 0, "apply: evdd_init");
    evdd_value_type ti = register_int_type();
    evdd_set_normalization(ti, EVDD_NORMALIZE_FIRST_NONZERO);

    EVDD f = evdd_false();
    EVDD t = unit_const_int(ti);

    EVDD tw = t;
    tw.w = intern_int(ti, 2);
    EVDD th = t;
    th.w = intern_int(ti, 3);
    EVDD mul_c = evdd_apply(tw, th, evdd_value_mul);
    EXPECT(mul_c.node == EVDD_TRUE_NODE && get_int(mul_c.w) == 6,
           "apply mul on TRUE edges multiplies weights");

    EVDD add_c = evdd_apply(tw, th, evdd_value_add);
    EXPECT(add_c.node == EVDD_TRUE_NODE && get_int(add_c.w) == 5,
           "apply add on TRUE edges adds weights");

    EVDD add_tt = evdd_apply(t, t, evdd_value_add);
    EXPECT(add_tt.node == EVDD_TRUE_NODE && get_int(add_tt.w) == 2,
           "apply(unit,unit,add) is true with weight 2");

    EVDD z = evdd_apply(f, tw, evdd_value_mul);
    EXPECT(EVDDISFALSE(z), "apply mul with FALSE is FALSE");

    /* a: low=0, high=2; b: low=2, high=4 (divides cleanly under first-nonzero).
       mul → low=0, high=8. */
    EVDD a_l = f;
    EVDD a_h = t;
    a_h.w = intern_int(ti, 2);
    EVDD a = evdd_makenode(0, a_l, a_h);

    EVDD b_l = t;
    EVDD b_h = t;
    b_l.w = intern_int(ti, 2);
    b_h.w = intern_int(ti, 4);
    EVDD b = evdd_makenode(0, b_l, b_h);

    EVDD prod = evdd_apply(a, b, evdd_value_mul);
    EVDD again = evdd_apply(a, b, evdd_value_mul);
    EXPECT(prod.node == again.node && prod.w == again.w,
           "apply cache returns same edge on second call");

    EVDD pl;
    pl.node = EVDDLOW(prod.node);
    pl.w = evdd_value_mul(prod.w, EVDDWLOW(prod.node));
    EVDD ph;
    ph.node = EVDDHIGH(prod.node);
    ph.w = evdd_value_mul(prod.w, EVDDWHIGH(prod.node));
    EXPECT(path_value_int(pl) == 0, "apply mul: low path value is 0");
    EXPECT(path_value_int(ph) == 8, "apply mul: high path value is 8");

    /* Level-1 diagram times constant 2: high 5 → 10. */
    EVDD c_l = f;
    EVDD c_h = t;
    c_h.w = intern_int(ti, 5);
    EVDD c = evdd_makenode(1, c_l, c_h);
    EVDD scaled = evdd_apply(c, tw, evdd_value_mul);
    EVDD sh;
    sh.node = EVDDHIGH(scaled.node);
    sh.w = evdd_value_mul(scaled.w, EVDDWHIGH(scaled.node));
    EVDD sl;
    sl.node = EVDDLOW(scaled.node);
    sl.w = evdd_value_mul(scaled.w, EVDDWLOW(scaled.node));
    EXPECT(path_value_int(sl) == 0 && path_value_int(sh) == 10,
           "apply mul: scale level-1 diagram by constant 2");

    evdd_done();
    teardown_values();
}

/* ---- Gate-style helpers (test-local; not library API yet) ---- */

/* A negative node is as invalid as one past the table (#40). */
static void test_evdd_ref_negative_node(void) {
    printf("\n== addref / delref on a negative node ==\n");
    EXPECT(evdd_init(16) == 0, "negative node: evdd_init");
    evdd_value_type t = register_int_type();
    EVDD bad = {-1, intern_int(t, 7)};

    reset_errors();
    EVDD r = evdd_addref(bad);
    EXPECT(g_error_count == 1 && g_last_error == BDD_ILLBDD && EVDDISFALSE(r),
           "negative node: addref is BDD_ILLBDD");
    reset_errors();
    r = evdd_delref(bad);
    EXPECT(g_error_count == 1 && g_last_error == BDD_ILLBDD && EVDDISFALSE(r),
           "negative node: delref is BDD_ILLBDD");
    EVDD past = {evddnodesize, bad.w};
    reset_errors();
    evdd_addref(past);
    evdd_delref(past);
    EXPECT(g_error_count == 2 && g_last_error == BDD_ILLBDD,
           "addref and delref past the table are BDD_ILLBDD");
    evdd_value_gbc();
    EXPECT(evdd_value_get(bad.w) == NULL,
           "negative node: a rejected addref does not hold the weight");

    evdd_done();
    teardown_values();
}

/* makenode_raw collects when the table is full. Its own children must
 * survive that even if nothing references them (#41). */
static void test_makenode_raw_full_table(void) {
    printf("\n== makenode_raw: children survive its own collection ==\n");
    const char *names[] = {"low child", "high child", "both children"};
    for (int which = 0; which < 3; which++) {
        evdd_init(16);
        evdd_value_type t = register_int_type();
        EVDD one = unit_const_int(t);
        EVDD two = evdd_const(intern_int(t, 2));
        int nkids = which == 2 ? 2 : 1;

        /* One unreferenced node to collect, so the table does not grow;
         * referenced ones up to the last slots; then the children. */
        evdd_makenode_raw(100, one, two);
        for (unsigned lv = 101; evddfreenum > nkids; lv++)
            evdd_addref(evdd_makenode_raw(lv, one, two));
        EVDD kid[2];
        for (int i = 0; i < nkids; i++)
            kid[i] = evdd_makenode_raw(10 + i, one, two);
        int size = evddnodesize;
        int full = evddfreenum == 0;

        EVDD lo = which == 1 ? two : kid[0];
        EVDD hi = which == 0 ? two : kid[nkids - 1];
        /* Pushing the first child (no room) or the second (room for one)
         * grows the stack. */
        int room = which == 0 ? 0 : 1;
        int held = 0;
        do {
            EVDD_PUSHREF(EVDD_TRUE_NODE);
            held++;
        } while (evddrefstacktop < evddrefstacksize - room);
        EVDD p = evdd_makenode_raw(1, lo, hi);

        int ok = full && evddnodesize == size && EVDDLOW(p.node) == lo.node &&
                 EVDDHIGH(p.node) == hi.node && evddrefstacktop == held;
        EVDD_POPREF(held);
        for (int i = 0; i < nkids; i++)
            ok = ok && kid[i].node != p.node && !EVDDISFREE(kid[i].node) &&
                 EVDDLEVEL(kid[i].node) == 10u + i;
        char msg[96];
        snprintf(msg, sizeof msg, "makenode_raw on a full table keeps its %s", names[which]);
        EXPECT(ok, msg);
        evdd_done();
        teardown_values();
    }
}

static int g_add_calls = 0;
static evdd_value_id counted_add(evdd_value_id a, evdd_value_id b) {
    ++g_add_calls;
    return evdd_value_add(a, b);
}

/* A result computed after an error must not be served from the cache: the
 * retry would return it with no error (#42). */
static void test_evdd_apply_error_not_cached(void) {
    printf("\n== apply: failed results are not cached ==\n");
    EXPECT(evdd_init(7) == 0, "failed apply: evdd_init");
    evdd_value_type t = register_int_type();
    evdd_value_type td = register_dbl_type();
    evdd_set_normalization(t, EVDD_NORMALIZE_FIRST_NONZERO);
    evddmaxnodesize = evddnodesize; /* there is no setter */
    EVDD one = unit_const_int(t);
    EVDD a = evdd_addref(evdd_makenode(0, one, evdd_const(intern_int(t, 2))));
    EVDD b = evdd_addref(evdd_makenode(1, one, evdd_const(intern_int(t, 3))));
    EVDD fill[16];
    int n = 0;
    while (evddfreenum > 0 && n < 16) {
        fill[n] = evdd_addref(evdd_makenode(2 + n, one, evdd_const(intern_int(t, 5))));
        n++;
    }

    reset_errors();
    evdd_apply(a, b, counted_add);
    EXPECT(evddfreenum == 0 && g_last_error == BDD_NODENUM,
           "failed apply: a full table is BDD_NODENUM");
    for (int i = 0; i < n; i++)
        evdd_delref(fill[i]);
    reset_errors();
    EVDD r = evdd_addref(evdd_apply(a, b, counted_add));
    evdd_gbc();
    EVDD fresh = evdd_apply(a, b, counted_add);
    EXPECT(g_error_count == 0 && !EVDDISFALSE(r) && r.node == fresh.node && r.w == fresh.w,
           "failed apply: the retry computes the right result");

    g_add_calls = 0;
    EVDD again = evdd_apply(a, b, counted_add);
    EXPECT(g_add_calls == 0 && again.node == fresh.node && again.w == fresh.w,
           "failed apply: a good result is still cached");

    /* The same for an error from the operation itself. */
    EVDD ci = evdd_const(intern_int(t, 2)), cd = evdd_const(intern_dbl(td, 0.5));
    reset_errors();
    evdd_apply(ci, cd, evdd_value_add);
    int first = g_error_count;
    evdd_apply(ci, cd, evdd_value_add);
    EXPECT(first == 1 && g_error_count == 2 && g_last_error == BDD_OP,
           "failed apply: mixed value types are reported again on a retry");

    evdd_done();
    teardown_values();
}

static void *dbl_add_times10(void *a, void *b) { return box_dbl(10 * (dbl_val(a) + dbl_val(b))); }

/* Before the freeze an algebra callback may change; an apply on two constants
 * normalizes nothing, so its cached result would outlive the change. */
static void test_algebra_change_drops_cached_applies(void) {
    printf("\n== algebra change before the freeze ==\n");
    evdd_init(100);
    evdd_value_type t = register_dbl_type();
    EVDD one = evdd_const(intern_dbl(t, 1.0)), two = evdd_const(intern_dbl(t, 2.0));
    EVDD before = evdd_apply(one, two, evdd_value_add);
    reset_errors();
    evdd_register_add_function(t, dbl_add_times10);
    EVDD after = evdd_apply(one, two, evdd_value_add);
    EXPECT(g_error_count == 0 && nearly(get_dbl(before.w), 3.0) && nearly(get_dbl(after.w), 30.0),
           "an apply after the change uses the new callback");
    evdd_done();
    teardown_values();
}

/* The strategy calls the algebra callbacks, so they freeze with it: a new one
 * would give the same function a second node (#55). */
static void test_normalize_freezes_algebra(void) {
    printf("\n== normalize freeze: algebra callbacks ==\n");
    evdd_init(100);
    evdd_value_type t = register_dbl_type();
    reset_errors();
    evdd_register_abs_cmp_function(t, NULL);
    evdd_register_abs_cmp_function(t, dbl_abs_cmp);
    EXPECT(g_error_count == 0, "algebra callbacks may change before the freeze");

    evdd_set_normalization(t, EVDD_NORMALIZE_MAX_MAGNITUDE);
    /* No value is interned yet: only the strategy can protect is_zero. */
    reset_errors();
    evdd_register_is_zero_function(t, dbl_is_zero); /* the current one: accepted */
    evdd_register_is_zero_function(t, NULL);
    EXPECT(g_error_count == 1 && g_last_error == BDD_OP && EVDDVALUEISZERO(t) == dbl_is_zero,
           "is_zero is frozen with the strategy");

    EVDD a = evdd_addref(evdd_makenode(0, evdd_const(intern_dbl(t, 2.0)),
                                       evdd_const(intern_dbl(t, 6.0))));
#define FROZEN(name, FIELD, cur)                                               \
    do {                                                                       \
        reset_errors();                                                        \
        evdd_register_##name##_function(t, cur);                               \
        int same = g_error_count;                                              \
        evdd_register_##name##_function(t, NULL);                              \
        EXPECT(same == 0 && g_error_count == 1 && g_last_error == BDD_OP &&    \
                   FIELD(t) == cur,                                            \
               #name " is frozen; registering the current one is accepted");   \
    } while (0)
    FROZEN(mul, EVDDVALUEMUL, dbl_mul);
    FROZEN(div, EVDDVALUEDIV, dbl_div);
    FROZEN(add, EVDDVALUEADD, dbl_add);
    FROZEN(sub, EVDDVALUESUB, dbl_sub);
    FROZEN(is_one, EVDDVALUEISONE, dbl_is_one);
    FROZEN(abs_cmp, EVDDVALUEABSCMP, dbl_abs_cmp);
    FROZEN(abs_sq, EVDDVALUEABSSQ, dbl_abs_sq);
    FROZEN(sqrt, EVDDVALUESQRT, dbl_sqrt);
#undef FROZEN

    EVDD b = evdd_makenode(0, evdd_const(intern_dbl(t, 2.0)), evdd_const(intern_dbl(t, 6.0)));
    EXPECT(a.node == b.node && a.w == b.w, "the same function still gets the same node");

    evdd_done();
    evdd_value_done();
    reset_errors();
    evdd_register_abs_cmp_function(t, NULL);
    EXPECT(g_error_count == 0 && EVDDVALUEABSCMP(t) == NULL,
           "evdd_value_done lifts the freeze of the algebra");
    teardown_values();
}

/* The generation must wrap to a cleared table: entries from before the wrap
 * would match again, and the signed counter overflowed (#55). */
static void test_cache_generation_wrap(void) {
    printf("\n== caches: generation wrap ==\n");
    EvddCache ec;
    EXPECT(EvddCache_init(&ec, 10) == 0, "generation wrap: EvddCache_init");
    ec.current_generation = INT_MAX;
    ec.table[0].generation = ec.current_generation;
    EvddCache_reset(&ec);
    EXPECT(!EvddCache_is_valid(&ec, &ec.table[0]) && ec.current_generation > 0,
           "EvddCache: reset past INT_MAX stays positive");
    ec.table[0].generation = 1; /* as stored in the first generation */
    ec.current_generation = UINT_MAX;
    EvddCache_reset(&ec);
    EXPECT(ec.current_generation == 1 && !EvddCache_is_valid(&ec, &ec.table[0]),
           "EvddCache: the wrap clears old entries");
    EvddCache_done(&ec);

    BddCache bc;
    EXPECT(BddCache_init(&bc, 10) == 0, "generation wrap: BddCache_init");
    bc.current_generation = INT_MAX;
    bc.table[0].generation = bc.current_generation;
    BddCache_reset(&bc);
    EXPECT(!BddCache_is_valid(&bc, &bc.table[0]) && bc.current_generation > 0,
           "BddCache: reset past INT_MAX stays positive");
    bc.table[0].generation = 1;
    bc.current_generation = UINT_MAX;
    BddCache_reset(&bc);
    EXPECT(bc.current_generation == 1 && !BddCache_is_valid(&bc, &bc.table[0]),
           "BddCache: the wrap clears old entries");
    bc.current_generation = UINT_MAX;
    EXPECT(BddCache_resize(&bc, 20) == 0 && !BddCache_is_valid(&bc, &bc.table[0]),
           "BddCache: entries of a resized table start invalid");
    BddCache_done(&bc);
    bc.current_generation = UINT_MAX;
    BddCache_reset(&bc);
    EXPECT(bc.current_generation == 1, "BddCache: the wrap without a table is safe");
}

/* Interning a pointer the table already owns must not free it, and an id
 * of 2^31 or more is as unknown as any other (#43). */
static void test_intern_same_pointer(void) {
    printf("\n== intern: same pointer twice, huge ids ==\n");
    const char *names[] = {"no callbacks", "hash index", "cell index"};
    for (int k = 0; k < 3; k++) {
        evdd_value_type t = evdd_new_value_type();
        evdd_register_free_function(t, int_free_internals);
        if (k > 0)
            evdd_register_compare_function(t, int_cmp);
        if (k == 1)
            evdd_register_hash_function(t, int_hash);
        if (k == 2)
            evdd_register_cell_function(t, cell_int, 1);
        g_freefun_calls = 0;
        int *p = box_int(7);
        evdd_value_id a = evdd_value_intern(p, t);
        evdd_value_id b = evdd_value_intern(p, t);
        char msg[96];
        snprintf(msg, sizeof msg, "same pointer twice is not freed (%s)", names[k]);
        /* Check the calls first: after a wrong free the value is gone. */
        EXPECT(a == b && g_freefun_calls == 0 && get_int(a) == 7, msg);
        if (k > 0) {
            evdd_value_id c = intern_int(t, 7);
            snprintf(msg, sizeof msg, "an equal copy is still freed (%s)", names[k]);
            EXPECT(c == a && g_freefun_calls == 1, msg);
        }
        teardown_values();
    }

    evdd_value_type t = register_int_type();
    intern_int(t, 7);
    const evdd_value_id huge[] = {0x80000000u, 0xFFFFFFFFu};
    for (evdd_value_id id : huge) {
        reset_errors();
        int unknown = !evdd_value_is_zero(id) && !evdd_value_is_one(id) &&
                      evdd_value_get(id) == NULL && g_error_count == 0;
        evdd_value_addref(id);
        evdd_value_delref(id);
        EXPECT(unknown && g_error_count == 2 && g_last_error == BDD_ILLBDD,
               "an id of 2^31 or more is unknown");
    }

    /* So are a collected id and any id without a table. */
    evdd_value_id gone = intern_int(t, 8);
    evdd_init(16);
    EVDD e = evdd_addref(evdd_makenode_raw(0, evdd_false(), unit_const_int(t)));
    evdd_value_gbc();
    EXPECT(evdd_value_is_zero(EVDDWLOW(e.node)) && get_int(EVDDWHIGH(e.node)) == 1,
           "a node with a zero weight survives evdd_value_gbc");
    evdd_done();
    reset_errors();
    int collected = !evdd_value_is_zero(gone) && evdd_value_get(gone) == NULL;
    evdd_value_addref(gone);
    EXPECT(collected && g_error_count == 1 && g_last_error == BDD_ILLBDD,
           "a collected id is unknown");
    evdd_value_done();
    reset_errors();
    int no_table = !evdd_value_is_zero(gone) && evdd_value_get(gone) == NULL;
    evdd_value_addref(gone);
    EXPECT(no_table && g_error_count == 1 && g_last_error == BDD_ILLBDD,
           "an id without a value table is unknown");
    teardown_values();
}

static EVDD evdd_const_dbl(evdd_value_type td, double v) {
    if (v == 0.0)
        return evdd_false();
    return evdd_const(intern_dbl(td, v));
}

static EVDD test_scalar_mul_dbl(EVDD f, evdd_value_type td, double c) {
    return evdd_apply(f, evdd_const_dbl(td, c), evdd_value_mul);
}

/** Pauli-X on a state whose top node is exactly @p level (swap cofactors). */
static EVDD test_gate_x_level(unsigned level, EVDD state) {
    if (EVDDISCONST(state.node) || EVDDLEVEL(state.node) != level)
        return state;
    EVDD low;
    low.node = EVDDLOW(state.node);
    low.w = evdd_value_mul(state.w, EVDDWLOW(state.node));
    EVDD high;
    high.node = EVDDHIGH(state.node);
    high.w = evdd_value_mul(state.w, EVDDWHIGH(state.node));
    return evdd_makenode(level, high, low);
}

static double path_value_dbl(EVDD e) {
    if (!EVDDISCONST(e.node))
        return -1.0;
    if (evdd_value_is_zero(e.w))
        return 0.0;
    return get_dbl(e.w);
}

static void amps_level0_dbl(EVDD s, double *a0, double *a1) {
    if (EVDDISCONST(s.node)) {
        *a0 = path_value_dbl(s);
        *a1 = 0.0;
        return;
    }
    EVDD e0;
    e0.node = EVDDLOW(s.node);
    e0.w = evdd_value_mul(s.w, EVDDWLOW(s.node));
    EVDD e1;
    e1.node = EVDDHIGH(s.node);
    e1.w = evdd_value_mul(s.w, EVDDWHIGH(s.node));
    *a0 = path_value_dbl(e0);
    *a1 = path_value_dbl(e1);
}

static int dbl_eq(double a, double b) {
    return fabs(a - b) < 1e-9;
}

static void test_evdd_gates(void) {
    printf("\n== evdd gate-style ==\n");

    EXPECT(evdd_init(128) == 0, "gates: evdd_init");
    /* Doubles + max-magnitude: ratios stay exact under X swap (unlike int
       first-nonzero truncation). */
    evdd_value_type td = register_dbl_type();
    evdd_set_normalization(td, EVDD_NORMALIZE_MAX_MAGNITUDE);

    EVDD f = evdd_false();

    EVDD ket0 = evdd_makenode(0, evdd_const_dbl(td, 1.0), f);
    EVDD ket1 = evdd_makenode(0, f, evdd_const_dbl(td, 1.0));

    double a0, a1;
    amps_level0_dbl(ket0, &a0, &a1);
    EXPECT(dbl_eq(a0, 1.0) && dbl_eq(a1, 0.0), "ket0 amplitudes (1,0)");
    amps_level0_dbl(ket1, &a0, &a1);
    EXPECT(dbl_eq(a0, 0.0) && dbl_eq(a1, 1.0), "ket1 amplitudes (0,1)");

    EVDD x0 = test_gate_x_level(0, ket0);
    EVDD x1 = test_gate_x_level(0, ket1);
    amps_level0_dbl(x0, &a0, &a1);
    EXPECT(dbl_eq(a0, 0.0) && dbl_eq(a1, 1.0), "X|0> = |1>");
    amps_level0_dbl(x1, &a0, &a1);
    EXPECT(dbl_eq(a0, 1.0) && dbl_eq(a1, 0.0), "X|1> = |0>");
    EXPECT(x0.node == ket1.node && x1.node == ket0.node,
           "X maps basis states onto each other (unique table)");

    EVDD scaled1 = test_scalar_mul_dbl(ket1, td, 3.0);
    amps_level0_dbl(scaled1, &a0, &a1);
    EXPECT(dbl_eq(a0, 0.0) && dbl_eq(a1, 3.0), "scalar mul 3|1> amplitudes (0,3)");

    EVDD psi = evdd_makenode(0, evdd_const_dbl(td, 2.0), evdd_const_dbl(td, 4.0));
    amps_level0_dbl(psi, &a0, &a1);
    EXPECT(dbl_eq(a0, 2.0) && dbl_eq(a1, 4.0), "psi amplitudes (2,4)");
    EVDD xpsi = test_gate_x_level(0, psi);
    amps_level0_dbl(xpsi, &a0, &a1);
    EXPECT(dbl_eq(a0, 4.0) && dbl_eq(a1, 2.0), "X|psi> swaps amplitudes");

    EVDD q1_ket0 = evdd_makenode(1, evdd_const_dbl(td, 1.0), f);
    EVDD ket10 = evdd_makenode(0, f, q1_ket0);
    EVDD after_x0 = test_gate_x_level(0, ket10);
    EXPECT(EVDDLEVEL(after_x0.node) == 0 &&
               EVDDHIGH(after_x0.node) == EVDD_TRUE_NODE &&
               evdd_value_is_zero(EVDDWHIGH(after_x0.node)),
           "X on q0 sends |10> to |00|-shaped node (high weight 0)");
    {
        EVDD low;
        low.node = EVDDLOW(after_x0.node);
        low.w = evdd_value_mul(after_x0.w, EVDDWLOW(after_x0.node));
        EVDD q1_low;
        q1_low.node = EVDDLOW(low.node);
        q1_low.w = evdd_value_mul(low.w, EVDDWLOW(low.node));
        EXPECT(EVDDLEVEL(low.node) == 1 && dbl_eq(path_value_dbl(q1_low), 1.0),
               "X|10> low cofactor is |0> on q1 with amp 1");
    }

    EVDD s0 = test_scalar_mul_dbl(ket0, td, 2.0);
    EVDD s1 = test_scalar_mul_dbl(ket1, td, 3.0);
    EVDD sum = evdd_apply(s0, s1, evdd_value_add);
    amps_level0_dbl(sum, &a0, &a1);
    EXPECT(dbl_eq(a0, 2.0) && dbl_eq(a1, 3.0), "apply-add builds 2|0>+3|1>");

    evdd_done();
    teardown_values();
}

static int buf_contains(const char *buf, const char *needle) {
    return buf != NULL && needle != NULL && strstr(buf, needle) != NULL;
}

static void test_evdd_dot(void) {
    printf("\n== evdd_printdot ==\n");

    EXPECT(evdd_init(64) == 0, "dot: evdd_init");
    evdd_value_type ti = register_int_type();
    evdd_set_normalization(ti, EVDD_NORMALIZE_FIRST_NONZERO);

    EVDD f = evdd_false();
    EVDD t = unit_const_int(ti);
    EVDD hi = t;
    hi.w = intern_int(ti, 4);
    EVDD n = evdd_makenode(0, f, hi);
    /* first-nonzero: low is (TRUE, ZERO), high weight 4 → factor from high. */

    char *buf = NULL;
    size_t buflen = 0;
    FILE *mem = open_memstream(&buf, &buflen);
    EXPECT(mem != NULL, "dot: open_memstream");
    if (mem) {
        evdd_fprintdot(mem, n, 0);
        fclose(mem);
    }

    EXPECT(buf_contains(buf, "digraph G"), "dot: digraph header");
    EXPECT(buf_contains(buf, "root ->"), "dot: root incoming edge");
    EXPECT(buf_contains(buf, "style=dashed"), "dot: low edge dashed");
    EXPECT(buf_contains(buf, "style=solid"), "dot: high edge solid");
    EXPECT(buf_contains(buf, "label=\"0\""), "dot: level label on node");
    /* high weight 4 appears as edge label (to_str from int type) */
    EXPECT(buf_contains(buf, "4"), "dot: prints weight 4 on an edge");
    EXPECT(buf_contains(buf, "shape=box, label=\"1\""), "dot: sole 1-terminal shown");

    /* Marks cleared: second print still works and produces digraph. */
    char *buf2 = NULL;
    size_t buflen2 = 0;
    FILE *mem2 = open_memstream(&buf2, &buflen2);
    if (mem2) {
        evdd_fprintdot(mem2, n, 0);
        fclose(mem2);
    }
    EXPECT(buf_contains(buf2, "digraph G"), "dot: second print after unmark");

    /* hide_zeros: omit zero-weight edges */
    char *buf3 = NULL;
    size_t buflen3 = 0;
    FILE *mem3 = open_memstream(&buf3, &buflen3);
    if (mem3) {
        evdd_fprintdot(mem3, n, 1);
        fclose(mem3);
    }
    EXPECT(buf_contains(buf3, "digraph G"), "dot hide0: digraph header");
    EXPECT(buf_contains(buf3, "style=solid"), "dot hide0: high edge kept");
    EXPECT(buf_contains(buf3, "4"), "dot hide0: weight 4 kept");
    EXPECT(!buf_contains(buf3, "style=dashed"), "dot hide0: no zero-weight low edge");
    EXPECT(buf_contains(buf3, "shape=box, label=\"1\""), "dot hide0: 1-terminal kept");

    free(buf);
    free(buf2);
    free(buf3);
    evdd_done();
    teardown_values();
}

/* Cell width 0.1. 0.10 bins to cell 1, 0.16 bins to cell 2 (llround(1.6)). */
static const double k_cell_width = 0.1;

static void cell_real(void *p, long long *cell)
{
    cell[0] = llround(dbl_val(p) / k_cell_width);
}

static int cmp_tol(void *a, void *b)
{
    return std::fabs(dbl_val(a) - dbl_val(b)) <= k_cell_width;
}

typedef struct {
    double re;
    double im;
} cdouble;

static cdouble *box_cd(double re, double im)
{
    cdouble *p = (cdouble *)malloc(sizeof(cdouble));
    p->re = re;
    p->im = im;
    return p;
}

static void cell_reim(void *p, long long *cell)
{
    cdouble *z = (cdouble *)p;
    cell[0] = llround(z->re / k_cell_width);
    cell[1] = llround(z->im / k_cell_width);
}

static int cmp_reim(void *a, void *b)
{
    cdouble *x = (cdouble *)a;
    cdouble *y = (cdouble *)b;
    double dre = x->re - y->re;
    double dim = x->im - y->im;
    return std::hypot(dre, dim) <= k_cell_width;
}

static void test_intern_cell_walk(void)
{
    evdd_value_id a, b, far, hash_id, cell_id;
    int frees;

    printf("\n== intern cell walk ==\n");

    /* Bad axis counts on a type with no interned rows. */
    evdd_value_type empty = evdd_new_value_type();
    reset_errors();
    evdd_register_cell_function(empty, cell_real, 0);
    EXPECT(g_error_count >= 1, "cell walk: naxes 0 is rejected");
    reset_errors();
    evdd_register_cell_function(empty, cell_real, EVDD_VALUE_MAX_AXES + 1);
    EXPECT(g_error_count >= 1, "cell walk: naxes above max is rejected");

    /* Clear before any intern: lookup goes back to the payload hash. */
    evdd_value_type cleared = evdd_new_value_type();
    evdd_register_hash_function(cleared, dbl_hash);
    evdd_register_compare_function(cleared, cmp_tol);
    evdd_register_free_function(cleared, int_free_internals);
    evdd_register_cell_function(cleared, cell_real, 1);
    evdd_register_cell_function(cleared, NULL, 0);
    EXPECT(evdd_value_functions_list[cleared].cellfun == NULL &&
               evdd_value_functions_list[cleared].naxes == 0,
           "cell walk: NULL clears the callback");
    a = intern_dbl(cleared, 0.10);
    b = intern_dbl(cleared, 0.16);
    EXPECT(a != b, "cell walk: after clear, the hash index misses the neighbor");

    /* Hash + tolerance compare never looks in the next bucket. */
    evdd_value_type exact = evdd_new_value_type();
    evdd_register_hash_function(exact, dbl_hash);
    evdd_register_compare_function(exact, cmp_tol);
    evdd_register_free_function(exact, int_free_internals);
    hash_id = intern_dbl(exact, 0.10);
    b = intern_dbl(exact, 0.16);
    EXPECT(hash_id != b, "cell walk: hash index misses the neighbor bucket");

    reset_errors();
    evdd_register_cell_function(exact, cell_real, 1);
    EXPECT(g_error_count >= 1 &&
               evdd_value_functions_list[exact].cellfun == NULL,
           "cell walk: register after intern is rejected");
    EXPECT(intern_dbl(exact, 0.10) == hash_id,
           "cell walk: rejected register keeps the hash id");

    reset_errors();
    evdd_register_cell_function(exact, NULL, 0);
    EXPECT(g_error_count >= 1 &&
               evdd_value_functions_list[exact].cellfun == NULL,
           "cell walk: clear after intern is rejected");
    EXPECT(intern_dbl(exact, 0.10) == hash_id,
           "cell walk: rejected clear keeps the hash id");

    evdd_value_type real = evdd_new_value_type();
    evdd_register_compare_function(real, cmp_tol);
    evdd_register_free_function(real, int_free_internals);
    evdd_register_cell_function(real, cell_real, 1);
    frees = g_freefun_calls;
    cell_id = intern_dbl(real, 0.10);
    b = intern_dbl(real, 0.16);
    EXPECT(cell_id == b && nearly(get_dbl(cell_id), 0.10),
           "cell walk: 1 axis merges the next cell and keeps the first payload");
    EXPECT(g_freefun_calls == frees + 1, "cell walk: neighbor hit frees the new payload");
    far = intern_dbl(real, 0.40);
    EXPECT(far != cell_id, "cell walk: 1 axis leaves a value two cells away distinct");
    a = intern_dbl(real, -0.10);
    b = intern_dbl(real, -0.16);
    EXPECT(a == b, "cell walk: 1 axis merges a negative neighbor");

    reset_errors();
    evdd_register_cell_function(real, NULL, 0);
    EXPECT(g_error_count >= 1 &&
               evdd_value_functions_list[real].cellfun == cell_real,
           "cell walk: clear after a cell intern is rejected");
    EXPECT(intern_dbl(real, 0.16) == cell_id,
           "cell walk: rejected clear still merges the neighbor");

    evdd_value_type plane = evdd_new_value_type();
    evdd_register_compare_function(plane, cmp_reim);
    evdd_register_free_function(plane, int_free_internals);
    evdd_register_cell_function(plane, cell_reim, 2);
    a = evdd_value_intern(box_cd(0.10, 0.10), plane);
    b = evdd_value_intern(box_cd(0.16, 0.16), plane);
    EXPECT(a == b, "cell walk: 2 axes merge the corner bucket");
    far = evdd_value_intern(box_cd(0.40, 0.10), plane);
    EXPECT(far != a, "cell walk: 2 axes leave a far re cell distinct");

    /* The interned flag clears with the table, so registration works again. */
    evdd_value_done();
    evdd_register_cell_function(exact, cell_real, 1);
    EXPECT(evdd_value_functions_list[exact].cellfun == cell_real,
           "cell walk: value_done allows a cell callback again");
    a = intern_dbl(exact, 0.10);
    b = intern_dbl(exact, 0.16);
    EXPECT(a == b, "cell walk: after value_done the new callback merges neighbors");

    teardown_values();
}

/* Nearby high weights share a node because intern merges them first. */
static void test_cell_diagram(void)
{
    printf("\n== cell callback on a diagram ==\n");

    EXPECT(evdd_init(64) == 0, "cell diagram: evdd_init");

    evdd_value_type t = register_dbl_type();
    evdd_register_compare_function(t, cmp_tol);
    evdd_register_cell_function(t, cell_real, 1);
    evdd_set_normalization(t, EVDD_NORMALIZE_FIRST_NONZERO);

    EVDD f = evdd_false();
    EVDD hi = unit_const_dbl(t);
    hi.w = intern_dbl(t, 0.10);
    EVDD n1 = evdd_makenode(0, f, hi);

    hi.w = intern_dbl(t, 0.16);
    EVDD n2 = evdd_makenode(0, f, hi);
    EXPECT(n1.node == n2.node && n1.node != EVDD_TRUE_NODE && n1.w == n2.w,
           "cell diagram: nearby weights share one node");
    EXPECT(nearly(get_dbl(n1.w), 0.10),
           "cell diagram: incoming weight keeps the first payload");

    hi.w = intern_dbl(t, 0.40);
    EVDD n3 = evdd_makenode(0, f, hi);
    EXPECT(n3.node == n1.node && n3.w != n1.w,
           "cell diagram: a weight two cells away is a different edge");

    evdd_done();
    teardown_values();
}

/* ------------------------------------------------------------------------=
 * Coverage: argument checks, operator lifecycle, node-table limits
 * ---------------------------------------------------------------------= */

/* Each registration with a type that was never created reports BDD_OP once
 * and changes nothing; so does interning with such a type. */
static void test_value_api_errors(void) {
    printf("\n== value API argument errors ==\n");
    teardown_values();
    evdd_value_type t = register_int_type();
    evdd_value_type bad = (evdd_value_type)evdd_value_type_number;
    int ok = 1;

#define BAD_TYPE_CALL(call)                                                    \
    do {                                                                       \
        reset_errors();                                                        \
        call;                                                                  \
        if (g_error_count != 1 || g_last_error != BDD_OP)                      \
            ok = 0;                                                            \
    } while (0)

    BAD_TYPE_CALL(evdd_register_cell_function(bad, cell_real, 1));
    BAD_TYPE_CALL(evdd_register_compare_function(bad, int_cmp));
    BAD_TYPE_CALL(evdd_register_free_function(bad, int_free_internals));
    BAD_TYPE_CALL(evdd_register_to_str_function(bad, int_tostr));
    BAD_TYPE_CALL(evdd_register_mul_function(bad, int_mul));
    BAD_TYPE_CALL(evdd_register_div_function(bad, int_div));
    BAD_TYPE_CALL(evdd_register_add_function(bad, int_add));
    BAD_TYPE_CALL(evdd_register_sub_function(bad, int_sub));
    BAD_TYPE_CALL(evdd_register_is_zero_function(bad, int_is_zero));
    BAD_TYPE_CALL(evdd_register_is_one_function(bad, int_is_one));
    BAD_TYPE_CALL(evdd_register_abs_cmp_function(bad, int_abs_cmp));
    BAD_TYPE_CALL(evdd_register_abs_sq_function(bad, int_abs_sq));
    BAD_TYPE_CALL(evdd_register_sqrt_function(bad, dbl_sqrt));
    BAD_TYPE_CALL(evdd_set_normalization(bad, EVDD_NORMALIZE_LOW));
#undef BAD_TYPE_CALL
    EXPECT(ok, "api errors: every register_* and set_normalization rejects an unknown type");
    EXPECT(evdd_value_type_number == (int)bad, "api errors: no type was created by the rejected calls");

    reset_errors();
    int frees = g_freefun_calls;
    evdd_value_id id = evdd_value_intern(box_int(4), bad);
    EXPECT(id == EVDD_VALUE_ZERO && g_last_error == BDD_OP && evddValueUsed == 0,
           "api errors: intern with an unknown type returns ZERO and stores nothing");
    EXPECT(g_freefun_calls == frees,
           "api errors: the payload is freed without another type's free callback");

    /* A strategy value outside the enumerators is rejected, the type stays open. */
    reset_errors();
    evdd_set_normalization(t, (evddNormalizeStrategy)5);
    EXPECT(g_last_error == BDD_OP && !evdd_value_functions_list[t].strategy_frozen &&
               EVDDVALUENORMALIZE(t) == NULL,
           "api errors: unknown normalization strategy is rejected");
    reset_errors();
    evdd_set_normalization(t, EVDD_NORMALIZE_LOW);
    EXPECT(g_error_count == 0 && evdd_value_functions_list[t].strategy_frozen,
           "api errors: a valid strategy is still accepted afterwards");

    teardown_values();
}

/* Cell ids at the ends of the long long range: neighbors clamp, no overflow. */
static void cell_extreme(void *p, long long *cell) {
    double v = dbl_val(p);
    cell[0] = v > 0 ? LLONG_MAX : (v < 0 ? LLONG_MIN : 0);
}

static void test_value_algebra_edges(void) {
    printf("\n== value algebra edge cases ==\n");
    teardown_values();
    (void)register_int_type(); /* type 0 is what get_type reports for untyped */
    evdd_value_type ti = register_int_type();
    evdd_value_type td = register_dbl_type();
    evdd_value_id two = intern_int(ti, 2);
    evdd_value_id three = intern_int(ti, 3);
    evdd_value_id half = intern_dbl(td, 0.5);

    EXPECT(evdd_value_unit(EVDD_VALUE_ZERO) == EVDD_VALUE_ZERO,
           "algebra edges: unit of ZERO is ZERO");
    EXPECT(evdd_value_unit_from_pair(EVDD_VALUE_ZERO, EVDD_VALUE_ZERO) == EVDD_VALUE_ZERO,
           "algebra edges: unit_from_pair of two zeros is ZERO");
    EXPECT(get_int(evdd_value_unit_from_pair(EVDD_VALUE_ZERO, three)) == 1,
           "algebra edges: unit_from_pair falls back to the second weight");
    EXPECT(evdd_value_sub(three, EVDD_VALUE_ZERO) == three,
           "algebra edges: a - 0 returns a itself");
    EXPECT(get_int(evdd_value_sub(three, two)) == 1, "algebra edges: 3 - 2 = 1");

    reset_errors();
    EXPECT(evdd_value_div(two, half) == EVDD_VALUE_ZERO && g_last_error == BDD_OP,
           "algebra edges: mixed-type div is reported and gives ZERO");
    reset_errors();
    EXPECT(evdd_value_sub(two, half) == EVDD_VALUE_ZERO && g_last_error == BDD_OP,
           "algebra edges: mixed-type sub is reported and gives ZERO");

    /* A type without a mul callback cannot multiply two non-unit values. */
    evdd_value_type nomul = evdd_new_value_type();
    evdd_register_hash_function(nomul, int_hash);
    evdd_register_compare_function(nomul, int_cmp);
    evdd_register_is_zero_function(nomul, int_is_zero);
    evdd_register_is_one_function(nomul, int_is_one);
    evdd_value_id n2 = intern_int(nomul, 2);
    evdd_value_id n1 = intern_int(nomul, 1);
    reset_errors();
    EXPECT(evdd_value_mul(n2, n2) == EVDD_VALUE_ZERO && g_last_error == BDD_OP,
           "algebra edges: mul without a mul callback is reported");
    reset_errors();
    EXPECT(evdd_value_mul(n2, n1) == n2 && g_error_count == 0,
           "algebra edges: the is_one short-cut needs no mul callback");

    /* Ids that name no live row: out of range, and collected by value gbc. */
    evdd_value_id gone = intern_int(ti, 77);
    evdd_value_addref(two);
    evdd_value_addref(three);
    evdd_value_addref(half);
    evdd_value_addref(n2);
    evdd_value_addref(n1);
    EXPECT(evdd_value_gbc() >= 1 && evdd_value_get(gone) == NULL,
           "algebra edges: value gbc frees an unreferenced id");
    evdd_value_id far = (evdd_value_id)100000;
    reset_errors();
    EXPECT(!evdd_value_is_zero(gone) && !evdd_value_is_one(gone) &&
               !evdd_value_is_zero(far) && !evdd_value_is_one(far),
           "algebra edges: a dead id is neither zero nor one");
    EXPECT(evdd_value_get_type(gone) == 0 && evdd_value_get_type(far) == 0 &&
               evdd_value_get(far) == NULL,
           "algebra edges: a dead id has no payload and reports type 0");
    EXPECT(evdd_value_mul(gone, far) == EVDD_VALUE_ZERO && g_error_count == 0,
           "algebra edges: mul of two dead ids is ZERO, not a mixed-type error");
    teardown_values();

    /* Cell callback at LLONG_MAX / LLONG_MIN: probing +1 / -1 clamps. */
    evdd_value_type tc = register_dbl_type();
    evdd_register_cell_function(tc, cell_extreme, 1);
    evdd_value_id p5 = intern_dbl(tc, 5.0);
    evdd_value_id p7 = intern_dbl(tc, 7.0);
    evdd_value_id m3 = intern_dbl(tc, -3.0);
    EXPECT(intern_dbl(tc, 5.0) == p5 && intern_dbl(tc, -3.0) == m3,
           "algebra edges: values in the extreme cells still uniquify");
    EXPECT(p5 != p7 && p5 != m3 && nearly(get_dbl(p7), 7.0),
           "algebra edges: compare still separates values sharing an extreme cell");

    /* No hash and no compare: linear search by pointer identity, so equal
     * payloads at different addresses stay distinct ids. */
    evdd_value_type tp = evdd_new_value_type();
    evdd_value_id q1 = intern_dbl(tp, 1.25);
    evdd_value_id q2 = intern_dbl(tp, 1.25);
    EXPECT(q1 != EVDD_VALUE_ZERO && q2 != EVDD_VALUE_ZERO && q1 != q2 &&
               nearly(get_dbl(q1), 1.25) && nearly(get_dbl(q2), 1.25),
           "algebra edges: without hash or compare, equal payloads are not merged");
    teardown_values();
}

/* EVDDISFALSE evaluates its argument twice; this evaluates it once. */
static bool is_false(EVDD e) { return EVDDISFALSE(e); }

static EVDD two_var_sum_operand(evdd_value_type t, unsigned level, double lo, double hi) {
    return evdd_makenode(level, evdd_const(intern_dbl(t, lo)), evdd_const(intern_dbl(t, hi)));
}

/* Value at assignment (x0, x1) of a diagram over levels 0 and 1. */
static double eval2(EVDD e, int x0, int x1) {
    double w = get_dbl(e.w);
    while (e.node != EVDD_TRUE_NODE) {
        int bit = EVDDLEVEL(e.node) == 0 ? x0 : x1;
        w *= get_dbl(bit ? EVDDWHIGH(e.node) : EVDDWLOW(e.node));
        e.node = bit ? EVDDHIGH(e.node) : EVDDLOW(e.node);
    }
    return w;
}

static void test_operator_lifecycle(void) {
    printf("\n== operator lifecycle ==\n");
    teardown_values();

    /* Operators can be started, resized and stopped without a node table. */
    EXPECT(!evdd_isrunning() && evdd_operator_resize(1) == 0,
           "op lifecycle: resize before init starts the operators");
    EXPECT(evdd_operator_init(64) == 0, "op lifecycle: a second operator_init is a no-op");
    evdd_operator_reset();
    reset_errors();
    EVDD r = evdd_apply(evdd_false(), evdd_false(), evdd_value_add);
    EXPECT(EVDDISFALSE(r) && g_last_error == BDD_RUNNING,
           "op lifecycle: apply without a node table is rejected");
    evdd_operator_done();
    evdd_operator_done();
    evdd_operator_reset();
    EXPECT(g_error_count == 1, "op lifecycle: done and reset when stopped are no-ops");

    EXPECT(evdd_init(64) == 0, "op lifecycle: evdd_init");
    evdd_value_type t = register_dbl_type();
    evdd_set_normalization(t, EVDD_NORMALIZE_FIRST_NONZERO);
    EVDD a = evdd_addref(two_var_sum_operand(t, 0, 1.0, 2.0));
    EVDD b = evdd_addref(two_var_sum_operand(t, 1, 10.0, 20.0));

    EVDD s1 = evdd_addref(evdd_apply(a, b, evdd_value_add));
    int ok = 1;
    for (int x0 = 0; x0 < 2; x0++)
        for (int x1 = 0; x1 < 2; x1++)
            ok &= nearly(eval2(s1, x0, x1), (x0 ? 2.0 : 1.0) + (x1 ? 20.0 : 10.0));
    EXPECT(ok, "op lifecycle: apply add before resizing");

    EXPECT(evdd_operator_resize(1) == 0, "op lifecycle: resize while running (clamped to 2)");
    EVDD s2 = evdd_apply(a, b, evdd_value_add);
    EXPECT(s2.node == s1.node && s2.w == s1.w,
           "op lifecycle: tiny cache gives the same canonical edge");
    EXPECT(evdd_operator_resize(1000) == 0, "op lifecycle: resize to a larger cache");
    EVDD s3 = evdd_apply(a, b, evdd_value_add);
    EXPECT(s3.node == s1.node && s3.w == s1.w,
           "op lifecycle: larger cache gives the same canonical edge");

    evdd_operator_done();
    reset_errors();
    r = evdd_apply(a, b, evdd_value_add);
    EXPECT(EVDDISFALSE(r) && g_last_error == BDD_RUNNING,
           "op lifecycle: apply after operator_done is rejected");
    EXPECT(evdd_operator_init(16) == 0, "op lifecycle: operators restart under a live table");
    EVDD s4 = evdd_apply(a, b, evdd_value_add);
    EXPECT(s4.node == s1.node && s4.w == s1.w && evddrefstacktop == 0,
           "op lifecycle: apply works again after the restart");

    evdd_done();
    teardown_values();

    /* EvddCache on its own: NULL table, generations, wrap-around, resize. */
    EvddCache c;
    memset(&c, 0, sizeof c);
    EvddCache_reset(&c);
    EXPECT(c.table == NULL && c.current_generation == 0,
           "op lifecycle: resetting a cache without a table does nothing");
    EXPECT(EvddCache_init(&c, 10) == 0 && c.tablesize >= 10 && c.current_generation == 1,
           "op lifecycle: cache init");
    EvddCacheData *e = EvddCache_lookup(&c, 12345u);
    EXPECT(!EvddCache_is_valid(&c, e), "op lifecycle: fresh cache entries are invalid");
    EvddCache_store(e, &c, 1, 2, 3, 4, 5, 6, 7);
    EXPECT(EvddCache_is_valid(&c, e) && e->res_node == 6 && e->res_w == 7,
           "op lifecycle: stored entry is valid");
    EvddCache_reset(&c);
    EXPECT(!EvddCache_is_valid(&c, e) && c.current_generation == 2,
           "op lifecycle: reset invalidates by bumping the generation");
    c.current_generation = -1;
    EvddCache_store(e, &c, 1, 2, 3, 4, 5, 6, 7);
    EXPECT(EvddCache_is_valid(&c, e), "op lifecycle: entry valid at generation -1");
    EvddCache_reset(&c);
    EXPECT(c.current_generation == 1 && e->generation == 0 && e->res_node == 0 &&
               !EvddCache_is_valid(&c, e),
           "op lifecycle: generation wrap clears the table");
    EvddCache_store(e, &c, 1, 2, 3, 4, 5, 6, 7);
    EXPECT(EvddCache_resize(&c, 50) == 0 && c.tablesize >= 50 && c.current_generation == 1,
           "op lifecycle: cache resize");
    e = EvddCache_lookup(&c, 12345u);
    EXPECT(!EvddCache_is_valid(&c, e), "op lifecycle: resize drops old entries");
    EvddCache_done(&c);
    EXPECT(c.table == NULL && c.tablesize == 0, "op lifecycle: cache done");
}

/* Diagram entry points reject bad edges and a stopped kernel. */
static void test_kernel_argument_checks(void) {
    printf("\n== kernel argument checks ==\n");
    teardown_values();

    /* Before evdd_init. */
    reset_errors();
    evdd_gbc();
    EXPECT(g_error_count == 0, "kernel args: gbc before init is a no-op");
    EXPECT(is_false(evdd_makenode_raw(0, evdd_false(), evdd_false())) &&
               g_last_error == BDD_RUNNING,
           "kernel args: makenode_raw before init is rejected");
    reset_errors();
    EVDD dummy = {1, EVDD_VALUE_ZERO};
    EXPECT(is_false(evdd_normalize(dummy)) && g_last_error == BDD_RUNNING,
           "kernel args: normalize before init is rejected");
    evdd_done();
    EXPECT(!evdd_isrunning() && evddnodes == NULL, "kernel args: done before init is a no-op");

    EXPECT(evdd_init(0) == 0 && evddnodesize >= 2 && evddfreenum == evddnodesize - 1,
           "kernel args: init(0) still allocates the terminal and a free slot");
    evdd_done();

    EXPECT(evdd_init(64) == 0, "kernel args: evdd_init");
    evdd_value_type t = register_dbl_type();
    evdd_set_normalization(t, EVDD_NORMALIZE_FIRST_NONZERO);
    EVDD live = evdd_addref(two_var_sum_operand(t, 0, 1.0, 2.0));
    int freenode = evddfreepos;
    EXPECT(EVDDISFREE(freenode), "kernel args: a free slot to point at");

    EVDD bad[3];
    bad[0].node = -1;
    bad[1].node = evddnodesize;
    bad[2].node = freenode;
    for (int i = 0; i < 3; i++)
        bad[i].w = live.w;

    reset_errors();
    EXPECT(is_false(evdd_apply(live, live, NULL)) && g_last_error == BDD_OP,
           "kernel args: apply with a NULL op is rejected");
    int ok = 1;
    for (int i = 0; i < 3; i++) {
        reset_errors();
        ok &= is_false(evdd_apply(bad[i], live, evdd_value_mul)) &&
              g_last_error == BDD_ILLBDD;
        reset_errors();
        ok &= is_false(evdd_apply(live, bad[i], evdd_value_mul)) &&
              g_last_error == BDD_ILLBDD;
        reset_errors();
        ok &= is_false(evdd_normalize(bad[i])) && g_last_error == BDD_ILLBDD;
    }
    EXPECT(ok, "kernel args: apply and normalize reject negative, out-of-range and free nodes");
    EXPECT(evddrefstacktop == 0, "kernel args: rejected calls leave the stack empty");

    /* addref / delref: negative, out of range and free slots. */
    ok = 1;
    for (int i = 0; i < 3; i++) {
        reset_errors();
        ok &= is_false(evdd_addref(bad[i])) && g_last_error == BDD_ILLBDD;
        reset_errors();
        ok &= is_false(evdd_delref(bad[i])) && g_last_error == BDD_ILLBDD;
    }
    EXPECT(ok && EVDDISFREE(freenode) && evddnodes[freenode].refcou == 0,
           "kernel args: addref and delref reject negative, out-of-range and free nodes");

    /* Reference counts saturate at MAXREF and then stay pinned. */
    EVDD pinned = two_var_sum_operand(t, 1, 3.0, 4.0);
    for (int i = 0; i < EVDD_MAXREF + 5; i++)
        evdd_addref(pinned);
    EXPECT(evddnodes[pinned.node].refcou == EVDD_MAXREF, "kernel args: refcou saturates");
    evdd_delref(pinned);
    evdd_gbc();
    EXPECT(evddnodes[pinned.node].refcou == EVDD_MAXREF && !EVDDISFREE(pinned.node),
           "kernel args: a saturated node ignores delref and survives gbc");
    EVDD loose = two_var_sum_operand(t, 2, 5.0, 6.0);
    evdd_delref(loose);
    EXPECT(evddnodes[loose.node].refcou == 0, "kernel args: delref at zero stays zero");

    /* evdd_unmark clears marks bottom-up and leaves unmarked nodes alone. */
    EVDD parent = evdd_makenode(3, live, evdd_const(intern_dbl(t, 9.0)));
    evdd_unmark(parent.node);
    EXPECT(!EVDDMARKED(parent.node) && !EVDDMARKED(live.node),
           "kernel args: unmark on an unmarked node is a no-op");
    EVDDSETMARK(parent.node);
    EVDDSETMARK(live.node);
    evdd_unmark(parent.node);
    EXPECT(!EVDDMARKED(parent.node) && !EVDDMARKED(live.node),
           "kernel args: unmark clears the node and its children");

    evdd_done();
    teardown_values();
}

/* Fill the table with addref'd nodes at fresh levels until no slot is free. */
static int fill_table(evdd_value_type t, unsigned *level) {
    EVDD f = evdd_false();
    EVDD one = unit_const_dbl(t);
    int made = 0;
    while (evddfreenum > 0) {
        evdd_addref(evdd_makenode_raw((*level)++, f, one));
        made++;
    }
    return made;
}

static void test_node_table_limits(void) {
    printf("\n== node table limits ==\n");
    teardown_values();
    unsigned level = 0;

    /* Limit equal to the current size: the table cannot grow. */
    EXPECT(evdd_init(8) == 0, "limits: evdd_init");
    evdd_value_type t = register_dbl_type();
    int size = evddnodesize;
    evddmaxnodesize = size;
    fill_table(t, &level);
    reset_errors();
    EVDD over = evdd_makenode_raw(level, evdd_false(), unit_const_dbl(t));
    EXPECT(EVDDISFALSE(over) && g_last_error == BDD_NODENUM && evddnodesize == size,
           "limits: full table at its maximum reports BDD_NODENUM");
    EVDD again = evdd_makenode_raw(0, evdd_false(), unit_const_dbl(t));
    EXPECT(again.node != EVDD_TRUE_NODE && EVDDLEVEL(again.node) == 0,
           "limits: existing nodes are still found when the table is full");
    evdd_done();
    teardown_values();

    /* Limit a little above the size: grows once, clamped, then stops. */
    level = 0;
    EXPECT(evdd_init(10) == 0, "limits: evdd_init");
    t = register_dbl_type();
    size = evddnodesize;
    evddmaxnodesize = size + 3;
    fill_table(t, &level);
    reset_errors();
    /* First overflow grows the table, clamped to the limit. */
    evdd_addref(evdd_makenode_raw(level++, evdd_false(), unit_const_dbl(t)));
    EXPECT(g_error_count == 0 && evddnodesize > size && evddnodesize <= evddmaxnodesize,
           "limits: growth is clamped to the maximum");
    int grown = evddnodesize;
    fill_table(t, &level);
    reset_errors();
    over = evdd_makenode_raw(level, evdd_false(), unit_const_dbl(t));
    EXPECT(EVDDISFALSE(over) && g_last_error == BDD_NODENUM && evddnodesize == grown,
           "limits: no prime fits under the maximum, so BDD_NODENUM");
    evdd_done();
    teardown_values();

    /* A large table grows by at most EVDD_DEFAULTMAXNODEINC (50000). */
    level = 0;
    EXPECT(evdd_init(50001) == 0, "limits: evdd_init large");
    t = register_dbl_type();
    size = evddnodesize;
    int made = fill_table(t, &level);
    reset_errors();
    EVDD extra = evdd_makenode_raw(level, evdd_false(), unit_const_dbl(t));
    EXPECT(g_error_count == 0 && extra.node != EVDD_TRUE_NODE &&
               evddnodesize > size && evddnodesize <= size + 50000,
           "limits: large table grows by at most 50000 nodes, not doubled");
    EVDD first = evdd_makenode_raw(0, evdd_false(), unit_const_dbl(t));
    EXPECT(made == size - 1 && first.node != EVDD_TRUE_NODE && EVDDLEVEL(first.node) == 0 &&
               evddfreenum == evddnodesize - size - 1,
           "limits: every node survives the resize and rehash");
    evdd_done();
    teardown_values();
}

/* ------------------------------------------------------------------------=
 * Failing allocations. The linker sends every malloc, calloc and realloc of
 * the library and of this file through these (CMakeLists.txt).
 * ---------------------------------------------------------------------= */

static int g_fail_alloc = -1; /* fail the allocation after this many; -1: none */

#ifdef EVDD_TEST_WRAP_ALLOC
#define OOM_HOOK 1
static int alloc_fails(void) { return g_fail_alloc >= 0 && g_fail_alloc-- == 0; }

extern "C" {
void *__real_malloc(size_t size);
void *__real_calloc(size_t n, size_t size);
void *__real_realloc(void *p, size_t size);
void *__wrap_malloc(size_t size) { return alloc_fails() ? NULL : __real_malloc(size); }
void *__wrap_calloc(size_t n, size_t size) {
    return alloc_fails() ? NULL : __real_calloc(n, size);
}
void *__wrap_realloc(void *p, size_t size) {
    return alloc_fails() ? NULL : __real_realloc(p, size);
}
}
#else
#define OOM_HOOK 0
#endif

/* Out of memory in the operation caches. Without the hook (see CMakeLists.txt)
 * no allocation fails and only the good case is checked. */
static void test_operator_out_of_memory(void) {
    printf("\n== operator caches: out of memory ==\n");
    evdd_init(50);
    evdd_value_type td = register_dbl_type();
    evdd_set_normalization(td, EVDD_NORMALIZE_MAX_MAGNITUDE);
    EVDD f = evdd_addref(two_var_sum_operand(td, 0, 1.0, 2.0));
    EVDD sum = evdd_addref(evdd_apply(f, f, evdd_value_add));
    int ok = 1;

    for (int k = 0; k < 2; k++) {
        evdd_operator_done();
        reset_errors();
        g_fail_alloc = k;
        int err = evdd_operator_init(50);
        g_fail_alloc = -1;
        ok &= !OOM_HOOK || (err < 0 && g_last_error == BDD_MEMORY);
        ok &= evdd_operator_init(50) == 0;
    }
    EXPECT(ok, "operator init: BDD_MEMORY for either cache, and a retry works");

    ok = 1;
    for (int k = 0; k < 2; k++) {
        reset_errors();
        g_fail_alloc = k;
        int err = evdd_operator_resize(500);
        g_fail_alloc = -1;
        ok &= !OOM_HOOK || (err < 0 && g_last_error == BDD_MEMORY);
        reset_errors();
        EVDD again = evdd_apply(f, f, evdd_value_add);
        ok &= g_error_count == 0 && again.node == sum.node && again.w == sum.w;
    }
    EXPECT(ok, "operator resize: after BDD_MEMORY evdd_apply still works");
    evdd_done();
    teardown_values();
}

/* ------------------------------------------------------------------------=
 * Operations against a dense reference
 * ---------------------------------------------------------------------= */

#define OPS_N 6
#define OPS_SIZE (1 << OPS_N)

static unsigned g_rng = 1;
static unsigned rng(void) {
    g_rng = g_rng * 1103515245u + 12345u;
    return (g_rng >> 16) & 0x7fff;
}

/** Value at assignment @p x; level 0 is the most significant bit. */
static double eval_dbl(EVDD e, int x) {
    double v = get_dbl(e.w);
    int n = e.node;
    while (!EVDDISCONST(n)) {
        int bit = (x >> (OPS_N - 1 - (int)EVDDLEVEL(n))) & 1;
        v *= get_dbl(bit ? EVDDWHIGH(n) : EVDDWLOW(n));
        n = bit ? EVDDHIGH(n) : EVDDLOW(n);
    }
    return v;
}

static int same_dense(EVDD e, const double *d) {
    for (int x = 0; x < OPS_SIZE; x++)
        if (!nearly(eval_dbl(e, x), d[x]))
            return 0;
    return 1;
}

static EVDD from_dense(evdd_value_type td, const double *d, int level, int x) {
    if (level == OPS_N)
        return d[x] == 0.0 ? evdd_false() : evdd_const(intern_dbl(td, d[x]));
    EVDD low = evdd_addref(from_dense(td, d, level + 1, x));
    EVDD high = evdd_addref(
        from_dense(td, d, level + 1, x | (1 << (OPS_N - 1 - level))));
    EVDD res = evdd_makenode((unsigned)level, low, high);
    evdd_delref(low);
    evdd_delref(high);
    return res;
}

/** Many zeros and repeats, so that levels are skipped. */
static void random_dense(double *d) {
    static const double pool[] = {0, 0, 0, 1, 1, 2, -1, 0.5, 4, -2};
    unsigned ignore = rng() % OPS_SIZE;
    for (int x = 0; x < OPS_SIZE; x++)
        d[x] = pool[rng() % 10];
    for (int x = 0; x < OPS_SIZE; x++)
        d[x] = d[x & ~(int)ignore];
}

static evdd_value_type ops_setup(int nodes) {
    evdd_init(nodes);
    evdd_value_type td = register_dbl_type();
    evdd_set_normalization(td, EVDD_NORMALIZE_MAX_MAGNITUDE);
    reset_errors();
    return td;
}

static void ops_teardown(void) {
    evdd_done();
    teardown_values();
}

static void test_ops_mul_add(void) {
    printf("\n== evdd_mul / evdd_add / evdd_scalar_mul ==\n");
    evdd_value_type td = ops_setup(50); /* small: collections happen inside */
    double da[OPS_SIZE], db[OPS_SIZE], dc[OPS_SIZE];
    int mul_ok = 1, add_ok = 1, scale_ok = 1, sub_ok = 1;

    for (int round = 0; round < 60; round++) {
        random_dense(da);
        random_dense(db);
        EVDD a = evdd_addref(from_dense(td, da, 0, 0));
        EVDD b = evdd_addref(from_dense(td, db, 0, 0));
        for (int x = 0; x < OPS_SIZE; x++) dc[x] = da[x] * db[x];
        mul_ok &= same_dense(evdd_mul(a, b), dc);
        for (int x = 0; x < OPS_SIZE; x++) dc[x] = da[x] + db[x];
        add_ok &= same_dense(evdd_add(a, b), dc);
        for (int x = 0; x < OPS_SIZE; x++) dc[x] = -3.0 * da[x];
        scale_ok &= same_dense(evdd_scalar_mul(a, intern_dbl(td, -3.0)), dc);
        sub_ok &= EVDDISFALSE(
            evdd_add(a, evdd_scalar_mul(a, intern_dbl(td, -1.0))));
        evdd_delref(a);
        evdd_delref(b);
        if (round % 10 == 9)
            evdd_value_gbc();
    }
    EXPECT(mul_ok, "mul: matches the dense product");
    EXPECT(add_ok, "add: matches the dense sum");
    EXPECT(scale_ok, "scalar_mul: matches the dense scaling");
    EXPECT(sub_ok, "add: a + (-1)a is FALSE");
    EXPECT(g_error_count == 0, "mul/add: no errors reported");

    EVDD a = evdd_addref(from_dense(td, da, 0, 0));
    EVDD b = evdd_addref(from_dense(td, db, 0, 0));
    EVDD c = unit_const_dbl(td), z = evdd_false();
    EXPECT(EVDDISFALSE(evdd_mul(a, z)) && EVDDISFALSE(evdd_mul(z, a)),
           "mul: zero operand gives FALSE");
    EVDD r = evdd_mul(c, a);
    EXPECT(r.node == a.node && r.w == a.w, "mul: one is the identity");
    r = evdd_add(z, a);
    EXPECT(r.node == a.node && r.w == a.w, "add: zero is the identity");
    EXPECT(EVDDISFALSE(evdd_scalar_mul(a, EVDD_VALUE_ZERO)),
           "scalar_mul: zero gives FALSE");
    evdd_delref(a);
    evdd_delref(b);
    ops_teardown();

    /* Scaled operands reuse the cached walk (power-of-two scales: exact). */
    td = ops_setup(5000);
    a = from_dense(td, da, 0, 0);
    b = from_dense(td, db, 0, 0);
    EVDD p = evdd_mul(a, b), s = evdd_add(a, b);
    int before = evddproduced;
    evdd_value_id two = intern_dbl(td, 2.0);
    EVDD p2 = evdd_mul(evdd_scalar_mul(b, two), evdd_scalar_mul(a, two));
    EVDD s2 = evdd_add(evdd_scalar_mul(b, two), evdd_scalar_mul(a, two));
    EXPECT(p2.node == p.node && nearly(get_dbl(p2.w), 4 * get_dbl(p.w)),
           "mul: scaled operands give the same node, scaled weight");
    EXPECT(s2.node == s.node && nearly(get_dbl(s2.w), 2 * get_dbl(s.w)),
           "add: scaled operands give the same node, scaled weight");
    EXPECT(evddproduced == before, "mul/add: scaled operands build no nodes");
    ops_teardown();

    evdd_init(64);
    evdd_value_type ti = register_int_type();
    evdd_set_normalization(ti, EVDD_NORMALIZE_FIRST_NONZERO);
    EVDD x = evdd_makenode(0, evdd_const(intern_int(ti, 2)), evdd_false());
    EVDD y = evdd_makenode(0, evdd_false(), evdd_const(intern_int(ti, 1)));
    y = evdd_scalar_mul(y, intern_int(ti, 4));
    x = evdd_scalar_mul(x, intern_int(ti, 1));
    EVDD i6 = evdd_add(x, y); /* (2, 4): 4/2 is exact */
    EXPECT(get_int(evdd_value_mul(i6.w, EVDDWHIGH(i6.node))) == 4 &&
               get_int(evdd_value_mul(i6.w, EVDDWLOW(i6.node))) == 2,
           "add: integer weights with an exact ratio");
    /* Weights 2 and 3: 3/2 truncates to 1, so the ratio must not be used. */
    EVDD u = evdd_makenode(1, evdd_const(intern_int(ti, 2)), evdd_false());
    EVDD v = evdd_makenode(1, evdd_const(intern_int(ti, 3)),
                           evdd_const(intern_int(ti, 15)));
    EVDD uv = evdd_add(u, v); /* (2,0) + (3,15) = (5,15) */
    EXPECT(get_int(evdd_value_mul(uv.w, EVDDWLOW(uv.node))) == 5 &&
               get_int(evdd_value_mul(uv.w, EVDDWHIGH(uv.node))) == 15,
           "add: integer weights with a truncating ratio");
    v = evdd_makenode(1, evdd_const(intern_int(ti, 3)),
                      evdd_const(intern_int(ti, 30)));
    uv = evdd_add(evdd_scalar_mul(u, intern_int(ti, 6)), v); /* 3/12 is 0 */
    EXPECT(get_int(evdd_value_mul(uv.w, EVDDWLOW(uv.node))) == 15 &&
               get_int(evdd_value_mul(uv.w, EVDDWHIGH(uv.node))) == 30,
           "add: integer weights with a ratio of zero");
    ops_teardown();
}

/** Real 2x2 matrices; param selects one. */
static const double g_mat[3][4] = {{0, 1, 1, 0}, {1, 1, 1, -1}, {1, 0, 0, -1}};
static evdd_value_type g_mat_type;
static int g_mat_gbc = 0;
static int g_mat_calls = 0;

static EVDD mat_scale(EVDD e, double c) {
    return c == 0 ? evdd_false()
                  : evdd_scalar_mul(e, intern_dbl(g_mat_type, c));
}

static EVDD mat_op(unsigned level, EVDD low, EVDD high, size_t param) {
    const double *m = g_mat[param];
    ++g_mat_calls;
    if (g_mat_gbc)
        evdd_value_gbc();
    EVDD l = evdd_add(mat_scale(low, m[0]), mat_scale(high, m[1]));
    EVDD_PUSHREF(l.node);
    EVDD h = evdd_add(mat_scale(low, m[2]), mat_scale(high, m[3]));
    EVDD_PUSHREF(h.node);
    EVDD res = evdd_makenode(level, l, h);
    EVDD_POPREF(2);
    return res;
}

static void mat_dense(double *d, unsigned target, unsigned cmask,
                      const double *m) {
    int t = 1 << (OPS_N - 1 - target);
    for (int x = 0; x < OPS_SIZE; x++) {
        int on = !(x & t);
        for (int l = 0; l < OPS_N; l++)
            if ((cmask >> l & 1) && !(x >> (OPS_N - 1 - l) & 1))
                on = 0;
        if (on) {
            double a = d[x], b = d[x | t];
            d[x] = m[0] * a + m[1] * b;
            d[x | t] = m[2] * a + m[3] * b;
        }
    }
}

static void test_ops_operation(void) {
    printf("\n== evdd_operation ==\n");
    evdd_value_type td = ops_setup(50);
    g_mat_type = td;
    double d[OPS_SIZE];
    int ok = 1;

    /* Every target with every control set, controls listed deepest first. */
    for (unsigned target = 0; target < OPS_N; target++) {
        for (unsigned cmask = 0; cmask < OPS_SIZE; cmask++) {
            if (cmask >> target & 1)
                continue;
            unsigned controls[OPS_N];
            int nc = 0;
            for (int l = OPS_N - 1; l >= 0; l--)
                if (cmask >> l & 1)
                    controls[nc++] = (unsigned)l;
            size_t gate = rng() % 3;
            random_dense(d);
            EVDD f = evdd_addref(from_dense(td, d, 0, 0));
            EVDD r = evdd_operation(f, target, controls, nc, mat_op, gate);
            mat_dense(d, target, cmask, g_mat[gate]);
            ok &= same_dense(r, d);
            evdd_delref(f);
        }
        evdd_value_gbc();
    }
    EXPECT(ok, "operation: all targets and control sets match dense");

    /* A gate sequence on one state, collecting between gates. */
    for (int x = 0; x < OPS_SIZE; x++) d[x] = x == 0;
    EVDD s = evdd_addref(from_dense(td, d, 0, 0));
    for (int k = 0; k < 200; k++) {
        unsigned t = rng() % OPS_N, c = rng() % OPS_N;
        size_t gate = rng() % 3;
        int nc = c != t && (rng() & 1);
        if (gate == 1) { /* keep amplitudes in range */
            for (int x = 0; x < OPS_SIZE; x++) d[x] *= 0.5;
            EVDD half = evdd_addref(evdd_scalar_mul(s, intern_dbl(td, 0.5)));
            evdd_delref(s);
            s = half;
        }
        EVDD r = evdd_addref(evdd_operation(s, t, &c, nc, mat_op, gate));
        evdd_delref(s);
        s = r;
        mat_dense(d, t, nc ? 1u << c : 0, g_mat[gate]);
        if (k % 7 == 0)
            evdd_value_gbc();
    }
    EXPECT(same_dense(s, d), "operation: gate sequence matches dense");
    EXPECT(g_error_count == 0, "operation: no errors reported");
    evdd_delref(s);
    ops_teardown();

    td = ops_setup(5000);
    g_mat_type = td;
    random_dense(d);
    EVDD f = from_dense(td, d, 0, 0);
    EVDD r1 = evdd_operation(f, 3, NULL, 0, mat_op, 0);
    g_mat_calls = 0;
    EVDD r2 = evdd_operation(evdd_scalar_mul(f, intern_dbl(td, 2.0)), 3, NULL,
                             0, mat_op, 0);
    EXPECT(g_mat_calls == 0 && r2.node == r1.node,
           "operation: a scaled operand is answered from the cache");
    evdd_operation(f, 3, NULL, 0, mat_op, 2);
    EXPECT(g_mat_calls > 0, "operation: param is part of the cache key");
    EVDD x2 = evdd_operation(r1, 3, NULL, 0, mat_op, 0);
    EXPECT(x2.node == f.node && nearly(get_dbl(x2.w), get_dbl(f.w)),
           "operation: X twice is the same node");
    EXPECT(EVDDISFALSE(evdd_operation(evdd_false(), 0, NULL, 0, mat_op, 0)),
           "operation: FALSE stays FALSE");

    unsigned same = 3, twice[2] = {1, 1};
    reset_errors();
    evdd_operation(f, 3, &same, 1, mat_op, 0);
    EXPECT(g_last_error == BDD_VARSET, "operation: target as control rejected");
    reset_errors();
    evdd_operation(f, 3, twice, 2, mat_op, 0);
    EXPECT(g_last_error == BDD_VARSET, "operation: repeated control rejected");
    reset_errors();
    evdd_operation(f, EVDD_MAXLEVEL, NULL, 0, mat_op, 0);
    EXPECT(g_last_error == BDD_VAR, "operation: level out of range rejected");
    reset_errors();
    evdd_operation(f, 3, NULL, 0, NULL, 0);
    EXPECT(g_last_error == BDD_OP, "operation: NULL callback rejected");
    reset_errors();
    g_mat_gbc = 1;
    evdd_operation(evdd_const(intern_dbl(td, 7.0)), 5, NULL, 0, mat_op, 1);
    g_mat_gbc = 0;
    EXPECT(g_last_error == BDD_OP,
           "operation: evdd_value_gbc from the callback is refused");
    EXPECT(evddrefstacktop == 0, "operation: reference stack is balanced");
    ops_teardown();
}

static int g_guard_calls = 0;

/** param 0: product, param 1: a where b is nonzero, else 0. */
static int guard_mul(EVDD a, EVDD b, size_t param, EVDD *res) {
    ++g_guard_calls;
    if (EVDDISFALSE(a) || EVDDISFALSE(b)) {
        *res = evdd_false();
        return 1;
    }
    if (EVDDISCONST(b.node)) {
        *res = param ? a : evdd_scalar_mul(a, b.w);
        return 1;
    }
    return 0;
}

static int guard_never(EVDD, EVDD, size_t, EVDD *) { return 0; }
static int unary_never(EVDD, size_t, EVDD *) { return 0; }

/** Keep f where level param is 1 (f times that variable). */
static int guard_project(EVDD f, size_t param, EVDD *res) {
    if (EVDDISFALSE(f)) {
        *res = f;
        return 1;
    }
    if (EVDDLEVEL(f.node) < param)
        return 0;
    EVDD high = f;
    if (EVDDLEVEL(f.node) == param) {
        high.node = EVDDHIGH(f.node);
        high.w = evdd_value_mul(f.w, EVDDWHIGH(f.node));
    }
    *res = evdd_makenode((unsigned)param, evdd_false(), high);
    return 1;
}

static void test_ops_guarded(void) {
    printf("\n== evdd_apply_guarded ==\n");
    evdd_value_type td = ops_setup(50);
    double da[OPS_SIZE], db[OPS_SIZE], dc[OPS_SIZE];
    int mul_ok = 1, mask_ok = 1, project_ok = 1;

    for (int round = 0; round < 60; round++) {
        random_dense(da);
        random_dense(db);
        EVDD a = evdd_addref(from_dense(td, da, 0, 0));
        EVDD b = evdd_addref(from_dense(td, db, 0, 0));
        for (int x = 0; x < OPS_SIZE; x++) dc[x] = da[x] * db[x];
        mul_ok &= same_dense(evdd_apply_guarded(a, b, guard_mul, 0), dc);
        for (int x = 0; x < OPS_SIZE; x++) dc[x] = db[x] != 0 ? da[x] : 0;
        mask_ok &= same_dense(evdd_apply_guarded(a, b, guard_mul, 1), dc);
        int l = round % OPS_N;
        for (int x = 0; x < OPS_SIZE; x++)
            dc[x] = (x >> (OPS_N - 1 - l) & 1) ? da[x] : 0;
        project_ok &= same_dense(
            evdd_apply_unary_guarded(a, guard_project, (size_t)l), dc);
        evdd_delref(a);
        evdd_delref(b);
    }
    EXPECT(mul_ok, "guarded: product matches dense");
    EXPECT(mask_ok, "guarded: param selects another function");
    EXPECT(project_ok, "unary guarded: projection matches dense");
    EXPECT(g_error_count == 0, "guarded: no errors reported");

    EVDD a = from_dense(td, da, 0, 0);
    g_guard_calls = 0;
    evdd_apply_guarded(a, unit_const_dbl(td), guard_mul, 0);
    EXPECT(g_guard_calls == 1, "guarded: a decided root is not descended");
    reset_errors();
    EVDD one = unit_const_dbl(td);
    EXPECT(EVDDISFALSE(evdd_apply_guarded(one, one, guard_never, 0)) &&
               g_last_error == BDD_OP,
           "guarded: undecided constants are an error");
    reset_errors();
    EXPECT(EVDDISFALSE(evdd_apply_unary_guarded(one, unary_never, 0)) &&
               g_last_error == BDD_OP,
           "unary guarded: an undecided constant is an error");
    ops_teardown();
}

static void test_ops_cube_norm(void) {
    printf("\n== evdd_cube / evdd_norm2 ==\n");
    evdd_value_type td = ops_setup(50);
    double d[OPS_SIZE];
    unsigned levels[OPS_N] = {0, 1, 2, 3, 4, 5};
    int ok = 1;

    for (int v = 0; v < OPS_SIZE; v++) {
        int bits[OPS_N];
        for (int l = 0; l < OPS_N; l++) bits[l] = v >> (OPS_N - 1 - l) & 1;
        for (int x = 0; x < OPS_SIZE; x++) d[x] = x == v ? 3.0 : 0.0;
        ok &= same_dense(evdd_cube(OPS_N, levels, bits, intern_dbl(td, 3.0)), d);
    }
    EXPECT(ok, "cube: every basis state");
    unsigned some[2] = {1, 4};
    int some_bits[2] = {1, 0};
    EVDD c = evdd_cube(2, some, some_bits, one_dbl(td));
    for (int x = 0; x < OPS_SIZE; x++) d[x] = (x >> 4 & 1) && !(x >> 1 & 1);
    EXPECT(same_dense(c, d), "cube: unlisted levels are free");
    EXPECT(nearly(get_dbl(evdd_norm2(c, OPS_N)), 16.0),
           "norm2: counts skipped levels");
    c = evdd_cube(0, NULL, NULL, one_dbl(td));
    EXPECT(EVDDISCONST(c.node) && c.w == one_dbl(td), "cube: no levels give a constant");
    unsigned bad[2] = {4, 1};
    reset_errors();
    evdd_cube(2, bad, some_bits, one_dbl(td));
    EXPECT(g_last_error == BDD_VARSET, "cube: unsorted levels rejected");

    ok = 1;
    reset_errors();
    for (int round = 0; round < 60; round++) {
        double sum = 0;
        random_dense(d);
        for (int x = 0; x < OPS_SIZE; x++) sum += d[x] * d[x];
        ok &= nearly(get_dbl(evdd_norm2(from_dense(td, d, 0, 0), OPS_N)), sum);
    }
    EXPECT(ok, "norm2: matches the dense sum of squares");
    EXPECT(nearly(get_dbl(evdd_norm2(evdd_const(intern_dbl(td, 3.0)), 4)), 144),
           "norm2: constant over four levels");
    EXPECT(evdd_norm2(evdd_false(), OPS_N) == EVDD_VALUE_ZERO,
           "norm2: FALSE has norm zero");
    EXPECT(g_error_count == 0, "norm2: no errors reported");
    c = evdd_cube(2, some, some_bits, one_dbl(td));
    evdd_norm2(c, 4);
    EXPECT(g_last_error == BDD_VAR, "norm2: diagram deeper than nlevels");
    ops_teardown();
}

/* As test_evdd_apply_error_not_cached, for every other cached operation. */
static void test_ops_error_not_cached(void) {
    printf("\n== operations: failed results are not cached ==\n");
    static const struct {
        const char *name;
        EVDD (*run)(EVDD, EVDD);
    } ops[] = {
        {"mul", evdd_mul},
        {"add", evdd_add},
        {"operation", [](EVDD a, EVDD) { return evdd_operation(a, 0, NULL, 0, mat_op, 0); }},
        {"guarded", [](EVDD a, EVDD b) { return evdd_apply_guarded(a, b, guard_mul, 0); }},
        {"unary guarded", [](EVDD a, EVDD) { return evdd_apply_unary_guarded(a, guard_project, 1); }},
    };
    for (const auto &op : ops) {
        evdd_value_type td = ops_setup(7);
        g_mat_type = td;
        evddmaxnodesize = evddnodesize; /* there is no setter */
        EVDD one = unit_const_dbl(td);
        EVDD a = evdd_addref(evdd_makenode(0, one, evdd_const(intern_dbl(td, 2.0))));
        EVDD b = evdd_addref(evdd_makenode(1, one, evdd_const(intern_dbl(td, 4.0))));
        EVDD fill[16];
        int n = 0;
        while (evddfreenum > 0 && n < 16) {
            fill[n] = evdd_addref(evdd_makenode(2 + n, one, evdd_const(intern_dbl(td, 8.0))));
            n++;
        }
        op.run(a, b);
        int failed = evddfreenum == 0 && g_last_error == BDD_NODENUM && evddrefstacktop == 0;
        for (int i = 0; i < n; i++)
            evdd_delref(fill[i]);
        reset_errors();
        EVDD r = evdd_addref(op.run(a, b));
        evdd_gbc(); /* empties the caches */
        EVDD fresh = op.run(a, b);
        char msg[96];
        snprintf(msg, sizeof msg, "%s: the retry after BDD_NODENUM is right", op.name);
        EXPECT(failed && g_error_count == 0 && !EVDDISFALSE(r) && r.node == fresh.node &&
                   r.w == fresh.w, msg);
        ops_teardown();
    }

    /* norm2 builds no nodes; it fails in the algebra. */
    evdd_init(16);
    evdd_value_type td = register_dbl_type();
    evdd_register_add_function(td, NULL);
    evdd_set_normalization(td, EVDD_NORMALIZE_MAX_MAGNITUDE);
    EVDD f = evdd_makenode(0, unit_const_dbl(td), evdd_const(intern_dbl(td, 2.0)));
    reset_errors();
    evdd_norm2(f, 1);
    int first = g_error_count;
    evdd_norm2(f, 1);
    EXPECT(first > 0 && g_error_count == 2 * first && g_last_error == BDD_OP,
           "norm2: a missing add is reported again on a retry");
    ops_teardown();
}

/* Every operation against the dense result. */
static int ops_match_dense(evdd_value_type td) {
    double da[OPS_SIZE], db[OPS_SIZE], d[OPS_SIZE];
    random_dense(da);
    random_dense(db);
    EVDD a = evdd_addref(from_dense(td, da, 0, 0));
    EVDD b = evdd_addref(from_dense(td, db, 0, 0));
    int ok = 1;

    for (int x = 0; x < OPS_SIZE; x++) d[x] = da[x] * db[x];
    ok &= same_dense(evdd_mul(a, b), d);
    ok &= same_dense(evdd_apply(a, b, evdd_value_mul), d);
    ok &= same_dense(evdd_apply_guarded(a, b, guard_mul, 0), d);
    for (int x = 0; x < OPS_SIZE; x++) d[x] = da[x] + db[x];
    ok &= same_dense(evdd_add(a, b), d);
    ok &= same_dense(evdd_apply(a, b, evdd_value_add), d);
    for (int x = 0; x < OPS_SIZE; x++) d[x] = x & 1 ? da[x] : 0;
    ok &= same_dense(evdd_apply_unary_guarded(a, guard_project, OPS_N - 1), d);
    const unsigned controls[] = {4, 1, 3};
    memcpy(d, da, sizeof d);
    mat_dense(d, 2, 1u << 4 | 1u << 1 | 1u << 3, g_mat[1]);
    ok &= same_dense(evdd_operation(a, 2, controls, 3, mat_op, 1), d);
    double sum = 0;
    for (int x = 0; x < OPS_SIZE; x++) sum += da[x] * da[x];
    ok &= nearly(sum ? get_dbl(evdd_norm2(a, OPS_N)) : 0, sum);
    evdd_delref(a);
    evdd_delref(b);
    return ok;
}

/* The reference stack may have to grow at any push. */
static void test_ops_refstack_growth(void) {
    printf("\n== operations: the reference stack grows during a walk ==\n");
    int ok = 1;
    for (int room = 0; room < 40; room++) {
        evdd_value_type td = ops_setup(50);
        g_mat_type = td;
        double d[OPS_SIZE];
        random_dense(d);
        EVDD a = evdd_addref(from_dense(td, d, 0, 0));
        random_dense(d);
        EVDD b = evdd_addref(from_dense(td, d, 0, 0));
        const unsigned controls[] = {1, 4};
        EVDD want[6], got[6];
        for (int pass = 0; pass < 2; pass++) {
            EVDD *r = pass ? got : want;
            for (int k = 0; k < 6; k++) {
                int held = 0;
                evdd_operator_reset();
                while (pass && evddrefstacktop < evddrefstacksize - room) {
                    EVDD_PUSHREF(EVDD_TRUE_NODE);
                    held++;
                }
                int top = evddrefstacktop;
                r[k] = k == 0   ? evdd_mul(a, b)
                       : k == 1 ? evdd_add(a, b)
                       : k == 2 ? evdd_apply(a, b, evdd_value_add)
                       : k == 3 ? evdd_apply_guarded(a, b, guard_mul, 0)
                       : k == 4 ? evdd_apply_unary_guarded(a, guard_project, 5)
                                : evdd_operation(a, 2, controls, 2, mat_op, 1);
                evdd_addref(r[k]);
                ok &= evddrefstacktop == top;
                EVDD_POPREF(held);
            }
        }
        for (int k = 0; k < 6; k++)
            ok &= got[k].node == want[k].node && got[k].w == want[k].w;
        ok &= g_error_count == 0;
        ops_teardown();
    }
    EXPECT(ok, "operations: same results wherever the stack grows");
}

/* With two or three slots, unrelated keys keep meeting in one entry. */
static void test_ops_tiny_cache(void) {
    printf("\n== operations: tiny caches ==\n");
    evdd_value_type td = ops_setup(200);
    g_mat_type = td;
    EXPECT(evdd_operator_resize(2) == 0, "tiny caches: resize");
    int ok = 1;
    for (int round = 0; round < 40; round++)
        ok &= ops_match_dense(td);
    EXPECT(ok && g_error_count == 0, "tiny caches: every operation matches dense");

    /* The same key but for the callback, in a single slot's reach. */
    EVDD c = evdd_const(intern_dbl(td, 3.0)), e = evdd_const(intern_dbl(td, 5.0));
    ok = 1;
    for (int k = 0; k < 8; k++) {
        ok &= nearly(get_dbl(evdd_apply(c, e, evdd_value_add).w), 8.0);
        ok &= nearly(get_dbl(evdd_apply(c, e, evdd_value_mul).w), 15.0);
        ok &= nearly(get_dbl(evdd_apply(c, e, evdd_value_sub).w), -2.0);
        ok &= nearly(get_dbl(evdd_apply(c, e, evdd_value_div).w), 0.6);
        ok &= nearly(get_dbl(evdd_apply(c, e, counted_add).w), 8.0);
    }
    EXPECT(ok, "tiny caches: the callback is part of the key");

    /* The unary guarded apply answers a repeat from the cache. */
    EVDD f = evdd_cube(3, (const unsigned[]){0, 1, 2}, (const int[]){1, 1, 1}, one_dbl(td));
    EXPECT(evdd_operator_resize(1000) == 0, "larger caches: resize");
    EVDD r1 = evdd_apply_unary_guarded(f, guard_project, 2);
    int before = evddproduced;
    EVDD r2 = evdd_apply_unary_guarded(f, guard_project, 2);
    EXPECT(r1.node == r2.node && r1.w == r2.w && evddproduced == before,
           "unary guarded: a repeat gives the same result");
    ops_teardown();
}

/* Random operands under every built-in strategy: skipped levels, zeros and
 * cancellation meet each way of placing weights. */
static void test_ops_all_strategies(void) {
    printf("\n== operations: every normalization strategy ==\n");
    static const struct {
        evddNormalizeStrategy s;
        const char *name;
    } strategies[] = {{EVDD_NORMALIZE_FIRST_NONZERO, "first nonzero"},
                      {EVDD_NORMALIZE_LOW, "low"},
                      {EVDD_NORMALIZE_MAX_MAGNITUDE, "max magnitude"},
                      {EVDD_NORMALIZE_L2, "L2"}};
    for (const auto &st : strategies) {
        evdd_init(50);
        evdd_value_type td = register_dbl_type();
        evdd_set_normalization(td, st.s);
        reset_errors();
        g_mat_type = td;
        int ok = 1;
        for (int round = 0; round < 100; round++) {
            ok &= ops_match_dense(td);
            if (round % 10 == 9)
                evdd_value_gbc();
        }
        char msg[96];
        snprintf(msg, sizeof msg, "strategy %s: every operation matches dense", st.name);
        EXPECT(ok && g_error_count == 0 && evddrefstacktop == 0, msg);
        ops_teardown();
    }
}

static void *dbl_add10(void *a, void *b) { return box_dbl(10 * (dbl_val(a) + dbl_val(b))); }
static void *dbl_abs_sq10(void *a) { return box_dbl(10 * dbl_val(a) * dbl_val(a)); }

/** Constant result: the sum of the cofactors. */
static EVDD sum_op(unsigned, EVDD low, EVDD high, size_t) { return evdd_add(low, high); }

/* Until the strategy freezes, algebra callbacks may change; results computed
 * with the old ones must go. */
static void test_ops_algebra_change(void) {
    printf("\n== operations: algebra callbacks replaced before the freeze ==\n");
    evdd_init(50);
    evdd_value_type td = register_dbl_type();
    EVDD c = evdd_const(intern_dbl(td, 3.0));
    /* A raw node does not freeze the strategy. */
    EVDD n = evdd_addref(evdd_makenode_raw(0, c, evdd_const(intern_dbl(td, 1.0))));
    reset_errors();
    int before = nearly(get_dbl(evdd_operation(c, 0, NULL, 0, sum_op, 0).w), 6.0) &&
                 nearly(get_dbl(evdd_norm2(n, 1)), 10.0);
    evdd_register_add_function(td, dbl_add10);
    int add = nearly(get_dbl(evdd_operation(c, 0, NULL, 0, sum_op, 0).w), 60.0) &&
              nearly(get_dbl(evdd_norm2(n, 1)), 100.0);
    evdd_register_abs_sq_function(td, dbl_abs_sq10);
    int abs_sq = nearly(get_dbl(evdd_value_abs_sq(c.w)), 90.0) &&
                 nearly(get_dbl(evdd_norm2(n, 1)), 10000.0);
    EXPECT(before && g_error_count == 0, "algebra change: results with the first callbacks");
    EXPECT(add, "algebra change: a new add is used at once");
    EXPECT(abs_sq, "algebra change: a new abs_sq is used at once");
    ops_teardown();
}

/* Out of memory at each allocation evdd_operation makes. */
static void test_ops_out_of_memory(void) {
    printf("\n== operations: out of memory ==\n");
    evdd_value_type td = ops_setup(50);
    g_mat_type = td;
    EVDD f = evdd_addref(evdd_makenode(1, unit_const_dbl(td), evdd_const(intern_dbl(td, 2.0))));
    const unsigned controls[] = {0, 2};
    int ok = 1;

    /* The control lists: two arrays, then the table of level lists. */
    for (int k = 0; k < 4; k++) {
        evdd_operator_done(); /* drops the table */
        evdd_operator_init(50);
        reset_errors();
        g_fail_alloc = k;
        EVDD r = evdd_operation(f, 1, controls, 2, mat_op, 0);
        int fired = g_fail_alloc < 0;
        g_fail_alloc = -1;
        ok &= !OOM_HOOK || (fired && EVDDISFALSE(r) && g_error_count == 1 &&
                            g_last_error == BDD_MEMORY && evddrefstacktop == 0);
        reset_errors();
        r = evdd_operation(f, 1, controls, 2, mat_op, 0);
        ok &= !EVDDISFALSE(r) && g_error_count == 0;
    }
    EXPECT(ok, "operation: BDD_MEMORY, and a retry works");
    evdd_delref(f);
    ops_teardown();
}

/** Run every operation on operands @p a, @p b; 1 if each reports @p err. */
static int ops_all_report(EVDD a, EVDD b, int err) {
    const unsigned level = 0;
    const int bit = 1;
    int ok = 1;
#define REPORTS(call)                                                          \
    do {                                                                       \
        reset_errors();                                                        \
        ok &= (call) && g_error_count == 1 && g_last_error == err;             \
    } while (0)
    REPORTS(is_false(evdd_apply(a, b, evdd_value_mul)));
    REPORTS(is_false(evdd_mul(a, b)));
    REPORTS(is_false(evdd_add(a, b)));
    REPORTS(is_false(evdd_apply_guarded(a, b, guard_mul, 0)));
    EVDD f = a.node == EVDD_TRUE_NODE ? b : a;
    REPORTS(is_false(evdd_scalar_mul(f, f.w)));
    REPORTS(is_false(evdd_operation(f, 0, NULL, 0, mat_op, 0)));
    REPORTS(is_false(evdd_apply_unary_guarded(f, guard_project, 0)));
    REPORTS(evdd_norm2(f, 1) == EVDD_VALUE_ZERO);
    if (err == BDD_RUNNING)
        REPORTS(is_false(evdd_cube(1, &level, &bit, f.w)));
#undef REPORTS
    return ok;
}

static void test_ops_bad_arguments(void) {
    printf("\n== operations: invalid arguments ==\n");
    evdd_value_type td = ops_setup(16);
    g_mat_type = td;
    EVDD one = unit_const_dbl(td);
    EVDD f = evdd_addref(evdd_makenode(0, one, evdd_const(intern_dbl(td, 2.0))));
    EVDD freed = evdd_makenode(1, one, evdd_const(intern_dbl(td, 3.0)));
    evdd_gbc();
    const EVDD bad[] = {{-1, one.w}, {evddnodesize, one.w}, freed};
    const char *names[] = {"negative", "past the table", "freed"};
    for (int k = 0; k < 3; k++) {
        char msg[96];
        snprintf(msg, sizeof msg, "operations: a node that is %s is BDD_ILLBDD", names[k]);
        EXPECT(ops_all_report(bad[k], one, BDD_ILLBDD) && ops_all_report(one, bad[k], BDD_ILLBDD),
               msg);
    }

    evdd_operator_done();
    EXPECT(ops_all_report(f, one, BDD_RUNNING), "operations: BDD_RUNNING without the caches");
    evdd_operator_init(16);

    reset_errors();
    evdd_apply_guarded(f, f, NULL, 0);
    evdd_apply_unary_guarded(f, NULL, 0);
    EXPECT(g_error_count == 2 && g_last_error == BDD_OP, "guarded: NULL callback rejected");

    const unsigned huge[] = {EVDD_MAXLEVEL, EVDD_MAXLEVEL};
    reset_errors();
    evdd_operation(f, 0, huge, 2, mat_op, 0);
    EXPECT(g_error_count == 1 && g_last_error == BDD_VAR,
           "operation: control out of range rejected");
    reset_errors();
    evdd_operation(f, 0, huge, -1, mat_op, 0);
    evdd_operation(f, 0, NULL, 1, mat_op, 0);
    EXPECT(g_error_count == 2 && g_last_error == BDD_VARSET,
           "operation: bad control list rejected");

    const unsigned level = 0;
    const int bit = 1;
    reset_errors();
    evdd_cube(-1, &level, &bit, one.w);
    evdd_cube(1, NULL, &bit, one.w);
    evdd_cube(1, &level, NULL, one.w);
    EXPECT(g_error_count == 3 && g_last_error == BDD_VARSET, "cube: bad lists rejected");
    reset_errors();
    evdd_cube(1, huge, &bit, one.w);
    EXPECT(g_error_count == 1 && g_last_error == BDD_VAR, "cube: level out of range rejected");

    reset_errors();
    evdd_norm2(one, -1);
    EXPECT(g_error_count == 1 && g_last_error == BDD_VAR, "norm2: negative nlevels rejected");
    evdd_value_type plain = evdd_new_value_type();
    evdd_register_free_function(plain, int_free_internals);
    evdd_value_id v = evdd_value_intern(box_dbl(2.0), plain);
    reset_errors();
    EXPECT(evdd_value_abs_sq(v) == EVDD_VALUE_ZERO && g_error_count == 1 &&
               g_last_error == BDD_OP,
           "abs_sq: a type without the callback is BDD_OP");

    evdd_done();
    EXPECT(ops_all_report(f, one, BDD_RUNNING), "operations: BDD_RUNNING after evdd_done");
    teardown_values();
}

/* ------------------------------------------------------------------------=
 * main
 * ---------------------------------------------------------------------= */

int main(void) {
    printf("MoToBuddy EVDD value test suite\n");
    bdd_error_hook(test_errhandler);

    test_type_registry();
    test_register_callbacks();
    test_types_done_reinit();
    test_intern_uniquing();
    test_intern_index_callback_freeze();
    test_intern_cell_walk();
    test_cell_diagram();
    test_intern_hash_index_scale();
    test_intern_hash_index_grow_boundary();
    test_intern_types_dont_alias();
    test_intern_hash_collision();
    test_intern_long_collision_chain();
    test_intern_clustered_hash();
    test_intern_no_hash_fallback();
    test_intern_contract_check();
    test_intern_two_types_index();
    test_intern_index_survives_value_done();
    test_intern_dedup_freefun();
    test_value_done_resets();
    test_is_zero_is_one();
    test_algebra();
    test_mixed_type_error();
    test_normalize_first_nonzero();
    test_normalize_low();
    test_normalize_max_magnitude();
    test_normalize_l2();
    test_normalize_custom_and_freeze();
    test_normalize_freeze_on_first_use();
    test_normalize_freeze_repeat();
    test_normalize_freeze_second_session();
    test_custom_needs_custom_callback();
    test_set_normalization_missing_callbacks();
    test_two_types_two_norms();
    test_independent_of_bdd_init();
    test_node_table_init();
    test_makenode_raw();
    test_evdd_zero_weight_edge();
    test_evdd_normalize();
    test_evdd_normalize_under_gc();
    test_evdd_refs_gbc();
    test_evdd_normalize_shared_result();
    test_value_gbc();
    test_value_gbc_edges();
    test_evdd_apply();
    test_evdd_ref_negative_node();
    test_makenode_raw_full_table();
    test_evdd_apply_error_not_cached();
    test_algebra_change_drops_cached_applies();
    test_normalize_freezes_algebra();
    test_cache_generation_wrap();
    test_intern_same_pointer();
    test_evdd_gates();
    test_evdd_dot();
    test_value_api_errors();
    test_value_algebra_edges();
    test_operator_lifecycle();
    test_kernel_argument_checks();
    test_node_table_limits();
    test_operator_out_of_memory();
    test_ops_mul_add();
    test_ops_operation();
    test_ops_guarded();
    test_ops_cube_norm();
    test_ops_error_not_cached();
    test_ops_refstack_growth();
    test_ops_tiny_cache();
    test_ops_all_strategies();
    test_ops_algebra_change();
    test_ops_out_of_memory();
    test_ops_bad_arguments();

    printf("\n----------------------------------------\n");
    printf("passed=%d failed=%d\n", g_passed, g_failed);
    if (g_failed == 0) {
        printf("All tests passed.\n");
        return 0;
    }
    printf("SOME TESTS FAILED.\n");
    return 1;
}
