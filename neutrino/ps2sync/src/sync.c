#include "sync.h"
#include "hmac.h"
#include "sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PATHLEN 320

sync_action_t sync_decide(int dest_exists, const uint8_t dest_sha[32], const uint8_t want[32])
{
    if (dest_exists && memcmp(dest_sha, want, 32) == 0)
        return ACT_SKIP;
    return ACT_COPY;
}

static void join(char *out, const char *a, const char *b)
{
    snprintf(out, PATHLEN, "%s/%s", a, b);
}

/* mkdir every component after "dev:/" (or after the first char). */
static int mkdir_p(const sync_cfg_t *cfg, const char *path)
{
    char tmp[PATHLEN];
    char *p;
    size_t n = strlen(path);

    if (n >= sizeof(tmp))
        return -1;
    memcpy(tmp, path, n + 1);
    p = strchr(tmp, ':');
    p = p ? p + 1 : tmp;
    while (*p == '/')
        p++;
    for (; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            cfg->fs->mkdir(cfg->fs->ctx, tmp);
            *p = '/';
        }
    }
    return cfg->fs->mkdir(cfg->fs->ctx, tmp);
}

static int mkdir_parent(const sync_cfg_t *cfg, const char *path)
{
    char tmp[PATHLEN];
    char *slash;
    snprintf(tmp, sizeof(tmp), "%s", path);
    slash = strrchr(tmp, '/');
    if (!slash)
        return 0;
    *slash = '\0';
    if (slash > tmp && slash[-1] == ':')
        return 0; /* parent is the device root */
    return mkdir_p(cfg, tmp);
}

struct runid_scan {
    int max;
};

static void runid_cb(void *u, const char *name, int is_dir)
{
    struct runid_scan *s = (struct runid_scan *)u;
    int v = 0;
    const char *c = name;
    if (!is_dir || !*name)
        return;
    for (; *c; c++) {
        if (*c < '0' || *c > '9')
            return;
        if (v > 9999999)
            return;
        v = v * 10 + (*c - '0');
    }
    if (v > s->max)
        s->max = v;
}

int sync_next_run_id(const sync_cfg_t *cfg)
{
    struct runid_scan s = {0};
    cfg->fs->list(cfg->fs->ctx, cfg->bak_root, runid_cb, &s);
    return s.max + 1;
}

int sync_load_manifest(const sync_cfg_t *cfg, manifest_t *m)
{
    char path[PATHLEN], err[128], hx_want[65], hx_got[65];
    uint8_t *txt = NULL, *sum = NULL, want[32], got[32];
    uint32_t tlen = 0, slen = 0;
    int r;

    join(path, cfg->src_root, "MANIFEST.sha256");
    cfg->log("Fetch %s\n", path);
    r = cfg->fs->read_all(cfg->fs->ctx, path, &sum, &slen, 4096);
    if (r < 0) {
        cfg->log("ERROR: cannot read %s (%d)\n", path, r);
        return -1;
    }
    if (manifest_parse_sumfile((const char *)sum, slen, want) < 0) {
        cfg->log("ERROR: %s is not '<sha256>  MANIFEST.txt'\n", path);
        free(sum);
        return -1;
    }
    free(sum);

    join(path, cfg->src_root, "MANIFEST.txt");
    cfg->log("Fetch %s\n", path);
    r = cfg->fs->read_all(cfg->fs->ctx, path, &txt, &tlen, 256 * 1024);
    if (r < 0) {
        cfg->log("ERROR: cannot read %s (%d)\n", path, r);
        return -1;
    }
    sha256(txt, tlen, got);
    if (memcmp(got, want, 32) != 0) {
        sha256_hex(want, hx_want);
        sha256_hex(got, hx_got);
        cfg->log("ERROR: manifest sha256 mismatch, nothing changed\n");
        cfg->log("  want %.16s... got %.16s... (%u bytes)\n", hx_want, hx_got, (unsigned)tlen);
        free(txt);
        return -1;
    }
    if (cfg->key != NULL) {
        uint8_t *sig = NULL, mac[32], wsig[32];
        uint32_t siglen = 0;
        join(path, cfg->src_root, "MANIFEST.sig");
        cfg->log("Fetch %s\n", path);
        r = cfg->fs->read_all(cfg->fs->ctx, path, &sig, &siglen, 4096);
        if (r < 0) {
            cfg->log("ERROR: no %s (%d): with a udpfs key an unsigned manifest is refused, nothing changed\n",
                     path, r);
            free(txt);
            return -1;
        }
        r = manifest_parse_sumfile((const char *)sig, siglen, wsig);
        free(sig);
        if (r < 0) {
            cfg->log("ERROR: %s is not '<hmac>  MANIFEST.txt', nothing changed\n", path);
            free(txt);
            return -1;
        }
        manifest_sig(cfg->key, txt, tlen, mac);
        if (ct_memcmp(mac, wsig, 32) != 0) {
            cfg->log("ERROR: MANIFEST.sig does not match (other key, or the manifest was changed), nothing changed\n");
            free(txt);
            return -1;
        }
        cfg->log("Manifest signature OK\n");
    } else {
        cfg->log("Manifest not signed-checked (no udpfs key): sha256 only\n");
    }
    r = manifest_parse((const char *)txt, tlen, m, err, sizeof(err));
    free(txt);
    if (r < 0) {
        cfg->log("ERROR: manifest: %s\n", err);
        return -1;
    }
    if (cfg->key != NULL) {
        /* the serial is inside the signed text: an older signed set, replayed
         * with its files, would roll the drive back */
        uint32_t have = sync_stored_serial(cfg);
        if (!m->has_serial) {
            cfg->log("ERROR: signed manifest has no '# serial' line, nothing changed\n");
            return -1;
        }
        if (m->serial < have) {
            cfg->log("ERROR: manifest serial %u is older than %u, synced before (replayed?), nothing changed\n",
                     (unsigned)m->serial, (unsigned)have);
            return -1;
        }
    }
    sha256_hex(want, hx_want);
    cfg->log("Manifest OK: %d files, sha256 %.16s...\n", m->count, hx_want);
    return 0;
}

