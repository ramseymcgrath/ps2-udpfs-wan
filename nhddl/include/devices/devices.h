#ifndef _DEVICES_H_
#define _DEVICES_H_

#include "common.h"
#include "target.h"

#define MAX_DEVICES 20

// Must scan the device entry for titles and add them to TargetList
typedef int (*titleScanFunc)(TargetList *result, struct DeviceMapEntry *device);
// Must sync the device
typedef void (*syncFunc)();

// Device map entry
struct DeviceMapEntry {
  char *mountpoint;               // Device mountpoint
  syncFunc sync;                  // Must sync the device
  titleScanFunc scan;             // Function used for scanning the device entry for titles. Can be NULL if device must be ignored during scanning. Might not be present in deviceModeMap
  struct DeviceMapEntry *metadev; // If set, cover art and options will be loaded from metadata device instead of this device. Set during initialization
  ModeType mode;                  // Device driver
  uint8_t index;                  // BDM internal device driver number, must be used for passing paths to Neutrino
};

// Contains all available devices.
// Device must be ignored if mode is MODE_ALL or MODE_NONE
extern struct DeviceMapEntry deviceModeMap[];

// Initializes device mode map and returns device count
int initDeviceMap();

// Uses MMCE devctl calls to switch memory card to given title ID
void mmceMountVMC(char *titleID);

//
// Device-specific scanning functions
//

// Scans given storage device for ISO files and appends valid launch candidates to TargetList
// Returns 0 if successful, non-zero if no targets were found or an error occurs
// Implemented in devices_iso.c
int findISO(TargetList *list, struct DeviceMapEntry *device);

// Scans given APA HDD for HDL partitions and appends valid launch candidates to TargetList
// Returns 0 if successful, non-zero if no targets were found or an error occurs
// Implemented in devices_hdl.c
int findHDLTargets(TargetList *result, struct DeviceMapEntry *device);

// If ministack leased its address with DHCP, writes it to addr (16 bytes) and returns 0
int udpfsGetDHCPAddress(char *addr);

// "255.255.255.255,mask=255.255.255.255,gw=255.255.255.255,dns=255.255.255.255" and the terminator
#define UDPFS_LEASE_SPEC_LEN 76
// Writes ministack's address, its route and its DNS server if it has them, to spec
// (UDPFS_LEASE_SPEC_LEN bytes) in the form Neutrino's -ip= takes.
// Returns 0 for a DHCP lease, 1 for a static address, negative on error.
int udpfsGetAddressSpec(char *spec);

// Address and port of the server in use, for a driver that can't look up a name.
// Empty if the server was found by broadcast
const char *udpfsServerAddress(void);

// The chosen endpoint, or the configured value with an older UDPFS module.
char *udpfsLaunchServer(void);
const char *udpfsLaunchStatus(void);

// Loads play history for the titles on this UDPFS device when the summary is available.
void udpfsLoadPlays(TargetList *titles, struct DeviceMapEntry *device);

// Live link numbers from udpfs_ioman. Counters wrap: take deltas
typedef struct {
  uint32_t connected, srtt_ms, retx, rd_bytes, rd_us;
} udpfsLinkStats;
// Returns 0, or the devctl error (e.g. with an older udpfs_ioman)
int udpfsGetLinkStats(udpfsLinkStats *stats);

#endif
