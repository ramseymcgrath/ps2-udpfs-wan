#include <stdio.h>
#include <string.h>

#include "loglines.h"
#include "plays.h"
#include "screen.h"
#include "ui/scene.h"
#include "ui/startup.h"

static StartupScreen g_screen;
static loglines_t g_log;
static int g_ready;

void screen_start(const char *rev)
{
    snprintf(g_screen.left, sizeof(g_screen.left), "ps2sync %s", rev);
    g_screen.statusColor = TextBrightColor;
    g_screen.detailColor = HeaderTextColor;
    if (initScreen(0) != 0)
        return;
    initScene();
    g_ready = 1;
    screen_resume();
}

void screen_stop(void)
{
    stopStartup();
}

void screen_resume(void)
{
    if (!g_ready)
        return;
    showStartup(&g_screen);
    startStartup(NULL);
}

void screen_status(const char *status, const char *detail)
{
    snprintf(g_screen.status, sizeof(g_screen.status), "%s", status);
    snprintf(g_screen.detail, sizeof(g_screen.detail), "%s", detail);
    g_screen.total = 0;
    g_screen.hintCount = 0;
    showStartup(&g_screen);
}

void screen_log(const char *text)
{
    int i;
    loglines_add(&g_log, text);
    snprintf(g_screen.detail, sizeof(g_screen.detail), "%s", g_log.last);
    g_screen.problemCount = g_log.problems;
    for (i = 0; i < g_log.problems; i++) {
        snprintf(g_screen.problems[i].text, sizeof(g_screen.problems[i].text), "%s", g_log.problem[i].text);
        g_screen.problems[i].color = g_log.problem[i].is_error ? ErrorTextColor : WarnTextColor;
    }
    showStartup(&g_screen);
}

void screen_progress(int phase, int done, int total)
{
    if (phase == 0)
        snprintf(g_screen.status, sizeof(g_screen.status), "Looking for updates");
    else if (phase == 1)
        snprintf(g_screen.status, sizeof(g_screen.status), "Updating %d of %d", done < total ? done + 1 : total, total);
    else
        snprintf(g_screen.status, sizeof(g_screen.status), "Getting covers: %d of %d", done, total);
    g_screen.done = done;
    g_screen.total = total;
    showStartup(&g_screen);
}

void screen_buttons(int which)
{
    memset(g_screen.hints, 0, sizeof(g_screen.hints));
    g_screen.hints[0].icon = ICON_CROSS;
    g_screen.hints[0].label = which == SCREEN_ASK ? "Update" : "Exit";
    g_screen.hintCount = 1;
    if (which == SCREEN_ASK) {
        g_screen.hints[1].icon = ICON_CIRCLE;
        g_screen.hints[1].label = "Only check";
        g_screen.hints[2].icon = ICON_TRIANGLE;
        g_screen.hints[2].label = "Exit";
        g_screen.hintCount = 3;
    }
    showStartup(&g_screen);
}

void screen_plays(uint8_t *text, uint32_t len)
{
    uint8_t heights[SKYLINE_MAX];
    FILE *file = g_ready ? fmemopen(text, len, "r") : NULL;
    PlayEntry *plays;
    if (!file)
        return;
    plays = readPlays(file);
    fclose(file);
    setSkyline(heights, playHeights(plays, heights, SKYLINE_MAX));
    freePlays(plays);
}
