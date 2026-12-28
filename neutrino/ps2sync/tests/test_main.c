/* Host unit tests for ps2sync: sha256, manifest parsing, the skip/copy
 * decision and the whole sync engine against an in-memory filesystem. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/clock.h"
#include "../src/coverpack.h"
#include "../src/loglines.h"
#include "../src/hmac.h"
#include "../src/manifest.h"
#include "../src/sha256.h"
#include "../src/sync.h"
#include "../src/yamlcfg.h"
#include "fakefs.h"

static int g_fail, g_checks;
#define CHECK(c)                                                              \
    do {                                                                      \
        g_checks++;                                                           \
        if (!(c)) {                                                           \
            g_fail++;                                                         \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #c); \
        }                                                                     \
    } while (0)

static int g_quiet = 1;
static char g_lastlog[8192];
static void tlog(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void tlog(const char *fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (strlen(g_lastlog) + strlen(line) < sizeof(g_lastlog))
        strcat(g_lastlog, line);
    if (!g_quiet)
        fputs(line, stdout);
}

static const char *hexof(const void *d, size_t n)
{
    static char out[65];
    uint8_t h[32];
    sha256(d, n, h);
    sha256_hex(h, out);
    return out;
}

/* ---------------- sha256 ---------------- */
static void test_sha256(void)
{
    sha256_ctx c;
    uint8_t h[32], p[32];
    char hx[65];
    static char mil[1000000];
    size_t i;

    CHECK(strcmp(hexof("", 0), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855") == 0);
    CHECK(strcmp(hexof("abc", 3), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad") == 0);
    CHECK(strcmp(hexof("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56),
                 "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1") == 0);
    CHECK(strcmp(hexof("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu", 112),
                 "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1") == 0);
    memset(mil, 'a', sizeof(mil));
    /* incremental in odd chunk sizes */
    sha256_init(&c);
    for (i = 0; i < sizeof(mil);) {
        size_t n = (i % 7) * 13 + 1;
        if (n > sizeof(mil) - i)
            n = sizeof(mil) - i;
        sha256_update(&c, mil + i, n);
        i += n;
    }
    sha256_final(&c, h);
    sha256_hex(h, hx);
    CHECK(strcmp(hx, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0") == 0);
    /* lengths around the padding boundary agree between one-shot and byte-wise */
    for (i = 50; i < 70; i++) {
        size_t j;
        sha256(mil, i, h);
        sha256_init(&c);
        for (j = 0; j < i; j++)
            sha256_update(&c, mil + j, 1);
        sha256_final(&c, p);
        CHECK(memcmp(h, p, 32) == 0);
    }
    CHECK(sha256_parse_hex("BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD", p) == 0);
    sha256("abc", 3, h);
    CHECK(memcmp(h, p, 32) == 0);
    CHECK(sha256_parse_hex("zz7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", p) < 0);
    CHECK(sha256_parse_hex("ba78", p) < 0);
}

/* ---------------- manifest ---------------- */
#define H1 "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
#define H2 "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"

static int parse(const char *s, manifest_t *m, char *err)
{
    return manifest_parse(s, strlen(s), m, err, 128);
}

static void test_manifest(void)
{
    static manifest_t m;
    char err[128];
    uint8_t h[32];

    CHECK(parse(H1 "  modules/a.irx\n" H2 " *config/b.toml\r\n\n# comment\n", &m, err) == 2);
    CHECK(strcmp(m.e[0].path, "modules/a.irx") == 0);
    CHECK(strcmp(m.e[1].path, "config/b.toml") == 0);
    sha256("abc", 3, h);
    CHECK(memcmp(m.e[0].sha, h, 32) == 0);
    /* no trailing newline, "./" prefix (sha256sum run on ./x) */
    CHECK(parse(H1 "  ./modules/a.irx", &m, err) == 1 && strcmp(m.e[0].path, "modules/a.irx") == 0);
    /* paths with spaces are kept */
    CHECK(parse(H1 "  config/a b.toml\n", &m, err) == 1 && strcmp(m.e[0].path, "config/a b.toml") == 0);

    CHECK(parse("", &m, err) < 0);
    CHECK(parse("# only comment\n", &m, err) < 0);
    CHECK(parse("ba7816bf  modules/a.irx\n", &m, err) < 0);
    CHECK(parse(H1 " modules/a.irx\n", &m, err) < 0);          /* single space */
    CHECK(parse("zz" H1 "  x\n", &m, err) < 0);
    CHECK(parse(H1 "  \n", &m, err) < 0);                       /* empty path */
    CHECK(parse(H1 "  ../evil\n", &m, err) < 0);
    CHECK(parse(H1 "  a/../../evil\n", &m, err) < 0);
    CHECK(parse(H1 "  /abs\n", &m, err) < 0);
    CHECK(parse(H1 "  mass0:/x\n", &m, err) < 0);
    CHECK(parse(H1 "  a\\b\n", &m, err) < 0);
    CHECK(parse(H1 "  a//b\n", &m, err) < 0);
    CHECK(parse(H1 "  a/\n", &m, err) < 0);
    CHECK(parse(H1 "  a\n" H2 "  a\n", &m, err) < 0);           /* duplicate */
    CHECK(parse(H1 "  ok\ngarbage line\n", &m, err) < 0 && strstr(err, "line 2") != NULL);
    {
        /* a truncated/corrupted tail is rejected, not half-applied */
        const char bad[] = H1 "  a\n" H2 "  b\x01\x02\x00\n";
        CHECK(manifest_parse(bad, sizeof(bad) - 1, &m, err, sizeof(err)) < 0);
    }

    CHECK(manifest_parse_sumfile(H1 "  MANIFEST.txt\n", strlen(H1) + 15, h) == 0);
    CHECK(manifest_parse_sumfile(H1 "\n", strlen(H1) + 1, h) == 0);
    CHECK(manifest_parse_sumfile(H1, 64, h) == 0);
    CHECK(manifest_parse_sumfile(H1 "x", 65, h) < 0);
    CHECK(manifest_parse_sumfile("abc", 3, h) < 0);
}

/* ---------------- decision ---------------- */
static void test_decide(void)
{
    uint8_t a[32], b[32];
    sha256("a", 1, a);
    sha256("b", 1, b);
    CHECK(sync_decide(0, a, a) == ACT_COPY); /* missing */
    CHECK(sync_decide(1, a, a) == ACT_SKIP); /* identical */
    CHECK(sync_decide(1, b, a) == ACT_COPY); /* differs */
}

/* A read error must never look like a missing file */
static void test_vfs_error(void)
{
    /* bdmfs_fatfs: -FRESULT */
    CHECK(sync_vfs_error("mass0:/neutrino/nhddl.yaml", -4) == SYNC_ENOENT);
    CHECK(sync_vfs_error("mass0:/neutrino/nhddl.yaml", -5) == SYNC_ENOENT);
    CHECK(sync_vfs_error("mass0:/neutrino/nhddl.yaml", -1) == -1); /* disk error */
    CHECK(sync_vfs_error("mass0:/neutrino/nhddl.yaml", -19) == -19);
    CHECK(sync_vfs_error("mass0:/neutrino/nhddl.yaml", -2) == -5); /* FatFs internal error */
    /* udpfs: negative errno */
    CHECK(sync_vfs_error("udpfs:/NEUTRINO-V2/a", -2) == SYNC_ENOENT);
    CHECK(sync_vfs_error("udpfs:/NEUTRINO-V2/a", -5) == -5);
    CHECK(sync_vfs_error("udpfs:/NEUTRINO-V2/a", -4) == -4);
}

/* ---------------- full sync on the fake fs ---------------- */
static fakefs_t g_fs;
static vfs_t g_vfs;
static sync_cfg_t g_cfg;
static manifest_t g_m;

static const char *F1 = "modules/udpfs_ioman.irx";
static const char *F2 = "config/bsd-udpfs.toml";
static const char *F3 = "config/new-file.toml";
static const char C1[] = "IRX module bytes v2";
static const char C2[] = "name = \"UDPFS driver\"\nargs = [\"ip=192.168.3.5\"]\n";
static const char C3[] = "brand new\n";

static void put_src(const char *rel, const char *data)
{
    char p[320];
    snprintf(p, sizeof(p), "udpfs:/NEUTRINO-V2/%s", rel);
    fakefs_put(&g_fs, p, data, (uint32_t)strlen(data));
}

static void put_dst(const char *rel, const char *data)
{
    char p[320];
    snprintf(p, sizeof(p), "mass0:/neutrino/%s", rel);
    fakefs_put(&g_fs, p, data, (uint32_t)strlen(data));
}

static int dst_is(const char *rel, const char *data)
{
    char p[320];
    ff_node_t *n;
    snprintf(p, sizeof(p), "mass0:/neutrino/%s", rel);
    n = fakefs_get(&g_fs, p);
    return n && !n->is_dir && n->len == strlen(data) && memcmp(n->data, data, n->len) == 0;
}

static int exists(const char *p)
{
    return fakefs_get(&g_fs, p) != NULL;
}

static int count_tmp(void)
{
    int i, c = 0;
    for (i = 0; i < FF_MAX; i++)
        if (g_fs.n[i].used && strstr(g_fs.n[i].path, ".sync-tmp"))
            c++;
    return c;
}

static uint32_t g_serial = 5;
static void make_manifest(void)
{
    char txt[1024] = "", line[256], sum[128];
    const char *files[3] = {F1, F2, F3};
    const char *data[3] = {C1, C2, C3};
    uint8_t h[32];
    char hx[65];
    int i;
    snprintf(txt, sizeof(txt), "# serial %u\n", (unsigned)g_serial);
    for (i = 0; i < 3; i++) {
        sha256(data[i], strlen(data[i]), h);
        sha256_hex(h, hx);
        snprintf(line, sizeof(line), "%s  %s\n", hx, files[i]);
        strcat(txt, line);
    }
    fakefs_put(&g_fs, "udpfs:/NEUTRINO-V2/MANIFEST.txt", txt, (uint32_t)strlen(txt));
    sha256(txt, strlen(txt), h);
    sha256_hex(h, hx);
    snprintf(sum, sizeof(sum), "%s  MANIFEST.txt\n", hx);
    fakefs_put(&g_fs, "udpfs:/NEUTRINO-V2/MANIFEST.sha256", sum, (uint32_t)strlen(sum));
}

/* fresh source share + drive with an existing neutrino/ (F1 old, F2 old) */
static void setup(int dry)
{
    fakefs_free(&g_fs);
    fakefs_init(&g_fs, &g_vfs);
    put_src(F1, C1);
    put_src(F2, C2);
    put_src(F3, C3);
    make_manifest();
    put_dst(F1, "IRX module bytes v1");
    put_dst(F2, "name = \"UDPFS driver\"\nargs = [\"ip=192.168.3.5\"]\x13\x37"); /* corrupted tail */
    fakefs_put(&g_fs, "mass0:/neutrino/neutrino.elf", "ELF", 3);
    g_cfg.fs = &g_vfs;
    g_cfg.log = tlog;
    g_cfg.src_root = "udpfs:/NEUTRINO-V2";
    g_cfg.dst_root = "mass0:/neutrino";
    g_cfg.bak_root = "mass0:/neutrino-bak";
    g_cfg.dry_run = dry;
    g_cfg.key = NULL;
    g_lastlog[0] = 0;
}

static void test_sync_full(void)
{
    sync_result_t r;
    ff_node_t *b;

    /* first run: 2 replaced (backed up), 1 new */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(g_m.count == 3);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0);
    CHECK(r.ok == 3 && r.skip == 0 && r.fail == 0 && r.would == 0);
    CHECK(r.run_id == 1);
    CHECK(dst_is(F1, C1) && dst_is(F2, C2) && dst_is(F3, C3));
    b = fakefs_get(&g_fs, "mass0:/neutrino-bak/0001/modules/udpfs_ioman.irx");
    CHECK(b && b->len == strlen("IRX module bytes v1") && memcmp(b->data, "IRX module bytes v1", b->len) == 0);
    CHECK(exists("mass0:/neutrino-bak/0001/config/bsd-udpfs.toml"));
    CHECK(!exists("mass0:/neutrino-bak/0001/config/new-file.toml")); /* nothing to back up */
    CHECK(count_tmp() == 0);
    CHECK(dst_is("neutrino.elf", "ELF")); /* untouched, no deletes */
    CHECK(strstr(g_lastlog, "OK   config/new-file.toml") != NULL);

    /* second run: everything identical -> SKIP, no writes at all */
    g_fs.writes = 0;
    g_lastlog[0] = 0;
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0);
    CHECK(r.skip == 3 && r.ok == 0 && r.fail == 0);
    CHECK(g_fs.writes == 0 && r.run_id == 0);
    CHECK(strstr(g_lastlog, "SKIP modules/udpfs_ioman.irx") != NULL);

    /* run ids continue after the highest existing numeric dir */
    setup(0);
    fakefs_mkdir_p(&g_fs, "mass0:/neutrino-bak/0003");
    fakefs_mkdir_p(&g_fs, "mass0:/neutrino-bak/notes");
    fakefs_put(&g_fs, "mass0:/neutrino-bak/0099", "file not dir", 12);
    CHECK(sync_next_run_id(&g_cfg) == 4);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.run_id == 4);
    CHECK(exists("mass0:/neutrino-bak/0004/config/bsd-udpfs.toml"));
}

/* A backup root that cannot be listed must not restart the run ids at 1 */
static void test_sync_list_error(void)
{
    sync_result_t r;
    setup(0);
    CHECK(sync_next_run_id(&g_cfg) == 1); /* no backup root yet */
    fakefs_put(&g_fs, "mass0:/neutrino-bak/0001/modules/udpfs_ioman.irx", "older", 5);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.fail_list = "mass0:/neutrino-bak";
    CHECK(sync_next_run_id(&g_cfg) < 0);
    CHECK(sync_run(&g_cfg, &g_m, &r) == -1 && r.fail == 1 && r.ok == 0 && r.run_id == 0);
    CHECK(strstr(g_lastlog, "cannot list mass0:/neutrino-bak") != NULL);
    CHECK(dst_is(F1, "IRX module bytes v1") && !exists("mass0:/neutrino/config/new-file.toml"));
    CHECK(fakefs_get(&g_fs, "mass0:/neutrino-bak/0001/modules/udpfs_ioman.irx")->len == 5);
    CHECK(!exists("mass0:/neutrino-bak/commit.journal") && count_tmp() == 0);
}

/* progress: phase 0 counts every manifest file, phase 1 each swapped one */
static int g_prog_calls[2], g_prog_last[2][2];
static void tprogress(int phase, int done, int total)
{
    g_prog_calls[phase]++;
    g_prog_last[phase][0] = done;
    g_prog_last[phase][1] = total;
}

static void test_sync_progress(void)
{
    sync_result_t r;
    setup(0);
    g_cfg.progress = tprogress;
    memset(g_prog_calls, 0, sizeof(g_prog_calls));
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.ok == 3);
    CHECK(g_prog_calls[0] == 4 && g_prog_last[0][0] == 3 && g_prog_last[0][1] == 3);
    CHECK(g_prog_calls[1] == 4 && g_prog_last[1][0] == 3 && g_prog_last[1][1] == 3);
    /* nothing changed: no swap phase */
    memset(g_prog_calls, 0, sizeof(g_prog_calls));
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.skip == 3);
    CHECK(g_prog_calls[0] == 4 && g_prog_calls[1] == 0);
    g_cfg.progress = NULL;
}

#define PACK_ID "00112233445566778899aabbccddeeff"
#define PACK_IDX "mass0:/neutrino/coverpack.idx"
#define PACK_SRC "udpfs:/ART/covers.pak"
#define PACK_DST "mass0:/neutrino/covers.pak"

/* The server's cover file: cover i is len bytes of its own letter */
static uint8_t g_pack[8 * 1024 * 1024];
static uint32_t g_pack_len;
static char g_pack_idx[4096];
static uint32_t g_pack_at[16][2]; /* offset and length */
static int g_pack_count;

static void pack_start(const char *id)
{
    memset(g_pack, 0, sizeof(g_pack));
    snprintf((char *)g_pack, COVERPACK_HEADER, "nhddl covers %s\n", id);
    g_pack_len = COVERPACK_HEADER;
    snprintf(g_pack_idx, sizeof(g_pack_idx), "# covers %s\n", id);
    g_pack_count = 0;
}

static void pack_add(const char *name, char letter, uint32_t len)
{
    uint8_t h[32];
    char hx[65];
    uint32_t at = (g_pack_len + COVERPACK_ALIGN - 1) / COVERPACK_ALIGN * COVERPACK_ALIGN;
    size_t n = strlen(g_pack_idx);
    memset(g_pack + at, letter, len);
    sha256(g_pack + at, len, h);
    sha256_hex(h, hx);
    snprintf(g_pack_idx + n, sizeof(g_pack_idx) - n, "%s %u %u %s\n", hx, (unsigned)at, (unsigned)len, name);
    g_pack_len = at + len;
    g_pack_at[g_pack_count][0] = at;
    g_pack_at[g_pack_count++][1] = len;
}

static void pack_publish(void)
{
    fakefs_put(&g_fs, PACK_SRC, g_pack, g_pack_len);
    fakefs_put(&g_fs, PACK_IDX, g_pack_idx, (uint32_t)strlen(g_pack_idx));
}

/* Only the space between covers may differ */
static int pack_same(void)
{
    ff_node_t *n = fakefs_get(&g_fs, PACK_DST);
    int i;
    if (!n || n->len != g_pack_len || memcmp(n->data, g_pack, COVERPACK_HEADER) != 0)
        return 0;
    for (i = 0; i < g_pack_count; i++)
        if (memcmp(n->data + g_pack_at[i][0], g_pack + g_pack_at[i][0], g_pack_at[i][1]) != 0)
            return 0;
    return 1;
}

static int g_cover_calls, g_cover_last, g_cover_total;
static int covers(sync_result_t *r)
{
    g_cover_last = 0;
    return sync_covers(&g_cfg, PACK_IDX, PACK_SRC, PACK_DST, r);
}

static int pack_count(const char *text)
{
    coverpack_t p;
    char copy[1024];
    int r;
    snprintf(copy, sizeof(copy), "%s", text);
    r = coverpack_parse(copy, &p);
    if (r == 0) {
        r = p.count;
        coverpack_free(&p);
    }
    return r;
}

static void test_coverpack(void)
{
#define H64 "98cc5516f378362dba42fbcb4cb88ef6c18dc45f48db60c4ede7a62d9d9ead5c"
#define TOP "# covers " PACK_ID "\n"
    coverpack_t p;
    char text[] = TOP H64 " 512 1000 A_COV.png\r\n" H64 " 2048 5 B_COV.png\n";
    CHECK(coverpack_parse(text, &p) == 0 && p.count == 2 && !strcmp(p.id, PACK_ID));
    CHECK(!strcmp(p.covers[0].name, "A_COV.png") && p.covers[0].offset == 512 && p.covers[0].length == 1000);
    CHECK(!strcmp(p.covers[1].name, "B_COV.png") && p.covers[1].offset == 2048 && p.covers[1].sha[0] == 0x98);
    coverpack_free(&p);
    CHECK(pack_count(TOP) == 0);
    /* PS1 games are named after their file */
    char ps1[] = TOP H64 " 512 9 Crash Bandicoot 2 - N. Sane & Co! (USA)_COV.png\n";
    CHECK(coverpack_parse(ps1, &p) == 0 && !strcmp(p.covers[0].name, "Crash Bandicoot 2 - N. Sane & Co! (USA)_COV.png"));
    coverpack_free(&p);
    char longest[] = TOP H64 " 512 9 " H64 H64;
    longest[strlen(longest) - 1] = '\0'; /* 127 characters */
    CHECK(pack_count(longest) == 1 && pack_count(TOP H64 " 512 9 " H64 H64) < 0);
    CHECK(pack_count(TOP H64 " 512 9 a\tb.png\n") < 0 && pack_count(TOP H64 " 512 9 a\\b.png\n") < 0);
    CHECK(pack_count("") < 0 && pack_count("# covers 1234\n") < 0 && pack_count(H64 " A_COV.png\n") < 0);
    CHECK(pack_count(TOP H64 " 0 5 A.png\n") < 0);                          /* over the header */
    CHECK(pack_count(TOP H64 " 513 5 A.png\n") < 0);                        /* not aligned */
    CHECK(pack_count(TOP H64 " 512 0 A.png\n") < 0);                        /* empty */
    CHECK(pack_count(TOP H64 " 512 1048577 A.png\n") < 0);                  /* too big */
    CHECK(pack_count(TOP H64 " 512 600 A.png\n" H64 " 1024 5 B.png\n") < 0); /* overlap */
    CHECK(pack_count(TOP H64 " 4294966784 5 A.png\n") < 0);                 /* past 2 GB */
    CHECK(pack_count(TOP H64 " 512 5 ../A.png\n") < 0 && pack_count(TOP H64 " 512 5 \n") < 0 && pack_count(TOP H64 " 512 5\n") < 0);
    CHECK(pack_count(TOP "z" H64 " 512 5 A.png\n") < 0 && pack_count(TOP H64 " 512 -5 A.png\n") < 0);
}

static void cover_progress(int phase, int done, int total)
{
    CHECK(phase == 2 && done >= g_cover_last && done <= total);
    g_cover_calls++;
    g_cover_last = done;
    g_cover_total = total;
}

static void test_sync_covers(void)
{
    enum { BIG = 900 * 1024 };
    sync_result_t r;
    ff_node_t *n;
    int i;

    setup(0);
    g_cfg.progress = cover_progress;
    g_cover_calls = 0;
    /* no index published: nothing to do */
    CHECK(covers(&r) == 0 && r.ok == 0 && g_cover_calls == 0);

    /* dry run: counts only */
    pack_start(PACK_ID);
    pack_add("SLUS_202.65_COV.png", 'a', 3);
    for (i = 0; i < 5; i++) /* more than one chunk */
        pack_add("BIG_COV.png", (char)('b' + i), BIG + i);
    pack_publish();
    g_cfg.dry_run = 1;
    CHECK(covers(&r) == 0 && r.would == 6 && !exists(PACK_DST));
    g_cfg.dry_run = 0;

    /* all of them, counted one by one */
    g_cover_calls = 0;
    CHECK(covers(&r) == 0 && r.ok == 6 && r.skip == 0 && r.fail == 0 && pack_same());
    CHECK(g_cover_calls == 7 && g_cover_last == 6 && g_cover_total == 6);

    /* complete: no reads of the pack, no writes, nothing on the screen */
    g_cover_calls = 0;
    g_fs.writes = 0;
    g_fs.fail_read = PACK_SRC;
    CHECK(covers(&r) == 0 && r.ok == 0 && r.skip == 6 && g_fs.writes == 0 && g_cover_calls == 0);
    g_fs.fail_read = NULL;

    /* new covers at the end: the old ones aren't fetched again, except the last chunk */
    pack_add("NEW_COV.png", 'x', 5000);
    pack_publish();
    n = fakefs_get(&g_fs, PACK_DST);
    n->data[COVERPACK_HEADER] = '!'; /* shows whether the start is written */
    CHECK(covers(&r) == 0 && r.ok >= 1 && r.ok <= 3 && r.ok + r.skip == 7);
    n = fakefs_get(&g_fs, PACK_DST);
    CHECK(n->len == g_pack_len && n->data[COVERPACK_HEADER] == '!');
    n->data[COVERPACK_HEADER] = 'a';
    CHECK(pack_same());

    /* cut off in the middle: goes on from there */
    n->len = COVERPACK_HEADER + 3 * BIG;
    CHECK(covers(&r) == 0 && r.skip > 0 && pack_same());

    /* the server's file was built again: start over */
    pack_start("ffeeddccbbaa99887766554433221100");
    pack_add("SLUS_202.65_COV.png", 'z', 700);
    pack_add("SLUS_207.51_COV.png", 'y', 700);
    pack_publish();
    CHECK(covers(&r) == 0 && r.ok == 2 && r.skip == 0 && pack_same());

    /* space of replaced covers is skipped, even when it is bigger than a chunk */
    g_pack_len += 3 * 1024 * 1024;
    pack_add("SLUS_202.65_COV.png", 'w', 700);
    pack_publish();
    CHECK(covers(&r) == 0 && r.fail == 0);
    n = fakefs_get(&g_fs, PACK_DST);
    CHECK(n->len == g_pack_len && n->data[g_pack_len - 1] == 'w');

    /* a cover that doesn't match the signed index is never written */
    fakefs_put(&g_fs, PACK_DST, "", 0);
    fakefs_get(&g_fs, PACK_SRC)->data[COVERPACK_HEADER + 5]++;
    CHECK(covers(&r) == -1 && r.fail == 1 && fakefs_get(&g_fs, PACK_DST)->len == COVERPACK_HEADER);
    /* nor is another file's header, or one that is cut off */
    pack_publish();
    fakefs_put(&g_fs, PACK_DST, "", 0);
    fakefs_get(&g_fs, PACK_SRC)->data[20]++;
    CHECK(covers(&r) == -1 && fakefs_get(&g_fs, PACK_DST)->len == 0);
    pack_publish();
    fakefs_get(&g_fs, PACK_SRC)->len = COVERPACK_HEADER + 100;
    CHECK(covers(&r) == -1 && fakefs_get(&g_fs, PACK_DST)->len == COVERPACK_HEADER);
    pack_publish();

    /* a drive that stores something else: thrown away, so it isn't trusted later */
    g_fs.corrupt_write = PACK_DST;
    CHECK(covers(&r) == -1 && r.fail == 1 && !exists(PACK_DST));
    g_fs.corrupt_write = NULL;
    /* a full drive keeps what it has */
    g_fs.fail_write = PACK_DST;
    CHECK(covers(&r) == -1 && r.fail == 1);
    g_fs.fail_write = NULL;
    CHECK(covers(&r) == 0 && fakefs_get(&g_fs, PACK_DST)->len == g_pack_len);

    /* a damaged index */
    fakefs_put(&g_fs, PACK_IDX, "hello\n", 6);
    CHECK(covers(&r) == -1 && r.fail == 1);
    g_cfg.progress = NULL;
}

static void test_sync_fresh_drive(void)
{
    sync_result_t r;
    /* drive without neutrino/ at all: dirs get created, no backup dir */
    fakefs_free(&g_fs);
    fakefs_init(&g_fs, &g_vfs);
    put_src(F1, C1);
    put_src(F2, C2);
    put_src(F3, C3);
    make_manifest();
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.ok == 3 && r.run_id == 0);
    CHECK(dst_is(F1, C1) && dst_is(F2, C2) && dst_is(F3, C3));
    CHECK(!exists("mass0:/neutrino-bak/0001")); /* nothing to back up */
    CHECK(!exists("mass0:/neutrino-bak/commit.journal"));
}

static void test_sync_dry(void)
{
    sync_result_t r;
    setup(1);
    put_dst(F3, C3); /* identical -> SKIP */
    g_fs.writes = 0;
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0);
    CHECK(r.would == 2 && r.skip == 1 && r.ok == 0 && r.fail == 0);
    CHECK(g_fs.writes == 0 && g_fs.removes == 0 && g_fs.renames == 0);
    CHECK(!exists("mass0:/neutrino-bak"));
    CHECK(strstr(g_lastlog, "COPY config/bsd-udpfs.toml") != NULL);
    /* dry run still catches a bad source */
    setup(1);
    put_src(F1, "tampered");
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0 && r.fail == 1 && r.would == 2);
}

