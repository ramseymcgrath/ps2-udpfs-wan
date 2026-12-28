#include "cardsync.h"
#include "cheats.h"
#include "vmc.h"
#include "common.h"
#include "covers.h"
#include "devices/devices.h"
#include "discid.h"
#include "dprintf.h"
#include "neutrino.h"
#include "options.h"
#include "plays.h"
#include "pngsize.h"
#include "pops.h"
#include "syncprogram.h"
#include "ui/args.h"
#include "ui/copy.h"
#include "ui/graphics.h"
#include "ui/pad.h"
#include "ui/scene.h"
#include "ui/startup.h"
#include "ui/ui.h"
#include <gsKit.h>
#include <fcntl.h>
#include <gsToolkit.h>
#include <libpad.h>
#include <malloc.h>
#include <ps2sdkapi.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <timer.h>
#include <unistd.h>

#define DIV_ROUND(n, d) (n + (d - 1)) / d

// Assuming 140x200 cover art
#define COVER_ART_RES_W 140
#define COVER_ART_RES_H 200
#define REFLECTION_HEIGHT 30

void closeUI();
int uiLoop(TargetList *titles);
int uiTitleOptionsLoop(TargetList *titles, Target *target);
int uiArgumentListLoop(Target *target, ArgumentList *titleArguments);
int uiCheatListLoop(Target *target, ArgumentList *titleArguments);
static void drawTitleList(TargetList *titles, Target *selected, int maxTitlesPerPage, GSTEXTURE *selectedTitleCover, const char *order);
static void showCopyScreen(void);
void uiLaunchTitle(Target *target, ArgumentList *arguments);
static void uiLaunchPOPSTitle(Target *target);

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

// UDPFS status for the title list, read once when the list opens.
// Empty when UDPFS is not in use or its module does not answer.
static char netServer[72];
static char netPS2Address[16];
// Round trip and read speed to the UDPFS server, refreshed by updateNetSpeed
static char netSpeed[32];
static int serverConnected;
static const char offlineNote[] = "Server can't be reached";
// The server if it has POPStarter. Its PS1 titles have their own view in the title list
static struct DeviceMapEntry *popsDevice;

static int offline(Target *target) {
  return target->device->mode == MODE_UDPFS && !serverConnected;
}

