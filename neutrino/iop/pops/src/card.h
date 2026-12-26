#ifndef CARD_H
#define CARD_H

/* The driver's settings: one line of module arguments, e.g.
 * "ip=192.168.1.10 mask=255.255.255.0 gw=192.168.1.1 server=192.168.1.2:62977 key=<32 hex digits>" */
#define CARD_CONFIG      "/POPSTARTER/UDPFS.CFG"
#define CARD_CONFIG_SIZE 240 /* longest line, with its NUL */
#define CARD_MAX_ARGS    8

/* Reads the settings from the first memory card that has them, or takes the
 * ones kept in memory when the cards can't be read. See card.c.
 * Returns their length, 0 if there are none. */
int card_read_config(char text[CARD_CONFIG_SIZE]);

/* Splits text in place into argv[1..], as a module gets its arguments.
 * Returns argc. argv[0] is not set. */
int card_split_args(char *text, char *argv[CARD_MAX_ARGS]);

#endif