static void test_sync_failures(void)
{
    sync_result_t r;

    /* manifest does not match MANIFEST.sha256 -> abort, nothing written */
    setup(0);
    fakefs_put(&g_fs, "udpfs:/NEUTRINO-V2/MANIFEST.txt", "x", 1);
    g_fs.writes = 0;
    CHECK(sync_load_manifest(&g_cfg, &g_m) < 0);
    CHECK(strstr(g_lastlog, "mismatch") != NULL);
    /* missing manifest */
    setup(0);
    g_fs.fail_read = "MANIFEST.sha256";
    CHECK(sync_load_manifest(&g_cfg, &g_m) < 0);

    /* source bytes differ from the manifest (transport corruption) */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    put_src(F2, "name = \"UDPFS driver\"\nargs = [\"ip=192.168.3.5\"]XX");
    g_fs.writes = 0;
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0);
    CHECK(r.fail == 1 && r.ok == 0);
    /* one bad file: nothing changes, not even the good ones */
    CHECK(dst_is(F2, "name = \"UDPFS driver\"\nargs = [\"ip=192.168.3.5\"]\x13\x37"));
    CHECK(dst_is(F1, "IRX module bytes v1") && !exists("mass0:/neutrino/config/new-file.toml"));
    CHECK(!exists("mass0:/neutrino-bak/0001/config/bsd-udpfs.toml"));
    CHECK(count_tmp() == 0);
    CHECK(strstr(g_lastlog, "Nothing changed: 1 file(s) failed") != NULL);

    /* source fetch fails (server gone) */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.fail_read = "udpfs:/NEUTRINO-V2/config";
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0 && r.fail == 2 && r.ok == 0);
    CHECK(dst_is(F1, "IRX module bytes v1") && count_tmp() == 0);

    /* destination unreadable (I/O error, not missing) -> FAIL, no write */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.fail_read = "mass0:/neutrino/modules";
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0 && r.fail == 1);
    g_fs.fail_read = NULL;
    CHECK(dst_is(F1, "IRX module bytes v1"));

    /* tmp copy reads back wrong -> FAIL, live untouched, tmp removed */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.corrupt_write = "bsd-udpfs.toml.sync-tmp";
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0 && r.fail == 1 && r.ok == 0);
    CHECK(dst_is(F1, "IRX module bytes v1"));
    CHECK(dst_is(F2, "name = \"UDPFS driver\"\nargs = [\"ip=192.168.3.5\"]\x13\x37"));
    CHECK(count_tmp() == 0);

    /* backup cannot be written (at commit) -> FAIL, old set kept */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.fail_write = "neutrino-bak/0001";
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0 && r.fail == 1 && r.ok == 0);
    CHECK(dst_is(F1, "IRX module bytes v1") && !exists("mass0:/neutrino/config/new-file.toml"));
    CHECK(count_tmp() == 0 && !exists("mass0:/neutrino-bak/commit.journal"));

    /* journal cannot be written -> nothing changes */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.fail_write = "commit.journal";
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0 && r.ok == 0);
    CHECK(dst_is(F1, "IRX module bytes v1") && count_tmp() == 0);

    /* staging fails late: no backup directory is left behind */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    put_src(F3, "tampered");
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0 && r.fail == 1);
    CHECK(!exists("mass0:/neutrino-bak/0001"));

    /* backup reads back wrong -> FAIL, live untouched */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.corrupt_write = "neutrino-bak/0001/modules";
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0 && r.fail == 1 && r.ok == 0);
    CHECK(dst_is(F1, "IRX module bytes v1"));

    /* old file cannot be removed -> FAIL, live untouched, tmp cleaned */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.fail_remove = "mass0:/neutrino/modules/udpfs_ioman.irx";
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0 && r.fail == 1);
    g_fs.fail_remove = NULL;
    CHECK(dst_is(F1, "IRX module bytes v1"));
    CHECK(dst_is(F2, "name = \"UDPFS driver\"\nargs = [\"ip=192.168.3.5\"]\x13\x37"));
    CHECK(!exists("mass0:/neutrino/config/new-file.toml"));
    /* fail_remove matches the tmp file too, so a stale tmp may remain. The
     * next run replaces it */
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.ok == 3 && r.skip == 0);
    CHECK(count_tmp() == 0 && dst_is(F1, C1));

    /* rename unsupported -> direct write fallback, still verified */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.fail_rename = 1;
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.ok == 3);
    CHECK(dst_is(F1, C1) && dst_is(F2, C2) && dst_is(F3, C3));
    CHECK(count_tmp() == 0);

    /* rename fails AND the direct write is bad -> old file restored */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.fail_rename = 1;
    g_fs.corrupt_write = "mass0:/neutrino/config/bsd-udpfs.toml";
    g_fs.corrupt_skip = 1; /* let the .sync-tmp write through */
    g_fs.corrupt_write_count = 1;
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0 && r.fail == 1 && r.ok == 0);
    CHECK(dst_is(F2, "name = \"UDPFS driver\"\nargs = [\"ip=192.168.3.5\"]\x13\x37"));
    CHECK(strstr(g_lastlog, "old file restored") != NULL);
    /* F1 had already been swapped in: put back, so the old set is whole */
    CHECK(dst_is(F1, "IRX module bytes v1"));
    CHECK(strstr(g_lastlog, "UNDO modules/udpfs_ioman.irx") != NULL);
    CHECK(!exists("mass0:/neutrino/config/new-file.toml"));
    CHECK(count_tmp() == 0);

    /* same, but for a new file: the bad file is removed */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.fail_rename = 1;
    g_fs.corrupt_write = "mass0:/neutrino/config/new-file.toml";
    g_fs.corrupt_skip = 1;
    g_fs.corrupt_write_count = 1;
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0 && r.fail == 1 && r.ok == 0);
    CHECK(!exists("mass0:/neutrino/config/new-file.toml"));
    CHECK(dst_is(F1, "IRX module bytes v1"));
    CHECK(dst_is(F2, "name = \"UDPFS driver\"\nargs = [\"ip=192.168.3.5\"]\x13\x37"));
    CHECK(count_tmp() == 0);

    /* power lost during the commit: F1 swapped in, F2 still old with its
     * staged temp left, F3 not yet there. The next run finishes the set. */
    setup(0);
    put_dst(F1, C1);
    fakefs_put(&g_fs, "mass0:/neutrino/config/bsd-udpfs.toml.sync-tmp", C2, (uint32_t)strlen(C2));
    fakefs_put(&g_fs, "mass0:/neutrino/config/new-file.toml.sync-tmp", C3, (uint32_t)strlen(C3));
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.ok == 2 && r.skip == 1);
    CHECK(dst_is(F1, C1) && dst_is(F2, C2) && dst_is(F3, C3) && count_tmp() == 0);

    /* stale tmp from an interrupted run is overwritten */
    setup(0);
    fakefs_put(&g_fs, "mass0:/neutrino/modules/udpfs_ioman.irx.sync-tmp", "junk", 4);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.ok == 3);
    CHECK(count_tmp() == 0 && dst_is(F1, C1));
}

