#include "cheats.h"
#include "vmc.h"
#include "common.h"
#include "devices/devices.h"
#include "dprintf.h"
#include "neutrino.h"
#include "options.h"
#include "plays.h"
#include "ui/args.h"
#include "ui/graphics.h"
#include "ui/pad.h"
#include "ui/ui.h"
#include <dmaKit.h>
#include <gsKit.h>
#include <gsToolkit.h>
#include <kernel.h>
#include <libpad.h>
#include <malloc.h>
#include <ps2sdkapi.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <timer.h>

#define DIV_ROUND(n, d) (n + (d - 1)) / d

// Assuming 140x200 cover art
#define COVER_ART_RES_W 140
#define COVER_ART_RES_H 200

void closeUI();
int uiLoop(TargetList *titles);
int uiTitleOptionsLoop(Target *title);
int uiArgumentListLoop(Target *target, ArgumentList *titleArguments);
int uiCheatListLoop(Target *target, ArgumentList *titleArguments);
static void drawTitleList(TargetList *titles, Target *selected, int maxTitlesPerPage, GSTEXTURE *selectedTitleCover, const char *order);
void uiLaunchTitle(Target *target, ArgumentList *arguments);
void drawGameID(const char *game_id);
int createSplashThread();
void uiSplashThread();
void closeUISplashThread();

GSGLOBAL *gsGlobal;
static GSTEXTURE *coverTexture;
// Cover art loads once the selection has stayed put this many frames. Held
// up/down repeats slower than this (0.3 s), so each title's cover still shows
// while scrolling. Held L1/R1 pages faster and skips the covers in between
#define COVER_SETTLE_FRAMES 6
#define SCROLL_REPEAT_NTSC 18
#define SCROLL_REPEAT_PAL 15
// Server cover reads are timed. When they average over COVER_SLOW_MS, covers
// that aren't in memory or on the HDD only load once the selection has also
// waited out a full scroll step, so a held D-pad never stalls on the server.
// Reads after stopping keep the average current, so it recovers on its own
#define COVER_SLOW_MS 80
#define COVER_NET_WAIT_FRAMES SCROLL_REPEAT_NTSC
static int coverNetMs = -1; // running average, -1 until the first read
static int coverPending; // selection moved, cover not loaded yet
static int coverFresh;   // a cover just loaded, start its slide-in
static char lineBuffer[255];

// Path relative to storage device mountpoint.
// Used to load cover art
static const char artPath[] = "/ART";

// Cover art sprite coordinates
// Initialized during uiInit from screen width and height
static int coverArtX2;
static int coverArtY2;
static int coverArtX1;

static const int keepoutArea = 20;
static const int headerHeight = 20 + keepoutArea;
static const int footerHeight = 40 + keepoutArea;

// Title list text: unselected titles a little dimmer than the selected one
static const uint64_t TitleColor = GS_SETREG_RGBA(0x68, 0x6C, 0x74, 0x80);

// UDPFS status for the title list, read once when the list opens.
// Empty when UDPFS is not in use or its module does not answer.
static char netServer[64];
static char netPS2Address[16];
// Round trip and read speed to the UDPFS server, refreshed by updateNetSpeed
static char netSpeed[32];

// Reads udpfs_ioman's counters. Speed is bytes over the time spent reading
// them, so idle time doesn't count. It holds the last value until at least
// 32 KB more has been read
static void updateNetSpeed() {
  static udpfsLinkStats last;
  static int haveLast;
  static char speed[16];
  udpfsLinkStats now;
  if (!netServer[0] || udpfsGetLinkStats(&now)) {
    netSpeed[0] = '\0';
    return;
  }
  if (haveLast) {
    uint32_t bytes = now.rd_bytes - last.rd_bytes, us = now.rd_us - last.rd_us;
    if (bytes < 32 * 1024 || !us)
      goto show; // keep the previous sample until there is enough new data
    uint32_t kbps = (uint32_t)(((uint64_t)bytes * 1000000u / us) / 1024u);
    if (kbps >= 1024)
      snprintf(speed, sizeof(speed), "%lu.%lu MB/s", (unsigned long)(kbps / 1024), (unsigned long)(kbps % 1024 * 10 / 1024));
    else
      snprintf(speed, sizeof(speed), "%lu KB/s", (unsigned long)kbps);
  }
  last = now;
  haveLast = 1;
show:
  if (!now.connected)
    snprintf(netSpeed, sizeof(netSpeed), "Reconnecting");
  else if (speed[0])
    snprintf(netSpeed, sizeof(netSpeed), "%lu ms  %s", (unsigned long)now.srtt_ms, speed);
  else
    snprintf(netSpeed, sizeof(netSpeed), "%lu ms", (unsigned long)now.srtt_ms);
}

static void initNetStatus() {
  char spec[UDPFS_LEASE_SPEC_LEN];
  netServer[0] = '\0';
  netPS2Address[0] = '\0';
  if (!(LAUNCHER_OPTIONS.mode & MODE_UDPFS) || udpfsGetAddressSpec(spec) < 0)
    return;
  spec[strcspn(spec, ",")] = '\0';
  strlcpy(netPS2Address, spec, sizeof(netPS2Address));
  strlcpy(netServer, LAUNCHER_OPTIONS.udpfsServer[0] ? LAUNCHER_OPTIONS.udpfsServer : "LAN server", sizeof(netServer));
}

//
// Motion: drifting particles, a light sweep, the sliding selection bar
// and the cover art easing in. Only the title list animates (it is
// redrawn every frame anyway).
//
#define PARTICLE_COUNT 28
static struct {
  float x, y, speed;
  uint8_t size, glow;
} particles[PARTICLE_COUNT];
static uint32_t rngState = 0x2468ACE1;
static unsigned int animFrame;

static uint32_t nextRandom() {
  rngState = rngState * 1664525u + 1013904223u;
  return rngState >> 8;
}

static void initParticles() {
  for (int i = 0; i < PARTICLE_COUNT; i++) {
    particles[i].x = nextRandom() % gsGlobal->Width;
    particles[i].y = nextRandom() % gsGlobal->Height;
    particles[i].size = 2 + nextRandom() % 4;
    // Bigger ones are nearer: faster and brighter
    particles[i].speed = 0.1f + particles[i].size * 0.12f;
    particles[i].glow = 0x08 + particles[i].size * 4 + nextRandom() % 8;
  }
}

// Triangle wave from 0 up to amplitude and back, over period frames
static int pulse(int period, int amplitude) {
  int t = animFrame % period;
  int half = period / 2;
  return ((t < half) ? t : period - t) * amplitude / half;
}

static void drawParticles(int move) {
  for (int i = 0; i < PARTICLE_COUNT; i++) {
    if (move) {
      particles[i].y -= particles[i].speed;
      if (particles[i].y < -particles[i].size) {
        particles[i].y = gsGlobal->Height;
        particles[i].x = nextRandom() % gsGlobal->Width;
      }
    }
    float x = particles[i].x, y = particles[i].y;
    drawRect(x, y, x + particles[i].size, y + particles[i].size, 0, GS_SETREG_RGBA(0x50, 0xB0, 0xFF, particles[i].glow));
  }
}

// A wide, slanted band of light that crosses the screen every ~15 seconds
static void drawLightSweep() {
  const int width = 220, slant = 160;
  int span = gsGlobal->Width + width + slant;
  float x = (float)((animFrame * 3 / 4) % span) - width - slant;
  uint64_t clear = GS_SETREG_RGBA(0x40, 0x90, 0xFF, 0x00);
  uint64_t lit = GS_SETREG_RGBA(0x40, 0x90, 0xFF, 0x0C);
  float h = gsGlobal->Height;
  // Two quads: fade in to the middle, fade out after it
  gsKit_prim_quad_gouraud(gsGlobal, x + slant, 0, x + slant + width / 2, 0, x, h, x + width / 2, h, 0, clear, lit, clear, lit);
  gsKit_prim_quad_gouraud(gsGlobal, x + slant + width / 2, 0, x + slant + width, 0, x + width / 2, h, x + width, h, 0, lit, clear, lit, clear);
}