static int verify_file(const sync_cfg_t *cfg, const char *path, const uint8_t want[32], uint32_t want_len)
{
    uint8_t *b = NULL, got[32];
    uint32_t n = 0;
    int r = cfg->fs->read_all(cfg->fs->ctx, path, &b, &n, SYNC_MAX_FILE);
    if (r < 0)
        return r;
    sha256(b, n, got);
    free(b);
    if (n != want_len || memcmp(got, want, 32) != 0)
        return -100;
    return 0;
}

/* write + read back + sha256. 0 ok. */
static int write_verified(const sync_cfg_t *cfg, const char *path, const uint8_t *buf, uint32_t len,
                          const uint8_t sha[32], const char *what)
{
    int r = cfg->fs->write_all(cfg->fs->ctx, path, buf, len);
    if (r < 0) {
        cfg->log("  %s: write %s failed (%d)\n", what, path, r);
        return r;
    }
    r = verify_file(cfg, path, sha, len);
    if (r < 0) {
        cfg->log("  %s: read-back of %s %s (%d)\n", what, path, r == -100 ? "MISMATCH" : "failed", r);
        return r;
    }
    return 0;
}


/* ---- the staged run (see sync.h) ---- */

enum { ST_NONE, ST_STAGED, ST_DONE };

typedef struct {
    uint8_t st;
    uint8_t have_old; /* the live file existed (backed up when committed) */
    uint8_t backed;   /* its backup was written and checked */
    uint32_t len;     /* of the new file */
    uint32_t old_len;
    uint8_t old_sha[32];
} ent_state_t;

static void paths(const sync_cfg_t *cfg, const sync_result_t *res, const manifest_entry_t *e, char *dst,
                  char *tmp, char *bak)
{
    join(dst, cfg->dst_root, e->path);
    snprintf(tmp, PATHLEN + 16, "%s.sync-tmp", dst);
    if (bak != NULL)
        snprintf(bak, PATHLEN, "%s/%04d/%s", cfg->bak_root, res->run_id, e->path);
}

/* 1 = there is something at path (or it could not be told), 0 = missing. */
static int path_exists(const sync_cfg_t *cfg, const char *path)
{
    uint8_t *b = NULL;
    uint32_t n = 0;
    int r = cfg->fs->read_all(cfg->fs->ctx, path, &b, &n, 0); /* max 0: no big read */
    free(b);
    return r != SYNC_ENOENT;
}

