/* test_cas.c : unit tests for the CAS module */
/* Copyright (c) 2026 Jon Mayo <jon@rm-f.net>
 * Licensed under BSD-2-Clause-Patent OR MIT */

#define _POSIX_C_SOURCE 200809L

#include "cas.h"
#include "cas-codec.h"
#include "cas-pack.h"
#include "test.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char tmpdir[] = "/tmp/test_cas_XXXXXX";

static void
cleanup(void)
{
    char cmd[512];

    snprintf(cmd, sizeof(cmd), "rm -rf %s", tmpdir);
    if (system(cmd)) { /* best effort */ }
}

/****************************************************************
 * Hash
 ****************************************************************/

static void
test_hash_known_vector(void)
{
    char hash[CAS_HASH_HEX + 1];

    // RFC 7693 appendix A: BLAKE2b-256("abc")
    cas_hash("abc", 3, hash);
    ASSERT_STR_EQ(hash,
        "bddd813c634239723171ef3fee98579b"
        "94964e3bb1cb3e427262c8c068d52319");
}

static void
test_hash_empty(void)
{
    char hash[CAS_HASH_HEX + 1];

    // BLAKE2b-256 of empty input
    cas_hash("", 0, hash);
    ASSERT_INT_EQ((int)strlen(hash), CAS_HASH_HEX);

    // same input produces the same hash
    char hash2[CAS_HASH_HEX + 1];
    cas_hash("", 0, hash2);
    ASSERT_STR_EQ(hash, hash2);
}

static void
test_hash_differs(void)
{
    char h1[CAS_HASH_HEX + 1];
    char h2[CAS_HASH_HEX + 1];

    cas_hash("hello", 5, h1);
    cas_hash("world", 5, h2);
    ASSERT(strcmp(h1, h2) != 0);
}

/****************************************************************
 * Put, open, close
 ****************************************************************/

static void
test_put_open(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/depot", tmpdir);

    struct cas *store = cas_new(depot);
    ASSERT(store != NULL);

    char hash[CAS_HASH_HEX + 1];
    ASSERT_INT_EQ(cas_put(store, "hello world", 11, hash), CAS_OK);
    ASSERT_INT_EQ((int)strlen(hash), CAS_HASH_HEX);

    // verify by opening
    struct cas_file cf;
    ASSERT_INT_EQ(cas_open(store, &cf, hash), CAS_OK);
    ASSERT_INT_EQ((int)cf.len, 11);
    ASSERT(memcmp(cf.data, "hello world", 11) == 0);
    cas_close(&cf);

    // hash matches typed-object computation
    char expected[CAS_HASH_HEX + 1];
    cas_hash_object("blob", "hello world", 11, expected);
    ASSERT_STR_EQ(hash, expected);

    cas_free(store);
}

/****************************************************************
 * Deduplication
 ****************************************************************/

static void
test_dedup(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/dedup", tmpdir);

    struct cas *store = cas_new(depot);
    char h1[CAS_HASH_HEX + 1];
    char h2[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_put(store, "same", 4, h1), CAS_OK);
    ASSERT_INT_EQ(cas_put(store, "same", 4, h2), CAS_OK);
    ASSERT_STR_EQ(h1, h2);

    cas_free(store);
}

/****************************************************************
 * Exists
 ****************************************************************/

static void
test_exists(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/exists", tmpdir);

    struct cas *store = cas_new(depot);
    char hash[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_put(store, "data", 4, hash), CAS_OK);
    ASSERT(cas_exists(store, hash));

    // nonexistent hash
    char fake[CAS_HASH_HEX + 1];
    memset(fake, '0', CAS_HASH_HEX);
    fake[CAS_HASH_HEX] = '\0';
    ASSERT(!cas_exists(store, fake));

    // invalid hash string
    ASSERT(!cas_exists(store, "not-a-hash"));
    ASSERT(!cas_exists(store, ""));

    cas_free(store);
}

