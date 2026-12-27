#include "common.h"
#include "devices/devices.h"
#include "devices/init.h"
#include "devices/title_id.h"
#include "dprintf.h"
#include "forwarder.h"
#include "neutrino.h"
#include "options.h"
#include "target.h"
#include "localcopy.h"
#include "ui/ui.h"
#include <ctype.h>
#include <debug.h>
#include <fcntl.h>
#include <kernel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Launcher options
LauncherOptions LAUNCHER_OPTIONS = {0};
// Options file name relative to CWD
static const char optionsFile[] = "nhddl.yaml";
static const char rootFallbackPath[] = "/nhddl/nhddl.yaml";

// Supported options
#define OPTION_VMODE "video"
#define OPTION_MODE "mode"
#define OPTION_UDPFS_IP "udpfs_ip"
#define OPTION_UDPFS_MASK "udpfs_mask"
#define OPTION_UDPFS_GW "udpfs_gw"
#define OPTION_UDPFS_DNS "udpfs_dns"
#define OPTION_UDPFS_SERVER "udpfs_server"
#define OPTION_UDPFS_SERVERS "udpfs_servers"
#define OPTION_UDPFS_KEY "udpfs_key"
#define OPTION_IMAGE "dvd"
#define OPTION_NO_INIT "noinit"

// Set once udpfs_servers is read, so that udpfs_server doesn't replace it
static int udpfsServerList = 0;

// Stores one of the UDPFS network options (mask, router, DNS server, servers, key).
// Returns 1 if name is one of them. The key's value is not logged.
static int setUDPFSOption(const char *name, const char *value) {
  if (!strcmp(OPTION_UDPFS_MASK, name))
    strlcpy(LAUNCHER_OPTIONS.udpfsMask, value, sizeof(LAUNCHER_OPTIONS.udpfsMask));
  else if (!strcmp(OPTION_UDPFS_GW, name))
    strlcpy(LAUNCHER_OPTIONS.udpfsGw, value, sizeof(LAUNCHER_OPTIONS.udpfsGw));
  else if (!strcmp(OPTION_UDPFS_DNS, name))
    strlcpy(LAUNCHER_OPTIONS.udpfsDns, value, sizeof(LAUNCHER_OPTIONS.udpfsDns));
  else if (!strcmp(OPTION_UDPFS_SERVERS, name)) {
    // An empty or overlong udpfs_servers leaves udpfs_server in use, as in
    // ps2sync. Cutting a list short could leave a different, valid entry.
    if (!value[0])
      return 1;
    if (strlen(value) >= sizeof(LAUNCHER_OPTIONS.udpfsServer)) {
      printf("udpfs_servers is too long, using udpfs_server\n");
      return 1;
    }
    strlcpy(LAUNCHER_OPTIONS.udpfsServer, value, sizeof(LAUNCHER_OPTIONS.udpfsServer));
    udpfsServerList = 1;
  } else if (!strcmp(OPTION_UDPFS_SERVER, name)) {
    // udpfs_servers wins wherever it is in the file. udpfs_server stays a
    // single entry for older ps2sync builds, which can't parse a list.
    if (udpfsServerList)
      return 1;
    if (strlen(value) >= sizeof(LAUNCHER_OPTIONS.udpfsServer)) {
      printf("udpfs_server is too long, ignored\n");
      return 1;
    }
    strlcpy(LAUNCHER_OPTIONS.udpfsServer, value, sizeof(LAUNCHER_OPTIONS.udpfsServer));
  } else if (!strcmp(OPTION_UDPFS_KEY, name)) {
    strlcpy(LAUNCHER_OPTIONS.udpfsKey, value, sizeof(LAUNCHER_OPTIONS.udpfsKey));
    printf("Using a UDPFS key\n");
    return 1;
  } else
    return 0;
  printf("Using %s %s\n", name, value);
  return 1;
}

#ifndef GIT_VERSION
#define GIT_VERSION "v-0.0.0-unknown"
#endif

