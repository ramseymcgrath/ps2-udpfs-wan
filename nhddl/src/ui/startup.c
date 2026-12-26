#include "ui/startup.h"
#include "ui/scene.h"
#include <gsKit.h>
#include <kernel.h>

#define KEEPOUT 20
#define BAR_WIDTH 300
#define BAR_HEIGHT 4

// The main thread has a higher priority than the one that draws, so it can change this while a frame is being
// drawn. changes tells the thread that its copy is part old and part new
static StartupScreen shown;
static volatile unsigned int changes;

#define THREAD_STACK_SIZE 0x4000
static uint8_t threadStack[THREAD_STACK_SIZE] __attribute__((aligned(16)));
static int threadID = -1;
static int stoppedSema;
static volatile int stopping;

static void drawBar(int y, int done, int total) {
  int x = (gsGlobal->Width - BAR_WIDTH) / 2;
  int end = x + BAR_WIDTH * (done < total ? done : total) / total;
  drawRect(x, y, x + BAR_WIDTH, y + BAR_HEIGHT, 0, AccentDimColor);
  drawGlow((x + end) / 2.0f, y + BAR_HEIGHT / 2, (end - x) / 2.0f + 16, 14, GlowColor);
  drawRect(x, y, end, y + BAR_HEIGHT, 0, AccentColor);
  // A light at the end that breathes, so a long file doesn't look stuck
  int size = 14 + pulse(60, 8);
  drawGlow(end, y + BAR_HEIGHT / 2, size, size, CoverGlowColor);
}

static void drawHints(const StartupScreen *screen, int y) {
  const int gap = 28, space = 5;
  int width = -gap;
  for (int i = 0; i < screen->hintCount; i++)
    width += gap + getIconWidth(screen->hints[i].icon) + space + getLineWidth(screen->hints[i].label);
  int x = (gsGlobal->Width - width) / 2, bottom = y + getFontLineHeight();
  for (int i = 0; i < screen->hintCount; i++) {
    drawIconWindow(x, y, 0, bottom, 0, TextureColor, ALIGN_VCENTER, screen->hints[i].icon);
    x += getIconWidth(screen->hints[i].icon) + space;
    drawText(x, y, 0, 0, 0, HeaderTextColor, screen->hints[i].label);
    x += getLineWidth(screen->hints[i].label) + gap;
  }
}

void drawStartup(const StartupScreen *screen) {
  int lh = getFontLineHeight();
  int x1 = KEEPOUT + 10, x2 = gsGlobal->Width - x1;
  int y = gsGlobal->Height - KEEPOUT - 4 * lh, floorY = y - 10;
  drawSkyline(floorY);
  drawTextWindow(x1, KEEPOUT, x2, 0, 0, HeaderTextColor, ALIGN_LEFT, screen->left);
  drawTextWindow(x1, KEEPOUT, x2, 0, 0, HeaderTextColor, ALIGN_RIGHT, screen->right);
  drawLogo((gsGlobal->Width - getLogoWidth()) / 2, gsGlobal->Height / 8, 2);

  if (screen->problemCount) {
    int height = screen->problemCount * lh, top = floorY - 8 - height;
    drawShade(gsGlobal->Width / 2, top + height / 2, gsGlobal->Width * 0.75f, height * 1.5f + lh, 0x78);
    for (int i = 0; i < screen->problemCount; i++)
      drawTextWindow(x1, top + i * lh, x2, 0, 0, screen->problems[i].color, ALIGN_HCENTER, screen->problems[i].text);
  }

  drawTextWindow(0, y, gsGlobal->Width, 0, 0, screen->statusColor, ALIGN_HCENTER, screen->status);
  y += lh;
  if (screen->total > 0) {
    drawBar(y + 5, screen->done, screen->total);
    y += BAR_HEIGHT + 10;
  }
  drawTextWindow(x1, y, x2, gsGlobal->Height, 0, screen->detailColor, ALIGN_HCENTER, screen->detail);
  if (screen->hintCount)
    drawHints(screen, y + 3 * lh / 2);
}

static void startupThread(void *arg) {
  static StartupScreen screen;
  const char *gameID = arg;
  while (!stopping) {
    unsigned int before;
    do {
      before = changes;
      asm volatile("" ::: "memory"); // Keeps the compiler from moving the copy out from between the two reads
      screen = shown;
      asm volatile("" ::: "memory");
    } while (before != changes);
    gsKit_TexManager_nextFrame(gsGlobal);
    stepScene();
    drawStartup(&screen);
    if (gameID)
      drawGameID(gameID);
    gameID = NULL;
    gsKit_queue_exec(gsGlobal);
    gsKit_finish();
    gsKit_sync_flip(gsGlobal);
  }
  SignalSema(stoppedSema);
  // stopStartup removes the thread
  SleepThread();
}

int startStartup(const char *gameID) {
  if (!gsGlobal || threadID >= 0)
    return -1;
  ee_sema_t semaphore = {.init_count = 0, .max_count = 1};
  if ((stoppedSema = CreateSema(&semaphore)) < 0)
    return stoppedSema;
  stopping = 0;

  ee_thread_t thread = {
      .func = startupThread,
      .stack = threadStack,
      .stack_size = THREAD_STACK_SIZE,
      .gp_reg = &_gp,
      .initial_priority = 2,
  };
  threadID = CreateThread(&thread);
  if (threadID >= 0 && StartThread(threadID, (void *)gameID) >= 0)
    return 0;
  if (threadID >= 0)
    DeleteThread(threadID);
  DeleteSema(stoppedSema);
  threadID = -1;
  return -1;
}

void showStartup(const StartupScreen *screen) {
  shown = *screen;
  changes++;
}

void stopStartup(void) {
  if (threadID < 0)
    return;
  stopping = 1;
  WaitSema(stoppedSema);
  TerminateThread(threadID);
  DeleteThread(threadID);
  DeleteSema(stoppedSema);
  threadID = -1;
}
