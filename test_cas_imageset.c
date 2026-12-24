/* test_cas_imageset.c : unit tests for the imageset manifest parser */

#include "cas-imageset.h"
#include "cas.h"
#include "test.h"

#include <string.h>

#define H1 "1111111111111111111111111111111111111111111111111111111111111111"
#define H2 "2222222222222222222222222222222222222222222222222222222222222222"
#define H3 "3333333333333333333333333333333333333333333333333333333333333333"
#define H4 "4444444444444444444444444444444444444444444444444444444444444444"

static int
parse_str(const char *text, struct imageset *im)
{
    return imageset_parse(text, strlen(text), im);
}

/****************************************************************
 * Structured parse
 ****************************************************************/

static void
test_parse_v1(void)
{
    static const char text[] =
        "imageset 1\n"
        "name hello\n"
        "version 1.0\n"
        "variant amd64 " H1 "\n"
        "variant arm64 " H2 "\n";
    struct imageset im;

    ASSERT_INT_EQ(parse_str(text, &im), 0);
    ASSERT_INT_EQ(im.version, 1);
    ASSERT_STR_EQ(im.name, "hello");
    ASSERT_STR_EQ(im.ver, "1.0");
    ASSERT_INT_EQ(im.nvariant, 2);
    ASSERT_STR_EQ(imageset_root_for(&im, "amd64"), H1);
    ASSERT_STR_EQ(imageset_root_for(&im, "arm64"), H2);
    ASSERT(imageset_root_for(&im, "riscv64") == NULL);
    /* version 1 names no configs */
    ASSERT(imageset_config_for(&im, "amd64") == NULL);
}

static void
test_parse_v2_config(void)
{
    static const char text[] =
        "imageset 2\n"
        "variant amd64 " H1 "\n"
        "variant arm64 " H2 "\n"
        "config amd64 " H3 "\n";
    struct imageset im;

    ASSERT_INT_EQ(parse_str(text, &im), 0);
    ASSERT_INT_EQ(im.version, 2);
    ASSERT_STR_EQ(imageset_config_for(&im, "amd64"), H3);
    /* a variant without its own config row has none */
    ASSERT(imageset_config_for(&im, "arm64") == NULL);
}

static void
test_parse_unknown_keys_ignored(void)
{
    static const char text[] =
        "imageset 1\n"
        "upstream https://example.invalid/x\n"
        "importer castool\n"
        "future-key whatever\n"
        "variant amd64 " H1 "\n";
    struct imageset im;

    ASSERT_INT_EQ(parse_str(text, &im), 0);
    ASSERT_INT_EQ(im.nvariant, 1);
    ASSERT_STR_EQ(im.upstream, "https://example.invalid/x");
    ASSERT_STR_EQ(im.importer, "castool");
}

static void
test_parse_rejects(void)
{
    struct imageset im;

    /* missing magic line */
    ASSERT_INT_EQ(parse_str("variant amd64 " H1 "\n", &im), -1);
    /* unsupported version */
    ASSERT_INT_EQ(parse_str("imageset 3\nvariant amd64 " H1 "\n", &im), -1);
    /* duplicate variant */
    ASSERT_INT_EQ(parse_str("imageset 1\n"
                            "variant amd64 " H1 "\n"
                            "variant amd64 " H2 "\n", &im), -1);
    /* config row in a version 1 image */
    ASSERT_INT_EQ(parse_str("imageset 1\n"
                            "variant amd64 " H1 "\n"
                            "config amd64 " H2 "\n", &im), -1);
    /* config naming an unknown variant */
    ASSERT_INT_EQ(parse_str("imageset 2\n"
                            "variant amd64 " H1 "\n"
                            "config arm64 " H2 "\n", &im), -1);
    /* short, non-hex hash */
    ASSERT_INT_EQ(parse_str("imageset 1\nvariant amd64 deadbeef\n", &im), -1);
    /* trailing garbage after the hash */
    ASSERT_INT_EQ(parse_str("imageset 1\nvariant amd64 " H1 " extra\n",
                            &im), -1);
}

/****************************************************************
 * Walker
 ****************************************************************/

struct seen {
    enum cas_imageset_ref_kind kind;
    char variant[32];
    char hash[CAS_HASH_HEX + 1];
};

struct walk_log {
    struct seen rows[16];
    int n;
    int stop_at;    /* stop the walk once this many rows are seen, or -1 */
};

static int
record(enum cas_imageset_ref_kind kind, const char *variant,
       const char *hash, void *ctx)
{
    struct walk_log *log = ctx;

    if (log->n < 16) {
        log->rows[log->n].kind = kind;
        snprintf(log->rows[log->n].variant, sizeof(log->rows[log->n].variant),
                 "%s", variant);
        snprintf(log->rows[log->n].hash, sizeof(log->rows[log->n].hash),
                 "%s", hash);
        log->n++;
    }
    if (log->stop_at >= 0 && log->n >= log->stop_at)
        return 1;
    return 0;
}

