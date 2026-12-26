// Implements support for MMCE devices
#include "common.h"
#include "devices/devices.h"
#include "dprintf.h"
#include "options.h"
#include "plays.h"
#include "ui/scene.h"
#include "ui/ui.h"
#include <errno.h>
#define NEWLIB_PORT_AWARE
#include <fileXio_rpc.h>
#include <kernel.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static char udpfsMountpoint[] = "udpfs0:";
// Read once the server answers, freed by udpfsLoadPlays
static PlayEntry *plays;

// Reads the play history and shows it as the towers of the splash screen
static void readServerPlays(void) {
  char path[PATH_MAX + 1];
  buildConfigFilePath(path, udpfsMountpoint, "plays.txt");
  // The UDPFS summary is generated on open. Older servers may not serve it.
  FILE *file = fopen(path, "r");
  if (!file)
    return;
  plays = readPlays(file);
  fclose(file);
  uint8_t heights[SKYLINE_MAX];
  setSkyline(heights, playHeights(plays, heights, SKYLINE_MAX));
}

void udpfsLoadPlays(TargetList *titles, struct DeviceMapEntry *device) {
  if (!plays)
    return;

  for (Target *title = titles->first; title; title = title->next) {
    // The server only knows its own path of a game that is also on a local drive
    Target *server = title->device != device && title->otherCopy ? title->otherCopy : title;
    if (server->device != device)
      continue;
    char *serverPath = server->fullPath;
    int pathIdx = getRelativePathIdx(serverPath);
    if (pathIdx < 0)
      continue;
    const char *relativePath = serverPath + pathIdx;
    while (*relativePath == '/' || *relativePath == '\\')
      relativePath++;
    const PlayEntry *entry = findPlay(plays, relativePath, title->id);
    if (entry) {
      title->lastPlayed = entry->lastPlayed;
      title->playSeconds = entry->seconds;
    }
  }
  freePlays(plays);
  plays = NULL;
}

// Mirrors ms_netcfg_t and UDPFS_DEVCTL_GET_NETCFG from this repo's
// neutrino/common/include/ministack_netcfg.h. udpfs_ioman answers it
#define UDPFS_DEVCTL_GET_NETCFG 0x5501
#define MS_NETCFG_DHCP 0x1
// dns was added last: an older udpfs_ioman fills only the fields before it.
typedef struct {
  uint32_t ip, mask, router, server, lease_s, flags, dns;
} udpfsNetcfg;

// Mirrors UDPFS_DEVCTL_GET_STATS and udpfs_live_stats_t
#define UDPFS_DEVCTL_GET_STATS 0x5502

// Mirrors UDPFS_DEVCTL_GET_SERVERS and udpfs_servers_report_t.
#define UDPFS_DEVCTL_GET_SERVERS 0x5503
#define UDPFS_SERVERS_MAX 4
#define UDPFS_SERVER_ANSWERED 1
#define UDPFS_SERVER_BAD_ENTRY 2
#define UDPFS_SERVER_LOOKUP_FAILED 3
#define UDPFS_SERVER_NO_ANSWER 4

typedef struct {
  char text[72];
  uint16_t port;
  uint32_t ip, result;
  int32_t detail;
} udpfsServerEntry;

typedef struct {
  uint32_t count;
  int32_t chosen;
  uint32_t ignored, broadcast_result;
  udpfsServerEntry entries[UDPFS_SERVERS_MAX];
} udpfsServersReport;

static char chosenServer[72], chosenAddress[22], serverStatus[640];
static int haveServerReport;

char *udpfsLaunchServer(void) {
  static char first[sizeof(LAUNCHER_OPTIONS.udpfsServer)];
  const char *start = LAUNCHER_OPTIONS.udpfsServer;
  size_t len;

  if (haveServerReport)
    return chosenServer;

  // Without a report, pass the first entry of the list. Neutrino takes one host.
  start += strspn(start, ", \t");
  len = strcspn(start, ",");
  while (len && (start[len - 1] == ' ' || start[len - 1] == '\t'))
    len--;
  memcpy(first, start, len);
  first[len] = '\0';
  return first;
}