// Draws the header and footer bands: a dark strip with a thin accent line
// facing the content. Lines are 2 pixels high so they hold still on
// interlaced TVs.
static void drawBands(int headerBottom, int footerTop) {
  drawRect(0, 0, gsGlobal->Width, headerBottom, 0, PanelColor);
  drawRect(0, headerBottom, gsGlobal->Width, headerBottom + 2, 0, AccentDimColor);
  drawRect(0, footerTop, gsGlobal->Width, gsGlobal->Height, 0, PanelColor);
  drawRect(0, footerTop - 2, gsGlobal->Width, footerTop, 0, AccentDimColor);
}

// Bands for the title options and argument list screens (two-line header)
static void drawOptionsBands() {
  drawBands(headerHeight + getFontLineHeight() + 4, gsGlobal->Height - footerHeight - getFontLineHeight() / 2 - 6);
}

void initVMode(GSGLOBAL *gsGlobal) {
  switch (LAUNCHER_OPTIONS.vmode) {
  case GS_MODE_NTSC:
    DPRINTF("Forcing NTSC mode\n");
    gsGlobal->Mode = GS_MODE_NTSC;
    gsGlobal->Interlace = GS_INTERLACED;
    gsGlobal->Field = GS_FIELD;
    gsGlobal->Width = 640;
    gsGlobal->Height = 448;
    break;
  case GS_MODE_PAL:
    DPRINTF("Forcing PAL mode\n");
    gsGlobal->Mode = GS_MODE_PAL;
    gsGlobal->Interlace = GS_INTERLACED;
    gsGlobal->Field = GS_FIELD;
    gsGlobal->Width = 640;
    gsGlobal->Height = 512;
    break;
  case GS_MODE_DTV_480P:
    DPRINTF("Forcing 480p mode\n");
    gsGlobal->Mode = GS_MODE_DTV_480P;
    gsGlobal->Interlace = GS_NONINTERLACED;
    gsGlobal->Field = GS_FRAME;
    gsGlobal->Width = 640;
    gsGlobal->Height = 448;
    break;
  default:
  }
}

