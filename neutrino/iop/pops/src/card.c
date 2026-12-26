/*
 * The driver's settings, from a memory card.
 *
 * POPStarter loads its drivers twice, before and after an IOP reset, and the
 * cards can only be read the first time. So the first load keeps the settings
 * in memory that the reset doesn't clear, and the second one uses and wipes
 * them. The reset or another module may overwrite a copy, so there are three.
 *
 * This way of getting past the reset, and the three places in memory that
 * survive it, are from UDPFS Assault, Copyright (c) 2026 Okeanos, licensed
 * under the Academic Free License version 2.0. Written anew for one file.
 */
#include <ioman.h>
#include <stdint.h>
#include <string.h>
#include <sysmem.h>

#include "card.h"

#define NO_DEVICE   (-19) /* open: there is no driver for the cards */
#define KEPT_COPIES 3
#define KEPT_MAGIC  0x47464355u
#ifndef KEPT_WINDOW
#define KEPT_WINDOW(i) (0x1D0000 + (i) * 0x10000)
#endif

typedef struct
{
    uint32_t magic;
    uint32_t hash;
    uint32_t length;
    char text[256 - 12];
} kept_t;

typedef char config_fits_check[CARD_CONFIG_SIZE <= sizeof(((kept_t *)0)->text) ? 1 : -1];

/* FNV-1a hash of the length and text, different for each copy */
static uint32_t kept_hash(const kept_t *k, int copy)
{
    uint32_t i, h = (2166136261u ^ (k->length + ((uint32_t)copy << 16))) * 16777619u;
    for (i = 0; i < k->length; i++)
        h = (h ^ (uint8_t)k->text[i]) * 16777619u;
    return h;
}

static void keep(const char *text, int length)
{
    int i;
    for (i = 0; i < KEPT_COPIES; i++) {
        kept_t *k = (kept_t *)KEPT_WINDOW(i);
        if (AllocSysMemory(ALLOC_ADDRESS, sizeof(*k), k) == NULL)
            continue; /* in use */
        memset(k, 0, sizeof(*k));
        k->length = length;
        memcpy(k->text, text, length);
        k->hash = kept_hash(k, i);
        k->magic = KEPT_MAGIC;
    }
}

static int take_kept(char *text)
{
    int i, length = 0;
    for (i = 0; i < KEPT_COPIES; i++) {
        kept_t *k = (kept_t *)KEPT_WINDOW(i);
        if (k->magic != KEPT_MAGIC || k->length >= CARD_CONFIG_SIZE || k->hash != kept_hash(k, i))
            continue; /* it may be another module's memory now */
        if (length == 0) {
            length = k->length;
            memcpy(text, k->text, length);
        }
        memset(k, 0, sizeof(*k));
    }
    return length;
}

int card_read_config(char text[CARD_CONFIG_SIZE])
{
    static const char *const paths[] = {"mc0:" CARD_CONFIG, "mc1:" CARD_CONFIG};
    int i, fd, length = 0;

    for (i = 0; i < 2 && length == 0; i++) {
        fd = open(paths[i], FIO_O_RDONLY);
        if (fd == NO_DEVICE) {
            length = take_kept(text);
            text[length] = 0;
            return length;
        }
        if (fd < 0)
            continue;
        length = read(fd, text, CARD_CONFIG_SIZE);
        close(fd);
        if (length < 0 || length == CARD_CONFIG_SIZE)
            length = 0;
    }
    keep(text, length); /* even when there are none, so an old copy isn't used */
    text[length] = 0;
    return length;
}

int card_split_args(char *text, char *argv[CARD_MAX_ARGS])
{
    int argc = 1;
    for (;;) {
        while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n')
            *text++ = 0;
        if (*text == 0 || argc == CARD_MAX_ARGS)
            return argc;
        argv[argc++] = text;
        while (*text != 0 && *text != ' ' && *text != '\t' && *text != '\r' && *text != '\n')
            text++;
    }
}