// Does a quick init for options given in argv
int argInit();
// Initializes modules, NHDDL configuraton, Neutrino path and device map
int init(char *elfPath);
char *resolveRootDevice(char *argv0);
// Loads NHDDL options from optionsFile
int loadOptions(char *cwdPath);
// Attempts to parse argv into LAUNCHER_OPTIONS
void parseArgv(int argc, char *argv[]);
// Parses argv[0] for mode postfix
ModeType parseFilename(const char *path);
// Tries to load IPCONFIG.DAT from memory card
void parseIPConfig();

int main(int argc, char *argv[]) {
  DPRINTF("*************\nNHDDL %s\nA Neutrino launcher by pcm720\n*************\n", GIT_VERSION);

  for (int i = 0; i < argc; i++)
    DPRINTF("argv[%d] = %s\n", i, argv[i]);

  // Parse arguments
  if ((argc > 0 && argv[0][0] == '-') || (argc > 1 && argv[1][0] == '-'))
    parseArgv(argc, argv);

  int res;
  if (LAUNCHER_OPTIONS.image && ((LAUNCHER_OPTIONS.mode != MODE_NONE) && !(LAUNCHER_OPTIONS.mode & MODE_HDL))) {
    res = forwardBoot();
    init_scr();
    logString("\n\nERROR: Failed to forward to Neutrino: %d\n", res);
    goto fail;
  }

  DPRINTF("Initializing UI\n");
  if ((res = uiInit())) {
    init_scr();
    logString("\n\nERROR: Failed to init UI: %d\n", res);
    goto fail;
  }

  // Start splash screen thread
  if ((res = startSplashScreen()) < 0) {
    init_scr();
    logString("\n\nERROR: Failed to start splash screen thread: %d\n", res);
    goto fail;
  }

  if ((argc > 0 && argv[0][0] == '-') || (argc > 1 && argv[1][0] == '-'))
    // If argv contains arguments, use them for init
    res = argInit();
  else {
    LAUNCHER_OPTIONS.mode = parseFilename(argv[0]);
    res = init(argv[0]);
  }

  if (res)
    goto fail;

  if ((res = initFileBuffer())) {
    uiSplashLogString(LEVEL_ERROR, "Failed to set up the file buffer: %d\n", res);
    goto fail;
  }

  uiSplashLogString(LEVEL_INFO_NODELAY, "Building target list...\n");

  TargetList *titles = malloc(sizeof(TargetList));
  titles->total = 0;
  titles->first = NULL;
  titles->last = NULL;

  // Scan every initialized device for entries
  for (int i = 0; i < MAX_DEVICES; i++) {
    if (deviceModeMap[i].mode == MODE_NONE || deviceModeMap[i].mountpoint == NULL)
      break;

    // Ignore devices without a scan function
    if (deviceModeMap[i].scan == NULL)
      continue;

    res = deviceModeMap[i].scan(titles, &deviceModeMap[i]);
    if (res != 0) {
      DPRINTF("WARN: failed to scan %s: %d\n", deviceModeMap[i].mountpoint, res);
    }
  }

  linkCopies(titles);
  if (titles->total == 0) {
    freeTargetList(titles);
    uiSplashLogString(LEVEL_WARN, "No targets found\n");
    goto fail;
  }

  for (int i = 0; i < MAX_DEVICES && deviceModeMap[i].mountpoint; i++) {
    if (deviceModeMap[i].mode == MODE_UDPFS)
      udpfsLoadPlays(titles, &deviceModeMap[i]);
  }

  stopUISplashThread();
  if ((res = uiLoop(titles))) {
    init_scr();
    logString("\n\nERROR: UI loop failed: %d\n", res);
    goto fail;
  }
  DPRINTF("UI loop done, exiting\n");
  freeTargetList(titles);
  return 0;

fail:
  sleep(10);
  stopUISplashThread();
  return 1;
}

// Initializes device map while logging errors
int initDevices() {
  uiSplashLogString(LEVEL_INFO, "Waiting for storage devices...\n");
  int res = initDeviceMap();
  if ((res < 0)) {
    uiSplashLogString(LEVEL_ERROR, "Failed to initialize devices\n");
    return -EIO;
  }
  if (!res) {
    uiSplashLogString(LEVEL_ERROR, "No devices found\n");
    return -ENODEV;
  }
  return 0;
}