/* ---------------- HMAC and the manifest signature ---------------- */
static const char *hex32(const uint8_t d[32])
{
    static char out[65];
    sha256_hex(d, out);
    return out;
}

static void test_hmac(void)
{
    uint8_t k[131], out[32], key[SYNC_KEY_LEN];
    int i;
    /* RFC 4231 cases 1, 2 and 6 (key longer than a block) */
    memset(k, 0x0b, 20);
    hmac_sha256(k, 20, "Hi There", 8, out);
    CHECK(strcmp(hex32(out), "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7") == 0);
    hmac_sha256((const uint8_t *)"Jefe", 4, "what do ya want for nothing?", 28, out);
    CHECK(strcmp(hex32(out), "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843") == 0);
    memset(k, 0xaa, 131);
    hmac_sha256(k, 131, "Test Using Larger Than Block-Size Key - Hash Key First", 54, out);
    CHECK(strcmp(hex32(out), "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54") == 0);

    /* manifest_sig = HMAC(key, label || txt), as Python's hmac computes it */
    for (i = 0; i < SYNC_KEY_LEN; i++)
        key[i] = (uint8_t)i;
    manifest_sig(key, "abc\n", 4, out);
    CHECK(strcmp(hex32(out), "16f36bb90f08e8845cd9660df70e3a3b748516f1b39409d90100a5b831762155") == 0);

    /* key parsing */
    CHECK(sync_parse_key("000102030405060708090A0b0c0d0e0f", k) == 0 && memcmp(k, key, 16) == 0);
    CHECK(sync_parse_key("000102030405060708090a0b0c0d0e0", k) < 0);   /* 31 digits */
    CHECK(sync_parse_key("000102030405060708090a0b0c0d0e0f0", k) < 0); /* 33 */
    CHECK(sync_parse_key("000102030405060708090a0b0c0d0e0g", k) < 0);
    CHECK(sync_parse_key("", k) < 0);
    CHECK(ct_memcmp("abcd", "abcd", 4) == 0 && ct_memcmp("abcd", "abce", 4) != 0);
}

