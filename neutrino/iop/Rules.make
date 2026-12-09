IOP_RULES_DIR := $(dir $(lastword $(MAKEFILE_LIST)))

IOP_SRC_DIR ?= src/
IOP_INC_DIR ?= src/
IOP_BIN_DIR ?= irx/

IOP_BIN ?= $(shell basename $(CURDIR)).irx
IOP_BIN := $(IOP_BIN:%=$(IOP_BIN_DIR)%)

all:: $(IOP_BIN)

clean::
	rm -f -r $(IOP_OBJS_DIR) $(IOP_BIN_DIR)

include $(PS2SDK)/Defs.make
include $(PS2SDK)/samples/Makefile.iopglobal

# include neutrino headers first. Some headers have the same name as ps2sdk ones.
IOP_CFLAGS := -Iinclude -I../common -I../../common/include $(IOP_CFLAGS)

ifeq ($(DEBUG),1)
IOP_CFLAGS += -DDEBUG
endif

# Size-optimized build for modules that stay resident next to the game
# (opt-in: set IOP_GC_SECTIONS = 1 in the module Makefile before including
# this file). Every function/object gets its own section and the linker drops
# the unreferenced ones. Code generation is unchanged; see iop/linkfile.gc for
# the linker script differences. _irx_id is only read by iopfixup, so it has to
# be kept explicitly.
ifeq ($(IOP_GC_SECTIONS),1)
IOP_CFLAGS += -ffunction-sections -fdata-sections
IOP_LDFLAGS += -Wl,--gc-sections -Wl,--undefined=_irx_id
IOP_LINKFILE := $(IOP_RULES_DIR)linkfile.gc
endif