/****************************************************************
 * Empty blob
 ****************************************************************/

static void
test_empty_blob(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/empty", tmpdir);

    struct cas *store = cas_new(depot);
    char hash[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_put(store, "", 0, hash), CAS_OK);
    ASSERT(cas_exists(store, hash));

    struct cas_file cf;
    ASSERT_INT_EQ(cas_open(store, &cf, hash), CAS_OK);
    ASSERT_INT_EQ((int)cf.len, 0);
    ASSERT(cf.data == NULL);
    cas_close(&cf);

    cas_free(store);
}

/****************************************************************
 * Open nonexistent
 ****************************************************************/

static void
test_open_missing(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/missing", tmpdir);

    struct cas *store = cas_new(depot);
    struct cas_file cf;

    char fake[CAS_HASH_HEX + 1];
    memset(fake, 'a', CAS_HASH_HEX);
    fake[CAS_HASH_HEX] = '\0';
    ASSERT_INT_EQ(cas_open(store, &cf, fake), CAS_ENOTFOUND);

    // malformed hash
    ASSERT_INT_EQ(cas_open(store, &cf, "bad"), CAS_ERR);

    cas_free(store);
}

/****************************************************************
 * Error strings
 ****************************************************************/

static void
test_cas_strerror(void)
{
    ASSERT(strlen(cas_strerror(CAS_OK)) > 0);
    ASSERT(strlen(cas_strerror(CAS_EIO)) > 0);
    ASSERT(strlen(cas_strerror(-999)) > 0);
}

/****************************************************************
 * Typed object API
 ****************************************************************/

static void
test_object_api(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/object", tmpdir);

    struct cas *store = cas_new(depot);
    ASSERT(store != NULL);

    // store a "tree" object
    char hash[CAS_HASH_HEX + 1];
    ASSERT_INT_EQ(cas_put_object(store, "tree", "body", 4, hash),
                  CAS_OK);

    // open as typed object, verify type
    struct cas_file cf;
    char type[CAS_TYPE_MAX + 1];
    ASSERT_INT_EQ(cas_open_object(store, &cf, hash, type,
                                  sizeof(type)), CAS_OK);
    ASSERT_STR_EQ(type, "tree");
    ASSERT_INT_EQ((int)cf.len, 4);
    ASSERT(memcmp(cf.data, "body", 4) == 0);
    cas_close(&cf);

    // cas_open rejects non-blob objects
    ASSERT_INT_EQ(cas_open(store, &cf, hash), CAS_ETYPE);

    // cas_hash_object matches stored hash
    char expected[CAS_HASH_HEX + 1];
    cas_hash_object("tree", "body", 4, expected);
    ASSERT_STR_EQ(hash, expected);

    // cas_hash_object differs from raw cas_hash
    char raw[CAS_HASH_HEX + 1];
    cas_hash("body", 4, raw);
    ASSERT(strcmp(hash, raw) != 0);

    cas_free(store);
}

/****************************************************************
 * Fsck
 ****************************************************************/

struct fsck_result {
    int ok;
    int corrupt;
    int total;
};

static int
fsck_counter(const char *hash, int status, void *ctx)
{
    (void)hash;
    struct fsck_result *r = ctx;

    r->total++;
    if (status == CAS_FSCK_OK)
        r->ok++;
    else if (status == CAS_FSCK_CORRUPT)
        r->corrupt++;
    return 0;
}

static void
test_fsck_clean(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/fsck_clean", tmpdir);

    struct cas *store = cas_new(depot);
    char h1[CAS_HASH_HEX + 1], h2[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_put(store, "aaa", 3, h1), CAS_OK);
    ASSERT_INT_EQ(cas_put(store, "bbb", 3, h2), CAS_OK);

    struct fsck_result r = {0};

    ASSERT_INT_EQ(cas_fsck(store, fsck_counter, &r), CAS_OK);
    ASSERT_INT_EQ(r.total, 2);
    ASSERT_INT_EQ(r.ok, 2);
    ASSERT_INT_EQ(r.corrupt, 0);

    cas_free(store);
}

