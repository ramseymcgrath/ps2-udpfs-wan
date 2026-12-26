#ifndef SCREEN_H
#define SCREEN_H

#include <stdint.h>

/*
 * The screen: NHDDL's startup screen (nhddl/src/ui), so that ps2sync and the
 * NHDDL it starts look like one program. It moves in a thread of its own and
 * nothing here waits for it. Without a working screen these do nothing.
 */
void screen_start(const char *rev);
/* Stops drawing. The last picture stays, also while the next program loads. */
void screen_stop(void);
/* After screen_stop */
void screen_resume(void);

/* What is going on, in a few words. Hides the progress bar and the buttons. */
void screen_status(const char *status, const char *detail);
/* Logged text: its last line is shown as the detail, and problems stay on. */
void screen_log(const char *text);
/* sync_cfg_t's progress */
void screen_progress(int phase, int done, int total);

/* The buttons to press, under the detail */
enum { SCREEN_ASK, SCREEN_EXIT };
void screen_buttons(int which);

/* Turns the towers into the games played, from the text of NHDDL's plays.txt */
void screen_plays(uint8_t *text, uint32_t len);

#endif
