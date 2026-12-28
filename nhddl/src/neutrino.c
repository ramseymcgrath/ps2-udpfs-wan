#define NEWLIB_PORT_AWARE
#include "argvlimit.h"
#include "cardsync.h"
#include "cheats.h"
#include "vmc.h"
#include "common.h"
#include "devices/devices.h"
#include "devices/init.h"
#include "dprintf.h"
#include "options.h"
#include "pops.h"
#include <debug.h>
#include <fileXio_rpc.h>
#include <iopcontrol.h>
#include <kernel.h>
#include <loadfile.h>
#include <sifrpc.h>
#include <stdint.h>
#include <stdio.h>
#include <sifcmd.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Path to Neutrino ELF
char NEUTRINO_ELF_PATH[PATH_MAX + 1];
// Neutrino ELF name relative to CWD
static const char neutrinoELF[] = "neutrino.elf";
// neutrino.elf fallback paths
static char *neutrinoMCFallbackPaths[] = {
    "mcX:/APPS/neutrino/neutrino.elf",
    "mcX:/NEUTRINO/NEUTRINO.ELF",
    "mcX:/NEUTRINO/neutrino.elf",
};
static char neutrinoStorageFallbackPath[] = "/neutrino/neutrino.elf";

// Arguments
static char isoArgument[] = "dvd";
static char bsdArgument[] = "bsd";
static char bsdfsArgument[] = "bsdfs";

// Neutrino bsd values
#define BSD_ATA "ata"
#define BSD_MX4SIO "mx4sio"
#define BSD_UDPFS "udpfs"
#define BSD_USB "usb"
#define BSD_ILINK "ilink"
#define BSD_MMCE "mmce"

// Neutrino bsdfs values
#define BSDFS_HDL "hdl"

int launchELF(int argc, char *argv[]);

// Assembles argument lists into argv for loader.elf.
// Expects argv to be initialized with at least (arguments->total) elements.
int assembleArgv(ArgumentList *arguments, char **argv[]) {
  Argument *curArg = arguments->first;
  int argCount = 1; // argv[0] is always neutrino.elf
  int argSize = 0;

  *argv[0] = NEUTRINO_ELF_PATH;
  while (curArg != NULL) {
    if (!curArg->isDisabled) {
      argSize = strlen(curArg->arg) + (curArg->value ? strlen(curArg->value) : 0) + 3; // + \0, = and -
      char *value = calloc(sizeof(char), argSize);

      if (!curArg->value || !strlen(curArg->value))
        snprintf(value, argSize, "-%s", curArg->arg);
      else
        snprintf(value, argSize, "-%s=%s", curArg->arg, curArg->value);

      (*argv)[argCount] = value;
      argCount++;
    }
    curArg = curArg->next;
  }

  // Free unused memory
  if (argCount != arguments->total)
    *argv = realloc(*argv, argCount * sizeof(char *));

  return argCount;
}

// Writes the arguments passed to Neutrino to nhddl/launch-args.txt on the
// title's device, with the udpfs key hidden, so a launch that goes wrong can
// be checked from the server
static void writeLaunchArguments(Target *target, int argc, char **argv) {
  if (!target->device || !target->device->mountpoint)
    return;
  char path[PATH_MAX];
  buildConfigFilePath(path, target->device->mountpoint, "/launch-args.txt");
  FILE *f = fopen(path, "w");
  if (!f)
    return;
  // A program gets at most 16 arguments and 256 bytes of them, and more hangs the launch
  fprintf(f, "%s (%s), %d of %d arguments, %d of %d argument bytes\n", target->name, target->id, argc, ELF_MAX_ARGS,
          argumentBytes(argc, argv), ELF_MAX_ARG_BYTES);
  for (int i = 0; i < argc; i++)
    fprintf(f, "%s\n", strncmp(argv[i], "-key=", 5) ? argv[i] : "-key=<hidden>");
  if (vmcLaunchStatus()[0])
    fprintf(f, "%s\n", vmcLaunchStatus());
  if (cheatLaunchStatus()[0])
    fprintf(f, "%s\n", cheatLaunchStatus());
  if (target->device->mode == MODE_UDPFS && udpfsLaunchStatus()[0])
    fputs(udpfsLaunchStatus(), f);
  // The paths passed in the launch config instead
  if (launchConfigSettings()[0])
    fprintf(f, "\n" LAUNCH_CONFIG_NAME ".toml:\n%s", launchConfigSettings());
  fclose(f);
}