int uiInit() {
  if (gsGlobal != NULL) {
    DPRINTF("Reinitializing UI\n");
    closeUI();
  }
  gsGlobal = gsKit_init_global();
  initVMode(gsGlobal);
  gsGlobal->PSM = GS_PSM_CT24; // Set color depth to avoid PAL VRAM issues
  gsGlobal->PSMZ = GS_PSMZ_16S;
  gsGlobal->PrimAlphaEnable = GS_SETTING_ON;
  gsGlobal->DoubleBuffering = GS_SETTING_ON;
  // Setup TEST register to ignore fully transparent pixels
  gsGlobal->Test->ATST = 7;    // Set alpha test method to NOTEQUAL (pixels with A not equal to AREF pass)
  gsGlobal->Test->AREF = 0x00; // Set reference value to 0x00 (transparent)
  gsGlobal->Test->AFAIL = 0;   // Don't update buffers when test fails

  dmaKit_init(D_CTRL_RELE_OFF, D_CTRL_MFD_OFF, D_CTRL_STS_UNSPEC, D_CTRL_STD_OFF, D_CTRL_RCYC_8, 1 << DMA_CHANNEL_GIF);

  // Initialize the DMAC
  int res;
  if ((res = dmaKit_chan_init(DMA_CHANNEL_GIF))) {
    DPRINTF("ERROR: Failed to initlize DMAC: %d\n", res);
    return res;
  }

  // Init screen
  gsKit_vram_clear(gsGlobal);
  gsKit_init_screen(gsGlobal);
  gsKit_display_buffer(gsGlobal); // Switch display buffer to avoid garbage appearing on screen
  gsKit_TexManager_init(gsGlobal);
  // Set alpha and mode, clear active buffer
  gsKit_set_primalpha(gsGlobal, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
  gsKit_set_test(gsGlobal, GS_ATEST_ON);
  gsKit_mode_switch(gsGlobal, GS_ONESHOT);
  gsKit_clear(gsGlobal, BGColor);
  initParticles();

  // Initialize resources
  if (initGraphics()) {
    DPRINTF("ERROR: Failed to initialize font\n");
    return -1;
  };

  // Init cover texture
  coverTexture = calloc(sizeof(GSTEXTURE), 1);
  coverArtX2 = (gsGlobal->Width - keepoutArea - 10);
  coverArtY2 = (gsGlobal->Height / 2) + (COVER_ART_RES_H / 2);
  coverArtX1 = coverArtX2 - COVER_ART_RES_W;
  coverTexture->Delayed = 1;

  return 0;
}

// Decoded covers stay in EE memory, so going back to a title never touches
// the disk or the network again. A 140x200 cover is 84-112 KB, so the cache
// tops out around 3.5 MB. Titles without a cover are cached too, so a miss
// isn't fetched from the server again
#define COVER_CACHE_SIZE 32
typedef struct {
  char id[16];
  GSTEXTURE tex; // Mem and Clut belong to the cache
  int missing;
  unsigned int used; // 0 marks a free slot
} CoverCacheEntry;
static CoverCacheEntry coverCache[COVER_CACHE_SIZE];
static unsigned int coverClock;

static CoverCacheEntry *findCover(const char *titleID) {
  for (int i = 0; i < COVER_CACHE_SIZE; i++)
    if (coverCache[i].used && !strncmp(coverCache[i].id, titleID, sizeof(coverCache[i].id)))
      return &coverCache[i];
  return NULL;
}

static void freeCover(CoverCacheEntry *e) {
  free(e->tex.Mem);
  free(e->tex.Clut);
  memset(e, 0, sizeof(*e));
}

static int readCoverPNG(GSTEXTURE *tex, const char *mountpoint, const char *titleID) {
  memset(tex, 0, sizeof(*tex));
  tex->Delayed = 1;
  snprintf(lineBuffer, 255, "%s%s/%s_COV.png", mountpoint, artPath, titleID);
  return gsKit_texture_png(gsGlobal, tex, lineBuffer);
}

static int coverNetSlow() { return coverNetMs > COVER_SLOW_MS; }

// Returns the cache entry for a title, reading the cover if it isn't cached.
// With allowNet unset, a cover that would come from the server isn't read and
// NULL is returned
static CoverCacheEntry *fetchCover(struct DeviceMapEntry *device, const char *titleID, int allowNet) {
  CoverCacheEntry *e = findCover(titleID);
  if (e) {
    e->used = ++coverClock;
    return e;
  }
  // Take a free slot or the least recently used one
  e = &coverCache[0];
  for (int i = 1; (i < COVER_CACHE_SIZE) && e->used; i++)
    if (coverCache[i].used < e->used)
      e = &coverCache[i];
  freeCover(e);

  if (device->metadev) { // Fallback to metadata device
    device = device->metadev;
  }
  int res = -1;
  // UDPFS titles: try the copy ps2sync caches in the HDD's ART folder first,
  // then fall back to the server
  if (device->mode == MODE_UDPFS) {
    for (int i = 0; (res != 0) && (i < MAX_DEVICES); i++)
      if ((deviceModeMap[i].mode == MODE_ATA) && deviceModeMap[i].mountpoint)
        res = readCoverPNG(&e->tex, deviceModeMap[i].mountpoint, titleID);
  }
  if ((res != 0) && (device->mode == MODE_UDPFS)) {
    if (!allowNet)
      return NULL; // e was freed above and stays a free slot
    u64 start = GetTimerSystemTime();
    res = readCoverPNG(&e->tex, device->mountpoint, titleID);
    int ms = (int)((GetTimerSystemTime() - start) / (kBUSCLK / 1000));
    coverNetMs = (coverNetMs < 0) ? ms : (coverNetMs * 3 + ms) / 4;
  } else if (res != 0)
    res = readCoverPNG(&e->tex, device->mountpoint, titleID);
  if (res != 0) {
    memset(&e->tex, 0, sizeof(e->tex));
    e->missing = 1;
  }
  strncpy(e->id, titleID, sizeof(e->id) - 1);
  e->used = ++coverClock;
  return e;
}

// Points the cover texture at a title's cover and uploads it. Returns -1 when
// the title has no cover and -2 when it needs the server and allowNet is unset
int loadCoverArt(struct DeviceMapEntry *device, char *titleID, int allowNet) {
  CoverCacheEntry *e = fetchCover(device, titleID, allowNet);
  if (!e)
    return -2;
  gsKit_TexManager_invalidate(gsGlobal, coverTexture);
  if (e->missing) {
    coverTexture->Mem = NULL;
    coverTexture->Clut = NULL;
    return -1;
  }
  coverTexture->Width = e->tex.Width;
  coverTexture->Height = e->tex.Height;
  coverTexture->PSM = e->tex.PSM;
  coverTexture->ClutPSM = e->tex.ClutPSM;
  coverTexture->TBW = e->tex.TBW;
  coverTexture->Mem = e->tex.Mem;
  coverTexture->Clut = e->tex.Clut;
  coverTexture->Filter = e->tex.Filter;
  coverTexture->ClutStorageMode = e->tex.ClutStorageMode;
  coverFresh = 1;
  gsKit_TexManager_bind(gsGlobal, coverTexture);
  return 0;
}

// Frees textures and deinits gsKit
void closeUI() {
  gsKit_vram_clear(gsGlobal);
  closeFont();
  free(coverTexture);
  coverTexture = NULL;
  for (int i = 0; i < COVER_CACHE_SIZE; i++)
    freeCover(&coverCache[i]);
  gsKit_deinit_global(gsGlobal);
}

static int hasPlayData(const Target *target) {
  return target->lastPlayed || target->playSeconds;
}

static int compareRecentTitles(const void *left, const void *right) {
  const Target *a = *(Target *const *)left;
  const Target *b = *(Target *const *)right;
  if (hasPlayData(a) != hasPlayData(b))
    return hasPlayData(b) - hasPlayData(a);
  if (a->lastPlayed != b->lastPlayed)
    return a->lastPlayed > b->lastPlayed ? -1 : 1;
  return (int)a->idx - (int)b->idx;
}

static void applyTitleOrder(TargetList *titles, Target *const *order) {
  titles->first = order[0];
  titles->last = order[titles->total - 1];
  for (int i = 0; i < titles->total; i++) {
    order[i]->idx = i;
    order[i]->prev = i > 0 ? order[i - 1] : NULL;
    order[i]->next = i + 1 < titles->total ? order[i + 1] : NULL;
  }
}

// Main UI loop. Displays the target list.
int uiLoop(TargetList *titles) {
  // Reinitialize UI if video mode doesn't match
  if ((LAUNCHER_OPTIONS.vmode != VMODE_NONE) && (gsGlobal->Mode != LAUNCHER_OPTIONS.vmode)) {
    uiInit();
  }

  int res = 0;
  Target **titleOrder = NULL;
  if ((gsGlobal == NULL) && (res = uiInit())) {
    DPRINTF("ERROR: Failed to init UI: %d\n", res);
    goto exit;
  }
  // Init gamepad inputs
  initPad();

  int isCoverUninitialized = 1;
  int coverSettle = 0;
  int prefetched = 0;
  int coverNetWait = 0;
  int selectedTitleIdx = 0;
  int maxTitlesPerPage = (gsGlobal->Height - (headerHeight + footerHeight)) / getFontLineHeight();
  Target *curTarget = titles->first;

  // Keep both orders so ties retain their place and Name restores the exact scan order.
  int recent = 0;
  for (Target *title = titles->first; title; title = title->next) {
    if (hasPlayData(title)) {
      titleOrder = malloc(2 * titles->total * sizeof(*titleOrder));
      break;
    }
  }
  if (titleOrder) {
    int i = 0;
    for (Target *title = titles->first; title; title = title->next)
      titleOrder[i++] = title;
    Target **recentOrder = titleOrder + titles->total;
    memcpy(recentOrder, titleOrder, titles->total * sizeof(*titleOrder));
    qsort(recentOrder, titles->total, sizeof(*recentOrder), compareRecentTitles);
  }

  // Get last launched title and find it in the target list
  char *lastTitle = calloc(sizeof(char), PATH_MAX + 1);
  if (!getLastLaunchedTitle(lastTitle)) {
    int mountpointLen;
    while (curTarget != NULL) {
      // Compare paths without the mountpoint
      mountpointLen = getRelativePathIdx(curTarget->fullPath);
      if (mountpointLen == -1)
        mountpointLen = 0;

      if (!strcmp(lastTitle, &curTarget->fullPath[mountpointLen])) {
        selectedTitleIdx = curTarget->idx;
        break;
      }
      curTarget = curTarget->next;
    }
    // Reinitialize target if last launched title couldn't be loaded
    if (curTarget == NULL) {
      curTarget = titles->first;
    }
  }
  free(lastTitle);

  // Load cover art
  isCoverUninitialized = loadCoverArt(curTarget->device, curTarget->id, 1);
  initNetStatus();
  updateNetSpeed();
  int netFrame = 0;

  // Main UI loop
  int frameCount = 0;
  int prevInput = 0;
  int input = 0;
  while (1) {
    drawBackground();
    gsKit_TexManager_nextFrame(gsGlobal);

    // Network numbers twice a second: a devctl, no network traffic
    if (++netFrame >= 30) {
      netFrame = 0;
      updateNetSpeed();
    }

    // Reload target if index has changed. The old cover is dropped right
    // away and the new one loads after the selection settles
    if (curTarget->idx != selectedTitleIdx) {
      curTarget = getTargetByIdx(titles, selectedTitleIdx);
      prefetched = 0;
      if (findCover(curTarget->id)) {
        // Cached: only an upload, no reason to wait
        isCoverUninitialized = loadCoverArt(curTarget->device, curTarget->id, 1);
        coverPending = 0;
        coverSettle = 0;
      } else {
        isCoverUninitialized = 1;
        coverPending = 1;
        coverSettle = COVER_SETTLE_FRAMES;
        coverNetWait = 0;
      }
    }
    if (coverSettle && !--coverSettle) {
      int res = loadCoverArt(curTarget->device, curTarget->id, !coverNetSlow() || coverNetWait);
      if (res == -2) {
        // Server is slow and the cover isn't on the HDD: wait out a scroll step
        coverSettle = COVER_NET_WAIT_FRAMES;
        coverNetWait = 1;
      } else {
        isCoverUninitialized = res;
        coverPending = 0;
      }
    } else if (!coverSettle && !input && (prefetched < 2) && (titles->total > 2)) {
      // Nothing pressed and the cover is up: read the next and previous
      // titles' covers, one per frame, so stepping to them is instant
      int idx = (prefetched == 0) ? (selectedTitleIdx + 1) % titles->total : (selectedTitleIdx - 1 + titles->total) % titles->total;
      Target *t = getTargetByIdx(titles, idx);
      if (t)
        fetchCover(t->device, t->id, !coverNetSlow());
      prefetched++;
    }

    // Draw title list
    const char *order = titleOrder ? (recent ? "Recent" : "Name") : NULL;
    drawTitleList(titles, curTarget, maxTitlesPerPage, isCoverUninitialized ? NULL : coverTexture, order);

    gsKit_queue_exec(gsGlobal);
    gsKit_finish();
    gsKit_sync_flip(gsGlobal);

    // Process user inputs:
    if (input == -1)            // If input is -1, block until input changes
      input = waitForInput(-1); // Used to ignore held inputs after returning from title options
    else
      input = pollInput();

    // Handle input only every Nth frame unless it changes. Paging keeps the
    // original 8 (PAL) or 10 (NTSC) frames, a held up/down steps slower
    int scrolling = input & (PAD_UP | PAD_DOWN);
    if (gsGlobal->Mode == GS_MODE_PAL)
      frameCount = (frameCount + 1) % (scrolling ? SCROLL_REPEAT_PAL : 8);
    else
      frameCount = (frameCount + 1) % (scrolling ? SCROLL_REPEAT_NTSC : 10);

    if (frameCount && (input == prevInput))
      continue;

    frameCount = 0;
    int selectPressed = (input & PAD_SELECT) && !(prevInput & PAD_SELECT);
    prevInput = input;

    if (input & (PAD_CROSS | PAD_CIRCLE)) {
      // Copy target, free title list and launch
      Target *target = copyTarget(curTarget);
      freeTargetList(titles);
      uiLaunchTitle(target, NULL);
      // Something went wrong, main loop must exit immediately
      res = -1;
      goto done;
    } else if (input & PAD_UP) {
      // Point to the previous title
      selectedTitleIdx = ((selectedTitleIdx - 1) + titles->total) % titles->total;
    } else if (input & PAD_DOWN) {
      // Advance to the next title
      selectedTitleIdx = (selectedTitleIdx + 1) % titles->total;
    } else if (input & PAD_R1) {
      // Switch to the next page
      if (selectedTitleIdx == titles->total - 1) {
        selectedTitleIdx = 0; // Wrap around if the last title is selected
      } else {
        selectedTitleIdx += maxTitlesPerPage;
        if (selectedTitleIdx >= titles->total)
          selectedTitleIdx = titles->total - 1;
      }
    } else if (input & PAD_L1) {
      // Switch to the previous page
      if (selectedTitleIdx == 0) {
        selectedTitleIdx = titles->total - 1; // Wrap around if the first title is selected
      } else {
        selectedTitleIdx -= maxTitlesPerPage;
        if (selectedTitleIdx < 0)
          selectedTitleIdx = 0;
      }
    } else if (input & PAD_TRIANGLE) {
      input = -1;    // Force UI loop to wait once uiTitleOptionsLoop returns
      prevInput = 0; // Reset previous input
      // Enter title options screen
      if ((res = uiTitleOptionsLoop(curTarget)) < 0) {
        // Something went wrong, main loop must exit immediately
        goto done;
      }
    } else if (input & PAD_START) {
      // Quit
      break;
    } else if (titleOrder && selectPressed) {
      recent = !recent;
      applyTitleOrder(titles, titleOrder + (recent ? titles->total : 0));
      selectedTitleIdx = curTarget->idx;
      prefetched = 0;
    }
  }

exit:
  closePad();
  closeUI();
done:
  free(titleOrder);
  return res;
}

static void drawTitleListFooter(int baseX, int canSort) {
  int baseY = gsGlobal->Height - footerHeight;
  drawIconWindow(baseX, baseY, 0, gsGlobal->Height, 0, FontMainColor, ALIGN_CENTER, ICON_CIRCLE);
  drawIconWindow(baseX + getIconWidth(ICON_CIRCLE), baseY, 0, gsGlobal->Height, 0, FontMainColor, ALIGN_CENTER, ICON_CROSS);
  drawTextWindow(baseX + 5 + getIconWidth(ICON_CIRCLE) + getIconWidth(ICON_CROSS), baseY, 0, gsGlobal->Height - 1, 0, HeaderTextColor, ALIGN_VCENTER,
                 "Launch title");

  drawIconWindow(0, baseY, gsGlobal->Width - getLineWidth("Exit") - 5, gsGlobal->Height, 0, FontMainColor, ALIGN_CENTER, ICON_START);
  drawTextWindow(5 + getIconWidth(ICON_START), baseY, gsGlobal->Width, gsGlobal->Height - 1, 0, HeaderTextColor, ALIGN_CENTER, "Exit");

  if (canSort) {
    int iconWidth = getIconWidth(ICON_SELECT);
    int sortX = gsGlobal->Width * 5 / 8 - (iconWidth + 5 + getLineWidth("Sort")) / 2;
    drawIconWindow(sortX, baseY, gsGlobal->Width, gsGlobal->Height, 0, FontMainColor, ALIGN_VCENTER | ALIGN_LEFT, ICON_SELECT);
    drawTextWindow(sortX + iconWidth + 5, baseY, gsGlobal->Width, gsGlobal->Height - 1, 0, HeaderTextColor, ALIGN_VCENTER | ALIGN_LEFT, "Sort");
  }

  drawIconWindow(gsGlobal->Width - baseX - 5 - getIconWidth(ICON_TRIANGLE) - getLineWidth("Title options"), baseY, gsGlobal->Width - baseX,
                 gsGlobal->Height, 0, FontMainColor, ALIGN_VCENTER | ALIGN_LEFT, ICON_TRIANGLE);
  drawTextWindow(0, baseY, gsGlobal->Width - baseX, gsGlobal->Height - 1, 0, HeaderTextColor, ALIGN_VCENTER | ALIGN_RIGHT, "Title options");
}

// Draws title list
static void drawTitleList(TargetList *titles, Target *selected, int maxTitlesPerPage, GSTEXTURE *selectedTitleCover, const char *order) {
  static float barY = -1;
  static int lastPage = -1, coverSlide;
  int selectedTitleIdx = selected->idx;
  int curPage = selectedTitleIdx / maxTitlesPerPage;
  int lh = getFontLineHeight();
  animFrame++;

  drawLightSweep();
  drawParticles(1);

  // Draw header and footer
  int titleY = headerHeight;
  int baseX = keepoutArea + 10;
  int headerY = headerHeight - getFontLineHeight();
  int footerTop = gsGlobal->Height - footerHeight + lh / 2 + 2;
  drawBands(headerHeight + 4, footerTop);
  drawTextWindow(baseX, headerY, gsGlobal->Width - baseX, 0, 0, TextBrightColor, ALIGN_HCENTER, "Title List");
  int pageCount = DIV_ROUND(titles->total, maxTitlesPerPage);
  if (order) {
    snprintf(lineBuffer, sizeof(lineBuffer), "%s  Page %d/%d   %d/%d", order, curPage + 1, pageCount, selectedTitleIdx + 1, titles->total);
    int pageX = (gsGlobal->Width + getLineWidth("Title List")) / 2 + 12;
    if (getLineWidth(lineBuffer) > gsGlobal->Width - baseX - pageX)
      snprintf(lineBuffer, sizeof(lineBuffer), "%s  Page %d/%d", order, curPage + 1, pageCount);
  } else {
    snprintf(lineBuffer, sizeof(lineBuffer), "Page %d/%d   %d/%d", curPage + 1, pageCount, selectedTitleIdx + 1, titles->total);
  }
  drawTextWindow(baseX, headerY, gsGlobal->Width - baseX, 0, 0, HeaderTextColor, ALIGN_RIGHT, lineBuffer);

  // UDPFS status: a status light and the server the titles come from
  if (netServer[0]) {
    int ledY = headerY + (getFontLineHeight() - 8) / 2;
    int glow = pulse(120, 0x50);
    // Amber while server cover reads are slow
    int red = coverNetSlow() ? 0xD0 : 0x30;
    drawRect(baseX - 3, ledY - 3, baseX + 11, ledY + 11, 0, GS_SETREG_RGBA(red, 0xD0, 0x60 - red / 4, 0x08 + glow / 4));
    drawRect(baseX, ledY, baseX + 8, ledY + 8, 0, GS_SETREG_RGBA(red, 0xA0 + glow, 0x60 - red / 4, 0x80));
    drawTextWindow(baseX + 14, headerY, (gsGlobal->Width - getLineWidth("Title List")) / 2 - 12, 0, 0, HeaderTextColor, ALIGN_LEFT, netServer);
  }

  drawTitleListFooter(baseX, order != NULL);

  // Draw title list
  Target *curTitle = titles->first;

  titleY += getFontLineHeight() / 2;

  // Selection bar: slides to the selected title, fades out to the right,
  // and its accent edge breathes
  float targetY = titleY + (selectedTitleIdx - curPage * maxTitlesPerPage) * lh;
  if ((barY < 0) || (curPage != lastPage))
    barY = targetY;
  else
    barY += (targetY - barY) * 0.2f;
  if ((barY - targetY < 0.5f) && (targetY - barY < 0.5f))
    barY = targetY;
  lastPage = curPage;
  {
    float x1 = baseX - 8, x2 = coverArtX1 - 16;
    uint64_t left = GS_SETREG_RGBA(0x00, 0x60, 0x98, 0x70), right = GS_SETREG_RGBA(0x00, 0x60, 0x98, 0x08);
    int edge = pulse(90, 0x40);
    gsKit_prim_quad_gouraud(gsGlobal, x1, barY, x2, barY, x1, barY + lh, x2, barY + lh, 0, left, right, left, right);
    drawRect(x1, barY, x1 + 3, barY + lh, 0, GS_SETREG_RGBA(0x00, 0x80 + edge, 0xB0 + edge, 0x80));
  }

  // Cover art eases in from the right once it has loaded
  if (coverFresh)
    coverSlide = 18;
  else
    coverSlide = coverSlide * 3 / 4;
  coverFresh = 0;
  int cx1 = coverArtX1 + coverSlide, cx2 = coverArtX2 + coverSlide;
  int cy2 = coverArtY2;
  // Reserve room for six lines under the cover when play history is available.
  int maxCoverBottom = footerTop - 2 - 8 - 6 * lh;
  if ((order || hasPlayData(selected)) && cy2 > maxCoverBottom)
    cy2 = maxCoverBottom;
  int cy1 = cy2 - COVER_ART_RES_H;

  while (curTitle != NULL) {
    // Do not display titles before the current page
    if (curTitle->idx < maxTitlesPerPage * curPage) {
      goto next;
    }
    // Do not display titles beyond the current page
    if (curTitle->idx >= maxTitlesPerPage * (curPage + 1)) {
      break;
    }

    // Draw title ID for selected title
    if (selectedTitleIdx == curTitle->idx) {
      // Draw title ID and device type under the cover art
      int infoY = drawTextWindow(coverArtX1, cy2 + 8, coverArtX2, 0, 0, TextBrightColor, ALIGN_HCENTER, curTitle->id);
      infoY = drawTextWindow(coverArtX1, infoY, coverArtX2, 0, 0, TextAccentColor, ALIGN_HCENTER, modeToString(curTitle->device->mode));
      if ((curTitle->device->mode == MODE_UDPFS) && netPS2Address[0]) {
        snprintf(lineBuffer, 255, "PS2 %s", netPS2Address);
        infoY = drawTextWindow(coverArtX1 - 20, infoY, coverArtX2 + 20, 0, 0, HeaderTextColor, ALIGN_HCENTER, lineBuffer);
      }
      if ((curTitle->device->mode == MODE_UDPFS) && netSpeed[0])
        infoY = drawTextWindow(coverArtX1 - 20, infoY, coverArtX2 + 20, 0, 0, coverNetSlow() ? TextAccentColor : HeaderTextColor, ALIGN_HCENTER, netSpeed);
      if (hasPlayData(curTitle)) {
        char time[PLAY_TIME_LEN], date[PLAY_DATE_LEN];
        formatPlayTime(time, curTitle->playSeconds);
        snprintf(lineBuffer, sizeof(lineBuffer), "Played %s", time);
        infoY = drawTextWindow(coverArtX1 - 20, infoY, coverArtX2 + 20, 0, 0, HeaderTextColor, ALIGN_HCENTER, lineBuffer);
        if (curTitle->lastPlayed) {
          formatPlayDate(date, curTitle->lastPlayed);
          snprintf(lineBuffer, sizeof(lineBuffer), "Last %s", date);
          drawTextWindow(coverArtX1, infoY, coverArtX2, 0, 0, HeaderTextColor, ALIGN_HCENTER, lineBuffer);
        }
      }
    }

    // Draw title name
    titleY = drawText(baseX, titleY, 0, coverArtX1 - 24, 0, ((selectedTitleIdx == curTitle->idx) ? TextBrightColor : TitleColor), curTitle->name);

  next:
    curTitle = curTitle->next;
  }

  // Draw cover art shadow and frame
  drawRect(cx1 + 4, cy1 + 6, cx2 + 8, cy2 + 10, 1, ShadowColor);
  drawRect(cx1 - 2, cy1 - 2, cx2 + 2, cy2 + 2, 1, AccentDimColor);

  // Draw cover art if it exists
  if (selectedTitleCover != NULL) {
    // Temporaily disable alpha blending
    // Some PNGs require inverted alpha channel value to display properly
    // Since cover art has nothing to blend, we can bypass the issue altogether
    gsGlobal->PrimAlphaEnable = GS_SETTING_OFF;
    gsKit_prim_sprite_texture(gsGlobal, selectedTitleCover, cx1, cy1, 0.0f, 0.0f, cx2, cy2, selectedTitleCover->Width,
                              selectedTitleCover->Height, 2, FontMainColor);
    gsGlobal->PrimAlphaEnable = GS_SETTING_ON;
  } else {
    gsKit_prim_sprite(gsGlobal, cx1, cy1, cx2, cy2, 1, BGColor);
    // Leave the frame empty while scrolling rather than flash "No cover art"
    if (!coverPending)
      drawTextWindow(cx1, cy1, cx2, cy2, 1, FontMainColor, ALIGN_CENTER, "No cover art");
  }
}

void drawTitleOptionsFooter(int baseX) {
  drawIconWindow(baseX, gsGlobal->Height - footerHeight, 0, gsGlobal->Height, 0, FontMainColor, ALIGN_CENTER, ICON_CIRCLE);
  drawIconWindow(baseX + getIconWidth(ICON_CIRCLE), gsGlobal->Height - footerHeight, 0, gsGlobal->Height, 0, FontMainColor, ALIGN_CENTER, ICON_CROSS);
  drawTextWindow(baseX + 5 + getIconWidth(ICON_CIRCLE) + getIconWidth(ICON_CROSS), gsGlobal->Height - 1 - footerHeight, 0, gsGlobal->Height, 0,
                 HeaderTextColor, ALIGN_VCENTER, "Toggle");

  drawIconWindow((gsGlobal->Width * 3 / 8) - getIconWidth(ICON_SQUARE), gsGlobal->Height - footerHeight, gsGlobal->Width, gsGlobal->Height, 0,
                 FontMainColor, ALIGN_VCENTER, ICON_SQUARE);
  drawTextWindow((gsGlobal->Width * 3 / 8) + 5, gsGlobal->Height - footerHeight, gsGlobal->Width, gsGlobal->Height, 0, HeaderTextColor, ALIGN_VCENTER,
                 "Test");

  drawIconWindow((gsGlobal->Width * 5 / 8), gsGlobal->Height - footerHeight, gsGlobal->Width - getLineWidth("Save") - 5, gsGlobal->Height, 0,
                 FontMainColor, ALIGN_VCENTER, ICON_START);
  drawTextWindow((gsGlobal->Width * 5 / 8) + 5 + getIconWidth(ICON_START), gsGlobal->Height - 1 - footerHeight, gsGlobal->Width, gsGlobal->Height, 0,
                 HeaderTextColor, ALIGN_VCENTER, "Save");

  drawIconWindow(gsGlobal->Width - baseX - 5 - getIconWidth(ICON_TRIANGLE) - getLineWidth("Cancel"), gsGlobal->Height - footerHeight,
                 gsGlobal->Width - baseX, gsGlobal->Height, 0, FontMainColor, ALIGN_VCENTER | ALIGN_LEFT, ICON_TRIANGLE);
  drawTextWindow(0, gsGlobal->Height - 1 - footerHeight, gsGlobal->Width - baseX, gsGlobal->Height, 0, HeaderTextColor, ALIGN_VCENTER | ALIGN_RIGHT,
                 "Cancel");

  drawTextWindow(0, gsGlobal->Height - 1 - footerHeight - getFontLineHeight() / 2, gsGlobal->Width, gsGlobal->Height, 0, HeaderTextColor,
                 ALIGN_TOP | ALIGN_HCENTER, "Switch views");
  drawIconWindow(0, gsGlobal->Height - footerHeight - getFontLineHeight() / 2, (gsGlobal->Width - getLineWidth("Switch views")) / 2 - 5,
                 gsGlobal->Height, 0, FontMainColor, ALIGN_TOP | ALIGN_RIGHT, ICON_L1);
  drawIconWindow((gsGlobal->Width + getLineWidth("Switch views")) / 2 + 5, gsGlobal->Height - footerHeight - getFontLineHeight() / 2, gsGlobal->Width,
                 gsGlobal->Height, 0, FontMainColor, ALIGN_TOP | ALIGN_LEFT, ICON_R1);
}

// Draws well-known Neutrino arguments
// Returns -1 if error occurs
int uiTitleOptionsLoop(Target *target) {
  int res = 0;

  // Load arguments from config files
  ArgumentList *titleArguments = loadLaunchArgumentLists(target);
  int input = 0;
  int activeArgumentIdx = 0;

  // Parse arguments
  for (int i = 0; i < (uiArgumentsTotal); i++)
    uiArguments[i].parse(&uiArguments[i], titleArguments);

  char titleInfo[64] = "";
  if (hasPlayData(target)) {
    char time[PLAY_TIME_LEN], date[PLAY_DATE_LEN];
    formatPlayTime(time, target->playSeconds);
    if (target->lastPlayed) {
      formatPlayDate(date, target->lastPlayed);
      snprintf(titleInfo, sizeof(titleInfo), "%s   Played %s   Last %s", target->id, time, date);
    } else {
      snprintf(titleInfo, sizeof(titleInfo), "%s   Played %s", target->id, time);
    }
  }

  int baseX = keepoutArea + 10;
  int lh = getFontLineHeight();
  int i = 0;
  while (1) {
    drawBackground();
    drawOptionsBands();

    // Draw header
    if (titleInfo[0])
      snprintf(lineBuffer, sizeof(lineBuffer), "%.*s\n%s", (int)(sizeof(lineBuffer) - strlen(titleInfo) - 2), target->name, titleInfo);
    else
      snprintf(lineBuffer, sizeof(lineBuffer), "%s\n%s", target->name, target->id);
    int headerBottom = drawTextWindow(baseX, headerHeight - lh, gsGlobal->Width - baseX, 0, 0, HeaderTextColor, ALIGN_HCENTER, lineBuffer);

    int startY = (titleInfo[0] ? headerBottom : headerHeight + lh) + lh / 2;
    for (i = 0; i < uiArgumentsTotal; i++) {
      startY = lh / 2 +
               uiArguments[i].draw(&uiArguments[i], (i == activeArgumentIdx) ? 1 : 0, baseX, startY, 0, gsGlobal->Width - baseX, 0);
    }

    // Draw footer
    drawTitleOptionsFooter(baseX);

    gsKit_queue_exec(gsGlobal);
    gsKit_finish();
    gsKit_sync_flip(gsGlobal);

    // Process user inputs
    input = waitForInput(-1);
    if (input & (PAD_L1 | PAD_R1)) {
      // L1 shows the full argument list, R1 the cheats
      if ((res = (input & PAD_R1) ? uiCheatListLoop(target, titleArguments) : uiArgumentListLoop(target, titleArguments)))
        goto exit;

      // Re-parse arguments
      activeArgumentIdx = 0;
      for (i = 0; i < uiArgumentsTotal; i++)
        uiArguments[i].parse(&uiArguments[i], titleArguments);
    } else if (input & PAD_SQUARE) {
      // Launch title without saving arguments
      uiLaunchTitle(target, titleArguments);
      res = -1; // If this was somehow reached, something went terribly wrong
      goto exit;
    } else if (input & PAD_START) {
      updateTitleLaunchArguments(target, titleArguments);
      goto exit;
    } else if (input & PAD_TRIANGLE) {
      // Quit to title list
      goto exit;
    } else {
      switch (uiArguments[activeArgumentIdx].handleInput(&uiArguments[activeArgumentIdx], input)) {
      case ACTION_CHANGED:
        uiArguments[activeArgumentIdx].marshal(&uiArguments[activeArgumentIdx], titleArguments);
        break;
      case ACTION_NEXT_ARGUMENT:
        if (activeArgumentIdx < uiArgumentsTotal - 1)
          activeArgumentIdx++;
        break;
      case ACTION_PREV_ARGUMENT:
        if (activeArgumentIdx > 0)
          activeArgumentIdx--;
        break;
      case ACTION_OPEN_CHEATS:
        if ((res = uiCheatListLoop(target, titleArguments)))
          goto exit;
        for (i = 0; i < uiArgumentsTotal; i++)
          uiArguments[i].parse(&uiArguments[i], titleArguments);
        break;
      default:
      }
    }
  }
exit:
  freeArgumentList(titleArguments);
  return res;
}

// Handles all arguments in arugment list
// Returns -1 if error occurs, 1 if parent needs to exit to title list
int uiArgumentListLoop(Target *target, ArgumentList *titleArguments) {
  int selectedArgIdx = 0;
  int input = 0;

  Argument *curArgument = titleArguments->first;
  while (1) {
    drawBackground();
    drawOptionsBands();
    int baseX = keepoutArea + 10;

    // Draw header
    snprintf(lineBuffer, 255, "%s\n%s", target->name, target->id);
    drawTextWindow(baseX, headerHeight - getFontLineHeight(), gsGlobal->Width - baseX, 0, 0, HeaderTextColor, ALIGN_HCENTER, lineBuffer);
    drawTextWindow(baseX, headerHeight + 1.5 * getFontLineHeight(), gsGlobal->Width - baseX, 0, 0, FontMainColor, ALIGN_HCENTER, "Launch arguments");

    // Draw footer
    drawTitleOptionsFooter(baseX);

    int startY = headerHeight + 2.5 * getFontLineHeight();
    int idx = 0;

    // Set number of elements per page according to line height and available screen height
    int maxArguments = (gsGlobal->Height - startY - footerHeight - getFontLineHeight() / 2) / getFontLineHeight();
    int curPage = selectedArgIdx / maxArguments;

    snprintf(lineBuffer, 255, "Page %d/%d", curPage + 1, (!titleArguments->total) ? 1 : DIV_ROUND(titleArguments->total, maxArguments));
    startY = drawTextWindow(baseX, startY - getFontLineHeight(), gsGlobal->Width - baseX, 0, 0, HeaderTextColor, ALIGN_RIGHT, lineBuffer);

    Argument *argument = titleArguments->first;
    while (argument != NULL) {
      // Do not display arguments before the current page
      if (idx < maxArguments * curPage) {
        idx++;
        goto next;
      }
      // Do not display arguments beyond the current page
      if (idx >= maxArguments * (curPage + 1)) {
        break;
      }

      // Draw argument
      if (!argument->isDisabled)
        drawIconWindow(baseX, startY, 20, startY + getFontLineHeight(), 0, FontMainColor, ALIGN_CENTER, ICON_ENABLED);

      snprintf(lineBuffer, 255, "%s%s%s %s", ((argument->isGlobal) ? "[G] " : ""), argument->arg, (!strlen(argument->value)) ? "" : ":",
               argument->value);
      startY = drawText(baseX + getIconWidth(ICON_ENABLED), startY, 0, 0, 0, ((selectedArgIdx == idx) ? ColorSelected : FontMainColor), lineBuffer);

      idx++;
    next:
      argument = argument->next;
    }

    gsKit_queue_exec(gsGlobal);
    gsKit_finish();
    gsKit_sync_flip(gsGlobal);

    // Process user inputs
    input = waitForInput(-1);
    if (input & (PAD_L1 | PAD_R1)) {
      return 0;
    } else if (input & PAD_SQUARE) {
      // Launch title without saving arguments
      uiLaunchTitle(target, titleArguments);
      return -1; // If this was somehow reached, something went terribly wrong
    } else if (input & PAD_START) {
      updateTitleLaunchArguments(target, titleArguments);
      return 1;
    } else if (input & PAD_TRIANGLE) {
      return 1;
    }

    // Ignore inputs when the argument is not initialized
    if (!curArgument)
      continue;

    if (input & (PAD_CROSS | PAD_CIRCLE)) {
      // Toggle argument
      curArgument->isDisabled = !curArgument->isDisabled;
      // If the argument was disabled, reset global flag
      if (curArgument->isDisabled)
        curArgument->isGlobal = 0;
    } else if (input & PAD_UP) {
      // Point to the previous argument
      selectedArgIdx = (selectedArgIdx - 1 + titleArguments->total) % titleArguments->total;
      curArgument = (curArgument->prev) ? curArgument->prev : titleArguments->last;
    } else if (input & PAD_DOWN) {
      // Advance to the next argument
      selectedArgIdx = (selectedArgIdx + 1) % titleArguments->total;
      curArgument = (curArgument->next) ? curArgument->next : titleArguments->first;
    }
  }
}

// Stores the chosen cheats in the title's arguments
static void storeCheatSelection(CheatList *cheats, ArgumentList *titleArguments) {
  char *selection = getCheatSelection(cheats);
  Argument *arg = getArgument(titleArguments, CHEAT_ARGUMENT);
  // With nothing chosen, still save "off" if defaults would turn cheats on
  if (!arg && !selection && !hasDefaultCheats(cheats))
    return;
  if (!arg)
    arg = insertArgument(titleArguments, CHEAT_ARGUMENT, "");
  free(arg->value);
  arg->value = selection ? selection : strdup("");
  arg->isDisabled = !selection;
  arg->isGlobal = 0;
}

// Lists the title's cheats from CHEATS/<ID>.cht and toggles them.
// Returns -1 if error occurs, 1 if parent needs to exit to title list
int uiCheatListLoop(Target *target, ArgumentList *titleArguments) {
  CheatList cheats;
  int loaded = !loadCheats(&cheats, target);
  // Cheats made for another release of the game write to the wrong
  // addresses, so they aren't offered
  char wrongVersion[96] = "";
  if (loaded && cheatVersionMismatch(&cheats, target)) {
    char version[16] = "";
    findVersionTag(target->name, version, sizeof(version));
    snprintf(wrongVersion, sizeof(wrongVersion), "The cheats for %s are for %s,\nthis is %s", target->id, cheats.version, version);
    freeCheats(&cheats);
    loaded = 0;
  }
  if (loaded) {
    Argument *arg = getArgument(titleArguments, CHEAT_ARGUMENT);
    if (!arg)
      applyDefaultCheats(&cheats);
    else if (!arg->isDisabled)
      applyCheatSelection(&cheats, arg->value);
  }

  // Only cheats with codes can be selected, not headings or mastercodes
  int selected = -1;
  for (int i = 0; loaded && (i < cheats.total); i++)
    if (!cheats.cheats[i].isHeader && !cheats.cheats[i].isMaster) {
      selected = i;
      break;
    }

  int res = 0;
  int baseX = keepoutArea + 10;
  int lh = getFontLineHeight();
  const char *notice = NULL;
  while (1) {
    drawBackground();
    drawOptionsBands();

    snprintf(lineBuffer, 255, "%s\n%s", target->name, target->id);
    drawTextWindow(baseX, headerHeight - lh, gsGlobal->Width - baseX, 0, 0, HeaderTextColor, ALIGN_HCENTER, lineBuffer);
    drawTextWindow(baseX, headerHeight + 1.5 * lh, gsGlobal->Width - baseX, 0, 0, FontMainColor, ALIGN_HCENTER, "Cheats");
    drawTitleOptionsFooter(baseX);

    int startY = headerHeight + 2.5 * lh;
    if (selected < 0) {
      if (wrongVersion[0])
        snprintf(lineBuffer, 255, "%s", wrongVersion);
      else
        snprintf(lineBuffer, 255, loaded ? "No cheats to choose for this title" : "No cheats for this title\nAdd them as CHEATS/%s.cht", target->id);
      drawTextWindow(baseX, startY + lh, gsGlobal->Width - baseX, 0, 0, HeaderTextColor, ALIGN_HCENTER, lineBuffer);
    } else {
      int maxRows = (gsGlobal->Height - startY - footerHeight - lh / 2) / lh;
      int curPage = selected / maxRows;
      int codes, hooks;
      countCheatCodes(&cheats, &codes, &hooks);
      snprintf(lineBuffer, 255, "%s   Codes %d/%d   Page %d/%d", notice ? notice : "", codes, CHEAT_MAX_CODES, curPage + 1,
               DIV_ROUND(cheats.total, maxRows));
      startY = drawTextWindow(baseX, startY - lh, gsGlobal->Width - baseX, 0, 0, notice ? TextAccentColor : HeaderTextColor, ALIGN_RIGHT, lineBuffer);

      for (int i = curPage * maxRows; (i < cheats.total) && (i < (curPage + 1) * maxRows); i++) {
        Cheat *c = &cheats.cheats[i];
        if (c->isHeader) {
          startY = drawText(baseX, startY, 0, gsGlobal->Width - baseX, 0, TextAccentColor, c->name);
          continue;
        }
        if (c->isMaster) {
          snprintf(lineBuffer, 255, "%s (always on)", c->name);
          startY = drawText(baseX + getIconWidth(ICON_ENABLED), startY, 0, gsGlobal->Width - baseX, 0, TitleColor, lineBuffer);
          continue;
        }
        if (c->enabled)
          drawIconWindow(baseX, startY, 20, startY + lh, 0, FontMainColor, ALIGN_CENTER, ICON_ENABLED);
        startY = drawText(baseX + getIconWidth(ICON_ENABLED), startY, 0, gsGlobal->Width - baseX, 0,
                          (i == selected) ? ColorSelected : FontMainColor, c->name);
      }
    }

    gsKit_queue_exec(gsGlobal);
    gsKit_finish();
    gsKit_sync_flip(gsGlobal);

    int input = waitForInput(-1);
    notice = NULL;
    if (input & (PAD_L1 | PAD_R1)) {
      if (loaded)
        storeCheatSelection(&cheats, titleArguments);
      break;
    } else if (input & PAD_SQUARE) {
      // Launch title without saving arguments
      if (loaded) {
        storeCheatSelection(&cheats, titleArguments);
        freeCheats(&cheats);
      }
      uiLaunchTitle(target, titleArguments);
      return -1; // If this was somehow reached, something went terribly wrong
    } else if (input & PAD_START) {
      if (loaded)
        storeCheatSelection(&cheats, titleArguments);
      updateTitleLaunchArguments(target, titleArguments);
      res = 1;
      break;
    } else if (input & PAD_TRIANGLE) {
      res = 1;
      break;
    }
    if (selected < 0)
      continue;

    int step = 0, jump = 0;
    if (input & PAD_UP)
      step = -1;
    else if (input & PAD_DOWN)
      step = 1;
    else if (input & PAD_LEFT)
      step = -1, jump = 10;
    else if (input & PAD_RIGHT)
      step = 1, jump = 10;

    if (input & (PAD_CROSS | PAD_CIRCLE)) {
      Cheat *c = &cheats.cheats[selected];
      c->enabled = !c->enabled;
      int codes, hooks;
      countCheatCodes(&cheats, &codes, &hooks);
      if ((codes > CHEAT_MAX_CODES) || (hooks > CHEAT_MAX_HOOKS)) {
        c->enabled = 0;
        notice = "Too many codes";
      }
    } else if (step) {
      // Move to the next selectable cheat, wrapping around. Left and right
      // move ten at a time
      int moves = jump ? jump : 1;
      int i = selected;
      while (moves) {
        i = (i + step + cheats.total) % cheats.total;
        if (!cheats.cheats[i].isHeader && !cheats.cheats[i].isMaster) {
          selected = i;
          moves--;
        }
      }
    }
  }
  if (loaded)
    freeCheats(&cheats);
  return res;
}

// Draws the launch card for target. status, when set, replaces the title's path
static void drawLaunchCard(Target *target, const char *status) {
  drawBackground();

  // Draw a card with the title and its path
  int lh = getFontLineHeight();
  int cardX1 = keepoutArea + 30, cardX2 = gsGlobal->Width - keepoutArea - 30;
  int cardY1 = gsGlobal->Height / 2 - 3 * lh, cardY2 = gsGlobal->Height / 2 + 3 * lh;
  drawRect(cardX1 + 6, cardY1 + 8, cardX2 + 6, cardY2 + 8, 0, ShadowColor);
  drawRect(cardX1, cardY1, cardX2, cardY2, 0, PanelColor);
  drawRect(cardX1, cardY1, cardX2, cardY1 + 3, 0, AccentColor);
  drawTextWindow(cardX1, cardY1 + lh / 2, cardX2, 0, 0, TextAccentColor, ALIGN_HCENTER, "Launching");
  snprintf(lineBuffer, 255, "%s\n%s", target->name, target->id);
  drawTextWindow(cardX1 + 10, cardY1 + 2 * lh, cardX2 - 10, 0, 0, TextBrightColor, ALIGN_HCENTER, lineBuffer);
  drawTextWindow(cardX1 + 10, cardY2 - 3 * lh / 2, cardX2 - 10, 0, 0, status ? TextAccentColor : HeaderTextColor, ALIGN_HCENTER,
                 status ? status : target->fullPath);
  drawGameID(target->id);

  gsKit_queue_exec(gsGlobal);
  gsKit_finish();
  gsKit_sync_flip(gsGlobal);
}

// Displays Game ID and launches the title
void uiLaunchTitle(Target *target, ArgumentList *arguments) {
  // Initialize arugments if not set
  if (arguments == NULL) {
    arguments = loadLaunchArgumentLists(target);
  }

  drawLaunchCard(target, NULL);

  // Cleanup the UI and launch title
  closePad();
  closeUI();
  launchTitle(target, arguments);
}

//
// GameID code based on https://github.com/CosmicScale/Retro-GEM-PS2-Disc-Launcher
//

static uint8_t calculateCRC(const uint8_t *data, int len) {
  uint8_t crc = 0x00;
  for (int i = 0; i < len; i++) {
    crc += data[i];
  }
  return 0x100 - crc;
}

void drawGameID(const char *gameID) {
  uint8_t data[64] = {0};
  int gidlen = strnlen(gameID, 11); // Ensure the length does not exceed 11 characters

  int dpos = 0;
  data[dpos++] = 0xA5; // detect word
  data[dpos++] = 0x00; // address offset
  dpos++;
  data[dpos++] = gidlen;

  memcpy(&data[dpos], gameID, gidlen);
  dpos += gidlen;

  data[dpos++] = 0x00;
  data[dpos++] = 0xD5; // end word
  data[dpos++] = 0x00; // padding

  int data_len = dpos;
  data[2] = calculateCRC(&data[3], data_len - 3);

  int xstart = (gsGlobal->Width / 2) - (data_len * 8);
  int ystart = gsGlobal->Height - (((gsGlobal->Height / 8) * 2) + 20);
  int height = 2;

  for (int i = 0; i < data_len; i++) {
    for (int j = 7; j >= 0; j--) {
      int x = xstart + (i * 16 + ((7 - j) * 2));
      int x1 = x + 1;
      gsKit_prim_sprite(gsGlobal, x, ystart, x1, ystart + height, 0, GS_SETREG_RGBA(0xFF, 0x00, 0xFF, 0x80));

      uint32_t color = (data[i] >> j) & 1 ? GS_SETREG_RGBA(0x00, 0xFF, 0xFF, 0x80) : GS_SETREG_RGBA(0xFF, 0xFF, 0x00, 0x80);
      gsKit_prim_sprite(gsGlobal, x1, ystart, x1 + 1, ystart + height, 0, color);
    }
  }
}

//
// Splash screen functions
//

struct {
  int32_t doneSema;          // Used to signal UI splash thread to exit
  int32_t newStringSema;     // Used to signal UI splash thread that a new string is ready
  int32_t drawnSema;         // Used to signal that UI splash thread has finished drawing or closed
  UILogLevelType level;      // Log level
  char neutrinoVersion[100]; // Neutrino version string
  char buf[255];             // String buffer. String must be null-terminated
} logBuffer = {};
#define THREAD_STACK_SIZE 0x1000
static uint8_t threadStack[THREAD_STACK_SIZE] __attribute__((aligned(16)));

// Initializes and starts UI splash thread
int startSplashScreen() {
  DPRINTF("Starting UI splash thread\n");
  // Initialize splash semaphores
  ee_sema_t semaphore;
  semaphore.init_count = 0;
  semaphore.max_count = 1;
  semaphore.option = 0;
  logBuffer.drawnSema = CreateSema(&semaphore);
  logBuffer.newStringSema = CreateSema(&semaphore);
  logBuffer.doneSema = CreateSema(&semaphore);

  // Initialize thread
  ee_thread_t thread;
  thread.func = uiSplashThread;
  thread.stack = threadStack;
  thread.stack_size = THREAD_STACK_SIZE;
  thread.gp_reg = &_gp;
  thread.initial_priority = 0x2;
  thread.attr = thread.option = 0;

  // Start thread
  int32_t threadID;
  if ((threadID = CreateThread(&thread)) >= 0) {
    if (StartThread(threadID, NULL) < 0) {
      DeleteThread(threadID);
      threadID = -1;
    }
  }

  return threadID;
}

// Draws loading splash screen in a separate thread
void uiSplashThread() {
  // Draw logo and version
  gsKit_mode_switch(gsGlobal, GS_PERSISTENT);
  gsKit_TexManager_nextFrame(gsGlobal);
  drawBackground();
  drawParticles(0);
  drawLogo((gsGlobal->Width - getLogoWidth()) / 2, gsGlobal->Height / 4, 2);
  drawTextWindow(0, (gsGlobal->Height / 4 + getLogoHeight() + 10), gsGlobal->Width, 0, 0, GS_SETREG_RGBA(0x40, 0x40, 0x40, 0x80), ALIGN_HCENTER,
                 GIT_VERSION);
  // Accent line under the version lines, and a band behind the log
  int splashLineY = gsGlobal->Height / 4 + getLogoHeight() + 2 * getFontLineHeight() + 18;
  drawRect(gsGlobal->Width / 2 - 90, splashLineY, gsGlobal->Width / 2 + 90, splashLineY + 2, 0, AccentDimColor);
  drawRect(0, gsGlobal->Height - footerHeight - getFontLineHeight() * 3 - 8, gsGlobal->Width, gsGlobal->Height - footerHeight + 8, 0, PanelColor);
  gsKit_mode_switch(gsGlobal, GS_ONESHOT);

  drawGameID("NHDDL");

  uint64_t color = HeaderTextColor;
  int logStartY = gsGlobal->Height - footerHeight - getFontLineHeight() * 3;
  // Loop until something sends a signal
  while (PollSema(logBuffer.doneSema) != logBuffer.doneSema) {
    gsKit_queue_exec(gsGlobal);
    gsKit_finish();
    gsKit_sync_flip(gsGlobal);
    // Wait until a new string is written to buffer
    WaitSema(logBuffer.newStringSema);
    gsKit_TexManager_nextFrame(gsGlobal);
    switch (logBuffer.level) {
    case LEVEL_INFO_NODELAY:
    case LEVEL_INFO:
      color = HeaderTextColor;
      break;
    case LEVEL_WARN:
      color = WarnTextColor;
      break;
    case LEVEL_ERROR:
      color = ErrorTextColor;
      break;
    }
    drawTextWindow(0, logStartY, gsGlobal->Width, gsGlobal->Height - footerHeight, 0, color, ALIGN_CENTER, logBuffer.buf);
    if (logBuffer.neutrinoVersion[0] != '\0')
      drawTextWindow(0, (gsGlobal->Height / 4 + getLogoHeight() + getFontLineHeight() + 10), gsGlobal->Width, 0, 0,
                     GS_SETREG_RGBA(0x40, 0x40, 0x40, 0x80), ALIGN_HCENTER, logBuffer.neutrinoVersion);
    SignalSema(logBuffer.drawnSema);
  }
  gsKit_queue_reset(gsGlobal->Per_Queue);
  DeleteSema(logBuffer.doneSema);
  DeleteSema(logBuffer.newStringSema);
  SignalSema(logBuffer.drawnSema);
  ExitDeleteThread();
}

// Stops UI splash thread
void stopUISplashThread() {
  SignalSema(logBuffer.doneSema);
  SignalSema(logBuffer.newStringSema);
  WaitSema(logBuffer.drawnSema);
  DeleteSema(logBuffer.drawnSema);
}

// Logs to splash screen and debug console in a thread-safe way
void uiSplashLogString(UILogLevelType level, const char *str, ...) {
  va_list args;
  va_start(args, str);

  logBuffer.level = level;
  vsnprintf(logBuffer.buf, 255, str, args);
  va_end(args);
  DPRINTF(logBuffer.buf);

  if (!gsGlobal)
    return;

  SignalSema(logBuffer.newStringSema);
  WaitSema(logBuffer.drawnSema);

  switch (level) {
  case LEVEL_INFO_NODELAY:
    return;
  case LEVEL_INFO:
    sleep(1);
    return;
  case LEVEL_WARN:
  case LEVEL_ERROR:
    sleep(2);
    return;
  }
}

// Sets Neutrino version on the splash screen
void uiSplashSetNeutrinoVersion(const char *str) {
  if (!gsGlobal)
    return;

  if (str[0] == '\0')
    return;

  strcpy(logBuffer.neutrinoVersion, "Neutrino");
  strncat(logBuffer.neutrinoVersion, str, 100 - 10);

  SignalSema(logBuffer.newStringSema);
  WaitSema(logBuffer.drawnSema);
}