// Reads Neutrino version and displays Neutrino path and version on the splash screen
void showNeutrinoSplash() {
  // Get Neturino version
  char *neutrinoVersion = getNeutrinoVersion();
  uiSplashSetNeutrinoVersion(neutrinoVersion);
  uiSplashLogString(LEVEL_INFO, "Found Neutrino at\n%s\n", NEUTRINO_ELF_PATH);
  free(neutrinoVersion);
}

// Does a quick init for options given in argv
int argInit() {
  int res;
  char cwdPath[PATH_MAX + 1];

  if ((res = initModules(LAUNCHER_OPTIONS.mode)) != 0)
    return res;

  // Initialize device map
  if (initDevices() < 0)
    return -EIO;

  // Search for neutrino.elf
  getcwd(cwdPath, PATH_MAX + 1);
  if (findNeutrinoELF(cwdPath)) {
    uiSplashLogString(LEVEL_ERROR, "Couldn't find neutrino.elf\n");
    return -ENOENT;
  }

  showNeutrinoSplash();
  return 0;
}

// Initializes modules, NHDDL configuraton, Neutrino path and device map
int init(char *elfPath) {
  uiSplashLogString(LEVEL_INFO_NODELAY, "Initializing...\n");
  int initialModules = 0;
  if (elfPath) {
    // Guess root device
    elfPath = resolveRootDevice(elfPath);
    char *path = strrchr(elfPath, '/');
    if (path)
      *(++path) = '\0'; // Terminate the path at directory

    initialModules = LAUNCHER_OPTIONS.mode;

    // Try to load options
    if (loadOptions(elfPath)) {
      DPRINTF("Failed to load options file, will use defaults\n");
      // Default to loading all devices
      LAUNCHER_OPTIONS.mode = MODE_ALL;
    }
  }

  int res = 0;
  if (initialModules != LAUNCHER_OPTIONS.mode) {
    // Load modules
    if ((res = initModules(LAUNCHER_OPTIONS.mode)) != 0) {
      free(elfPath);
      return res;
    }
  }

  // Initialize device map
  if (initDevices() < 0) {
    free(elfPath);
    return -EIO;
  }

  // Search for neutrino.elf
  res = findNeutrinoELF(elfPath);
  free(elfPath);
  if (res < 0) {
    uiSplashLogString(LEVEL_ERROR, "Couldn't find neutrino.elf\n");
    return -ENOENT;
  }

  showNeutrinoSplash();
  return 0;
}

// Parses mode string into enum
ModeType parseMode(const char *modeStr) {
  if (!strncmp(modeStr, "ata", 3))
    return MODE_ATA;
  if (!strncmp(modeStr, "mx4sio", 6))
    return MODE_MX4SIO;
  if (!strncmp(modeStr, "udpfs", 5))
    return MODE_UDPFS;
  if (!strncmp(modeStr, "usb", 3))
    return MODE_USB;
  if (!strncmp(modeStr, "ilink", 5))
    return MODE_ILINK;
  if (!strncmp(modeStr, "mmce", 4))
    return MODE_MMCE;
  if (!strncmp(modeStr, "hdl", 3))
    return MODE_HDL;
  return MODE_NONE;
}

// Parses argv[0] for mode postfix
ModeType parseFilename(const char *path) {
  char *modeStr = strrchr(path, '-');
  if (!modeStr)
    return MODE_NONE;

  modeStr++;

  if (!strncmp(modeStr, "ata", 3))
    return MODE_ATA;
  if (!strncmp(modeStr, "m4s", 3))
    return MODE_MX4SIO;
  if (!strncmp(modeStr, "udpfs", 5))
    return MODE_UDPFS;
  if (!strncmp(modeStr, "usb", 3))
    return MODE_USB;
  if (!strncmp(modeStr, "ilink", 5))
    return MODE_ILINK;
  if (!strncmp(modeStr, "mmce", 4))
    return MODE_MMCE;
  if (!strncmp(modeStr, "hdl", 3))
    return MODE_HDL;

  return MODE_NONE;
}