static void
test_fsck_corrupt(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/fsck_corrupt", tmpdir);

    struct cas *store = cas_new(depot);
    char hash[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_put(store, "good data", 9, hash), CAS_OK);

    /* corrupt the file by appending a byte */
    char path[sizeof(depot) + CAS_HASH_HEX + 8];
    snprintf(path, sizeof(path), "%s/%.2s/%s", depot, hash, hash);
    FILE *fp = fopen(path, "a");
    ASSERT(fp != NULL);
    if (fp) {
        fputc('X', fp);
        fclose(fp);
    }

    ASSERT_INT_EQ(cas_fsck_object(store, hash), CAS_FSCK_CORRUPT);

    struct fsck_result r = {0};

    ASSERT_INT_EQ(cas_fsck(store, fsck_counter, &r), CAS_ERR);
    ASSERT_INT_EQ(r.corrupt, 1);

    cas_free(store);
}

static void
test_fsck_empty_store(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/fsck_empty", tmpdir);

    struct cas *store = cas_new(depot);
    struct fsck_result r = {0};

    ASSERT_INT_EQ(cas_fsck(store, fsck_counter, &r), CAS_OK);
    ASSERT_INT_EQ(r.total, 0);

    cas_free(store);
}

/****************************************************************
 * Foreach and remove
 ****************************************************************/

struct count_ctx {
    int count;
};

static int
count_visitor(const char *hash, void *ctx)
{
    (void)hash;
    struct count_ctx *c = ctx;

    c->count++;
    return 0;
}

static void
test_foreach(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/foreach", tmpdir);

    struct cas *store = cas_new(depot);
    char h1[CAS_HASH_HEX + 1], h2[CAS_HASH_HEX + 1];
    char h3[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_put(store, "one", 3, h1), CAS_OK);
    ASSERT_INT_EQ(cas_put(store, "two", 3, h2), CAS_OK);
    ASSERT_INT_EQ(cas_put(store, "three", 5, h3), CAS_OK);

    struct count_ctx cc = {0};

    cas_foreach(store, count_visitor, &cc);
    ASSERT_INT_EQ(cc.count, 3);

    ASSERT_INT_EQ(cas_remove(store, h2), CAS_OK);
    ASSERT(!cas_exists(store, h2));

    cc.count = 0;
    cas_foreach(store, count_visitor, &cc);
    ASSERT_INT_EQ(cc.count, 2);

    /* remove nonexistent */
    ASSERT_INT_EQ(cas_remove(store, h2), CAS_ENOTFOUND);

    cas_free(store);
}

/****************************************************************
 * Lifecycle
 ****************************************************************/

static void
test_cas_lifecycle(void)
{
    struct cas *store = cas_new(NULL); // defaults to "depot"
    ASSERT(store != NULL);
    cas_free(store);
    cas_free(NULL); // should not crash
}

/****************************************************************
 * Pre-compressed ingest (v2 objects)
 ****************************************************************/

/* ingest a raw payload under the NONE codec: stored as a v2
 * object but read back byte-for-byte at the plaintext address */
static void
test_ingest_none(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/ing_none", tmpdir);

    struct cas *store = cas_new(depot);
    const char *msg = "content-addressable storage";
    size_t len = strlen(msg);

    char hash[CAS_HASH_HEX + 1];
    cas_hash_object("blob", msg, len, hash);

    ASSERT_INT_EQ(cas_put_precompressed(store, "blob", CAS_CODEC_NONE,
                                        msg, len, len, hash), CAS_OK);
    ASSERT(cas_exists(store, hash));

    struct cas_file cf;
    ASSERT_INT_EQ(cas_open(store, &cf, hash), CAS_OK);
    ASSERT_INT_EQ((int)cf.len, (int)len);
    ASSERT(memcmp(cf.data, msg, len) == 0);
    cas_close(&cf);

    cas_free(store);
}