static void put_sig(const uint8_t key[SYNC_KEY_LEN])
{
    ff_node_t *n = fakefs_get(&g_fs, "udpfs:/NEUTRINO-V2/MANIFEST.txt");
    uint8_t mac[32];
    char line[128];
    manifest_sig(key, n->data, n->len, mac);
    snprintf(line, sizeof(line), "%s  MANIFEST.txt\n", hex32(mac));
    fakefs_put(&g_fs, "udpfs:/NEUTRINO-V2/MANIFEST.sig", line, (uint32_t)strlen(line));
}

static void test_sync_signed(void)
{
    uint8_t key[SYNC_KEY_LEN], other[SYNC_KEY_LEN];
    sync_result_t r;
    ff_node_t *n;
    int i;
    for (i = 0; i < SYNC_KEY_LEN; i++) {
        key[i] = (uint8_t)(0x40 + i);
        other[i] = (uint8_t)(0x41 + i);
    }

    /* signed with our key: accepted, sync goes ahead */
    setup(0);
    put_sig(key);
    g_cfg.key = key;
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(strstr(g_lastlog, "Manifest signature OK") != NULL);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.ok == 3);

    /* a key but no MANIFEST.sig: refused */
    setup(0);
    g_cfg.key = key;
    CHECK(sync_load_manifest(&g_cfg, &g_m) < 0);
    CHECK(strstr(g_lastlog, "unsigned manifest is refused") != NULL);

    /* signed with another key: refused */
    setup(0);
    put_sig(other);
    g_cfg.key = key;
    CHECK(sync_load_manifest(&g_cfg, &g_m) < 0);
    CHECK(strstr(g_lastlog, "MANIFEST.sig does not match") != NULL);

    /* manifest changed after signing, sha256 file updated to match: the
     * signature still catches it */
    setup(0);
    put_sig(key);
    n = fakefs_get(&g_fs, "udpfs:/NEUTRINO-V2/MANIFEST.txt");
    n->data[0] = n->data[0] == 'a' ? 'b' : 'a';
    {
        uint8_t h[32];
        char sum[128];
        sha256(n->data, n->len, h);
        snprintf(sum, sizeof(sum), "%s  MANIFEST.txt\n", hex32(h));
        fakefs_put(&g_fs, "udpfs:/NEUTRINO-V2/MANIFEST.sha256", sum, (uint32_t)strlen(sum));
    }
    g_cfg.key = key;
    CHECK(sync_load_manifest(&g_cfg, &g_m) < 0);

    /* garbage signature file */
    setup(0);
    fakefs_put(&g_fs, "udpfs:/NEUTRINO-V2/MANIFEST.sig", "nope\n", 5);
    g_cfg.key = key;
    CHECK(sync_load_manifest(&g_cfg, &g_m) < 0);

    /* no key: unsigned manifests still work (LAN, broadcast) */
    setup(0);
    g_cfg.key = NULL;
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(strstr(g_lastlog, "not signed-checked") != NULL);
}

