/* ps2sync engine: platform independent. The PS2 build plugs in fileXio
 * (vfs_ps2.c), the host tests plug in an in-memory fake (tests/fakefs.c). */
#ifndef PS2SYNC_SYNC_H
#define PS2SYNC_SYNC_H

#include <stdint.h>

#include "manifest.h"

/* Largest file synced. A run holds at most two copies of one file in EE RAM
 * (32 MB, shared with ps2sync and its heap). */
#define SYNC_MAX_FILE (8u * 1024u * 1024u)
#define SYNC_ENOENT   (-2) /* vfs read_all: file does not exist */

typedef struct vfs {
    void *ctx;
    /* Whole file into a malloc'd buffer (caller free()s it).
     * 0 = ok, SYNC_ENOENT = missing, other < 0 = error. */
    int (*read_all)(void *ctx, const char *path, uint8_t **buf, uint32_t *len, uint32_t max);
    /* Create/truncate, write all, close. 0 = ok. */
    int (*write_all)(void *ctx, const char *path, const uint8_t *buf, uint32_t len);
    /* Part of a file. Returns the bytes read, less than len at the end of the file, or < 0. */
    int (*read_at)(void *ctx, const char *path, uint32_t off, uint8_t *buf, uint32_t len);
    /* Writes at off, which can be past the end, and closes. off 0 creates/truncates. 0 = ok. */
    int (*write_at)(void *ctx, const char *path, uint32_t off, const uint8_t *buf, uint32_t len);
    /* Size of a file, or < 0. */
    int (*size)(void *ctx, const char *path);
    int (*remove)(void *ctx, const char *path);
    int (*rename)(void *ctx, const char *from, const char *to);
    /* 0 = created or already a directory. */
    int (*mkdir)(void *ctx, const char *path);
    /* Calls cb for each entry of dir. < 0 if dir cannot be opened. */
    int (*list)(void *ctx, const char *dir, void (*cb)(void *u, const char *name, int is_dir), void *u);
} vfs_t;

typedef void (*sync_log_fn)(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

typedef struct {
    vfs_t *fs;
    sync_log_fn log;
    const char *src_root; /* "udpfs:/NEUTRINO-V2"  */
    const char *dst_root; /* "mass0:/neutrino"     */
    const char *bak_root; /* "mass0:/neutrino-bak" */
    int dry_run;
    /* The udpfs key (SYNC_KEY_LEN bytes), or NULL. With a key the manifest
     * must have a valid MANIFEST.sig (HMAC, hmac.h) or nothing is synced, so
     * the files' sha256 sums all come from someone who has the key. */
    const uint8_t *key;
    /* Optional: called as sync_run checks files (phase 0) and swaps the
     * changed ones in (phase 1), and as sync_covers copies covers (phase 2),
     * with done of total so far. */
    void (*progress)(int phase, int done, int total);
} sync_cfg_t;

typedef struct {
    int ok, skip, fail, would; /* would = dry run: would copy */
    int run_id;                /* backup dir number used, 0 = none made */
} sync_result_t;

typedef enum { ACT_SKIP, ACT_COPY } sync_action_t;

/* The skip/copy decision: SKIP only if the destination exists and its
 * sha256 equals the manifest's. */
sync_action_t sync_decide(int dest_exists, const uint8_t dest_sha[32], const uint8_t want[32]);

/* Next backup run id: 1 + the largest all-digit directory name in bak_root
 * (1 if bak_root is missing or empty). */
int sync_next_run_id(const sync_cfg_t *cfg);

/* Fetch src_root/MANIFEST.txt and MANIFEST.sha256 (and MANIFEST.sig with
 * a key), check them and parse the manifest. With a key the manifest also
 * needs a serial no lower than the one last accepted on this drive
 * (bak_root/serial), so an old signed set cannot be replayed. Returns 0, or
 * logs why it failed and returns < 0. Nothing is written. */
int sync_load_manifest(const sync_cfg_t *cfg, manifest_t *m);

/* The serial last accepted on this drive (0 = none yet). */
uint32_t sync_stored_serial(const sync_cfg_t *cfg);

/* Call this before any network use. If a run was cut off while swapping files
 * in (bak_root/commit.journal), it puts each checked staged file whose live
 * file is missing in place, so the drive is never left without one. Returns the
 * number fixed (0 = nothing to do), < 0 on a read error. */
int sync_recover(const sync_cfg_t *cfg);

/*
 * Bring the drive in line with the manifest, as one set:
 *   1. stage: every file that differs is fetched, checked against the
 *      manifest and written next to the live one as <file>.sync-tmp (read
 *      back and checked). Nothing else is written. If any file fails here,
 *      the temp files are removed and nothing changes.
 *   2. commit: a journal lists the staged files. Then each live file is
 *      backed up (bak_root/NNNN/) and replaced by its temp file (checked
 *      again). If one fails, the files already replaced are restored from
 *      their backups, so the drive keeps the old set.
 * A run cut off during the commit is finished by sync_recover at the next
 * start, then by the next run (ps2sync itself is never in the set).
 * On success the manifest's serial is stored.
 * Returns 0 when the drive matches the manifest (or would, in a dry run).
 * res->ok counts files replaced, res->fail files that stopped the run.
 */
int sync_run(const sync_cfg_t *cfg, const manifest_t *m, sync_result_t *res);

/* Cover art. index_path is the index of the cover file (coverpack.h), which
 * should be a file the manifest already verified. Copies the part of the cover
 * file src that dst doesn't have yet, a chunk at a time. Every cover is checked
 * against its sha256 before it is written, and each chunk is read back. After a
 * cut-off run, the next one goes on from there. A file that was built again is
 * copied from the start. Progress is phase 2.
 * res: ok = copied, skip = already there, would = dry run, fail = stopped.
 * 0 = ok or no index, -1 = stopped. */
int sync_covers(const sync_cfg_t *cfg, const char *index_path, const char *src, const char *dst, sync_result_t *res);

#endif