#ifdef CAS_WITH_MINIZ
/* ingest a real DEFLATE payload and read it back decoded; the
 * address is the plaintext hash, independent of the encoding */
static void
test_ingest_compressed(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/ing_z", tmpdir);

    struct cas *store = cas_new(depot);

    char plain[512];
    for (size_t i = 0; i < sizeof(plain); i++)
        plain[i] = (char)('a' + (i % 4));
    size_t len = sizeof(plain);

    char hash[CAS_HASH_HEX + 1];
    cas_hash_object("blob", plain, len, hash);

    /* encode the payload the way an offline producer would */
    unsigned char payload[1024];
    size_t plen = sizeof(payload);
    ASSERT_INT_EQ(cas_codec_encode(CAS_CODEC_DEFLATE, plain, len,
                                   payload, &plen), CAS_OK);
    ASSERT(plen < len);

    ASSERT_INT_EQ(cas_put_precompressed(store, "blob", CAS_CODEC_DEFLATE,
                                        payload, plen, len, hash),
                  CAS_OK);

    /* the same content ingested twice is a dedup no-op */
    ASSERT_INT_EQ(cas_put_precompressed(store, "blob", CAS_CODEC_DEFLATE,
                                        payload, plen, len, hash),
                  CAS_OK);

    struct cas_file cf;
    ASSERT_INT_EQ(cas_open(store, &cf, hash), CAS_OK);
    ASSERT_INT_EQ((int)cf.len, (int)len);
    ASSERT(memcmp(cf.data, plain, len) == 0);
    cas_close(&cf);

    cas_free(store);
}
#endif

/* an object stored under a codec with no registered decoder fails
 * cleanly rather than returning garbage */
static void
test_ingest_unsupported(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/ing_unsup", tmpdir);

    struct cas *store = cas_new(depot);
    const char *msg = "unreadable";
    size_t len = strlen(msg);

    char hash[CAS_HASH_HEX + 1];
    cas_hash_object("blob", msg, len, hash);

    ASSERT_INT_EQ(cas_put_precompressed(store, "blob", CAS_CODEC_ZSTD,
                                        msg, len, len, hash), CAS_OK);
    ASSERT(cas_exists(store, hash));

    struct cas_file cf;
    ASSERT_INT_EQ(cas_open(store, &cf, hash), CAS_ETYPE);

    cas_free(store);
}

#ifdef CAS_WITH_MINIZ
/* a v2 object whose header claims a plaintext length the decode path would
 * reject (an absurd inflation ratio) is refused at write time, so it is
 * never stored to later fail a read or drive a huge decode allocation
 * (H-011) */
static void
test_decode_bomb_rejected(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/bomb", tmpdir);

    struct cas *store = cas_new(depot);

    /* a tiny real DEFLATE payload */
    unsigned char payload[64];
    size_t plen = sizeof(payload);
    ASSERT_INT_EQ(cas_codec_encode(CAS_CODEC_DEFLATE, "xxxxxxxx", 8,
                                   payload, &plen), CAS_OK);

    /* lie: claim the payload inflates to 100 MB, a >256:1 ratio */
    size_t fake_len = 100u * 1024 * 1024;
    char hash[CAS_HASH_HEX + 1];
    cas_hash_object("blob", "", 0, hash);   /* address is irrelevant here */

    /* the write-side guard refuses it; nothing is stored */
    ASSERT_INT_EQ(cas_put_precompressed(store, "blob", CAS_CODEC_DEFLATE,
                                        payload, plen, fake_len, hash),
                  CAS_ERR);
    ASSERT(!cas_exists(store, hash));

    cas_free(store);
}