static void test_sync_recover(void)
{
    sync_result_t r;
    /* cut off mid-commit: F1's live file removed, its checked temp left,
     * journal present. Recovery (no network) puts it back. */
    setup(0);
    fakefs_put(&g_fs, "mass0:/neutrino/modules/udpfs_ioman.irx.sync-tmp", C1, (uint32_t)strlen(C1));
    {
        ff_node_t *n = fakefs_get(&g_fs, "mass0:/neutrino/modules/udpfs_ioman.irx");
        free(n->data);
        n->data = NULL;
        n->used = 0;
    }
    fakefs_put(&g_fs, "mass0:/neutrino/config/bsd-udpfs.toml.sync-tmp", C2, (uint32_t)strlen(C2));
    {
        static const char j[] = "modules/udpfs_ioman.irx\nconfig/bsd-udpfs.toml\n../evil\n";
        fakefs_put(&g_fs, "mass0:/neutrino-bak/commit.journal", j, (uint32_t)strlen(j));
    }
    CHECK(sync_recover(&g_cfg) == 1);
    CHECK(dst_is(F1, C1));
    /* F2's live file was still there: left for the sync to finish */
    CHECK(dst_is(F2, "name = \"UDPFS driver\"\nargs = [\"ip=192.168.3.5\"]\x13\x37"));
    CHECK(!exists("mass0:/neutrino-bak/commit.journal"));
    CHECK(!exists("mass0:/evil"));
    CHECK(sync_recover(&g_cfg) == 0); /* nothing left to do */
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.ok == 2 && r.skip == 1 && count_tmp() == 0);
}