// Reads udpfs_ioman's counters. Speed is bytes over the time spent reading
// them, so idle time doesn't count. It holds the last value until at least
// 32 KB more has been read
static void updateNetSpeed() {
  static udpfsLinkStats last;
  static int haveLast;
  static char speed[16];
  udpfsLinkStats now;
  static uint64_t nextCheck;
  uint64_t ticks = GetTimerSystemTime();
  if (ticks < nextCheck)
    return;
  nextCheck = ticks + kBUSCLK / 2;
  if (!(LAUNCHER_OPTIONS.mode & MODE_UDPFS) || udpfsGetLinkStats(&now)) {
    serverConnected = 0;
    netSpeed[0] = '\0';
    return;
  }
  serverConnected = now.connected;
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

// Returns the ID to show for the title. A PS1 title's id is the name of its file
static const char *shownID(const Target *target) { return target->type == TARGET_PS2 ? target->id : "PS1"; }

static int canLaunch(Target *target) {
  updateNetSpeed();
  if (!offline(target))
    return 1;
  copyPrompt(target, offlineNote, 0);
  return 0;
}

static void initNetStatus() {
  char spec[UDPFS_LEASE_SPEC_LEN];
  netServer[0] = '\0';
  netPS2Address[0] = '\0';
  if (!(LAUNCHER_OPTIONS.mode & MODE_UDPFS) || udpfsGetAddressSpec(spec) < 0)
    return;
  spec[strcspn(spec, ",")] = '\0';
  strlcpy(netPS2Address, spec, sizeof(netPS2Address));
  const char *server = udpfsLaunchServer();
  strlcpy(netServer, server[0] ? server : "LAN server", sizeof(netServer));
}

int uiInit() {
  if (gsGlobal != NULL) {
    DPRINTF("Reinitializing UI\n");
    closeUI();
  }
  int res;
  if ((res = initScreen(LAUNCHER_OPTIONS.vmode)))
    return res;
  initScene();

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
  char *id;
  GSTEXTURE tex; // Mem and Clut belong to the cache
  int missing;
  unsigned int used; // 0 marks a free slot
} CoverCacheEntry;
static CoverCacheEntry coverCache[COVER_CACHE_SIZE];
static unsigned int coverClock;

static CoverCacheEntry *findCover(const char *titleID) {
  for (int i = 0; i < COVER_CACHE_SIZE; i++)
    if (coverCache[i].used && !strcmp(coverCache[i].id, titleID))
      return &coverCache[i];
  return NULL;
}

static void freeCover(CoverCacheEntry *e) {
  free(e->id);
  free(e->tex.Mem);
  free(e->tex.Clut);
  memset(e, 0, sizeof(*e));
}

static int readCoverPNG(GSTEXTURE *tex, const char *mountpoint, const char *titleID) {
  memset(tex, 0, sizeof(*tex));
  tex->Delayed = 1;
  snprintf(lineBuffer, 255, "%s%s/%s_COV.png", mountpoint, artPath, titleID);
  // gsKit allocates whatever size the header gives, so read it first
  uint8_t header[PNG_SIZE_BYTES];
  int fd = open(lineBuffer, O_RDONLY);
  if (fd < 0)
    return -1;
  int size = read(fd, header, sizeof(header));
  close(fd);
  if (size < 0 || !coverSizeAllowed(header, size))
    return -1;
  return gsKit_texture_png(gsGlobal, tex, lineBuffer);
}

// Reads the cover from the cover file ps2sync keeps on the HDD
static int readPackedCoverPNG(GSTEXTURE *tex, const char *titleID) {
  int size;
  void *png = readPackedCover(titleID, &size);
  if (!png)
    return -1;
  memset(tex, 0, sizeof(*tex));
  tex->Delayed = 1;
  int res = coverSizeAllowed(png, size) ? gsKit_texture_png_mem(gsGlobal, tex, png, size) : -1;
  free(png);
  return res;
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
  // UDPFS titles: try the cover file ps2sync keeps on the HDD and the HDD's
  // ART folder first, then fall back to the server
  if (device->mode == MODE_UDPFS) {
    res = readPackedCoverPNG(&e->tex, titleID);
    for (int i = 0; (res != 0) && (i < MAX_DEVICES); i++)
      if ((deviceModeMap[i].mode == MODE_ATA) && deviceModeMap[i].mountpoint)
        res = readCoverPNG(&e->tex, deviceModeMap[i].mountpoint, titleID);
  }
  if ((res != 0) && (device->mode == MODE_UDPFS)) {
    if (!allowNet || !serverConnected)
      return NULL; // e was freed above and stays a free slot
    u64 start = GetTimerSystemTime();
    res = readCoverPNG(&e->tex, device->mountpoint, titleID);
    int ms = (int)((GetTimerSystemTime() - start) / (kBUSCLK / 1000));
    coverNetMs = (coverNetMs < 0) ? ms : (coverNetMs * 3 + ms) / 4;
  } else if (res != 0) {
    res = readCoverPNG(&e->tex, device->mountpoint, titleID);
    if ((res != 0) && (device->mode == MODE_ATA))
      res = readPackedCoverPNG(&e->tex, titleID);
  }
  if (res != 0) {
    memset(&e->tex, 0, sizeof(e->tex));
    e->missing = 1;
  }
  e->id = strdup(titleID);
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
  closeCoverPack();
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

// Returns the scan order followed by the recent order, or NULL without play data
static Target **makeTitleOrder(TargetList *titles) {
  Target **order = NULL;
  for (Target *title = titles->first; title; title = title->next) {
    if (hasPlayData(title)) {
      order = malloc(2 * titles->total * sizeof(*order));
      break;
    }
  }
  if (order) {
    int i = 0;
    for (Target *title = titles->first; title; title = title->next)
      order[i++] = title;
    Target **recentOrder = order + titles->total;
    memcpy(recentOrder, order, titles->total * sizeof(*order));
    qsort(recentOrder, titles->total, sizeof(*recentOrder), compareRecentTitles);
  }
  return order;
}

// Reads the titles for POPS from the server. Returns NULL after telling the user if there are none
static TargetList *readPOPSTitles(void) {
  int y = gsGlobal->Height / 2 - 2 * getFontLineHeight();
  drawScene(0);
  drawTextWindow(30, y, gsGlobal->Width - 30, 0, 0, TextBrightColor, ALIGN_HCENTER, "Reading the PS1 games");
  showCopyScreen();

  TargetList *titles = calloc(1, sizeof(TargetList));
  updateNetSpeed();
  if (serverConnected && !findPOPSTitles(titles, popsDevice))
    return titles;
  freeTargetList(titles);
  drawScene(0);
  drawTextWindow(30, y, gsGlobal->Width - 30, 0, 0, TextBrightColor, ALIGN_HCENTER,
                 serverConnected ? "No .VCD files in the server's POPS folder" : offlineNote);
  drawTextWindow(30, gsGlobal->Height - footerHeight, gsGlobal->Width - 30, gsGlobal->Height, 0, HeaderTextColor, ALIGN_CENTER,
                 "Cross or Triangle to go back");
  showCopyScreen();
  waitForInput(PAD_CROSS | PAD_TRIANGLE);
  return NULL;
}

// Main UI loop. Displays the target list.
int uiLoop(TargetList *titles) {
  // Reinitialize UI if video mode doesn't match
  if ((LAUNCHER_OPTIONS.vmode != VMODE_NONE) && (gsGlobal->Mode != LAUNCHER_OPTIONS.vmode)) {
    uiInit();
  }

  int res = 0;
  Target **titleOrder = NULL;
  // titles is the view on the screen: one of these two
  TargetList *games = titles, *popsTitles = NULL;
  if ((gsGlobal == NULL) && (res = uiInit())) {
    DPRINTF("ERROR: Failed to init UI: %d\n", res);
    goto exit;
  }
  // Init gamepad inputs
  initPad();
  // Copy saves made since the last start before either copy of a game is played
  syncCards(titles, NULL);
  const char *syncProgram = updateSyncProgram();
  if (syncProgram) {
    closePad();
    closeUI();
    launchSyncProgram(syncProgram);
  }

  int isCoverUninitialized = 1;
  int coverSettle = 0;
  int prefetched = 0;
  int coverNetWait = 0;
  int selectedTitleIdx = 0;
  int otherIdx = 0; // Selection in the view that isn't on the screen
  int isOtherView = 0;
  int maxTitlesPerPage = (gsGlobal->Height - (headerHeight + footerHeight)) / getFontLineHeight();
  Target *curTarget = titles->first;

  // Keep both orders so ties retain their place and Name restores the exact scan order.
  int recent = 0;
  titleOrder = makeTitleOrder(titles);
  popsDevice = findPOPS();

  // Get last launched title and find it in the target list
  char *lastTitle = calloc(sizeof(char), PATH_MAX + 1);
  struct DeviceMapEntry *lastDevice = NULL;
  if (!getLastLaunchedTitle(lastTitle, &lastDevice)) {
    Target *last = findTitle(titles, lastTitle, lastDevice);
    if (last) {
      curTarget = last;
      selectedTitleIdx = last->idx;
    }
  }
  free(lastTitle);

  // Load cover art
  initNetStatus();
  updateNetSpeed();
  isCoverUninitialized = loadCoverArt(curTarget->device, curTarget->id, 1);

  // Main UI loop
  int frameCount = 0;
  int prevInput = 0;
  int input = 0;
  while (1) {
    stepScene();
    drawScene(1);
    gsKit_TexManager_nextFrame(gsGlobal);

    // Network numbers twice a second: a devctl, no network traffic
    updateNetSpeed();

    // Reload target if index has changed. The old cover is dropped right
    // away and the new one loads after the selection settles
    if (curTarget->idx != selectedTitleIdx || isOtherView) {
      isOtherView = 0;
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
      if (res == -2 && serverConnected) {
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
    const char *order = titles == popsTitles ? "PS1" : recent ? "Recent" : titleOrder || popsDevice ? "Name" : NULL;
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
      if (!canLaunch(curTarget))
        continue;
      if (curTarget->type == TARGET_POPS) {
        // Only returns if the title couldn't be started
        uiLaunchPOPSTitle(curTarget);
        input = -1;
        prevInput = 0;
        continue;
      }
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
    } else if ((input & PAD_TRIANGLE) && titles == games) { // Titles for POPS have no options
      input = -1;    // Force UI loop to wait once uiTitleOptionsLoop returns
      prevInput = 0; // Reset previous input
      Target *otherCopy = curTarget->otherCopy;
      int total = titles->total;
      if (recent) // A copy is added in scan order
        applyTitleOrder(titles, titleOrder);
      if ((res = uiTitleOptionsLoop(titles, curTarget)) < 0) {
        // Something went wrong, main loop must exit immediately
        goto done;
      }
      if (titles->total != total) {
        // Select the new copy, or the one left on the server
        if (titles->total > total)
          otherCopy = curTarget->otherCopy;
        curTarget = otherCopy;
        free(titleOrder);
        titleOrder = makeTitleOrder(titles);
        recent = recent && titleOrder;
      }
      if (recent)
        applyTitleOrder(titles, titleOrder + titles->total);
      selectedTitleIdx = curTarget->idx;
      prefetched = 0;
    } else if (input & PAD_START) {
      // Quit
      break;
    } else if (selectPressed && (titleOrder || popsDevice)) {
      // Name, Recent if there is play data, then PS1 if the server has POPStarter
      int showPOPS = titles == games && popsDevice && (recent || !titleOrder);
      if (titles == games && titleOrder) {
        recent = !recent;
        applyTitleOrder(titles, titleOrder + (recent ? titles->total : 0));
        selectedTitleIdx = curTarget->idx;
        prefetched = 0;
      }
      if (showPOPS && !popsTitles && !(popsTitles = readPOPSTitles())) {
        input = -1;
        prevInput = 0;
      } else if (showPOPS || titles != games) {
        titles = showPOPS ? popsTitles : games;
        int idx = selectedTitleIdx;
        selectedTitleIdx = otherIdx;
        otherIdx = idx;
        isOtherView = 1;
      }
    }
  }

exit:
  closePad();
  closeUI();
done:
  if (popsTitles)
    freeTargetList(popsTitles);
  free(titleOrder);
  return res;
}

// Draws a button and what it does. Returns the X coordinate after it
static int drawHint(int x, IconType icon, const char *label) {
  int y = gsGlobal->Height - footerHeight;
  drawIconWindow(x, y, 0, gsGlobal->Height, 0, TextureColor, ALIGN_VCENTER, icon);
  x += getIconWidth(icon) + 5;
  drawTextWindow(x, y, 0, gsGlobal->Height - 1, 0, HeaderTextColor, ALIGN_VCENTER, label);
  return x + getLineWidth(label);
}

static void drawTitleListFooter(int baseX, int canSort, int hasOptions) {
  const char *view = popsDevice ? "View" : "Sort";
  // Evenly spaced: the first hint starts at baseX and the last one ends at the same distance from the right
  int exitX = gsGlobal->Width - baseX - getIconWidth(ICON_START) - 5 - getLineWidth("Exit");
  drawHint(baseX, ICON_CROSS, "Play");
  if (hasOptions)
    drawHint(baseX + (exitX - baseX) / 3, ICON_TRIANGLE, "Options");
  if (canSort)
    drawHint(baseX + (exitX - baseX) * 2 / 3, ICON_SELECT, view);
  drawHint(exitX, ICON_START, "Exit");
}

// Dims a text color, down to a third at 0
static uint64_t dim(uint64_t color, float light) {
  int scale = 85 + (light < 1 ? light : 1) * 171;
  uint64_t result = color & ~0xFFFFFFull;
  for (int shift = 0; shift < 24; shift += 8)
    result |= (((color >> shift) & 0xFF) * scale >> 8) << shift;
  return result;
}

// Draws the cover with a glow around it and a faint reflection under it
static void drawCover(GSTEXTURE *cover, int x1, int y1, int x2, int y2) {
  float centerX = (x1 + x2) / 2.0f, centerY = (y1 + y2) / 2.0f;
  float w = x2 - x1, h = y2 - y1;
  // Hold back the lights behind the cover and the text under it
  drawShade(centerX, centerY, w * 1.2f, h * 0.95f, 0x60);
  drawShade(centerX, y2 + REFLECTION_HEIGHT + 3 * getFontLineHeight(), w, 5 * getFontLineHeight(), 0x68);
  drawGlow(centerX, centerY, w * 0.85f, h * 0.75f, CoverGlowColor);
  if (!cover) {
    drawRect(x1, y1, x2, y2, 1, BGColor);
    // Leave it empty while scrolling rather than flash "No cover art"
    if (!coverPending)
      drawTextWindow(x1, y1, x2, y2, 1, FontMainColor, ALIGN_CENTER, "No cover art");
    return;
  }
  // Temporaily disable alpha blending
  // Some PNGs require inverted alpha channel value to display properly
  // Since cover art has nothing to blend, we can bypass the issue altogether
  gsGlobal->PrimAlphaEnable = GS_SETTING_OFF;
  gsKit_prim_sprite_texture(gsGlobal, cover, x1, y1, 0.0f, 0.0f, x2, y2, cover->Width, cover->Height, 2, TextureColor);
  gsGlobal->PrimAlphaEnable = GS_SETTING_ON;

  // The reflection is added to the background at a fixed alpha for the same reason
  const uint64_t near = GS_SETREG_RGBA(0x24, 0x24, 0x28, 0x80), far = GS_SETREG_RGBA(0x00, 0x00, 0x00, 0x80);
  float v = cover->Height * (1 - REFLECTION_HEIGHT / h);
  gsKit_set_primalpha(gsGlobal, GS_SETREG_ALPHA(0, 2, 2, 1, 0x80), 0);
  gsKit_set_test(gsGlobal, GS_ATEST_OFF);
  gsKit_prim_quad_goraud_texture_3d(gsGlobal, cover, x1, y2 + 2, 0, 0, cover->Height, x2, y2 + 2, 0, cover->Width, cover->Height, x1,
                                    y2 + 2 + REFLECTION_HEIGHT, 0, 0, v, x2, y2 + 2 + REFLECTION_HEIGHT, 0, cover->Width, v, near, near, far, far);
  gsKit_set_test(gsGlobal, GS_ATEST_ON);
  gsKit_set_primalpha(gsGlobal, GS_SETREG_ALPHA(0, 1, 0, 1, 0), 0);
}

// Draws title list
static void drawTitleList(TargetList *titles, Target *selected, int maxTitlesPerPage, GSTEXTURE *selectedTitleCover, const char *order) {
  static int coverSlide;
  int selectedTitleIdx = selected->idx;
  int curPage = selectedTitleIdx / maxTitlesPerPage;
  int lh = getFontLineHeight();

  // Draw header and footer
  int titleY = headerHeight;
  int baseX = keepoutArea + 10;
  int headerY = headerHeight - lh;
  snprintf(lineBuffer, sizeof(lineBuffer), "%s%s%d / %d", order ? order : "", order ? "   " : "", selectedTitleIdx + 1, titles->total);
  int countX = gsGlobal->Width - baseX - getLineWidth(lineBuffer);
  drawText(countX, headerY, 0, 0, 0, HeaderTextColor, lineBuffer);

  // UDPFS status: a status light and the server the titles come from
  if (netServer[0]) {
    int ledY = headerY + (lh - 8) / 2;
    int glow = pulse(120, 0x50);
    // Amber when disconnected or cover reads are slow
    int red = (!serverConnected || coverNetSlow()) ? 0xD0 : 0x30;
    drawGlow(baseX + 4, ledY + 4, 14, 14, GS_SETREG_RGBA(red, 0xD0, 0x60 - red / 4, 0x20 + glow / 2));
    drawRect(baseX, ledY, baseX + 8, ledY + 8, 0, GS_SETREG_RGBA(red, 0xA0 + glow, 0x60 - red / 4, 0x80));
    drawTextWindow(baseX + 14, headerY, countX - 12, 0, 0, HeaderTextColor, ALIGN_LEFT, netServer);
  }

  drawTitleListFooter(baseX, order != NULL, selected->type != TARGET_POPS);

  // Draw title list
  Target *curTitle = titles->first;

  titleY += lh / 2;

  // Cover art eases in from the right once it has loaded
  if (coverFresh)
    coverSlide = 18;
  else
    coverSlide = coverSlide * 3 / 4;
  coverFresh = 0;
  int cx1 = coverArtX1 + coverSlide, cx2 = coverArtX2 + coverSlide;
  // Leave room for the reflection and six lines under it
  int cy2 = gsGlobal->Height - footerHeight + lh / 2 - REFLECTION_HEIGHT - 6 - 6 * lh;
  if (cy2 > coverArtY2)
    cy2 = coverArtY2;
  // PS1 covers are square: keep their shape in the space of a PS2 cover
  int coverHeight = COVER_ART_RES_H;
  if (selectedTitleCover && selectedTitleCover->Height * COVER_ART_RES_W < selectedTitleCover->Width * COVER_ART_RES_H)
    coverHeight = COVER_ART_RES_W * selectedTitleCover->Height / selectedTitleCover->Width;
  int cy1 = cy2 - coverHeight;
  drawCover(selectedTitleCover, cx1, cy1, cx2, cy2);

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
      int infoY = drawTextWindow(coverArtX1, cy2 + REFLECTION_HEIGHT + 6, coverArtX2, 0, 0, TextBrightColor, ALIGN_HCENTER, shownID(curTitle));
      infoY = drawTextWindow(coverArtX1, infoY, coverArtX2, 0, 0, TextAccentColor, ALIGN_HCENTER, modeToString(curTitle->device->mode));
      if (offline(curTitle))
        infoY = drawTextWindow(coverArtX1, infoY, coverArtX2, 0, 0, TextBrightColor, ALIGN_HCENTER, "Server can't\nbe reached");
      else if ((curTitle->device->mode == MODE_UDPFS) && netPS2Address[0]) {
        snprintf(lineBuffer, 255, "PS2 %s", netPS2Address);
        infoY = drawTextWindow(coverArtX1 - 20, infoY, coverArtX2 + 20, 0, 0, HeaderTextColor, ALIGN_HCENTER, lineBuffer);
      }
      if ((curTitle->device->mode == MODE_UDPFS) && serverConnected && netSpeed[0])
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
    int right = coverArtX1 - 24;
    if (curTitle->otherCopy && isLocalDrive(curTitle->device)) {
      const char *tag = "[on this PS2]";
      drawTextWindow(baseX, titleY, right, 0, 0, TextAccentColor, ALIGN_RIGHT, tag);
      right -= getLineWidth(tag) + 12;
    }
    // Titles fade towards the top and bottom of the list
    int row = curTitle->idx - maxTitlesPerPage * curPage, rowsLeft = maxTitlesPerPage - 1 - row;
    float light = ((row < rowsLeft ? row : rowsLeft) + 1) / 3.0f;
    if (selectedTitleIdx != curTitle->idx)
      titleY = drawText(baseX, titleY, 0, right, 0, dim(offline(curTitle) ? OfflineTextColor : FontMainColor, light), curTitle->name);
    else if (offline(curTitle))
      titleY = drawGlowText(baseX, titleY, right, OfflineSelectedColor, OfflineGlowColor, curTitle->name);
    else
      titleY = drawGlowText(baseX, titleY, right, ColorSelected, GlowColor, curTitle->name);

  next:
    curTitle = curTitle->next;
  }
}

static void drawTitleOptionsFooter(int baseX) {
  drawIconWindow(baseX, gsGlobal->Height - footerHeight, 0, gsGlobal->Height, 0, TextureColor, ALIGN_CENTER, ICON_CIRCLE);
  drawIconWindow(baseX + getIconWidth(ICON_CIRCLE), gsGlobal->Height - footerHeight, 0, gsGlobal->Height, 0, TextureColor, ALIGN_CENTER, ICON_CROSS);
  drawTextWindow(baseX + 5 + getIconWidth(ICON_CIRCLE) + getIconWidth(ICON_CROSS), gsGlobal->Height - 1 - footerHeight, 0, gsGlobal->Height, 0,
                 HeaderTextColor, ALIGN_VCENTER, "Toggle");

  drawIconWindow((gsGlobal->Width * 3 / 8) - getIconWidth(ICON_SQUARE), gsGlobal->Height - footerHeight, gsGlobal->Width, gsGlobal->Height, 0,
                 TextureColor, ALIGN_VCENTER, ICON_SQUARE);
  drawTextWindow((gsGlobal->Width * 3 / 8) + 5, gsGlobal->Height - footerHeight, gsGlobal->Width, gsGlobal->Height, 0, HeaderTextColor, ALIGN_VCENTER,
                 "Test");

  drawIconWindow((gsGlobal->Width * 5 / 8), gsGlobal->Height - footerHeight, gsGlobal->Width - getLineWidth("Save") - 5, gsGlobal->Height, 0,
                 TextureColor, ALIGN_VCENTER, ICON_START);
  drawTextWindow((gsGlobal->Width * 5 / 8) + 5 + getIconWidth(ICON_START), gsGlobal->Height - 1 - footerHeight, gsGlobal->Width, gsGlobal->Height, 0,
                 HeaderTextColor, ALIGN_VCENTER, "Save");

  drawIconWindow(gsGlobal->Width - baseX - 5 - getIconWidth(ICON_TRIANGLE) - getLineWidth("Cancel"), gsGlobal->Height - footerHeight,
                 gsGlobal->Width - baseX, gsGlobal->Height, 0, TextureColor, ALIGN_VCENTER | ALIGN_LEFT, ICON_TRIANGLE);
  drawTextWindow(0, gsGlobal->Height - 1 - footerHeight, gsGlobal->Width - baseX, gsGlobal->Height, 0, HeaderTextColor, ALIGN_VCENTER | ALIGN_RIGHT,
                 "Cancel");

  drawTextWindow(0, gsGlobal->Height - 1 - footerHeight - getFontLineHeight() / 2, gsGlobal->Width, gsGlobal->Height, 0, HeaderTextColor,
                 ALIGN_TOP | ALIGN_HCENTER, "Switch views");
  drawIconWindow(0, gsGlobal->Height - footerHeight - getFontLineHeight() / 2, (gsGlobal->Width - getLineWidth("Switch views")) / 2 - 5,
                 gsGlobal->Height, 0, TextureColor, ALIGN_TOP | ALIGN_RIGHT, ICON_L1);
  drawIconWindow((gsGlobal->Width + getLineWidth("Switch views")) / 2 + 5, gsGlobal->Height - footerHeight - getFontLineHeight() / 2, gsGlobal->Width,
                 gsGlobal->Height, 0, TextureColor, ALIGN_TOP | ALIGN_LEFT, ICON_R1);
}

static void drawCopyScreen(Target *target, const char *message, const char *footer) {
  int lh = getFontLineHeight();
  drawScene(0);
  snprintf(lineBuffer, sizeof(lineBuffer), "%s\n%s", target->name, shownID(target));
  drawTextWindow(30, headerHeight - lh, gsGlobal->Width - 30, 0, 0, HeaderTextColor, ALIGN_HCENTER, lineBuffer);
  drawTextWindow(30, gsGlobal->Height / 2 - 2 * lh, gsGlobal->Width - 30, 0, 0, TextBrightColor, ALIGN_HCENTER, message);
  drawTextWindow(30, gsGlobal->Height - footerHeight, gsGlobal->Width - 30, gsGlobal->Height, 0, HeaderTextColor, ALIGN_CENTER, footer);
}

static void showCopyScreen(void) {
  gsKit_queue_exec(gsGlobal);
  gsKit_finish();
  gsKit_sync_flip(gsGlobal);
}

int copyProgress(Target *target, const char *phase, uint64_t done, uint64_t total, const char *rate) {
  stepScene();
  drawCopyScreen(target, phase, "Triangle to stop");
  if (total) {
    int y = gsGlobal->Height / 2;
    int width = gsGlobal->Width - 120;
    drawRect(60, y, 60 + width, y + 10, 0, AccentDimColor);
    int end = 60 + width * done / total;
    drawRect(60, y, end, y + 10, 0, AccentColor);
    drawGlow(end, y + 5, 40, 24, GlowColor);
    snprintf(lineBuffer, sizeof(lineBuffer), "%u%%   %s", (unsigned)(done * 100 / total), rate);
    drawTextWindow(30, y + getFontLineHeight(), gsGlobal->Width - 30, 0, 0, TextAccentColor, ALIGN_HCENTER, lineBuffer);
  }
  showCopyScreen();
  return pollInput() & PAD_TRIANGLE;
}

int copyPrompt(Target *target, const char *message, int confirm) {
  static const char *const footers[] = {"Cross or Triangle to go back", "Cross to delete     Triangle to cancel",
                                        "Cross to save     Triangle to cancel", "Cross to install     Triangle for later"};
  drawCopyScreen(target, message, footers[confirm]);
  showCopyScreen();
  return !(waitForInput(PAD_CROSS | PAD_TRIANGLE) & PAD_TRIANGLE);
}

CardAction cardPrompt(Target *target, const char *message) {
  drawCopyScreen(target, message, "Cross: server     Square: this PS2     Triangle: later");
  showCopyScreen();
  int input = waitForInput(PAD_CROSS | PAD_SQUARE | PAD_TRIANGLE);
  if (input & PAD_TRIANGLE)
    return CARD_KEEP;
  return (input & PAD_CROSS) ? CARD_DOWNLOAD : CARD_UPLOAD;
}

// Draws well-known Neutrino arguments
// Returns -1 if error occurs
int uiTitleOptionsLoop(TargetList *titles, Target *target) {
  int res = 0;

  // Load arguments from config files
  ArgumentList *titleArguments = loadLaunchArgumentLists(target);
  int input = 0;
  int activeArgumentIdx = 0;
  int hasServerCopy = target->otherCopy && isLocalDrive(target->device);
  struct DeviceMapEntry *drive = target->device->mode == MODE_UDPFS && !target->otherCopy ? firstLocalDrive() : NULL;
  const char *action = hasServerCopy ? "Delete from this PS2" : drive ? "Copy to this PS2" : NULL;
  int itemCount = uiArgumentsTotal + (action != NULL);
  int split = 0;
  while (split < uiArgumentsTotal && strcmp(uiArguments[split].arg, "gsm"))
    split++;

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
    drawScene(0);

    // Draw header
    if (titleInfo[0])
      snprintf(lineBuffer, sizeof(lineBuffer), "%.*s\n%s", (int)(sizeof(lineBuffer) - strlen(titleInfo) - 2), target->name, titleInfo);
    else
      snprintf(lineBuffer, sizeof(lineBuffer), "%s\n%s", target->name, target->id);
    int headerBottom = drawTextWindow(baseX, headerHeight - lh, gsGlobal->Width - baseX, 0, 0, HeaderTextColor, ALIGN_HCENTER, lineBuffer);

    int startY = (titleInfo[0] ? headerBottom : headerHeight + lh) + lh / 2;
    // Split before the video modes so the action fits above the footer on NTSC.
    int secondPage = action && activeArgumentIdx >= split;
    int first = secondPage ? split : 0;
    int end = action && !secondPage ? split : uiArgumentsTotal;
    for (i = first; i < end; i++) {
      startY = lh / 2 +
               uiArguments[i].draw(&uiArguments[i], (i == activeArgumentIdx) ? 1 : 0, baseX, startY, 0, gsGlobal->Width - baseX, 0);
    }

    if (action) {
      int selected = activeArgumentIdx == uiArgumentsTotal;
      drawItem(baseX + getIconWidth(ICON_ENABLED), startY, 0, selected, secondPage ? action : "More options below");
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
      if (!canLaunch(target))
        continue;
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
    } else if (activeArgumentIdx == uiArgumentsTotal) {
      if (input & PAD_UP)
        activeArgumentIdx--;
      else if (input & PAD_DOWN)
        activeArgumentIdx = 0;
      else if (input & (PAD_CROSS | PAD_CIRCLE)) {
        if (drive && !canLaunch(target))
          continue;
        if (drive ? copyGame(titles, target, drive) : deleteGame(titles, target))
          goto exit;
      }
    } else {
      switch (uiArguments[activeArgumentIdx].handleInput(&uiArguments[activeArgumentIdx], input)) {
      case ACTION_CHANGED:
        uiArguments[activeArgumentIdx].marshal(&uiArguments[activeArgumentIdx], titleArguments);
        break;
      case ACTION_NEXT_ARGUMENT:
        if (activeArgumentIdx + 1 < itemCount)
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
    drawScene(0);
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
        drawIconWindow(baseX, startY, 20, startY + getFontLineHeight(), 0, TextureColor, ALIGN_CENTER, ICON_ENABLED);

      snprintf(lineBuffer, 255, "%s%s%s %s", ((argument->isGlobal) ? "[G] " : ""), argument->arg, (!strlen(argument->value)) ? "" : ":",
               argument->value);
      startY = drawItem(baseX + getIconWidth(ICON_ENABLED), startY, 0, selectedArgIdx == idx, lineBuffer);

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
      if (!canLaunch(target))
        continue;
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
    drawScene(0);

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
          startY = drawText(baseX + getIconWidth(ICON_ENABLED), startY, 0, gsGlobal->Width - baseX, 0, HeaderTextColor, lineBuffer);
          continue;
        }
        if (c->enabled)
          drawIconWindow(baseX, startY, 20, startY + lh, 0, TextureColor, ALIGN_CENTER, ICON_ENABLED);
        startY = drawItem(baseX + getIconWidth(ICON_ENABLED), startY, gsGlobal->Width - baseX, i == selected, c->name);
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
      if (!canLaunch(target))
        continue;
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

// Draws the launch card for target. status, when set, replaces the title's path.
// gameID is shown as a barcode for devices like the RetroGEM, or is NULL
static void drawLaunchCard(Target *target, const char *status, const char *gameID) {
  drawScene(0);

  int lh = getFontLineHeight();
  int x1 = keepoutArea + 30, x2 = gsGlobal->Width - x1;
  int y = gsGlobal->Height / 2 - 3 * lh;
  drawTextWindow(x1, y + lh / 2, x2, 0, 0, TextAccentColor, ALIGN_HCENTER, "Launching");
  int width = getLineWidth(target->name);
  int nameX = width < x2 - x1 ? (gsGlobal->Width - width) / 2 : x1;
  drawGlowText(nameX, y + 2 * lh, x2, ColorSelected, GlowColor, target->name);
  drawTextWindow(x1, y + 3 * lh, x2, 0, 0, TextBrightColor, ALIGN_HCENTER, shownID(target));
  drawTextWindow(x1, y + 9 * lh / 2, x2, 0, 0, status ? TextAccentColor : HeaderTextColor, ALIGN_HCENTER, status ? status : target->fullPath);
  if (gameID)
    drawGameID(gameID);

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

  syncCards(NULL, target);
  drawLaunchCard(target, NULL, target->id);

  // Cleanup the UI and launch title
  closePad();
  closeUI();
  launchTitle(target, arguments);
}

// Gets the memory card ready, loads POPStarter and launches the PS1 title in POPS.
// Returns to the title list with the UI still open if one of them failed
static void uiLaunchPOPSTitle(Target *target) {
  ProgramLaunch launch;
  char discID[DISC_ID_SIZE], address[UDPFS_LEASE_SPEC_LEN];
  drawLaunchCard(target, "Checking the memory card", NULL);
  if (udpfsGetAddressSpec(address) < 0)
    address[0] = '\0';
  if (preparePOPSCard(target, address, udpfsServerAddress(), LAUNCHER_OPTIONS.udpfsKey))
    return;

  // The barcode stays on the screen while POPStarter is read
  int hasID = !getPOPSDiscID(target->fullPath, discID);
  drawLaunchCard(target, "Loading POPStarter", hasID ? discID : NULL);
  const char *error = loadPOPS(&launch, target, PROGRAM_BUFFER);
  if (error) {
    copyPrompt(target, error, 0);
    return;
  }

  closePad();
  closeUI();
  launchPOPS(target, &launch);
}

//
// Splash screen functions
//

// Only touched by the main thread
static StartupScreen splash = {.left = GIT_VERSION};

int startSplashScreen() {
  showStartup(&splash);
  return startStartup("NHDDL");
}

void stopUISplashThread() { stopStartup(); }

// Logs to splash screen and debug console
void uiSplashLogString(UILogLevelType level, const char *str, ...) {
  va_list args;
  va_start(args, str);
  vsnprintf(splash.detail, sizeof(splash.detail), str, args);
  va_end(args);
  DPRINTF("%s", splash.detail);

  int problem = level == LEVEL_WARN || level == LEVEL_ERROR;
  strlcpy(splash.status, problem ? "" : "Loading your games", sizeof(splash.status));
  splash.statusColor = TextBrightColor;
  splash.detailColor = level == LEVEL_WARN ? WarnTextColor : level == LEVEL_ERROR ? ErrorTextColor : HeaderTextColor;
  showStartup(&splash);

  if (level != LEVEL_INFO_NODELAY)
    sleep(problem ? 2 : 1);
}

// Sets Neutrino version on the splash screen
void uiSplashSetNeutrinoVersion(const char *str) {
  if (str[0] == '\0')
    return;

  snprintf(splash.right, sizeof(splash.right), "Neutrino%s", str);
  showStartup(&splash);
}
