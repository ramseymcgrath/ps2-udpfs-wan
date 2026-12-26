// Checks which drivers NHDDL loads to find the drive it was started from
#include <errno.h>
#define init_scr()
#define main nhddlMain
#include "../src/main.c"
#undef main
#include <assert.h>
#include <sys/stat.h>

static ModeType loaded;
static const char *lateFile; // appears once the MX4SIO driver is loaded

int initModules(ModeType mode) {
  loaded |= mode;
  if (lateFile && (mode & MODE_MX4SIO))
    close(open(lateFile, O_CREAT | O_WRONLY, 0644));
  return 0;
}

unsigned int sleep(unsigned int seconds) {
  (void)seconds;
  return 0;
}

static void resolve(const char *argv0, const char *want, ModeType modes) {
  char path[64];
  snprintf(path, sizeof(path), "%s", argv0);
  loaded = MODE_NONE;
  char *found = resolveRootDevice(path);
  assert(!strcmp(found, want));
  assert(loaded == modes);
  free(found);
}

int main(void) {
  mkdir("mass0:", 0755);
  // The MX4SIO driver blocks memory card slot 2, so a drive that has the file must do without it
  close(open("mass0:/nhddl.elf", O_CREAT | O_WRONLY, 0644));
  resolve("mass0:/nhddl.elf", "mass0:/nhddl.elf", MODE_ATA | MODE_USB);
  resolve("mass:/nhddl.elf", "mass0:/nhddl.elf", MODE_ATA | MODE_USB);

  // Started from an MX4SIO card
  lateFile = "mass0:/card.elf";
  resolve("mass0:/card.elf", "mass0:/card.elf", MODE_ATA | MODE_USB | MODE_MX4SIO);
  puts("root device: ok");
  return 0;
}