// Parses video mode string into enum
VModeType parseVMode(const char *modeStr) {
  if (!strncmp(modeStr, "ntsc", 4))
    return VMODE_NTSC;
  if (!strncmp(modeStr, "pal", 3))
    return VMODE_PAL;
  if (!strncmp(modeStr, "480p", 4))
    return VMODE_480P;
  return VMODE_NONE;
}

// Attempts to parse argv into LAUNCHER_OPTIONS
void parseArgv(int argc, char *argv[]) {
  LAUNCHER_OPTIONS.mode = MODE_NONE;
  char *arg;
  for (int i = 0; i < argc; i++) {
    arg = argv[i];
    if ((arg == NULL) || (arg[0] != '-'))
      continue;

    // Find argument name
    char *val = strchr(arg, '=');
    if (val) {
      // Terminate argument and advance pointers to point to value and argument
      *val = '\0';
      val++;
    }
    arg++;

    if (val && !strcmp(OPTION_VMODE, arg)) {
      DPRINTF("Using VMode %s\n", val);
      LAUNCHER_OPTIONS.vmode = parseVMode(val);
    } else if (val && !strcmp(OPTION_MODE, arg)) {
      DPRINTF("Using mode %s\n", val);
      LAUNCHER_OPTIONS.mode |= parseMode(val);
    } else if (val && !strcmp(OPTION_UDPFS_IP, arg)) {
      DPRINTF("Using UDPFS IP %s\n", val);
      strlcpy(LAUNCHER_OPTIONS.udpfsIp, val, sizeof(LAUNCHER_OPTIONS.udpfsIp));
    } else if (val && setUDPFSOption(arg, val)) {
      // stored
    } else if (val && !strcmp(OPTION_IMAGE, arg)) {
      DPRINTF("Using image %s\n", val);
      LAUNCHER_OPTIONS.image = strdup(val);
    } else if (!strcmp(OPTION_NO_INIT, arg)) {
      DPRINTF("Skipping IOP init\n");
      LAUNCHER_OPTIONS.noInit = 1;
    }
  }

  if (LAUNCHER_OPTIONS.mode == MODE_NONE)
    LAUNCHER_OPTIONS.mode = MODE_ALL;
}

// Loads NHDDL options from optionsFile
int loadOptions(char *cwdPath) {
  char lineBuffer[PATH_MAX + sizeof(optionsFile) + 1];
  if (cwdPath[0] != '\0') {
    // If path is valid, try it
    strcpy(lineBuffer, cwdPath);
    strcat(lineBuffer, optionsFile);
    if (tryFile(lineBuffer)) {
      DPRINTF("Trying device fallback path\n");
      char *mountpoint = strchr(lineBuffer, '/');
      if (mountpoint) {
        *mountpoint = '\0';
        strcat(lineBuffer, rootFallbackPath);
        if (tryFile(lineBuffer))
          return -ENOENT;
      } else
        return -ENOENT;
    }
  } else
    return -ENOENT;

  // Load NHDDL options file into ArgumentList
  ArgumentList *options = calloc(1, sizeof(ArgumentList));
  if (loadArgumentList(options, NULL, lineBuffer)) {
    // Else, fail
    DPRINTF("Can't load options file, will use defaults\n");
    freeArgumentList(options);
    return -ENOENT;
  }

  // Parse the list into Options
  Argument *arg = options->first;
  while (arg != NULL) {
    if (!arg->isDisabled) {
      if (strcmp(OPTION_VMODE, arg->arg) == 0) {
        printf("Using VMode %s\n", arg->value);
        LAUNCHER_OPTIONS.vmode = parseVMode(arg->value);
      } else if (strcmp(OPTION_MODE, arg->arg) == 0) {
        printf("Using mode %s\n", arg->value);
        LAUNCHER_OPTIONS.mode |= parseMode(arg->value);
      } else if (strcmp(OPTION_UDPFS_IP, arg->arg) == 0) {
        printf("Using UDPFS IP %s\n", arg->value);
        strlcpy(LAUNCHER_OPTIONS.udpfsIp, arg->value, sizeof(LAUNCHER_OPTIONS.udpfsIp));
      } else {
        setUDPFSOption(arg->arg, arg->value);
      }
    }
    arg = arg->next;
  }
  freeArgumentList(options);

  return 0;
}

