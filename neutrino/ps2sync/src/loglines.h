#ifndef LOGLINES_H
#define LOGLINES_H

/*
 * What the startup screen shows of the log: its newest line, and the last few
 * that say what went wrong. The whole log goes to udptty.
 */
#define LOGLINES_LEN      96
#define LOGLINES_PROBLEMS 4

typedef struct {
    char part[LOGLINES_LEN]; /* a line still without its newline */
    char last[LOGLINES_LEN];
    struct {
        char text[LOGLINES_LEN];
        int is_error; /* 0 = a warning */
    } problem[LOGLINES_PROBLEMS]; /* oldest first */
    int problems;
} loglines_t;

/* Adds logged text: a piece of a line, or one or more whole lines. */
void loglines_add(loglines_t *l, const char *text);

#endif