/* 1 = SKIP, 2 = WOULD (dry run), 0 = staged, < 0 = FAIL (nothing staged).
 * Writes only <file>.sync-tmp: the live set and the backups are untouched. */
static int stage_one(const sync_cfg_t *cfg, const manifest_entry_t *e, ent_state_t *s)
{
    char src[PATHLEN], dst[PATHLEN], tmp[PATHLEN + 16], hx[65];
    uint8_t *old = NULL, *nw = NULL, got[32];
    uint32_t oldlen = 0, nwlen = 0;
    int have_old, r, rc = -1;

    if (strlen(cfg->src_root) + strlen(e->path) + 2 > PATHLEN - 16 ||
        strlen(cfg->dst_root) + strlen(e->path) + 2 > PATHLEN - 16 ||
        strlen(cfg->bak_root) + strlen(e->path) + 8 > PATHLEN - 16) {
        cfg->log("FAIL %s: path too long\n", e->path);
        return -1;
    }
    join(src, cfg->src_root, e->path);
    join(dst, cfg->dst_root, e->path);
    snprintf(tmp, sizeof(tmp), "%s.sync-tmp", dst);

    /* the live file: only its hash is kept */
    r = cfg->fs->read_all(cfg->fs->ctx, dst, &old, &oldlen, SYNC_MAX_FILE);
    if (r < 0 && r != SYNC_ENOENT) {
        cfg->log("FAIL %s: cannot read %s (%d)\n", e->path, dst, r);
        return -1;
    }
    have_old = (r == 0);
    if (have_old)
        sha256(old, oldlen, s->old_sha);
    free(old);
    s->old_len = oldlen;
    if (sync_decide(have_old, s->old_sha, e->sha) == ACT_SKIP) {
        if (!cfg->dry_run)
            cfg->fs->remove(cfg->fs->ctx, tmp); /* a stale one from a cut-off run */
        cfg->log("SKIP %s %u\n", e->path, (unsigned)oldlen);
        return 1;
    }

    /* the new file; must match the manifest */
    r = cfg->fs->read_all(cfg->fs->ctx, src, &nw, &nwlen, SYNC_MAX_FILE);
    if (r < 0) {
        cfg->log("FAIL %s: fetch %s failed (%d)\n", e->path, src, r);
        goto out;
    }
    sha256(nw, nwlen, got);
    if (memcmp(got, e->sha, 32) != 0) {
        sha256_hex(got, hx);
        cfg->log("FAIL %s: source sha256 %.16s... != manifest (%u bytes)\n", e->path, hx, (unsigned)nwlen);
        goto out;
    }
    if (cfg->dry_run) {
        cfg->log("COPY %s %u (dry run: dest %s)\n", e->path, (unsigned)nwlen, have_old ? "differs" : "missing");
        rc = 2;
        goto out;
    }

    /* the new content next to the live file, checked */
    mkdir_parent(cfg, dst);
    cfg->fs->remove(cfg->fs->ctx, tmp);
    if (write_verified(cfg, tmp, nw, nwlen, e->sha, "tmp") < 0) {
        cfg->fs->remove(cfg->fs->ctx, tmp);
        cfg->log("FAIL %s: temp copy bad\n", e->path);
        goto out;
    }
    cfg->log("NEW  %s %u staged%s\n", e->path, (unsigned)nwlen, have_old ? "" : " (new file)");
    s->have_old = (uint8_t)have_old;
    s->len = nwlen;
    s->st = ST_STAGED;
    rc = 0;
out:
    free(nw);
    return rc;
}

/* Put the backed-up file back (or remove a file that is new). 0 = ok. */
static int restore_one(const sync_cfg_t *cfg, const sync_result_t *res, const manifest_entry_t *e,
                       const ent_state_t *s)
{
    char dst[PATHLEN], tmp[PATHLEN + 16], bak[PATHLEN];
    uint8_t *b = NULL, sha[32];
    uint32_t n = 0;
    int r;

    paths(cfg, res, e, dst, tmp, bak);
    if (!s->have_old) {
        cfg->fs->remove(cfg->fs->ctx, dst);
        return path_exists(cfg, dst) ? -1 : 0;
    }
    if (!s->backed)
        return path_exists(cfg, dst) ? 0 : -1; /* never touched */
    r = cfg->fs->read_all(cfg->fs->ctx, bak, &b, &n, SYNC_MAX_FILE);
    if (r < 0)
        return r;
    sha256(b, n, sha);
    if (n != s->old_len || memcmp(sha, s->old_sha, 32) != 0) {
        free(b);
        return -100; /* the backup is not the old file */
    }
    cfg->fs->remove(cfg->fs->ctx, dst);
    r = write_verified(cfg, dst, b, n, sha, "restore");
    free(b);
    return r;
}