// Launches target, passing arguments to Neutrino.
// Expects arguments to be initialized
void launchTitle(Target *target, ArgumentList *arguments) {
  // Append arguments
  char *bsdValue;
  // Map target device index to Neutrino bsd argument
  switch (target->device->mode) {
  case MODE_ATA:
    bsdValue = BSD_ATA;
    break;
  case MODE_MX4SIO:
    bsdValue = BSD_MX4SIO;
    break;
  case MODE_UDPFS:
    bsdValue = BSD_UDPFS;
    break;
  case MODE_USB:
    bsdValue = BSD_USB;
    break;
  case MODE_ILINK:
    bsdValue = BSD_ILINK;
    break;
  case MODE_MMCE:
    bsdValue = BSD_MMCE;
    break;
  case MODE_HDL:
    bsdValue = BSD_ATA;
    appendArgument(arguments, newArgument(bsdfsArgument, BSDFS_HDL));
    break;
  default:
    DPRINTF("ERROR: Unsupported mode\n");
    return;
  }

  DPRINTF("Updating last launched title\n");
  if (updateLastLaunchedTitle(target->device, target->fullPath)) {
    DPRINTF("ERROR: Failed to update last launched title\n");
  }
  markCardsPlayed(target);

  // Sync storage device before loading Neutrino
  if (target->device->sync)
    target->device->sync();

  DPRINTF("Mounting VMC on MMCE devices\n");
  mmceMountVMC(target->id);

  // Append bsd and ISO path
  appendArgument(arguments, newArgument(bsdArgument, bsdValue));
  appendArgument(arguments, newArgument(isoArgument, target->fullPath));
  // Use quickboot to reduce load times (except for HDL mode because it requires hdlfs module)
  if (target->device->mode != MODE_HDL)
    appendArgument(arguments, newArgument("qb", ""));
  // Pass the DHCP lease on, so Neutrino's ministack loads reuse the address instead of
  // running DHCP again after each IOP reboot. -ip needs this repo's Neutrino loader,
  // which a DHCP lease implies. A static address is only passed, with its route, if
  // udpfs_server or udpfs_key is set, because those need that loader too. The server and
  // the key are passed as well, so nhddl.yaml is the one place to configure them.
  if (target->device->mode == MODE_UDPFS) {
    char spec[UDPFS_LEASE_SPEC_LEN];
    char *server = udpfsLaunchServer();
    int hasKey = LAUNCHER_OPTIONS.udpfsKey[0] != '\0';
    int r = udpfsGetAddressSpec(spec);
    if (r == 0 || (r == 1 && (LAUNCHER_OPTIONS.udpfsServer[0] || hasKey)))
      appendArgument(arguments, newArgument("ip", spec));
    if (server[0])
      appendArgument(arguments, newArgument("server", server));
    if (hasKey)
      appendArgument(arguments, newArgument("key", LAUNCHER_OPTIONS.udpfsKey));
  }

  // Point mc0 at the title's own card. Done here so every way of launching
  // a title gets it, the forwarder included
  prepareVMCArguments(target, arguments);

  // Write the launch config: cheats and the long path arguments (adds -cfg)
  prepareCheatArguments(target, arguments, NEUTRINO_ELF_PATH);

  // Assemble argv
  char **argv = malloc(((arguments->total) + 1) * sizeof(char *));
  int argCount = assembleArgv(arguments, &argv);

  writeLaunchArguments(target, argCount, argv);

  DPRINTF("Launching %s (%s) with arguments:\n", target->name, target->id);
  for (int i = 0; i < argCount; i++) {
    if (!strncmp(argv[i], "-key=", 5))
      DPRINTF("%d: -key=<hidden>\n", i + 1);
    else
      DPRINTF("%d: %s\n", i + 1, argv[i]);
  }

  // Starting Neutrino with more than the kernel passes on only shows a black screen
  if (!argumentsFit(argCount, argv)) {
    int overArgs = argCount - ELF_MAX_ARGS;
    int overBytes = argumentBytes(argCount, argv) - ELF_MAX_ARG_BYTES;
    init_scr();
    logString("\n\n\nERROR: The launch options of %s are too long\n", target->name);
    if (overArgs > 0)
      logString("%d arguments over the limit of %d\n", overArgs, ELF_MAX_ARGS);
    if (overBytes > 0)
      logString("%d bytes over the limit of %d\n", overBytes, ELF_MAX_ARG_BYTES);
    sleep(10);
    return;
  }

  launchELF(argCount, argv);
}

