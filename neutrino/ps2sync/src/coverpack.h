/* The cover file: every cover in one file, made on the server by
 * scripts/mkcovers.py. NHDDL reads it too. The PS2's drive drivers search a
 * folder from the start for every file they open, so with one file per cover
 * that takes longer than the download.
 *
 * covers.pak: "nhddl covers <id>\n" padded with zeros to COVERPACK_HEADER,
 * then the PNG files, each at a multiple of COVERPACK_ALIGN. New ones are only
 * added at the end. The id changes when the file is built again.
 *
 * coverpack.idx: "# covers <id>\n", then a line for each cover in the order of
 * the file: "<sha256 hex> <offset> <length> <name>\n". Names can have spaces, as
 * those of PS1 games do. It is part of the signed set. */
#ifndef PS2SYNC_COVERPACK_H
#define PS2SYNC_COVERPACK_H

#include <stdint.h>

#define COVERPACK_HEADER    512
#define COVERPACK_ALIGN     512
#define COVERPACK_MAX       (1024u * 1024u) /* biggest cover */
#define COVERPACK_INDEX_MAX (1024u * 1024u)
#define COVERPACK_NAME_MAX  128 /* with the terminator */

typedef struct {
    const char *name;
    uint32_t offset, length;
    uint8_t sha[32];
} cover_t;

typedef struct {
    char id[33];
    cover_t *covers;
    int count;
} coverpack_t;

/* Parses an index. Changes text, and the names point into it. 0 = ok, -1 = damaged. */
int coverpack_parse(char *text, coverpack_t *pack);
void coverpack_free(coverpack_t *pack);

/* 1 if this is the start of the cover file that pack describes. */
int coverpack_is(const coverpack_t *pack, const uint8_t header[COVERPACK_HEADER]);

#endif