#define OLD1 "IRX module bytes v1"
#define OLD2 "name = \"UDPFS driver\"\nargs = [\"ip=192.168.3.5\"]\x13\x37"
#define TMP2 "mass0:/neutrino/config/bsd-udpfs.toml.sync-tmp"
#define JOURNAL "mass0:/neutrino-bak/commit.journal"

static int file_is(const char *path, const char *data)
{
    ff_node_t *n = fakefs_get(&g_fs, path);
    return n && !n->is_dir && n->len == strlen(data) && memcmp(n->data, data, n->len) == 0;
}

static void put_tmp(const char *rel, const char *data)
{
    char p[320];
    snprintf(p, sizeof(p), "mass0:/neutrino/%s.sync-tmp", rel);
    fakefs_put(&g_fs, p, data, (uint32_t)strlen(data));
}

/* Power cut after the first of three files was swapped in. The journal is the
 * one sync_run wrote: it is captured from a run that dies at F2's backup. */
static void setup_cut(void)
{
    static char journal[2048];
    sync_result_t r;
    ff_node_t *n;
    uint32_t len;

    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    /* the undo of the failed run can't remove the journal, so it stays */
    g_fs.fail_write = "neutrino-bak/0001/config";
    g_fs.fail_remove = "commit.journal";
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0);
    g_fs.fail_write = g_fs.fail_remove = NULL;
    n = fakefs_get(&g_fs, JOURNAL);
    CHECK(n && n->len < sizeof(journal));
    len = n->len;
    memcpy(journal, n->data, len);

    setup(0);
    put_dst(F1, C1);
    put_tmp(F2, C2);
    put_tmp(F3, C3);
    fakefs_put(&g_fs, "mass0:/neutrino-bak/0001/modules/udpfs_ioman.irx", OLD1, (uint32_t)strlen(OLD1));
    fakefs_put(&g_fs, JOURNAL, journal, len);
}

static void test_sync_recover_hashes(void)
{
    sync_result_t r;

    /* finishes all three, with no network, and backs up the one not yet swapped */
    setup_cut();
    CHECK(sync_recover(&g_cfg) == 2);
    CHECK(dst_is(F1, C1) && dst_is(F2, C2) && dst_is(F3, C3) && count_tmp() == 0);
    CHECK(file_is("mass0:/neutrino-bak/0001/config/bsd-udpfs.toml", OLD2));
    CHECK(file_is("mass0:/neutrino-bak/0001/modules/udpfs_ioman.irx", OLD1));
    CHECK(!exists(JOURNAL) && sync_recover(&g_cfg) == 0);

    /* a truncated live file is replaced, and doesn't overwrite its backup */
    setup_cut();
    put_dst(F2, "name");
    fakefs_put(&g_fs, "mass0:/neutrino-bak/0001/config/bsd-udpfs.toml", OLD2, (uint32_t)strlen(OLD2));
    CHECK(sync_recover(&g_cfg) == 2);
    CHECK(dst_is(F2, C2) && !exists(JOURNAL));
    CHECK(file_is("mass0:/neutrino-bak/0001/config/bsd-udpfs.toml", OLD2));

    /* a failed write keeps the journal and the temp, a second run completes it */
    setup_cut();
    g_fs.fail_rename = 1;
    g_fs.fail_write = "mass0:/neutrino/config/bsd-udpfs.toml";
    CHECK(sync_recover(&g_cfg) == SYNC_INCOMPLETE);
    CHECK(exists(JOURNAL) && exists(TMP2) && dst_is(F3, C3));
    g_fs.fail_write = NULL;
    CHECK(sync_recover(&g_cfg) == 1);
    CHECK(dst_is(F2, C2) && count_tmp() == 0 && !exists(JOURNAL));

    /* a temp that isn't the journal's file is never moved in */
    setup_cut();
    put_tmp(F2, "junk");
    CHECK(sync_recover(&g_cfg) == SYNC_INCOMPLETE);
    CHECK(dst_is(F2, OLD2) && exists(JOURNAL));

    /* a sync that then fails keeps the temps the journal needs */
    setup_cut();
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    g_fs.fail_read = "udpfs:/NEUTRINO-V2/config/new-file";
    CHECK(sync_run(&g_cfg, &g_m, &r) < 0);
    CHECK(exists(TMP2) && exists(JOURNAL));
    g_fs.fail_read = NULL;
    CHECK(sync_recover(&g_cfg) == 2);
    CHECK(dst_is(F2, C2) && dst_is(F3, C3));

    /* a sync that finds every file right drops a journal that is left over */
    setup_cut();
    put_dst(F2, C2);
    put_dst(F3, C3);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.skip == 3);
    CHECK(!exists(JOURNAL) && count_tmp() == 0);
}

#define SERIAL "mass0:/neutrino-bak/serial"

/* -1 if it can't be read */
static int64_t stored_serial(void)
{
    uint32_t v;
    return sync_stored_serial(&g_cfg, &v) < 0 ? -1 : (int64_t)v;
}

static void test_sync_serial_file(void)
{
    static const char *const bad[] = {"", "x\n", "12x\n", "4294967296\n"};
    uint8_t key[SYNC_KEY_LEN];
    sync_result_t r;
    size_t i;
    for (i = 0; i < SYNC_KEY_LEN; i++)
        key[i] = (uint8_t)(0x40 + i);
    g_serial = 5;

    /* no file yet: the first run */
    setup(0);
    put_sig(key);
    g_cfg.key = key;
    CHECK(stored_serial() == 0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);

    fakefs_put(&g_fs, SERIAL, "4294967295\n", 11);
    CHECK(stored_serial() == 4294967295LL);

    /* there but unreadable: a signed sync is refused */
    fakefs_put(&g_fs, SERIAL, "9\n", 2);
    g_fs.fail_read = SERIAL;
    CHECK(stored_serial() == -1);
    CHECK(sync_load_manifest(&g_cfg, &g_m) < 0);
    CHECK(strstr(g_lastlog, "cannot read the last accepted serial") != NULL);
    g_fs.fail_read = NULL;
    for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        fakefs_put(&g_fs, SERIAL, bad[i], (uint32_t)strlen(bad[i]));
        CHECK(sync_load_manifest(&g_cfg, &g_m) < 0);
    }

    /* without a key nothing vouches for the serial, so it is not stored */
    setup(0);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0 && g_m.serial == 5);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.ok == 3 && !exists(SERIAL));
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.skip == 3 && !exists(SERIAL));
}