// Attempts to find neutrino.elf at current path or one of fallback paths
int findNeutrinoELF(char *cwdPath) {
  if (cwdPath && cwdPath[0] != '\0') {
    // If path is valid, try it
    strcpy(NEUTRINO_ELF_PATH, cwdPath);
    strcat(NEUTRINO_ELF_PATH, neutrinoELF);
    if (!tryFile(NEUTRINO_ELF_PATH))
      return 0;
  }

  // If neutrino.elf doesn't exist in CWD and all modules are loaded, try fallback paths on storage devices
  struct DeviceMapEntry *device;
  for (int i = 0; i < MAX_DEVICES; i++) {
    NEUTRINO_ELF_PATH[0] = '\0';
    if (deviceModeMap[i].mode == MODE_NONE)
      break;

    if (deviceModeMap[i].metadev)
      device = deviceModeMap[i].metadev;
    else
      device = &deviceModeMap[i];

    if (device->mountpoint != NULL) {
      strcpy(NEUTRINO_ELF_PATH, device->mountpoint);
      strcat(NEUTRINO_ELF_PATH, neutrinoStorageFallbackPath);
      if (!tryFile(NEUTRINO_ELF_PATH))
        return 0;
    }
  }

  // Try MMCE if init type is EXTENDED or FULL
  for (int i = 0; i < 2; i++) {
    sprintf(NEUTRINO_ELF_PATH, "mmce%d:%s", i, neutrinoStorageFallbackPath);
    if (!tryFile(NEUTRINO_ELF_PATH))
      return 0;
  }

  // Fallback to memory card paths
  NEUTRINO_ELF_PATH[0] = '\0';
  for (int i = 0; i < 2; i++) {
    for (int j = 0; j < (sizeof(neutrinoMCFallbackPaths) / sizeof(char *)); j++) {
      neutrinoMCFallbackPaths[j][2] = i + '0';
      if (!tryFile(neutrinoMCFallbackPaths[j])) {
        strcpy(NEUTRINO_ELF_PATH, neutrinoMCFallbackPaths[j]);
        return 0;
      }
    }
  }

  if (NEUTRINO_ELF_PATH[0] == '\0') {
    return -ENOENT;
  }
  return 0;
}

// Reads version.txt from NEUTRINO_ELF_PATH
// Returns empty string if the file could not be read
char *getNeutrinoVersion() {
  // Get full path to Neutrino directory
  const char *slashIdx = strrchr(NEUTRINO_ELF_PATH, '/');
  if (slashIdx == NULL)
    return strdup("");

  // Get the length of directory path
  int len = slashIdx - NEUTRINO_ELF_PATH;

  // Build path to version.txt
  char versionFilePath[PATH_MAX];
  strncpy(versionFilePath, NEUTRINO_ELF_PATH, len);
  versionFilePath[len] = '\0';
  strcat(versionFilePath, "/version.txt");

  // Open version.txt
  FILE *file = fopen(versionFilePath, "r");
  if (file == NULL)
    return strdup("");

  // Read the first line into versionFilePath, reusing it
  versionFilePath[0] = ' ';
  if (fgets(&versionFilePath[1], sizeof(versionFilePath) - 1, file) == NULL) {
    fclose(file);
    return strdup("");
  }

  fclose(file);

  // Trim newline
  len = strlen(versionFilePath);
  if (len > 0 && versionFilePath[len - 1] == '\n') {
    versionFilePath[len - 1] = '\0';
  }

  return strdup(versionFilePath);
}

__attribute__((section("._launch_args"))) // Place launchArgs in the _launch_args memory section
__attribute__((aligned(16)))              // Align the pointer
static void *launchArgs = NULL;           // Used to mark the start of argv copy used to start Neutrino

__attribute__((section("._launch_elf"))) // Place launchELF in the _launch_elf memory section
__attribute__((noreturn))                // Mark as noreturn
int launchELF(int argc, char *argv[]) {
  // Set the stack pointer location to point to the end of the unused kernel region to use as a stack
  asm volatile("move $sp, %0\n" : : "r"(0xffff0) : "memory");

  t_ExecData elfdata = {0};

  // Wipe Neutrino ELF memory regions
  for (int i = 0x1000000; i < GetMemorySize(); i += 64) {
    asm volatile("\tsq $0, 0(%0) \n"
                 "\tsq $0, 16(%0) \n"
                 "\tsq $0, 32(%0) \n"
                 "\tsq $0, 48(%0) \n" ::"r"(i));
  }

  // Writeback data cache before loading ELF.
  FlushCache(WRITEBACK_DCACHE);

  // Load Neutrino ELF into memory
  SifLoadFileInit();
  int ret = SifLoadElf(argv[0], &elfdata);
  SifLoadFileExit();
  if (!(ret == 0 && elfdata.epc != 0)) {
    init_scr();
    scr_clear();
    scr_printf(".\n\n\n\tFailed to load %s: %d\n", argv[0], ret);
    __builtin_trap();
  }

  // Copy launch arguments from user memory into kernel memory
  char **largv = (char **)&launchArgs;
  char *argStart = (char *)&launchArgs + (argc * 0x4);
  for (int i = 0; i < argc; i++) {
    strcpy(argStart, argv[i]);
    largv[i] = argStart;
    argStart += strlen(largv[i]) + 1;
  }

  // The rest of the code doesn't use libc functions
  // Wipe NHDDL memory
  for (int i = 0x100000; i < 0x1000000; i += 64) {
    asm volatile("\tsq $0, 0(%0) \n"
                 "\tsq $0, 16(%0) \n"
                 "\tsq $0, 32(%0) \n"
                 "\tsq $0, 48(%0) \n" ::"r"(i));
  }

  FlushCache(WRITEBACK_DCACHE);
  FlushCache(INVALIDATE_ICACHE);
  TerminateLibrary();
  _ExecPS2((void *)elfdata.epc, (void *)elfdata.gp, argc, largv);
  KExit(-1);
  __builtin_trap();
}