/* fsck decodes a v2 object and verifies the plaintext hash */
static void
test_fsck_compressed(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/fsck_z", tmpdir);

    struct cas *store = cas_new(depot);

    char plain[256];
    for (size_t i = 0; i < sizeof(plain); i++)
        plain[i] = (char)('x' + (i % 3));
    size_t len = sizeof(plain);

    char hash[CAS_HASH_HEX + 1];
    cas_hash_object("blob", plain, len, hash);

    unsigned char payload[512];
    size_t plen = sizeof(payload);
    ASSERT_INT_EQ(cas_codec_encode(CAS_CODEC_DEFLATE, plain, len,
                                   payload, &plen), CAS_OK);

    ASSERT_INT_EQ(cas_put_precompressed(store, "blob", CAS_CODEC_DEFLATE,
                                        payload, plen, len, hash),
                  CAS_OK);

    ASSERT_INT_EQ(cas_fsck_object(store, hash), CAS_FSCK_OK);
    ASSERT_INT_EQ(cas_fsck(store, NULL, NULL), CAS_OK);

    cas_free(store);
}
#endif

/* fsck cannot verify an object whose codec has no decoder */
static void
test_fsck_unsupported_codec(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/fsck_unsup", tmpdir);

    struct cas *store = cas_new(depot);
    const char *msg = "opaque";
    size_t len = strlen(msg);

    char hash[CAS_HASH_HEX + 1];
    cas_hash_object("blob", msg, len, hash);

    ASSERT_INT_EQ(cas_put_precompressed(store, "blob", CAS_CODEC_ZSTD,
                                        msg, len, len, hash), CAS_OK);

    /* reported as a skip, and it does not fail the whole fsck */
    ASSERT_INT_EQ(cas_fsck_object(store, hash), CAS_FSCK_NOCODEC);
    ASSERT_INT_EQ(cas_fsck(store, NULL, NULL), CAS_OK);

    cas_free(store);
}

/****************************************************************
 * Write-side compression (cas_put_object_z)
 ****************************************************************/

#ifdef CAS_WITH_MINIZ
/* compressible data is stored compressed at its plaintext address */
static void
test_put_z_compresses(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/put_z", tmpdir);

    struct cas *store = cas_new(depot);

    unsigned char data[512];
    memset(data, 'A', sizeof(data));

    char hash[CAS_HASH_HEX + 1];
    ASSERT_INT_EQ(cas_put_object_z(store, "blob", CAS_CODEC_DEFLATE, data,
                                   sizeof(data), hash), CAS_OK);

    /* address is the plaintext hash, same as an uncompressed put */
    char expected[CAS_HASH_HEX + 1];
    cas_hash_object("blob", data, sizeof(data), expected);
    ASSERT_STR_EQ(hash, expected);

    /* stored region is smaller than the plaintext */
    struct cas_file raw;
    unsigned char tr[CAS_PACK_BLOCK];
    ASSERT_INT_EQ(cas_open_loose_raw(store, &raw, hash, tr), CAS_OK);
    ASSERT(raw.len < sizeof(data));
    cas_close(&raw);

    /* and it reads back decoded */
    struct cas_file cf;
    ASSERT_INT_EQ(cas_open(store, &cf, hash), CAS_OK);
    ASSERT_INT_EQ((int)cf.len, (int)sizeof(data));
    ASSERT(cf.data[0] == 'A' && cf.data[511] == 'A');
    cas_close(&cf);

    cas_free(store);
}
#endif

/* incompressible data falls back to a raw store, still correct.
 * With no encoder linked (default build) compression is skipped;
 * under miniz an incompressible payload does not fit and is also
 * stored raw.  Either way the object is correct. */
