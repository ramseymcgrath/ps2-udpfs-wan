// Checks which drivers are loaded when some of them can't start, like the hard drive's on a slim PS2
#include <fileXio_rpc.h>
#include <stdint.h>
#define fileXioInit() (void)0
#define fileXioExit() (void)0
#include "../src/devices/init.c"
#include <assert.h>
#include <sys/stat.h>

// The drivers' data isn't needed, only an address and a size for each one
#define IRX(mod)                                                                                                                                     \
  unsigned char mod##_irx[16] __attribute__((aligned(16)));                                                                                          \
  uint32_t size_##mod##_irx = sizeof(mod##_irx);
IRX(iomanX) IRX(fileXio) IRX(sio2man) IRX(mcman) IRX(mcserv) IRX(freepad) IRX(mmceman) IRX(ps2dev9) IRX(bdm) IRX(bdmfs_fatfs) IRX(ata_bd)
IRX(usbd_mini) IRX(usbmass_bd_mini) IRX(mx4sio_bd_mini) IRX(iLinkman) IRX(IEEE1394_bd_mini) IRX(smap) IRX(ministack) IRX(udpfs_ioman)
IRX(ps2hdd_bdm) IRX(ps2hdd) IRX(ps2fs)

LauncherOptions LAUNCHER_OPTIONS;
static const char *missing[2]; // Drivers without their hardware
static int errors, warnings;
static int bufferLimit, bufferSize, bufferCalls;

int fileXioSetRWBufferSize(int size) {
  bufferCalls++;
  bufferSize = size <= bufferLimit ? size : 0; // A failed call leaves no buffer
  return bufferSize ? 0 : -ENOMEM;
}

int SifIopReset(const char *args, int mode) {
  (void)args;
  (void)mode;
  return 1;
}
int SifIopSync(void) { return 1; }

unsigned int sleep(unsigned int seconds) {
  (void)seconds;
  return 0;
}

void uiSplashLogString(UILogLevelType level, const char *str, ...) {
  (void)str;
  errors += level == LEVEL_ERROR;
  warnings += level == LEVEL_WARN;
}

static int isModule(unsigned char *irx, const char *name) {
  for (size_t i = 0; i < MODULE_COUNT; i++)
    if (moduleList[i].irx == irx)
      return !strcmp(moduleList[i].name, name);
  abort();
}

int SifExecModuleBuffer(void *irx, uint32_t size, uint32_t argLength, const char *args, int *result) {
  (void)size;
  (void)argLength;
  (void)args;
  *result = 0;
  for (int i = 0; i < 2; i++)
    if (missing[i] && isModule(irx, missing[i]))
      *result = 1; // MODULE_NO_RESIDENT_END
  return 1;
}

static int isLoaded(const char *name) {
  for (size_t i = 0; i < MODULE_COUNT; i++)
    if (!strcmp(moduleList[i].name, name))
      return (loadedModules >> i) & 1;
  abort();
}

static void restart(const char *first, const char *second) {
  loadedModules = 0;
  errors = 0;
  warnings = 0;
  bufferLimit = 65536;
  bufferSize = 0;
  bufferCalls = 0;
  LAUNCHER_OPTIONS.mode = MODE_NONE;
  strcpy(LAUNCHER_OPTIONS.udpfsIp, "dhcp");
  missing[0] = first;
  missing[1] = second;
}

// Returns the address read from a memory card's IPCONFIG.DAT, or "" if it was refused
static const char *ipFrom(const char *contents) {
  FILE *f = fopen("mc0:/SYS-CONF/IPCONFIG.DAT", "wb");
  assert(f && fputs(contents, f) >= 0 && !fclose(f));
  LAUNCHER_OPTIONS.udpfsIp[0] = '\0';
  int res = parseIPConfig();
  assert(res > 0 ? res == (int)strlen(LAUNCHER_OPTIONS.udpfsIp) : !LAUNCHER_OPTIONS.udpfsIp[0]);
  return LAUNCHER_OPTIONS.udpfsIp;
}

static void testIPConfig(void) {
  assert(!mkdir("mc0:", 0777) && !mkdir("mc0:/SYS-CONF", 0777));
  assert(!strcmp(ipFrom("192.168.100.200 255.255.255.0 192.168.100.1\n"), "192.168.100.200"));
  assert(!strcmp(ipFrom("192.168.100.200"), "192.168.100.200"));
  assert(!strcmp(ipFrom("192.168.0.10 255.255.255.0 192.168.0.1\n"), "192.168.0.10"));
  assert(!strcmp(ipFrom("10.0.0.5\r\n"), "10.0.0.5"));
  assert(!*ipFrom("10.0.0.5"));
  assert(!*ipFrom(""));
  assert(!*ipFrom(" 10.0.0.5 255.255.255.0"));
  assert(!*ipFrom("192.168.100.2000 255.255.255.0"));
}

int main(void) {
  testIPConfig();
  // With a hard drive
  restart(NULL, NULL);
  assert(!initModules(MODE_ATA | MODE_USB) && LAUNCHER_OPTIONS.mode == (MODE_ATA | MODE_USB));
  assert(isLoaded("ata_bd") && isLoaded("usbmass_bd_mini"));

  // Started from a USB drive without a hard drive in the PS2
  restart("ata_bd", NULL);
  assert(!initModules(MODE_ATA | MODE_USB) && LAUNCHER_OPTIONS.mode == MODE_USB && !errors);
  assert(!isLoaded("ata_bd") && isLoaded("usbd_mini") && isLoaded("usbmass_bd_mini"));

  // nhddl.yaml has mode: udpfs and mode: ata. main.c sets the mode before the drivers are loaded
  restart("ata_bd", NULL);
  LAUNCHER_OPTIONS.mode = MODE_UDPFS | MODE_ATA;
  assert(!initModules(LAUNCHER_OPTIONS.mode) && LAUNCHER_OPTIONS.mode == MODE_UDPFS && !errors);
  assert(isLoaded("udpfs_ioman"));

  // There is nothing else to use
  restart("ata_bd", NULL);
  assert(initModules(MODE_ATA) && errors == 1);
  restart("ata_bd", NULL);
  assert(initModules(MODE_ATA | MODE_HDL) && errors == 1);

  // The network was asked for, so its error is shown
  restart("smap", NULL);
  assert(initModules(MODE_UDPFS | MODE_USB) && errors == 1);

  // Without nhddl.yaml, everything that is there gets used
  restart("smap", "ata_bd");
  assert(!initModules(MODE_ALL) && LAUNCHER_OPTIONS.mode == (MODE_MMCE | MODE_USB | MODE_BASIC) && !errors);
  assert(isLoaded("usbmass_bd_mini"));

  // Files are read in 64 KiB pieces, or in 16 KiB pieces if memory is short
  restart(NULL, NULL);
  assert(!initModules(MODE_USB) && !bufferCalls); // The drivers come first
  assert(!initFileBuffer() && bufferSize == 65536 && bufferCalls == 1 && !warnings);
  bufferLimit = 16384;
  assert(!initFileBuffer() && bufferSize == 16384 && bufferCalls == 3 && warnings == 1);
  bufferLimit = 0;
  assert(initFileBuffer() < 0 && bufferCalls == 5);
  puts("modules: ok");
  return 0;
}