/* Back the live file up, then swap the staged file in. 0 = ok; on failure
 * this file is left as it was (or restored). */
static int commit_one(const sync_cfg_t *cfg, sync_result_t *res, const manifest_entry_t *e, ent_state_t *s)
{
    char dst[PATHLEN], tmp[PATHLEN + 16], bak[PATHLEN];
    uint8_t *b = NULL, sha[32];
    uint32_t n = 0;
    int r;

    paths(cfg, res, e, dst, tmp, bak);
    if (s->have_old) {
        /* the live file must still be the one staging saw */
        r = cfg->fs->read_all(cfg->fs->ctx, dst, &b, &n, SYNC_MAX_FILE);
        if (r == 0)
            sha256(b, n, sha);
        if (r < 0 || n != s->old_len || memcmp(sha, s->old_sha, 32) != 0) {
            free(b);
            cfg->log("FAIL %s: live file changed or unreadable (%d)\n", e->path, r);
            return -1;
        }
        if (res->run_id == 0) {
            res->run_id = sync_next_run_id(cfg);
            cfg->log("Backup dir %s/%04d\n", cfg->bak_root, res->run_id);
        }
        paths(cfg, res, e, dst, tmp, bak);
        mkdir_parent(cfg, bak);
        r = write_verified(cfg, bak, b, n, sha, "backup");
        free(b);
        if (r < 0) {
            cfg->log("FAIL %s: backup failed, live file untouched\n", e->path);
            return -1;
        }
        s->backed = 1;
        if ((r = cfg->fs->remove(cfg->fs->ctx, dst)) < 0) {
            cfg->log("FAIL %s: cannot remove the old file (%d), live file untouched\n", e->path, r);
            return -1;
        }
    } else if (path_exists(cfg, dst)) {
        /* staging saw no file here: something else made one */
        cfg->log("FAIL %s: a file appeared at %s, left alone\n", e->path, dst);
        return -1;
    }
    r = cfg->fs->rename(cfg->fs->ctx, tmp, dst);
    if (r < 0) {
        uint8_t *nw = NULL;
        uint32_t nwlen = 0;
        cfg->log("  rename failed (%d), writing %s directly\n", r, dst);
        r = cfg->fs->read_all(cfg->fs->ctx, tmp, &nw, &nwlen, SYNC_MAX_FILE);
        if (r == 0)
            r = cfg->fs->write_all(cfg->fs->ctx, dst, nw, nwlen);
        free(nw);
    }
    if (r >= 0)
        r = verify_file(cfg, dst, e->sha, s->len);
    cfg->fs->remove(cfg->fs->ctx, tmp); /* only left if rename failed */
    if (r < 0) {
        cfg->log("  final read-back of %s %s (%d)\n", dst, r == -100 ? "MISMATCH" : "failed", r);
        if (restore_one(cfg, res, e, s) == 0)
            cfg->log("FAIL %s: %s\n", e->path, s->have_old ? "old file restored" : "new file bad, removed");
        else
            cfg->log("FAIL %s: RESTORE FAILED, copy back %s by hand\n", e->path, bak);
        return -1;
    }
    cfg->log("OK   %s%s\n", e->path, s->have_old ? " (replaced)" : " (new)");
    return 0;
}

/* ---- commit journal and accepted serial, both kept in bak_root ---- */

static void journal_path(const sync_cfg_t *cfg, char *out)
{
    join(out, cfg->bak_root, "commit.journal");
}

static void serial_path(const sync_cfg_t *cfg, char *out)
{
    join(out, cfg->bak_root, "serial");
}