// Replaces user memory with the image in PROGRAM_BUFFER and starts it.
// Runs with the stack in the unused kernel region. NHDDL's memory is gone once
// the copy starts, so nothing here can use libc, globals or anything else in gram
__attribute__((section("._launch_elf"))) // Place startImage in the _launch_elf memory section
__attribute__((noreturn, noinline))      // Mark as noreturn
static void startImage(uint32_t entry, uint32_t size, int argc, char *argv[]) {
  uint32_t dst = USER_MEMORY_START;
  uint32_t src = (uint32_t)PROGRAM_BUFFER;
  uint32_t end = USER_MEMORY_START + ((size + 15) & ~15);

  while (dst < end) {
    asm volatile("\tlq $8, 0(%0) \n"
                 "\tsq $8, 0(%1) \n" ::"r"(src), "r"(dst) : "$8", "memory");
    src += 16;
    dst += 16;
  }
  // Wipe the rest of the user memory, including the buffer
  end = GetMemorySize();
  while (dst < end) {
    asm volatile("\tsq $0, 0(%0) \n" ::"r"(dst) : "memory");
    dst += 16;
  }

  FlushCache(WRITEBACK_DCACHE);
  FlushCache(INVALIDATE_ICACHE);
  _ExecPS2((void *)entry, NULL, argc, argv);
  __builtin_trap();
}

// Starts the image in PROGRAM_BUFFER with its path as the only argument
__attribute__((noreturn)) static void jumpToImage(ProgramLaunch *launch) {
  // Copy the argument from user memory into kernel memory
  char **largv = (char **)&launchArgs;
  asm("" : "+r"(largv)); // launchArgs is only the start of the free memory, so hide its size
  largv[0] = (char *)&largv[1];
  strcpy(largv[0], launch->elfPath);

  // Switch to the stack startImage needs before calling it
  register uint32_t a0 asm("a0") = launch->entry;
  register uint32_t a1 asm("a1") = launch->size;
  register int a2 asm("a2") = 1;
  register char **a3 asm("a3") = largv;
  asm volatile("move $sp, %0 \n"
               "jr %1 \n"
               "nop \n" ::"r"(0xffff0), "r"(startImage), "r"(a0), "r"(a1), "r"(a2), "r"(a3) : "memory");
  __builtin_unreachable();
}

// Launches ps2sync as the PS2 does when it starts. It comes back to NHDDL.
// It only has the drivers for the internal drive, so that is always mass0: there
void launchSyncProgram(const char *path) {
  // launchELF wipes the stack before it reads this
  static char *argv[] = {NULL, "-boot", "next=mass0:/neutrino/nhddl-v2.elf"};
  argv[0] = (char *)path;
  DPRINTF("Launching %s\n", path);
  launchELF(3, argv);
}

// Launches PS1 target in POPS with POPStarter, previously loaded into PROGRAM_BUFFER.
// POPStarter expects a PS2 without NHDDL's drivers and loads its own from the memory card
void launchPOPS(Target *target, ProgramLaunch *launch) {
  if (target->device->sync)
    target->device->sync();
  DPRINTF("Launching %s\n", launch->elfPath);

  fileXioExit();
  while (!SifIopReset("", 0)) {
  };
  while (!SifIopSync()) {
  };
  sceSifInitRpc(0);
  SifLoadFileInit();
  SifLoadModule("rom0:SIO2MAN", 0, NULL);
  SifLoadModule("rom0:MCMAN", 0, NULL);
  SifLoadModule("rom0:MCSERV", 0, NULL);
  SifLoadFileExit();

  // Remove the interrupt handlers that use NHDDL's memory
  sceSifExitRpc();
  TerminateLibrary();
  jumpToImage(launch);
}