static void
test_put_z_fallback(void)
{
    char depot[512];
    snprintf(depot, sizeof(depot), "%s/put_z_fb", tmpdir);

    struct cas *store = cas_new(depot);

    /* all-distinct bytes do not compress within the raw size */
    unsigned char data[256];
    for (int i = 0; i < 256; i++)
        data[i] = (unsigned char)i;

    char hash[CAS_HASH_HEX + 1];
    ASSERT_INT_EQ(cas_put_object_z(store, "blob", CAS_CODEC_DEFLATE, data,
                                   sizeof(data), hash), CAS_OK);

    /* stored raw: region equals the plaintext length */
    struct cas_file raw;
    unsigned char tr[CAS_PACK_BLOCK];
    ASSERT_INT_EQ(cas_open_loose_raw(store, &raw, hash, tr), CAS_OK);
    ASSERT_INT_EQ((int)raw.len, (int)sizeof(data));
    cas_close(&raw);

    struct cas_file cf;
    ASSERT_INT_EQ(cas_open(store, &cf, hash), CAS_OK);
    ASSERT_INT_EQ((int)cf.len, (int)sizeof(data));
    ASSERT(memcmp(cf.data, data, sizeof(data)) == 0);
    cas_close(&cf);

    cas_free(store);
}

/****************************************************************
 * Hardening regressions
 ****************************************************************/

/* A read-only handle (cas_new_ro) must reject every write and remove. */
static void
test_readonly_rejects_writes(void)
{
    char depot[512];

    snprintf(depot, sizeof(depot), "%s/ro_guard", tmpdir);

    struct cas *w = cas_new(depot);

    ASSERT(w != NULL);

    char h[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_put(w, "seed", 4, h), CAS_OK);
    cas_free(w);

    struct cas *ro = cas_new_ro(depot);

    ASSERT(ro != NULL);

    char h2[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_put(ro, "x", 1, h2), CAS_ERR);
    ASSERT_INT_EQ(cas_put_object(ro, "blob", "x", 1, h2), CAS_ERR);
    ASSERT_INT_EQ(cas_remove(ro, h), CAS_ERR);
    /* the seed object is untouched */
    ASSERT(cas_exists(ro, h));
    cas_free(ro);
}

/* A type containing a space formats a header parse_header cannot read back,
 * so the write must be refused rather than storing an unreadable object. */
static void
test_type_with_space_rejected(void)
{
    char depot[512];

    snprintf(depot, sizeof(depot), "%s/badtype", tmpdir);

    struct cas *s = cas_new(depot);

    ASSERT(s != NULL);

    char h[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_put_object(s, "a b", "x", 1, h), CAS_ERR);
    ASSERT_INT_EQ(cas_put_object(s, "a\tb", "x", 1, h), CAS_ERR);
    /* a normal type still works */
    ASSERT_INT_EQ(cas_put_object(s, "blob", "x", 1, h), CAS_OK);
    cas_free(s);
}

/* cas_open_loose_raw must reject a file with a valid magic but a header
 * parse_header cannot read; cas.h promises CAS_ERR on a malformed trailer. */
static void
test_loose_raw_rejects_malformed_header(void)
{
    char depot[512];

    snprintf(depot, sizeof(depot), "%s/looseraw", tmpdir);

    struct cas *s = cas_new(depot);

    ASSERT(s != NULL);

    /* write a 64-byte object file: 8-byte V1 magic, then 56 bytes with no
     * NUL or space, so the embedded header cannot parse */
    const char *hash =
        "1111111111111111111111111111111111111111111111111111111111111111";
    char dir[600], path[700];

    snprintf(dir, sizeof(dir), "%s/%.2s", depot, hash);
    mkdir(dir, 0755);
    snprintf(path, sizeof(path), "%s/%s", dir, hash);

    static const unsigned char magic[] = CAS_PACK_TRAILER_MAGIC;
    unsigned char block[CAS_PACK_BLOCK];

    memset(block, 0xFF, sizeof(block));
    memcpy(block, magic, CAS_PACK_MAGIC_LEN);

    FILE *fp = fopen(path, "wb");

    ASSERT(fp != NULL);
    if (fp) {
        fwrite(block, 1, sizeof(block), fp);
        fclose(fp);
    }

    struct cas_file cf;
    char trailer[CAS_PACK_BLOCK];

    ASSERT_INT_EQ(cas_open_loose_raw(s, &cf, hash, trailer), CAS_ERR);
    cas_free(s);
}