uint32_t sync_stored_serial(const sync_cfg_t *cfg)
{
    char path[PATHLEN];
    uint8_t *b = NULL;
    uint32_t n = 0, v = 0, i;
    serial_path(cfg, path);
    if (cfg->fs->read_all(cfg->fs->ctx, path, &b, &n, 64) != 0)
        return 0;
    for (i = 0; i < n && b[i] >= '0' && b[i] <= '9' && v < 429496729u; i++)
        v = v * 10 + (b[i] - '0');
    free(b);
    return v;
}

static void store_serial(const sync_cfg_t *cfg, uint32_t serial)
{
    char path[PATHLEN], txt[16];
    serial_path(cfg, path);
    mkdir_p(cfg, cfg->bak_root);
    snprintf(txt, sizeof(txt), "%u\n", (unsigned)serial);
    if (cfg->fs->write_all(cfg->fs->ctx, path, (const uint8_t *)txt, (uint32_t)strlen(txt)) < 0)
        cfg->log("WARNING: could not store serial %u in %s\n", (unsigned)serial, path);
}

int sync_recover(const sync_cfg_t *cfg)
{
    char jp[PATHLEN], dst[PATHLEN], tmp[PATHLEN + 16];
    uint8_t *b = NULL;
    uint32_t n = 0, i = 0;
    int r, fixed = 0;

    journal_path(cfg, jp);
    r = cfg->fs->read_all(cfg->fs->ctx, jp, &b, &n, 64 * 1024);
    if (r == SYNC_ENOENT)
        return 0;
    if (r < 0) {
        cfg->log("WARNING: cannot read %s (%d)\n", jp, r);
        return r;
    }
    cfg->log("A sync was cut off while swapping files in: finishing it\n");
    while (i < n) {
        char rel[MANIFEST_MAX_PATH];
        uint32_t s = i, l;
        while (i < n && b[i] != '\n')
            i++;
        l = i - s;
        i++;
        if (l == 0 || l >= sizeof(rel))
            continue;
        memcpy(rel, &b[s], l);
        rel[l] = 0;
        if (manifest_path_ok(rel) < 0 || strlen(cfg->dst_root) + l + 2 > PATHLEN - 16)
            continue;
        join(dst, cfg->dst_root, rel);
        snprintf(tmp, sizeof(tmp), "%s.sync-tmp", dst);
        /* a staged file was checked before the journal was written; one
         * whose live file is gone is put in place */
        if (path_exists(cfg, dst) || !path_exists(cfg, tmp))
            continue;
        r = cfg->fs->rename(cfg->fs->ctx, tmp, dst);
        if (r < 0) {
            uint8_t *t = NULL;
            uint32_t tl = 0;
            r = cfg->fs->read_all(cfg->fs->ctx, tmp, &t, &tl, SYNC_MAX_FILE);
            if (r == 0)
                r = cfg->fs->write_all(cfg->fs->ctx, dst, t, tl);
            free(t);
        }
        cfg->log("%s %s\n", r < 0 ? "RECOVER FAILED" : "RECOVER", rel);
        if (r >= 0)
            fixed++;
    }
    free(b);
    cfg->fs->remove(cfg->fs->ctx, jp);
    return fixed;
}

static int write_journal(const sync_cfg_t *cfg, const manifest_t *m, const ent_state_t *st)
{
    static char txt[MANIFEST_MAX_ENTRIES * (MANIFEST_MAX_PATH + 1)];
    char jp[PATHLEN];
    size_t len = 0;
    int i;
    for (i = 0; i < m->count; i++)
        if (st[i].st == ST_STAGED)
            len += (size_t)snprintf(&txt[len], sizeof(txt) - len, "%s\n", m->e[i].path);
    journal_path(cfg, jp);
    mkdir_p(cfg, cfg->bak_root);
    return cfg->fs->write_all(cfg->fs->ctx, jp, (const uint8_t *)txt, (uint32_t)len);
}

static void drop_staged(const sync_cfg_t *cfg, const sync_result_t *res, const manifest_t *m,
                        const ent_state_t *st)
{
    char dst[PATHLEN], tmp[PATHLEN + 16];
    int i;
    for (i = 0; i < m->count; i++)
        if (st[i].st == ST_STAGED) {
            paths(cfg, res, &m->e[i], dst, tmp, NULL);
            cfg->fs->remove(cfg->fs->ctx, tmp);
        }
}

