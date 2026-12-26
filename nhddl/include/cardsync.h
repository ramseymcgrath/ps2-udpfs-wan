#ifndef _CARDSYNC_H_
#define _CARDSYNC_H_

#include "target.h"

typedef enum {
  CARD_KEEP = 0,
  CARD_DOWNLOAD, // The server's card replaces the one on the drive
  CARD_UPLOAD,   // The drive's card replaces the one on the server
  CARD_ASK,      // Both have new saves
} CardAction;

// Compares the SHA-256 of a card on the server, on the drive and when both were last the same.
// An empty string is a card that is missing or has no saves.
CardAction chooseCardAction(const char *server, const char *local, const char *synced);

// Makes the memory cards on the UDPFS server and on the PS2's drive the same.
// With only set, syncs just that title's cards and leaves problems and questions for the next start.
// titles can be NULL if only is set.
void syncCards(TargetList *titles, Target *only);

// Remembers that the title is about to run from the drive and can change its cards.
// Neutrino doesn't reliably update the time of a card file.
void markCardsPlayed(Target *target);

#endif