static void test_sync_serial(void)
{
    uint8_t key[SYNC_KEY_LEN];
    sync_result_t r;
    int i;
    for (i = 0; i < SYNC_KEY_LEN; i++)
        key[i] = (uint8_t)(0x40 + i);

    /* a successful signed sync stores the serial */
    g_serial = 7;
    setup(0);
    put_sig(key);
    g_cfg.key = key;
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0 && g_m.has_serial && g_m.serial == 7);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0);
    CHECK(stored_serial() == 7);

    /* an older signed manifest (replay) is refused, an equal one is fine */
    g_serial = 6;
    make_manifest();
    put_sig(key);
    CHECK(sync_load_manifest(&g_cfg, &g_m) < 0);
    CHECK(strstr(g_lastlog, "older than 7") != NULL);
    g_serial = 7;
    make_manifest();
    put_sig(key);
    CHECK(sync_load_manifest(&g_cfg, &g_m) == 0);
    CHECK(sync_run(&g_cfg, &g_m, &r) == 0 && r.skip == 3);

    /* a signed manifest without a serial is refused */
    g_serial = 5;
    setup(0);
    {
        /* drop the serial line from the generated manifest, re-sum, re-sign */
        ff_node_t *n = fakefs_get(&g_fs, "udpfs:/NEUTRINO-V2/MANIFEST.txt");
        char *nl = memchr(n->data, '\n', n->len);
        uint32_t cut = (uint32_t)(nl - (char *)n->data) + 1;
        uint8_t h[32];
        char sum[128];
        memmove(n->data, n->data + cut, n->len - cut);
        n->len -= cut;
        sha256(n->data, n->len, h);
        snprintf(sum, sizeof(sum), "%s  MANIFEST.txt\n", hex32(h));
        fakefs_put(&g_fs, "udpfs:/NEUTRINO-V2/MANIFEST.sha256", sum, (uint32_t)strlen(sum));
    }
    put_sig(key);
    g_cfg.key = key;
    CHECK(sync_load_manifest(&g_cfg, &g_m) < 0);
    CHECK(strstr(g_lastlog, "no '# serial'") != NULL);

    /* manifest parser: serial forms, reserved and case-clashing names */
    {
        static manifest_t m;
        char err[128];
        const char *h = "0000000000000000000000000000000000000000000000000000000000000000";
        char txt[512];
        snprintf(txt, sizeof(txt), "# serial 12\n%s  a.elf\n", h);
        CHECK(manifest_parse(txt, strlen(txt), &m, err, sizeof(err)) == 1 && m.serial == 12);
        snprintf(txt, sizeof(txt), "# serial 1x\n%s  a.elf\n", h);
        CHECK(manifest_parse(txt, strlen(txt), &m, err, sizeof(err)) < 0);
        snprintf(txt, sizeof(txt), "# serial 1\n# serial 2\n%s  a.elf\n", h);
        CHECK(manifest_parse(txt, strlen(txt), &m, err, sizeof(err)) < 0);
        snprintf(txt, sizeof(txt), "%s  a.elf.sync-tmp\n", h);
        CHECK(manifest_parse(txt, strlen(txt), &m, err, sizeof(err)) < 0);
        snprintf(txt, sizeof(txt), "%s  Mod/A.irx\n%s  mod/a.IRX\n", h, h);
        CHECK(manifest_parse(txt, strlen(txt), &m, err, sizeof(err)) < 0);
        snprintf(txt, sizeof(txt), "# a comment\n%s  a.elf\n", h);
        CHECK(manifest_parse(txt, strlen(txt), &m, err, sizeof(err)) == 1 && !m.has_serial);
    }
    g_serial = 5;
}

/* -m MANIFEST.txt MANIFEST.sha256 [MANIFEST.sig <key hex>]: check a real
 * manifest (and its signature, made by scripts/mkmanifest.sh) */
static int check_real(const char *txtp, const char *sump, const char *sigp, const char *keyhex)
{
    static manifest_t m;
    static char txt[256 * 1024], sum[256];
    char err[128], hx[65];
    uint8_t want[32], got[32];
    size_t tl, sl;
    int i, n;
    FILE *f = fopen(txtp, "rb"), *g = fopen(sump, "rb");
    if (!f || !g)
        return 2;
    tl = fread(txt, 1, sizeof(txt), f);
    sl = fread(sum, 1, sizeof(sum), g);
    fclose(f);
    fclose(g);
    if (manifest_parse_sumfile(sum, sl, want) < 0)
        return printf("bad sum file\n"), 1;
    sha256(txt, tl, got);
    if (memcmp(want, got, 32))
        return printf("manifest sha256 mismatch\n"), 1;
    if (sigp != NULL) {
        static char sig[256];
        uint8_t key[SYNC_KEY_LEN], wsig[32], mac[32];
        size_t gl;
        FILE *s = fopen(sigp, "rb");
        if (!s || sync_parse_key(keyhex, key) < 0)
            return printf("bad sig file or key\n"), 2;
        gl = fread(sig, 1, sizeof(sig), s);
        fclose(s);
        if (manifest_parse_sumfile(sig, gl, wsig) < 0)
            return printf("bad sig file\n"), 1;
        manifest_sig(key, txt, tl, mac);
        if (ct_memcmp(mac, wsig, 32) != 0)
            return printf("signature mismatch\n"), 1;
        printf("signature OK\n");
    }
    n = manifest_parse(txt, tl, &m, err, sizeof(err));
    if (n < 0)
        return printf("parse: %s\n", err), 1;
    for (i = 0; i < n; i++) {
        sha256_hex(m.e[i].sha, hx);
        printf("%s  %s\n", hx, m.e[i].path);
    }
    printf("manifest OK: %d entries\n", n);
    return 0;
}

static int yget(const char *text, const char *name, char *out, uint32_t n)
{
    return yamlcfg_get(text, (uint32_t)strlen(text), name, out, n);
}