const char *udpfsServerAddress(void) {
  return chosenAddress;
}

const char *udpfsLaunchStatus(void) {
  return serverStatus;
}

static void logServerStatus(const char *line, UILogLevelType level) {
  size_t len = strlen(serverStatus);
  uiSplashLogString(level, "%s", line);
  snprintf(serverStatus + len, sizeof(serverStatus) - len, "%s", line);
}

// Returns a negative value when a report confirms the connection failed.
static int readServerReport(void) {
  udpfsServersReport report = {0};
  char line[128];

  chosenServer[0] = '\0';
  chosenAddress[0] = '\0';
  serverStatus[0] = '\0';
  haveServerReport = 0;
  if (fileXioDevctl(udpfsMountpoint, UDPFS_DEVCTL_GET_SERVERS, NULL, 0, &report, sizeof(report)) < 0 ||
      report.count > UDPFS_SERVERS_MAX || report.chosen < -1 || report.chosen >= (int32_t)report.count)
    return 0;
  haveServerReport = 1;
  if (!LAUNCHER_OPTIONS.udpfsServer[0])
    return 0;

  for (uint32_t i = 0; i < report.count; i++) {
    const udpfsServerEntry *entry = &report.entries[i];
    switch (entry->result) {
    case UDPFS_SERVER_BAD_ENTRY:
      snprintf(line, sizeof(line), "UDPFS: %s: bad entry\n", entry->text);
      break;
    case UDPFS_SERVER_LOOKUP_FAILED:
      snprintf(line, sizeof(line), "UDPFS: %s: lookup failed (%d)\n", entry->text, (int)entry->detail);
      break;
    case UDPFS_SERVER_NO_ANSWER:
      snprintf(line, sizeof(line), "UDPFS: %s: no answer\n", entry->text);
      break;
    default:
      continue;
    }
    logServerStatus(line, LEVEL_INFO);
  }
  if (report.ignored) {
    snprintf(line, sizeof(line), "UDPFS: ignoring %u extra server entries\n", (unsigned)report.ignored);
    logServerStatus(line, LEVEL_INFO);
  }
  if (report.chosen >= 0) {
    const udpfsServerEntry *entry = &report.entries[report.chosen];
    snprintf(chosenServer, sizeof(chosenServer), "%s", entry->text);
    snprintf(chosenAddress, sizeof(chosenAddress), "%u.%u.%u.%u:%u", (unsigned)(entry->ip >> 24), (unsigned)(entry->ip >> 16) & 0xff,
             (unsigned)(entry->ip >> 8) & 0xff, (unsigned)entry->ip & 0xff, entry->port);
    snprintf(line, sizeof(line), "UDPFS: using %s\n", chosenServer);
    logServerStatus(line, LEVEL_INFO);
  } else if (report.broadcast_result == UDPFS_SERVER_ANSWERED) {
    logServerStatus("UDPFS: using broadcast discovery\n", LEVEL_INFO);
  } else {
    logServerStatus("UDPFS: no server answered\n", LEVEL_ERROR);
    return -ENODEV;
  }
  return 0;
}

int udpfsGetLinkStats(udpfsLinkStats *stats) {
  memset(stats, 0, sizeof(*stats));
  int r = fileXioDevctl(udpfsMountpoint, UDPFS_DEVCTL_GET_STATS, NULL, 0, stats, sizeof(*stats));
  return (r < 0) ? r : 0;
}

// If ministack leased its address with DHCP, writes it to addr (16 bytes) and returns 0.
// Returns -ENOENT for a static address, or the devctl error (e.g. with a udpfs_ioman
// that does not support it).
int udpfsGetDHCPAddress(char *addr) {
  udpfsNetcfg nc = {0};
  int r = fileXioDevctl(udpfsMountpoint, UDPFS_DEVCTL_GET_NETCFG, NULL, 0, &nc, sizeof(nc));
  if (r < 0)
    return r;
  if (!(nc.flags & MS_NETCFG_DHCP))
    return -ENOENT;
  snprintf(addr, 16, "%u.%u.%u.%u", (unsigned)(nc.ip >> 24), (unsigned)(nc.ip >> 16) & 0xff, (unsigned)(nc.ip >> 8) & 0xff,
           (unsigned)nc.ip & 0xff);
  return 0;
}

