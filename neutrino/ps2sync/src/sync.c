#include "sync.h"
#include "coverpack.h"
#include "hmac.h"
#include "sha256.h"

#include <errno.h>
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

int sync_vfs_error(const char *path, int err)
{
    int missing = strncmp(path, "mass", 4) == 0 ? (err == -4 || err == -5) : err == -ENOENT;
    if (missing)
        return SYNC_ENOENT;
    return err == SYNC_ENOENT ? -EIO : err;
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
    int r = cfg->fs->list(cfg->fs->ctx, cfg->bak_root, runid_cb, &s);
    if (r < 0 && r != SYNC_ENOENT)
        return r;
    return s.max + 1;
}

static void serial_path(const sync_cfg_t *cfg, char *out);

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
        /* The serial is inside the signed text. Without this check, an older
         * signed set could be replayed with its files and roll the drive back */
        uint32_t have;
        if (!m->has_serial) {
            cfg->log("ERROR: signed manifest has no '# serial' line, nothing changed\n");
            return -1;
        }
        r = sync_stored_serial(cfg, &have);
        if (r < 0) {
            serial_path(cfg, path);
            cfg->log("ERROR: cannot read the last accepted serial in %s (%d), nothing changed\n", path, r);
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

/* 1 = something is at path (or that is unknown), 0 = missing. */
static int path_exists(const sync_cfg_t *cfg, const char *path)
{
    uint8_t *b = NULL;
    uint32_t n = 0;
    int r = cfg->fs->read_all(cfg->fs->ctx, path, &b, &n, 0); /* max 0: no big read */
    free(b);
    return r != SYNC_ENOENT;
}

/* 1 = SKIP, 2 = WOULD (dry run), 0 = staged, < 0 = FAIL (nothing staged).
 * Only writes <file>.sync-tmp, never the live set or the backups. */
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

    /* the live file, of which only the hash is kept */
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

    /* the new file, which must match the manifest */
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

    /* write the new content next to the live file and check it */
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

/* Back up the live file, then swap in the staged one. 0 = ok. On failure the
 * live file is left as it was (or restored). */
static int commit_one(const sync_cfg_t *cfg, sync_result_t *res, const manifest_entry_t *e, ent_state_t *s,
                      int run_id)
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
            res->run_id = run_id;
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
        /* there was no file here at staging, so something else made one */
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

int sync_stored_serial(const sync_cfg_t *cfg, uint32_t *serial)
{
    char path[PATHLEN];
    uint8_t *b = NULL;
    uint32_t n = 0, v = 0, i, digits;
    int r;

    *serial = 0;
    serial_path(cfg, path);
    r = cfg->fs->read_all(cfg->fs->ctx, path, &b, &n, 64);
    if (r == SYNC_ENOENT)
        return 0;
    if (r != 0)
        return r;
    for (i = 0; i < n && b[i] >= '0' && b[i] <= '9' && v <= (0xffffffffu - (b[i] - '0')) / 10; i++)
        v = v * 10 + (b[i] - '0');
    digits = i;
    while (i < n && (b[i] == '\r' || b[i] == '\n'))
        i++;
    free(b);
    if (digits == 0 || i != n)
        return -1;
    *serial = v;
    return 0;
}

static void store_serial(const sync_cfg_t *cfg, const manifest_t *m)
{
    char path[PATHLEN], txt[16];
    uint32_t serial = m->serial, have;

    /* only a signed manifest may raise it, or any server could lock the drive out */
    if (cfg->key == NULL || !m->has_serial || sync_stored_serial(cfg, &have) < 0 || serial <= have)
        return;
    serial_path(cfg, path);
    mkdir_p(cfg, cfg->bak_root);
    snprintf(txt, sizeof(txt), "%u\n", (unsigned)serial);
    if (cfg->fs->write_all(cfg->fs->ctx, path, (const uint8_t *)txt, (uint32_t)strlen(txt)) < 0)
        cfg->log("WARNING: could not store serial %u in %s\n", (unsigned)serial, path);
}

/* What the journal holds about a file besides its path. A line starting with
 * ':' carries it for the path above. An older ps2sync skips that line, since
 * ':' is never in a path. */
typedef struct {
    int has_sha; /* 0 = journal from an older ps2sync */
    int run_id;  /* backup dir of the cut-off run, 0 = the file is new */
    uint8_t sha[32], old_sha[32];
} jent_t;

/* The next line of the journal. 0 if it is empty or doesn't fit in out. */
static uint32_t journal_line(const uint8_t *b, uint32_t n, uint32_t *i, char *out, uint32_t max)
{
    uint32_t s = *i, l;
    while (*i < n && b[*i] != '\n')
        (*i)++;
    l = *i - s;
    (*i)++;
    if (l >= max)
        return 0;
    memcpy(out, &b[s], l);
    out[l] = 0;
    return l;
}

/* ":<new sha>" or ":<new sha> <old sha> <run id>" */
static void journal_hashes(const char *line, uint32_t l, jent_t *j)
{
    uint32_t k;
    if (l < 65 || sha256_parse_hex(line + 1, j->sha) < 0)
        return;
    if (l > 65) {
        if (l < 131 || line[65] != ' ' || sha256_parse_hex(line + 66, j->old_sha) < 0 || line[130] != ' ')
            return;
        for (k = 131; k < l && line[k] >= '0' && line[k] <= '9' && j->run_id <= 9999999; k++)
            j->run_id = j->run_id * 10 + (line[k] - '0');
        if (k != l)
            return;
    }
    j->has_sha = 1;
}

/* Gets the new file into dst. 0 = it is there, < 0 = not yet. */
static int recover_one(const sync_cfg_t *cfg, const char *rel, const char *dst, const char *tmp, const jent_t *j,
                       int *fixed)
{
    uint8_t *b = NULL, got[32];
    uint32_t n = 0;
    int r, have;

    r = cfg->fs->read_all(cfg->fs->ctx, dst, &b, &n, SYNC_MAX_FILE);
    if (r < 0 && r != SYNC_ENOENT) {
        cfg->log("RECOVER FAILED %s: cannot read it (%d)\n", rel, r);
        return -1;
    }
    have = (r == 0);
    if (have) {
        sha256(b, n, got);
        if (memcmp(got, j->sha, 32) == 0) {
            free(b);
            cfg->fs->remove(cfg->fs->ctx, tmp);
            return 0;
        }
        /* The cut may have come before its backup was complete. A live file
         * that isn't the old one is half written, so keep the backup then */
        if (j->run_id > 0 && memcmp(got, j->old_sha, 32) == 0) {
            char bak[PATHLEN];
            snprintf(bak, sizeof(bak), "%s/%04d/%s", cfg->bak_root, j->run_id, rel);
            mkdir_parent(cfg, bak);
            if (write_verified(cfg, bak, b, n, got, "backup") < 0) {
                free(b);
                cfg->log("RECOVER FAILED %s: backup failed\n", rel);
                return -1;
            }
        }
        free(b);
    }
    b = NULL;
    r = cfg->fs->read_all(cfg->fs->ctx, tmp, &b, &n, SYNC_MAX_FILE);
    if (r == 0) {
        sha256(b, n, got);
        if (memcmp(got, j->sha, 32) != 0)
            r = -100;
    }
    if (r == 0 && have)
        r = cfg->fs->remove(cfg->fs->ctx, dst);
    if (r == 0) {
        if (cfg->fs->rename(cfg->fs->ctx, tmp, dst) < 0)
            r = cfg->fs->write_all(cfg->fs->ctx, dst, b, n);
        if (r == 0)
            r = verify_file(cfg, dst, j->sha, n);
    }
    free(b);
    if (r < 0) {
        cfg->log("RECOVER FAILED %s (%d)\n", rel, r);
        return -1;
    }
    cfg->fs->remove(cfg->fs->ctx, tmp); /* only left if rename failed */
    cfg->log("RECOVER %s\n", rel);
    (*fixed)++;
    return 0;
}

int sync_recover(const sync_cfg_t *cfg)
{
    char jp[PATHLEN], dst[PATHLEN], tmp[PATHLEN + 16];
    uint8_t *b = NULL;
    uint32_t n = 0, i = 0;
    int r, fixed = 0, left = 0;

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
        char rel[MANIFEST_MAX_PATH], extra[160];
        jent_t j;
        uint32_t l = journal_line(b, n, &i, rel, sizeof(rel));

        memset(&j, 0, sizeof(j));
        if (i < n && b[i] == ':') {
            uint32_t el = journal_line(b, n, &i, extra, sizeof(extra));
            journal_hashes(extra, el, &j);
        }
        if (l == 0 || manifest_path_ok(rel) < 0 || strlen(cfg->dst_root) + l + 2 > PATHLEN - 16)
            continue;
        join(dst, cfg->dst_root, rel);
        snprintf(tmp, sizeof(tmp), "%s.sync-tmp", dst);
        if (j.has_sha) {
            if (recover_one(cfg, rel, dst, tmp, &j, &fixed) < 0)
                left++;
            continue;
        }
        /* staged files were checked before the journal was written, so one
         * whose live file is gone can go in its place */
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
    if (left) {
        cfg->log("WARNING: %d file(s) of the cut-off sync not finished, trying again at the next start\n", left);
        return SYNC_INCOMPLETE;
    }
    cfg->fs->remove(cfg->fs->ctx, jp);
    return fixed;
}

static int write_journal(const sync_cfg_t *cfg, const manifest_t *m, const ent_state_t *st, int run_id)
{
    /* per file: the path line and the ':' line of two hashes and a run id */
    static char txt[MANIFEST_MAX_ENTRIES * (MANIFEST_MAX_PATH + 1 + 150)];
    char jp[PATHLEN], hx[65], hx_old[65];
    size_t len = 0;
    int i;
    for (i = 0; i < m->count; i++) {
        if (st[i].st != ST_STAGED)
            continue;
        sha256_hex(m->e[i].sha, hx);
        len += (size_t)snprintf(&txt[len], sizeof(txt) - len, "%s\n:%s", m->e[i].path, hx);
        if (st[i].have_old) {
            sha256_hex(st[i].old_sha, hx_old);
            len += (size_t)snprintf(&txt[len], sizeof(txt) - len, " %s %d", hx_old, run_id);
        }
        len += (size_t)snprintf(&txt[len], sizeof(txt) - len, "\n");
    }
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
    int i, j, staged = 0, run_id = 0, pending;

    memset(res, 0, sizeof(*res));
    memset(st, 0, sizeof(st));
    journal_path(cfg, jp);
    /* a cut-off run that sync_recover could not finish */
    pending = !cfg->dry_run && path_exists(cfg, jp);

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
        /* the pending journal may need these temp files */
        if (!pending)
            drop_staged(cfg, res, m, st);
        if (!cfg->dry_run)
            cfg->log("Nothing changed: %d file(s) failed, %d staged file(s) discarded\n", res->fail, staged);
        return -1;
    }
    if (cfg->dry_run)
        return 0;
    if (staged == 0) {
        if (pending)
            cfg->fs->remove(cfg->fs->ctx, jp); /* every file is right by now */
        store_serial(cfg, m);
        return 0;
    }

    /* 2. commit, with a journal so a cut-off run can be finished */
    for (i = 0; i < m->count && run_id == 0; i++)
        if (st[i].st == ST_STAGED && st[i].have_old)
            run_id = sync_next_run_id(cfg);
    if (run_id < 0) {
        if (!pending)
            drop_staged(cfg, res, m, st);
        cfg->log("Nothing changed: cannot list %s (%d)\n", cfg->bak_root, run_id);
        res->fail++;
        return -1;
    }
    if (write_journal(cfg, m, st, run_id) < 0) {
        if (!pending)
            drop_staged(cfg, res, m, st);
        cfg->log("Nothing changed: cannot write the commit journal in %s\n", cfg->bak_root);
        res->fail++;
        return -1;
    }
    cfg->log("All %d changed file(s) staged and checked, swapping them in\n", staged);
    if (cfg->progress)
        cfg->progress(1, 0, staged);
    for (i = 0; i < m->count; i++) {
        if (st[i].st != ST_STAGED)
            continue;
        if (commit_one(cfg, res, &m->e[i], &st[i], run_id) == 0) {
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
    store_serial(cfg, m);
    return 0;
}

/* ---- cover art ---- */

#define COVER_CHUNK (2 * COVERPACK_MAX) /* written and checked at a time */

/* How many covers of pack are in the file at path. */
static int covers_present(const sync_cfg_t *cfg, const char *path, const coverpack_t *pack, uint8_t *buf)
{
    int size = cfg->fs->size(cfg->fs->ctx, path), n = 0;
    uint32_t have = size < 0 ? 0 : (uint32_t)size;

    if (have < COVERPACK_HEADER ||
        cfg->fs->read_at(cfg->fs->ctx, path, 0, buf, COVERPACK_HEADER) != COVERPACK_HEADER || !coverpack_is(pack, buf))
        return 0;
    while (n < pack->count && pack->covers[n].offset + pack->covers[n].length <= have)
        n++;
    /* a run can be cut off before it checked the last chunk, so write that again */
    if (n < pack->count)
        while (n > 0 && have - pack->covers[n - 1].offset <= COVER_CHUNK)
            n--;
    return n;
}

/* Copies len bytes of the cover file that hold covers first to next - 1, or
 * the header when there are none. buf holds two chunks. 0 = ok. */
static int copy_covers(const sync_cfg_t *cfg, const char *src, const char *dst, const coverpack_t *pack, int first,
                       int next, uint32_t start, uint32_t len, uint8_t *buf)
{
    const cover_t *c = pack->covers;
    uint8_t *back = buf + COVER_CHUNK, got[32];
    int i, r;

    r = cfg->fs->read_at(cfg->fs->ctx, src, start, buf, len);
    if (r != (int)len) {
        cfg->log("FAIL covers: cannot read %s (%d)\n", src, r);
        return -1;
    }
    if (start == 0 && !coverpack_is(pack, buf)) {
        cfg->log("FAIL covers: %s is not the one in the index\n", src);
        return -1;
    }
    for (i = first; i < next; i++) {
        sha256(buf + (c[i].offset - start), c[i].length, got);
        if (memcmp(got, c[i].sha, 32) != 0) {
            cfg->log("FAIL cover %s: sha256 mismatch\n", c[i].name);
            return -1;
        }
        if (cfg->progress)
            cfg->progress(2, i + 1, pack->count);
    }
    r = cfg->fs->write_at(cfg->fs->ctx, dst, start, buf, len);
    if (r < 0) {
        cfg->log("FAIL covers: cannot write %s (%d)\n", dst, r);
        return -1;
    }
    if (cfg->fs->read_at(cfg->fs->ctx, dst, start, back, len) != (int)len || memcmp(buf, back, len) != 0) {
        cfg->log("FAIL covers: read-back of %s MISMATCH\n", dst);
        cfg->fs->remove(cfg->fs->ctx, dst); /* the next run would trust it */
        return -1;
    }
    return 0;
}

int sync_covers(const sync_cfg_t *cfg, const char *index_path, const char *src, const char *dst, sync_result_t *res)
{
    /* aligned, so the PS2 reads and writes whole sectors */
    static uint8_t buf[2 * COVER_CHUNK] __attribute__((aligned(64)));
    uint8_t *text = NULL;
    uint32_t len = 0;
    coverpack_t pack = {0};
    int n, next, r;

    memset(res, 0, sizeof(*res));
    r = cfg->fs->read_all(cfg->fs->ctx, index_path, &text, &len, COVERPACK_INDEX_MAX);
    if (r == SYNC_ENOENT)
        return 0; /* no covers published */
    if (r == 0) {
        /* make it a string */
        uint8_t *p = realloc(text, len + 1);
        r = -1;
        if (p) {
            text = p;
            text[len] = '\0';
            r = coverpack_parse((char *)text, &pack);
        }
    }
    if (r < 0) {
        cfg->log("FAIL covers: cannot use %s (%d)\n", index_path, r);
        res->fail = 1;
        goto out;
    }
    n = covers_present(cfg, dst, &pack, buf);
    res->skip = n;
    if (cfg->dry_run) {
        res->would = pack.count - n;
    } else if (n < pack.count) {
        if (cfg->progress)
            cfg->progress(2, n, pack.count);
        if (n == 0)
            r = copy_covers(cfg, src, dst, &pack, 0, 0, 0, COVERPACK_HEADER, buf);
        for (; r == 0 && n < pack.count; n = next) {
            uint32_t start = pack.covers[n].offset, size = 0;
            for (next = n; next < pack.count; next++) {
                uint32_t end = pack.covers[next].offset + pack.covers[next].length;
                if (end - start > COVER_CHUNK)
                    break;
                size = end - start;
            }
            r = copy_covers(cfg, src, dst, &pack, n, next, start, size, buf);
            if (r == 0)
                res->ok += next - n;
        }
        if (r < 0)
            res->fail = 1;
    }
    cfg->log("Covers: %d new, %d already here%s\n", cfg->dry_run ? res->would : res->ok, res->skip,
             cfg->dry_run ? " (dry run)" : "");
out:
    coverpack_free(&pack);
    free(text);
    return res->fail ? -1 : 0;
}