static void test_yamlcfg(void)
{
    {
        char q[40];
        CHECK(yget("udpfs_key: \"00112233445566778899aabbccddeeff\"\n", "udpfs_key", q, 33) == 1 &&
              strcmp(q, "00112233445566778899aabbccddeeff") == 0);
        CHECK(yget("udpfs_key: '0011'\n", "udpfs_key", q, sizeof(q)) == 1 && strcmp(q, "0011") == 0);
        CHECK(yget("udpfs_key: \"0011'\n", "udpfs_key", q, sizeof(q)) == 1 && strcmp(q, "\"0011'") == 0);
        CHECK(yget("udpfs_key: \"\"\n", "udpfs_key", q, sizeof(q)) == 0);
    }

    {
        char list[160];
        CHECK(yget("udpfs_server: 192.168.1.10:62978, \t ps2.example.com:62977   # home and away\n",
                   "udpfs_server", list, sizeof(list)) == 1);
        CHECK(!strcmp(list, "192.168.1.10:62978, \t ps2.example.com:62977"));
    }

    {
        /* udpfs_servers wins wherever it is. Older builds read only
         * udpfs_server, so it can keep a single entry for them. */
        static const char both[] = "udpfs_servers: 192.168.90.88, ps2.example.com\n"
                                   "udpfs_server: ps2.example.com\n";
        static const char only_one[] = "udpfs_server: ps2.example.com # single\n";
        static const char empty_list[] = "udpfs_servers:   # not set\nudpfs_server: 203.0.113.7\n";
        static const char long_list[] = "udpfs_servers: aaaaaaaaaaaaaaaaaaaa,bbbbbbbbbbbbbbbbbbbb\n"
                                        "udpfs_server: 203.0.113.7\n";
        char v[32];

        CHECK(yamlcfg_server(both, sizeof(both) - 1, v, sizeof(v)) == 1 &&
              !strcmp(v, "192.168.90.88, ps2.example.com"));
        CHECK(yamlcfg_server(only_one, sizeof(only_one) - 1, v, sizeof(v)) == 1 && !strcmp(v, "ps2.example.com"));
        CHECK(yamlcfg_server(empty_list, sizeof(empty_list) - 1, v, sizeof(v)) == 1 && !strcmp(v, "203.0.113.7"));
        static const char long_only[] = "udpfs_servers: aaaaaaaaaaaaaaaaaaaa,bbbbbbbbbbbbbbbbbbbb\n";
        CHECK(yamlcfg_server(long_list, sizeof(long_list) - 1, v, sizeof(v)) == 1 && !strcmp(v, "203.0.113.7"));
        CHECK(yamlcfg_server(long_only, sizeof(long_only) - 1, v, sizeof(v)) == -1);
        CHECK(yamlcfg_server("mode: udpfs\n", 12, v, sizeof(v)) == 0);
        /* an older build looking up udpfs_server doesn't match udpfs_servers */
        CHECK(yget("udpfs_servers: 192.168.90.88, ps2.example.com\n", "udpfs_server", v, sizeof(v)) == 0);
    }

    static const char y[] =
        "mode: udpfs # only this\r\n"
        "#udpfs_server: 10.0.0.1\n"
        "$udpfs_key: 11111111111111111111111111111111\n"
        "  udpfs_server:   203.0.113.7:62977   # home\n"
        "udpfs_ip: dhcp\n"
        "udpfs_ipx: nope\n"
        "udpfs_gw:\n"
        "udpfs_mask:    # nothing\n"
        "title: a#1 game # as YAML: '#' starts a comment only after a blank\n"
        "udpfs_key: 000102030405060708090a0b0c0d0e0f";
    char v[40];

    CHECK(yget(y, "udpfs_server", v, sizeof(v)) == 1 && !strcmp(v, "203.0.113.7:62977"));
    CHECK(yget(y, "mode", v, sizeof(v)) == 1 && !strcmp(v, "udpfs"));
    CHECK(yget(y, "udpfs_ip", v, sizeof(v)) == 1 && !strcmp(v, "dhcp")); /* not udpfs_ipx */
    /* last line, no newline. The disabled ($) one above does not count */
    CHECK(yget(y, "udpfs_key", v, sizeof(v)) == 1 && !strcmp(v, "000102030405060708090a0b0c0d0e0f"));
    CHECK(yget(y, "title", v, sizeof(v)) == 1 && !strcmp(v, "a#1 game"));
    CHECK(yget(y, "udpfs_gw", v, sizeof(v)) == 0);   /* empty */
    CHECK(yget(y, "udpfs_mask", v, sizeof(v)) == 0); /* only a comment */
    CHECK(yget(y, "udpfs", v, sizeof(v)) == 0);      /* a prefix of other names */
    CHECK(yget(y, "missing", v, sizeof(v)) == 0);
    CHECK(yget("", "mode", v, sizeof(v)) == 0);
    CHECK(yget(y, "udpfs_key", v, 32) == -1); /* 32 chars need 33 bytes */
    CHECK(yget(y, "udpfs_key", v, 33) == 1);
    CHECK(yget("a: 1\na: 2\n", "a", v, sizeof(v)) == 1 && !strcmp(v, "2")); /* last wins */
}

static void test_clock(void)
{
    /* 2026-12-11 16:39:39 UTC = 2026-12-12 01:39:39 JST */
    const unsigned char now[8] = {0, 39, 39, 16, 11, 12, 2026 & 0xff, 2026 >> 8};
    unsigned char rtc[8];
    long long t = clock_mtime_to_unix(now);
    CHECK(t == 1797007179LL);
    CHECK(clock_unix_to_rtc(t, rtc) == 0);
    CHECK(rtc[1] == 0x39 && rtc[2] == 0x39 && rtc[3] == 0x01 && rtc[5] == 0x12 && rtc[6] == 0x12 && rtc[7] == 0x26);
    CHECK(clock_rtc_to_unix(rtc) == t);
    /* New Year's Eve in UTC is already January 1st in Japan */
    {
        const unsigned char nye[8] = {0, 0, 30, 20, 31, 12, 2026 & 0xff, 2026 >> 8};
        CHECK(clock_unix_to_rtc(clock_mtime_to_unix(nye), rtc) == 0);
        CHECK(rtc[3] == 0x05 && rtc[5] == 0x01 && rtc[6] == 0x01 && rtc[7] == 0x27);
    }
    /* Leap day, and rejects */
    {
        const unsigned char leap[8] = {0, 0, 0, 12, 29, 2, 2028 & 0xff, 2028 >> 8};
        const unsigned char bad[8] = {0, 0, 0, 12, 29, 2, 2027 & 0xff, 2027 >> 8};
        const unsigned char badbcd[8] = {0, 0x5a, 0, 0, 0, 0x01, 0x01, 0x26};
        CHECK(clock_mtime_to_unix(leap) > 0);
        CHECK(clock_mtime_to_unix(bad) == -1);
        CHECK(clock_rtc_to_unix(badbcd) == -1);
        CHECK(clock_unix_to_rtc(0, rtc) == -1); /* 1970 */
    }
}

static void test_loglines(void)
{
    static loglines_t l;
    int i;
    char text[2 * LOGLINES_LEN];

    loglines_add(&l, "Fetch udpfs:/NEUTRINO-V2/MANIFEST.txt\n");
    CHECK(!strcmp(l.last, "Fetch udpfs:/NEUTRINO-V2/MANIFEST.txt") && l.problems == 0);

    /* lines can come in pieces, or with blank lines and indents around them */
    loglines_add(&l, "\n3 ok / 1 skip");
    CHECK(!strcmp(l.last, "Fetch udpfs:/NEUTRINO-V2/MANIFEST.txt"));
    loglines_add(&l, " / 0 fail");
    loglines_add(&l, "\n");
    CHECK(!strcmp(l.last, "3 ok / 1 skip / 0 fail"));
    loglines_add(&l, "  smap.irx  4096 B  LOAD FAILED id=-1\n");
    CHECK(!strcmp(l.last, "smap.irx  4096 B  LOAD FAILED id=-1"));
    CHECK(l.problems == 1 && l.problem[0].is_error && !strcmp(l.problem[0].text, l.last));

    /* what went wrong, and what is normal */
    loglines_add(&l, "UDPFS: 192.168.1.5: no answer\nUDPFS: using example.org\n");
    CHECK(l.problems == 1);
    loglines_add(&l, "UDPFS: no server answered\n");
    CHECK(l.problems == 2 && !l.problem[1].is_error);
    loglines_add(&l, "WARNING: could not store serial 5\nERROR: cannot read x (-5)\n");
    CHECK(l.problems == 4 && !l.problem[2].is_error && l.problem[3].is_error);

    /* the newest ones are kept */
    for (i = 0; i < 3; i++) {
        snprintf(text, sizeof(text), "FAIL file%d: rename\n", i);
        loglines_add(&l, text);
    }
    CHECK(l.problems == LOGLINES_PROBLEMS && !strcmp(l.problem[0].text, "ERROR: cannot read x (-5)"));
    CHECK(!strcmp(l.problem[3].text, "FAIL file2: rename"));

    /* long lines are cut */
    memset(text, 'x', sizeof(text));
    strcpy(&text[sizeof(text) - 2], "\n");
    loglines_add(&l, text);
    CHECK(strlen(l.last) == LOGLINES_LEN - 1);
    loglines_add(&l, "next\n");
    CHECK(!strcmp(l.last, "next"));
}

int main(int argc, char **argv)
{
    if (argc == 4 && strcmp(argv[1], "-m") == 0)
        return check_real(argv[2], argv[3], NULL, NULL);
    if (argc == 6 && strcmp(argv[1], "-m") == 0)
        return check_real(argv[2], argv[3], argv[4], argv[5]);
    if (argc > 1 && strcmp(argv[1], "-v") == 0)
        g_quiet = 0;
    test_sha256();
    test_yamlcfg();
    test_manifest();
    test_decide();
    test_vfs_error();
    test_sync_full();
    test_sync_fresh_drive();
    test_sync_list_error();
    test_sync_progress();
    test_coverpack();
    test_sync_covers();
    test_sync_dry();
    test_sync_failures();
    test_hmac();
    test_sync_signed();
    test_sync_recover();
    test_sync_recover_hashes();
    test_sync_serial();
    test_sync_serial_file();
    test_clock();
    test_loglines();
    fakefs_free(&g_fs);
    printf("%d checks, %d failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
