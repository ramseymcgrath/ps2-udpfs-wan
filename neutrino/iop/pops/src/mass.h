#ifndef MASS_H
#define MASS_H

/* Adds the "mass" device. Its files are the server's.
 * Returns 0, or a negative number if it can't be added. */
int mass_init(void);

/* Lets requests through to the server. They wait until this is called, and
 * fail if there is no connection. */
void mass_ready(void);

/* Waits until a game is done saving (no write for half a second). Gives up
 * after 5 seconds, as writes don't return without a connection. */
void mass_wait_writes(void);

#endif