// Writes ministack's address to spec (UDPFS_LEASE_SPEC_LEN bytes) in the form
// Neutrino's -ip= takes: "a.b.c.d", then ",mask=a.b.c.d" and ",gw=a.b.c.d" when
// ministack has a route, and ",dns=a.b.c.d" when it has a DNS server. In game,
// Neutrino needs the route to reach a server outside the PS2's subnet and the DNS
// server to look up a server given by name.
// Returns 0 for a DHCP lease, 1 for a static address, or the devctl error.
int udpfsGetAddressSpec(char *spec) {
  udpfsNetcfg nc = {0};
  int r = fileXioDevctl(udpfsMountpoint, UDPFS_DEVCTL_GET_NETCFG, NULL, 0, &nc, sizeof(nc));
  if (r < 0)
    return r;
  int n = snprintf(spec, UDPFS_LEASE_SPEC_LEN, "%u.%u.%u.%u", (unsigned)(nc.ip >> 24), (unsigned)(nc.ip >> 16) & 0xff,
                   (unsigned)(nc.ip >> 8) & 0xff, (unsigned)nc.ip & 0xff);
  if (nc.mask != 0 && nc.router != 0)
    n += snprintf(&spec[n], UDPFS_LEASE_SPEC_LEN - n, ",mask=%u.%u.%u.%u,gw=%u.%u.%u.%u", (unsigned)(nc.mask >> 24),
             (unsigned)(nc.mask >> 16) & 0xff, (unsigned)(nc.mask >> 8) & 0xff, (unsigned)nc.mask & 0xff,
             (unsigned)(nc.router >> 24), (unsigned)(nc.router >> 16) & 0xff, (unsigned)(nc.router >> 8) & 0xff,
             (unsigned)nc.router & 0xff);
  if (nc.dns != 0)
    snprintf(&spec[n], UDPFS_LEASE_SPEC_LEN - n, ",dns=%u.%u.%u.%u", (unsigned)(nc.dns >> 24), (unsigned)(nc.dns >> 16) & 0xff,
             (unsigned)(nc.dns >> 8) & 0xff, (unsigned)nc.dns & 0xff);
  return (nc.flags & MS_NETCFG_DHCP) ? 0 : 1;
}

// Initializes map entries for MMCE devices
int initUDPFSDevices(int newDeviceIdx) {
  DIR *directory;

  int deviceCount = 0;

  if (readServerReport() < 0)
    return 0;

  // Check right away, then every 100 ms for up to 40 seconds
  const struct timespec retryDelay = {.tv_nsec = 100000000};
  for (int attempts = 400; attempts > 0; attempts--) {
    directory = opendir(udpfsMountpoint);
    if (directory != NULL) {
      closedir(directory);
      readServerPlays();
      uiSplashLogString(LEVEL_INFO_NODELAY, "Found device %s\n", udpfsMountpoint);
      char addr[16];
      if (!udpfsGetDHCPAddress(addr))
        uiSplashLogString(LEVEL_INFO_NODELAY, "PS2 IP address %s (DHCP)\n", addr);

      deviceModeMap[newDeviceIdx].mode = MODE_UDPFS;
      deviceModeMap[newDeviceIdx].index = 0;
      deviceModeMap[newDeviceIdx].mountpoint = strdup(udpfsMountpoint);
      deviceModeMap[newDeviceIdx].scan = &findISO;

      deviceCount++;
      newDeviceIdx++;
      return deviceCount;
    }
    if (attempts > 1)
      nanosleep(&retryDelay, NULL);
  }
  return 0;
}