/* fsck must fail closed: if a bucket directory cannot be read, the scan is
 * incomplete and fsck must report an error rather than "clean".  Triggered by
 * an unreadable bucket, which root bypasses, so this is skipped under root. */
static void
test_fsck_fails_closed_on_unreadable_bucket(void)
{
    if (geteuid() == 0)
        return; /* root ignores the mode bits; cannot provoke the fault */

    char depot[512];

    snprintf(depot, sizeof(depot), "%s/fsck_closed", tmpdir);

    struct cas *s = cas_new(depot);

    ASSERT(s != NULL);

    char h[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_put(s, "seed", 4, h), CAS_OK);

    /* a clean store first verifies OK */
    ASSERT_INT_EQ(cas_fsck(s, NULL, NULL), CAS_OK);

    /* make the object's bucket directory unreadable */
    char bucket[600];

    snprintf(bucket, sizeof(bucket), "%s/%.2s", depot, h);
    ASSERT_INT_EQ(chmod(bucket, 0), 0);

    /* fsck can no longer read the bucket, so it must not report success */
    int rc = cas_fsck(s, NULL, NULL);

    ASSERT_INT_EQ(chmod(bucket, 0755), 0); /* restore for cleanup */
    ASSERT(rc != CAS_OK);
    cas_free(s);
}

/* cas_check_loose_buffer verifies a fetched loose-object file in memory
 * against the address it claims: the admission check a downloader runs
 * before placing bytes at their content address (H-007). */
static void
test_check_loose_buffer(void)
{
    char depot[512];

    snprintf(depot, sizeof(depot), "%s/clb", tmpdir);

    struct cas *s = cas_new(depot);

    ASSERT(s != NULL);

    const char *payload = "the quick brown fox";
    char hash[CAS_HASH_HEX + 1];

    ASSERT_INT_EQ(cas_put(s, payload, strlen(payload), hash), CAS_OK);

    /* reconstruct the on-disk loose-object file: data region then trailer */
    struct cas_file raw;
    unsigned char tr[CAS_PACK_BLOCK];

    ASSERT_INT_EQ(cas_open_loose_raw(s, &raw, hash, tr), CAS_OK);

    size_t filelen = raw.len + CAS_PACK_BLOCK;
    unsigned char *buf = malloc(filelen);

    ASSERT(buf != NULL);
    if (!buf) {
        cas_close(&raw);
        cas_free(s);
        return;
    }
    memcpy(buf, raw.data, raw.len);
    memcpy(buf + raw.len, tr, CAS_PACK_BLOCK);
    cas_close(&raw);

    /* the untouched bytes verify against their address */
    ASSERT_INT_EQ(cas_check_loose_buffer(hash, buf, filelen,
                                         NULL, 0, NULL, NULL, NULL),
                  CAS_FSCK_OK);

    /* a flipped data byte no longer hashes to the address */
    buf[0] ^= 0xFF;
    ASSERT_INT_EQ(cas_check_loose_buffer(hash, buf, filelen,
                                         NULL, 0, NULL, NULL, NULL),
                  CAS_FSCK_CORRUPT);
    buf[0] ^= 0xFF;

    /* a corrupt trailer magic is rejected */
    buf[raw.len] ^= 0xFF;
    ASSERT_INT_EQ(cas_check_loose_buffer(hash, buf, filelen,
                                         NULL, 0, NULL, NULL, NULL),
                  CAS_FSCK_CORRUPT);
    buf[raw.len] ^= 0xFF;

    /* a buffer shorter than a trailer is malformed, not a pass */
    ASSERT_INT_EQ(cas_check_loose_buffer(hash, buf, CAS_PACK_BLOCK - 1,
                                         NULL, 0, NULL, NULL, NULL),
                  CAS_FSCK_CORRUPT);

    /* a non-hex address is refused outright */
    char bad[CAS_HASH_HEX + 1];

    memcpy(bad, hash, CAS_HASH_HEX + 1);
    bad[0] = 'z';
    ASSERT_INT_EQ(cas_check_loose_buffer(bad, buf, filelen,
                                         NULL, 0, NULL, NULL, NULL),
                  CAS_FSCK_BADNAME);

    /* the out-params hand back the decoded plaintext and type */
    char type[CAS_TYPE_MAX + 1];
    const unsigned char *plain;
    size_t plen;
    unsigned char *owned = NULL;

    ASSERT_INT_EQ(cas_check_loose_buffer(hash, buf, filelen,
                                         type, sizeof(type),
                                         &plain, &plen, &owned),
                  CAS_FSCK_OK);
    ASSERT_INT_EQ((int)plen, (int)strlen(payload));
    ASSERT(memcmp(plain, payload, plen) == 0);
    ASSERT_INT_EQ(strcmp(type, "blob"), 0);
    free(owned);

    free(buf);
    cas_free(s);
}