// Attempts to guess device type from path
ModeType guessDeviceType(const char *path) {
  if (!strncmp(path, "mc", 2))
    return MODE_BASIC;
  if (!strncmp(path, "mmce", 4))
    return MODE_MMCE;
  if (!strncmp(path, "ata", 3))
    return MODE_ATA;
  if (!strncmp(path, "hdd", 3))
    return MODE_HDL;
  if (!strncmp(path, "udpfs", 5))
    return MODE_UDPFS;
  if (!strncmp(path, "usb", 3))
    return MODE_USB;
  if (!strncmp(path, "mx4sio", 6))
    return MODE_MX4SIO;
  if (!strncmp(path, "ilink", 5))
    return MODE_ILINK;
  if (!strncmp(path, "mass", 4))
    return MODE_BDM;
  return MODE_NONE;
}

int probePath(char *filePath, int probeAttempts) {
  // Wait for IOP to initialize device driver
  int res = 0;
  for (int attempts = 0; attempts < probeAttempts; attempts++) {
    res = open(filePath, O_RDONLY);
    if (res >= 0) {
      close(res);
      return 0;
    }
    sleep(1);
  }
  return res;
}

// Attempts to detect root device and load device drivers required for accessing CWD
// Returns root path to device ELF
char *resolveRootDevice(char *argv0) {
  char *result = strdup(argv0);
  // Load device drivers for boot path
  printf("Resolve root: argv[0] is %s, guessing device type\n", argv0);
  ModeType device = guessDeviceType(argv0);
  if (device == MODE_BASIC) {
    printf("Resolve root: loading basic drivers\n");
    initModules(MODE_BASIC);
    return result;
  } else if (device == MODE_MMCE) {
    printf("Resolve root: loading MMCE drivers\n");
    initModules(MODE_MMCE);
    return result;
  } else if (device == MODE_HDL) {
    printf("Resolve root: loading HDD drivers\n");
    initModules(MODE_HDL);
    probePath(argv0, 10);
    return result;
  } else if (device == MODE_ATA) {
    printf("Resolve root: loading ATA drivers\n");
    initModules(MODE_ATA);
    probePath(argv0, 10);
    return result;
  } else if (device == MODE_USB) {
    printf("Resolve root: loading USB drivers\n");
    initModules(MODE_USB);
    probePath(argv0, 2);
    return result;
  } else if (device == MODE_MX4SIO) {
    printf("Resolve root: loading MX4SIO drivers\n");
    initModules(MODE_MX4SIO);
    probePath(argv0, 2);
    return result;
  } else if (device == MODE_BDM) {
    printf("Resolve root: probing root path for BDM device\n");
    initModules(MODE_ATA | MODE_USB);

    if (argv0[4] == ':' || argv0[6] != '/') {
      // argv[0] is "mass:" or doesn't have a trailing slash, fix it to "mass?:/"
      int arglen = strlen(argv0) + 3;
      free(result);
      result = (char *)malloc(arglen);
      int startPos = ((argv0[5] == '/') || (argv0[5] == ':')) ? 6 : 5;
      snprintf(result, arglen, "mass?:/%s", &argv0[startPos]);
    }

    int fd = 0;
    int attempts = 0;
    for (int i = 0; i < 8; i++) {
      result[4] = '0' + i;
      printf("Resolve root: probing %s\n", result);
      if (probePath(result, 5)) {
        // The MX4SIO driver blocks memory card slot 2, so it's only loaded if no other drive has the file
        printf("Resolve root: failed to probe, loading MX4SIO drivers\n");
        initModules(MODE_ATA | MODE_USB | MODE_MX4SIO);
        if (probePath(result, 2))
          return result; // No BDM devices were found
      }
      fd = open(result, O_RDONLY);
      if (fd >= 0) {
        printf("Resolve root: found root path\n");
        close(fd);
        return result;
      }
    }
  }

  return result;
}
