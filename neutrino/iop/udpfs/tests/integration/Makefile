# Host integration harness for the v2 connection core (src/v2/conn.c):
# real UDP against the Go v2 server, optionally through linkproxy.
#   make            build $(BUILD)/v2harness (plain) and $(BUILD)/v2harness-asan,
#                   $(BUILD)/fhiharness(-asan) (the fhi read path),
#                   $(BUILD)/popsharness(-asan) (iop/pops, the driver for PS1 games)
#   ./run.sh ...    run the tests (see run.sh)
SRC     := ../../src/v2
BUILD   ?= build
CC      ?= cc
CFLAGS  := -Wall -Wextra -Werror -std=c99 -O2 -g -I$(SRC) -pthread
ASAN    := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
SRCS    := v2harness.c hostconn.c $(SRC)/netargs.c $(SRC)/conn.c $(SRC)/hmac_sha256.c $(SRC)/wire2.c $(SRC)/rxmap.c $(SRC)/rto.c $(SRC)/stats.c
DEPS    := $(SRCS) hostconn.h $(wildcard $(SRC)/*.h)
# The fhi read path (rapath + ra) over the same host glue
FSRCS   := fhiharness.c hostconn.c $(SRC)/rapath.c $(SRC)/ra.c $(SRC)/conn.c $(SRC)/hmac_sha256.c $(SRC)/wire2.c $(SRC)/rxmap.c $(SRC)/rto.c
FDEPS   := $(FSRCS) hostconn.h $(wildcard $(SRC)/*.h)

# The driver for PS1 games over the same host glue
POPS    := ../../../pops
PSRCS   := popsharness.c hostconn.c $(POPS)/src/mass.c $(SRC)/../udpfs_core.c $(SRC)/servers.c $(SRC)/netargs.c $(SRC)/conn.c $(SRC)/hmac_sha256.c $(SRC)/wire2.c $(SRC)/rxmap.c $(SRC)/rto.c
PDEPS   := $(PSRCS) hostconn.h $(wildcard $(SRC)/*.h $(SRC)/../*.h $(POPS)/src/*.h)
PFLAGS  := -DFEATURE_UDPFS_IOMAN -DFEATURE_UDPFS_POPS -I$(POPS)/tests/host/stubs -I../host/stubs -I$(POPS)/src -I$(SRC)/.. -I../../../ministack/include -I../../../../common/include

.PHONY: all clean
all: $(BUILD)/popsharness $(BUILD)/popsharness-asan $(BUILD)/v2harness $(BUILD)/v2harness-asan $(BUILD)/fhiharness $(BUILD)/fhiharness-asan

$(BUILD)/fhiharness: $(FDEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(FSRCS)

$(BUILD)/fhiharness-asan: $(FDEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(ASAN) -o $@ $(FSRCS)

$(BUILD)/v2harness: $(DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(SRCS)

$(BUILD)/v2harness-asan: $(DEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(ASAN) -o $@ $(SRCS)

$(BUILD)/popsharness: $(PDEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(PFLAGS) -o $@ $(PSRCS)

$(BUILD)/popsharness-asan: $(PDEPS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) $(PFLAGS) $(ASAN) -o $@ $(PSRCS)

clean:
	rm -rf build