int sync_run(const sync_cfg_t *cfg, const manifest_t *m, sync_result_t *res)
{
    static ent_state_t st[MANIFEST_MAX_ENTRIES];
    char jp[PATHLEN];
    int i, j, staged = 0;

    memset(res, 0, sizeof(*res));
    memset(st, 0, sizeof(st));

    /* 1. stage */
    if (cfg->progress)
        cfg->progress(0, 0, m->count);
    for (i = 0; i < m->count; i++) {
        int r = stage_one(cfg, &m->e[i], &st[i]);
        if (cfg->progress)
            cfg->progress(0, i + 1, m->count);
        if (r == 0)
            staged++;
        else if (r == 1)
            res->skip++;
        else if (r == 2)
            res->would++;
        else
            res->fail++;
    }
    if (res->fail) {
        drop_staged(cfg, res, m, st);
        if (!cfg->dry_run)
            cfg->log("Nothing changed: %d file(s) failed, %d staged file(s) discarded\n", res->fail, staged);
        return -1;
    }
    if (cfg->dry_run)
        return 0;
    if (staged == 0) {
        if (m->has_serial && m->serial > sync_stored_serial(cfg))
            store_serial(cfg, m->serial);
        return 0;
    }

    /* 2. commit, with a journal so a cut-off run can be finished */
    if (write_journal(cfg, m, st) < 0) {
        drop_staged(cfg, res, m, st);
        cfg->log("Nothing changed: cannot write the commit journal in %s\n", cfg->bak_root);
        res->fail++;
        return -1;
    }
    journal_path(cfg, jp);
    cfg->log("All %d changed file(s) staged and checked, swapping them in\n", staged);
    if (cfg->progress)
        cfg->progress(1, 0, staged);
    for (i = 0; i < m->count; i++) {
        if (st[i].st != ST_STAGED)
            continue;
        if (commit_one(cfg, res, &m->e[i], &st[i]) == 0) {
            st[i].st = ST_DONE;
            res->ok++;
            if (cfg->progress)
                cfg->progress(1, res->ok, staged);
            continue;
        }
        /* keep the old set: undo the files already swapped, drop the rest */
        res->fail++;
        st[i].st = ST_STAGED; /* its temp file, if still there, goes too */
        for (j = i - 1; j >= 0; j--) {
            if (st[j].st != ST_DONE)
                continue;
            if (restore_one(cfg, res, &m->e[j], &st[j]) == 0)
                cfg->log("UNDO %s\n", m->e[j].path);
            else
                cfg->log("UNDO %s FAILED, copy it back from %s/%04d by hand\n", m->e[j].path, cfg->bak_root,
                         res->run_id);
            st[j].st = ST_NONE;
        }
        drop_staged(cfg, res, m, st);
        cfg->fs->remove(cfg->fs->ctx, jp);
        cfg->log("Old set kept: %s failed to swap in\n", m->e[i].path);
        res->ok = 0;
        return -1;
    }
    cfg->fs->remove(cfg->fs->ctx, jp);
    if (m->has_serial && m->serial > sync_stored_serial(cfg))
        store_serial(cfg, m->serial);
    return 0;
}

/* ---- cover art cache ---- */

#define COVER_INDEX_MAX (1024u * 1024u)
#define COVER_MAX       (1024u * 1024u)

static int unhex32(const char *s, uint8_t out[32])
{
    int i;
    for (i = 0; i < 64; i++) {
        char c = s[i];
        int v = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
        if (v < 0)
            return -1;
        if (i & 1)
            out[i / 2] |= (uint8_t)v;
        else
            out[i / 2] = (uint8_t)(v << 4);
    }
    return 0;
}

/* A cover file name: letters, digits, '_', '.', '-' only, so an index line
 * can never point outside dst_dir. */
static int cover_name_ok(const char *s, size_t n)
{
    size_t i;
    if (n == 0 || n > 63 || s[0] == '.')
        return 0;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' ||
              c == '-'))
            return 0;
    }
    return 1;
}

typedef struct {
    char (*names)[64];
    int n, cap;
} name_set_t;

