# ps2sync.elf (EE). Build it in ps2max/dev with scripts/release/build-neutrino.sh (in
# the root of this repo).
# Expects the IRX files in irx/ (the build script copies them there):
#   ps2sdk: iomanX fileXio sio2man padman bdm bdmfs_fatfs ata_bd
#   neutrino: dev9_ns smap ministack udpfs_ioman (UDPFS_IOMAN=1, v2)
REV ?= $(shell git rev-parse --short HEAD 2>/dev/null || echo dev)

IRX_NAMES = iomanX fileXio sio2man padman dev9_ns bdm bdmfs_fatfs ata_bd smap ministack udpfs_ioman

EE_BIN = ps2sync_unpacked.elf
EE_BIN_PACKED = ps2sync.elf
# The screen is NHDDL's startup screen, built from its sources
NHDDL ?= ../../nhddl
UI_OBJS = obj/ui/graphics.o obj/ui/scene.o obj/ui/startup.o obj/plays.o
EE_OBJS = obj/main.o obj/screen.o obj/loglines.o obj/coverpack.o $(UI_OBJS) obj/sync.o obj/hmac.o obj/manifest.o obj/sha256.o obj/vfs_ps2.o obj/yamlcfg.o obj/clock.o $(IRX_NAMES:%=obj/%_irx.o)
EE_LIBS = -lelf-loader -lcdvd -lfileXio -lpatches -lpad -lgskit_toolkit -lgskit -ldmakit -lpng -lz -lm -lkernel
EE_INCS += -I$(NHDDL)/include -I$(GSKIT)/include -I$(PS2SDK)/ports/include
EE_LDFLAGS += -L$(GSKIT)/lib -L$(PS2SDK)/ports/lib
WARNINGS = -Wall -Wextra -Werror -Wno-unused-parameter
EE_CFLAGS += -Isrc -DPS2SYNC_REV=\"$(REV)\"
EE_OPTFLAGS = -Os

all: $(EE_BIN_PACKED)

$(EE_BIN_PACKED): $(EE_BIN)
	ps2-packer $< $@ > /dev/null

obj/%.o: src/%.c src/*.h
	@mkdir -p obj
	$(EE_CC) $(EE_CFLAGS) $(WARNINGS) $(EE_INCS) -c $< -o $@

$(UI_OBJS): obj/%.o: $(NHDDL)/src/%.c $(NHDDL)/include/ui/*.h $(NHDDL)/include/plays.h
	@mkdir -p $(@D)
	$(EE_CC) $(EE_CFLAGS) $(EE_INCS) -c $< -o $@

obj/%_irx.c: irx/%.irx
	@mkdir -p obj
	bin2c $< $@ $*_irx

obj/%_irx.o: obj/%_irx.c
	$(EE_CC) $(EE_CFLAGS) $(EE_INCS) -c $< -o $@

clean:
	rm -rf obj $(EE_BIN) $(EE_BIN_PACKED) ps2sync.map

.PRECIOUS: obj/%_irx.c

include $(PS2SDK)/samples/Makefile.pref
include $(PS2SDK)/samples/Makefile.eeglobal