static void
test_walk_order(void)
{
    static const char text[] =
        "imageset 2\n"
        "variant amd64 " H1 "\n"
        "variant arm64 " H2 "\n"
        "config amd64 " H3 "\n";
    struct walk_log log = { .n = 0, .stop_at = -1 };

    ASSERT_INT_EQ(cas_imageset_walk(text, strlen(text), record, &log),
                  CAS_OK);
    ASSERT_INT_EQ(log.n, 3);
    ASSERT_INT_EQ(log.rows[0].kind, CAS_IMAGESET_REF_VARIANT);
    ASSERT_STR_EQ(log.rows[0].hash, H1);
    ASSERT_INT_EQ(log.rows[1].kind, CAS_IMAGESET_REF_VARIANT);
    ASSERT_STR_EQ(log.rows[1].hash, H2);
    ASSERT_INT_EQ(log.rows[2].kind, CAS_IMAGESET_REF_CONFIG);
    ASSERT_STR_EQ(log.rows[2].variant, "amd64");
    ASSERT_STR_EQ(log.rows[2].hash, H3);
}

static void
test_walk_stop(void)
{
    static const char text[] =
        "imageset 1\n"
        "variant amd64 " H1 "\n"
        "variant arm64 " H2 "\n"
        "variant riscv64 " H4 "\n";
    struct walk_log log = { .n = 0, .stop_at = 1 };

    /* a callback that stops the walk makes cas_imageset_walk report CAS_ERR */
    ASSERT_INT_EQ(cas_imageset_walk(text, strlen(text), record, &log),
                  CAS_ERR);
    ASSERT_INT_EQ(log.n, 1);
}

static void
test_walk_rejects(void)
{
    struct walk_log log = { .n = 0, .stop_at = -1 };

    /* a dangling config visits nothing and reports an error */
    static const char dangling[] =
        "imageset 2\n"
        "variant amd64 " H1 "\n"
        "config arm64 " H2 "\n";
    ASSERT_INT_EQ(cas_imageset_walk(dangling, strlen(dangling), record,
                                    &log), CAS_ERR);
    ASSERT_INT_EQ(log.n, 0);

    /* a duplicate variant is rejected before any visit */
    log.n = 0;
    static const char dup[] =
        "imageset 1\n"
        "variant amd64 " H1 "\n"
        "variant amd64 " H2 "\n";
    ASSERT_INT_EQ(cas_imageset_walk(dup, strlen(dup), record, &log),
                  CAS_ERR);
    ASSERT_INT_EQ(log.n, 0);
}

/* The walker enforces the same ceilings the structured parser does: a
 * variant name too long to store (H-064), and more rows than
 * IMAGESET_MAXVARIANT allows (H-064, which also bounds the O(n^2) dup check
 * in H-065). */
static void
test_walk_enforces_caps(void)
{
    struct walk_log log = { .n = 0, .stop_at = -1 };

    /* a variant name at IMAGESET_VARIANTLEN (16) or longer is refused */
    static const char longname[] =
        "imageset 1\n"
        "variant thisnameistoolong " H1 "\n";  /* 17 chars: too long */
    ASSERT_INT_EQ(cas_imageset_walk(longname, strlen(longname), record,
                                    &log), CAS_ERR);
    ASSERT_INT_EQ(log.n, 0);

    /* one variant row over IMAGESET_MAXVARIANT (8) is refused before any
     * visit, so a huge manifest cannot drive the walk quadratic.  The cap is
     * per kind, matching imageset_parse, so nine variants is rejected even
     * though it is under the old 2*MAXVARIANT total bound. */
    static const char toomany[] =
        "imageset 1\n"
        "variant v0 " H1 "\n" "variant v1 " H1 "\n"
        "variant v2 " H1 "\n" "variant v3 " H1 "\n"
        "variant v4 " H1 "\n" "variant v5 " H1 "\n"
        "variant v6 " H1 "\n" "variant v7 " H1 "\n"
        "variant v8 " H1 "\n";
    log.n = 0;
    ASSERT_INT_EQ(cas_imageset_walk(toomany, strlen(toomany), record,
                                    &log), CAS_ERR);
    ASSERT_INT_EQ(log.n, 0);

    /* eight variants plus nine configs: the config cap is independent of the
     * variant cap, so the extra config row is refused (version 2). */
    static const char toomanyconfig[] =
        "imageset 2\n"
        "variant v0 " H1 "\n" "variant v1 " H1 "\n"
        "variant v2 " H1 "\n" "variant v3 " H1 "\n"
        "variant v4 " H1 "\n" "variant v5 " H1 "\n"
        "variant v6 " H1 "\n" "variant v7 " H1 "\n"
        "config v0 " H1 "\n" "config v1 " H1 "\n"
        "config v2 " H1 "\n" "config v3 " H1 "\n"
        "config v4 " H1 "\n" "config v5 " H1 "\n"
        "config v6 " H1 "\n" "config v7 " H1 "\n"
        "config v0 " H1 "\n";
    log.n = 0;
    ASSERT_INT_EQ(cas_imageset_walk(toomanyconfig, strlen(toomanyconfig),
                                    record, &log), CAS_ERR);
    ASSERT_INT_EQ(log.n, 0);
}

int
main(void)
{
    RUN(test_parse_v1);
    RUN(test_parse_v2_config);
    RUN(test_parse_unknown_keys_ignored);
    RUN(test_parse_rejects);
    RUN(test_walk_order);
    RUN(test_walk_stop);
    RUN(test_walk_rejects);
    RUN(test_walk_enforces_caps);
    TEST_REPORT();
}