/* An uppercase hex address must be refused, not stored under a bucket that
 * cas_foreach (lowercase only) never lists, which would hide the object
 * from fsck and gc (H-009). */
static void
test_put_object_at_rejects_uppercase_hash(void)
{
    char depot[512];

    snprintf(depot, sizeof(depot), "%s/upper", tmpdir);

    struct cas *s = cas_new(depot);

    ASSERT(s != NULL);

    /* a valid lowercase address, then the same with one uppercase digit */
    char lower[CAS_HASH_HEX + 1];

    cas_hash_object("blob", "x", 1, lower);

    char upper[CAS_HASH_HEX + 1];

    memcpy(upper, lower, CAS_HASH_HEX + 1);
    for (int i = 0; i < CAS_HASH_HEX; i++)
        if (upper[i] >= 'a' && upper[i] <= 'f') {
            upper[i] = (char)(upper[i] - 'a' + 'A');
            break;
        }

    ASSERT_INT_EQ(cas_put_object_at(s, "blob", "x", 1, upper), CAS_ERR);
    ASSERT(!cas_exists(s, upper));
    cas_free(s);
}

/****************************************************************
 * Main
 ****************************************************************/

int
main(void)
{
    if (!mkdtemp(tmpdir)) {
        perror("mkdtemp");
        return 1;
    }
    atexit(cleanup);

    fprintf(stderr, "--- cas tests ---\n");

    RUN(test_hash_known_vector);
    RUN(test_hash_empty);
    RUN(test_hash_differs);
    RUN(test_put_open);
    RUN(test_dedup);
    RUN(test_exists);
    RUN(test_empty_blob);
    RUN(test_open_missing);
    RUN(test_cas_strerror);
    RUN(test_object_api);
    RUN(test_ingest_none);
    RUN(test_ingest_unsupported);
    RUN(test_fsck_unsupported_codec);
    RUN(test_put_z_fallback);
#ifdef CAS_WITH_MINIZ
    RUN(test_ingest_compressed);
    RUN(test_decode_bomb_rejected);
    RUN(test_fsck_compressed);
    RUN(test_put_z_compresses);
#endif
    RUN(test_fsck_clean);
    RUN(test_fsck_corrupt);
    RUN(test_fsck_empty_store);
    RUN(test_foreach);
    RUN(test_cas_lifecycle);

    RUN(test_readonly_rejects_writes);
    RUN(test_type_with_space_rejected);
    RUN(test_loose_raw_rejects_malformed_header);
    RUN(test_fsck_fails_closed_on_unreadable_bucket);
    RUN(test_check_loose_buffer);
    RUN(test_put_object_at_rejects_uppercase_hash);

    TEST_REPORT();
}