static void collect_name(void *u, const char *name, int is_dir)
{
    name_set_t *ns = u;
    if (is_dir || strlen(name) > 63)
        return;
    if (ns->n == ns->cap) {
        int cap = ns->cap ? ns->cap * 2 : 256;
        char (*p)[64] = realloc(ns->names, (size_t)cap * 64);
        if (!p)
            return;
        ns->names = p;
        ns->cap = cap;
    }
    strcpy(ns->names[ns->n++], name);
}

static int cmp_name(const void *a, const void *b)
{
    return strcmp((const char *)a, (const char *)b);
}

int sync_covers(const sync_cfg_t *cfg, const char *index_path, const char *src_dir, const char *dst_dir,
                sync_result_t *res)
{
    uint8_t *idx = NULL;
    uint32_t idxlen = 0;
    name_set_t have = {0};
    char *line, *end;
    int total = 0, done = 0, r;

    memset(res, 0, sizeof(*res));
    r = cfg->fs->read_all(cfg->fs->ctx, index_path, &idx, &idxlen, COVER_INDEX_MAX);
    if (r == SYNC_ENOENT)
        return 0; /* no covers published */
    if (r < 0) {
        cfg->log("FAIL covers: cannot read %s (%d)\n", index_path, r);
        return -1;
    }
    /* make it a string and count entries for the progress bar */
    {
        uint8_t *p = realloc(idx, idxlen + 1);
        if (!p) {
            free(idx);
            return -1;
        }
        idx = p;
        idx[idxlen] = '\0';
    }
    for (line = (char *)idx; *line; line++)
        total += *line == '\n';

    cfg->fs->list(cfg->fs->ctx, dst_dir, collect_name, &have);
    if (have.n > 1)
        qsort(have.names, (size_t)have.n, 64, cmp_name);
    if (!cfg->dry_run)
        cfg->fs->mkdir(cfg->fs->ctx, dst_dir);
    if (cfg->progress)
        cfg->progress(2, 0, total);

    for (line = (char *)idx; *line; line = end) {
        char name[64], src[PATHLEN], dst[PATHLEN], tmp[PATHLEN + 16];
        uint8_t want[32], got[32], *buf = NULL;
        uint32_t len = 0;
        size_t n;

        end = strchr(line, '\n');
        end = end ? end + 1 : line + strlen(line);
        n = (size_t)(end - line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            n--;
        if (n == 0 || line[0] == '#')
            continue;
        done++;
        if (n < 66 || line[64] != ' ' || unhex32(line, want) < 0 || !cover_name_ok(line + 65, n - 65)) {
            res->fail++;
            continue;
        }
        memcpy(name, line + 65, n - 65);
        name[n - 65] = '\0';
        if (have.n && bsearch(name, have.names, (size_t)have.n, 64, cmp_name)) {
            res->skip++;
        } else if (cfg->dry_run) {
            res->would++;
        } else {
            join(src, src_dir, name);
            join(dst, dst_dir, name);
            snprintf(tmp, sizeof(tmp), "%s.sync-tmp", dst);
            r = cfg->fs->read_all(cfg->fs->ctx, src, &buf, &len, COVER_MAX);
            if (r == 0) {
                sha256(buf, len, got);
                r = memcmp(got, want, 32) ? -1 : 0;
                if (r < 0)
                    cfg->log("FAIL cover %s: sha256 mismatch\n", name);
            } else {
                cfg->log("FAIL cover %s: fetch failed (%d)\n", name, r);
            }
            if (r == 0)
                r = write_verified(cfg, tmp, buf, len, want, "cover");
            if (r == 0)
                r = cfg->fs->rename(cfg->fs->ctx, tmp, dst);
            if (r == 0) {
                res->ok++;
            } else {
                cfg->fs->remove(cfg->fs->ctx, tmp);
                res->fail++;
            }
            free(buf);
        }
        if (res->fail >= 16 && res->ok == 0) {
            cfg->log("FAIL covers: giving up after %d failures in a row\n", res->fail);
            break;
        }
        if (cfg->progress && (done % 16 == 0 || done == total))
            cfg->progress(2, done, total);
    }
    free(idx);
    free(have.names);
    cfg->log("Covers: %d new, %d already here, %d failed%s\n", cfg->dry_run ? res->would : res->ok, res->skip,
             res->fail, cfg->dry_run ? " (dry run)" : "");
    return res->fail ? -1 : 0;
}
