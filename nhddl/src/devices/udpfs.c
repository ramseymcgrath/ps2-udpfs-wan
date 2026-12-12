// Implements support for MMCE devices
#include "common.h"
#include "devices/devices.h"
#include "dprintf.h"
#include "options.h"
#include "plays.h"
#include "ui/ui.h"
#include <errno.h>
#define NEWLIB_PORT_AWARE
#include <fileXio_rpc.h>
#include <kernel.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char udpfsMountpoint[] = "udpfs0:";

void udpfsLoadPlays(TargetList *titles, struct DeviceMapEntry *device) {
  char path[PATH_MAX + 1];
  buildConfigFilePath(path, device->mountpoint, "plays.txt");
  // The UDPFS summary is generated on open. Older servers may not serve it.
  FILE *file = fopen(path, "r");
  if (!file)
    return;
  PlayEntry *entries = readPlays(file);
  fclose(file);
  if (!entries)
    return;

  for (Target *title = titles->first; title; title = title->next) {
    if (title->device != device)
      continue;
    int pathIdx = getRelativePathIdx(title->fullPath);
    if (pathIdx < 0)
      continue;
    const char *relativePath = title->fullPath + pathIdx;
    while (*relativePath == '/' || *relativePath == '\\')
      relativePath++;
    const PlayEntry *entry = findPlay(entries, relativePath, title->id);
    if (entry) {
      title->lastPlayed = entry->lastPlayed;
      title->playSeconds = entry->seconds;
    }
  }
  freePlays(entries);
}

// Mirrors ms_netcfg_t and UDPFS_DEVCTL_GET_NETCFG from Neutrino's
// common/include/ministack_netcfg.h (ps2-netplay fork; answered by udpfs_ioman)
#define UDPFS_DEVCTL_GET_NETCFG 0x5501
#define MS_NETCFG_DHCP 0x1
// dns was added last: an older udpfs_ioman fills only the fields before it.
typedef struct {
  uint32_t ip, mask, router, server, lease_s, flags, dns;
} udpfsNetcfg;

// Mirrors UDPFS_DEVCTL_GET_STATS and udpfs_live_stats_t
#define UDPFS_DEVCTL_GET_STATS 0x5502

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
// ministack has a route, and ",dns=a.b.c.d" when it has a DNS server. Without the
// route, Neutrino's in-game network stack could not reach a server outside the
// PS2's subnet; without the DNS server, it could not look up a server given by name.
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

  // Wait for IOP to initialize device driver
  for (int attempts = 0; attempts < 20; attempts++) {
    sleep(2);
    directory = opendir(udpfsMountpoint);
    if (directory != NULL) {
      closedir(directory);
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
  }
  return 0;
}
