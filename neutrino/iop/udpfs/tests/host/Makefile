# Host unit tests for the UDPFS v2 modules and IOMAN core.
#   make test   builds and runs all tests, plain and with ASan/UBSan
#   make plain  plain build only
#   make asan   sanitizer build only
SRC     := ../../src/v2
COMMON  := ../../../../common/include
CC      ?= cc
CFLAGS  := -Wall -Wextra -Werror -std=c99 -O2 -g -I$(SRC) -I$(COMMON)
ASAN    := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
TESTS   := test_wire test_rxmap test_rto test_ra test_conn test_rapath test_stats test_auth test_rxcopy test_core test_core_pops test_servers
OUT     := build
TESTS   += test_core_fhi test_core_bd

test_wire_SRCS  := test_wire.c $(SRC)/wire2.c
test_rxmap_SRCS := test_rxmap.c $(SRC)/rxmap.c
test_rto_SRCS   := test_rto.c $(SRC)/rto.c
test_ra_SRCS    := test_ra.c $(SRC)/ra.c
test_conn_SRCS  := test_conn.c $(SRC)/conn.c $(SRC)/wire2.c $(SRC)/rxmap.c $(SRC)/rto.c $(SRC)/hmac_sha256.c
test_auth_SRCS  := test_auth.c $(SRC)/conn.c $(SRC)/wire2.c $(SRC)/rxmap.c $(SRC)/rto.c $(SRC)/hmac_sha256.c $(SRC)/netargs.c
test_rapath_SRCS := test_rapath.c $(SRC)/rapath.c $(SRC)/ra.c
test_stats_SRCS := test_stats.c $(SRC)/stats.c
test_rxcopy_SRCS := test_rxcopy.c
test_servers_SRCS := test_servers.c $(SRC)/servers.c $(SRC)/netargs.c
test_core_SRCS := test_core.c $(SRC)/../udpfs_core.c $(SRC)/servers.c $(SRC)/netargs.c
test_core_HDRS := $(wildcard stubs/*.h $(SRC)/../*.h)
test_core_pops_SRCS := $(test_core_SRCS)
test_core_pops_HDRS := $(test_core_HDRS)
test_core_fhi_SRCS := $(test_core_SRCS)
test_core_fhi_HDRS := $(test_core_HDRS)
test_core_bd_SRCS := $(test_core_SRCS)
test_core_bd_HDRS := $(test_core_HDRS)

$(OUT)/plain/test_core_pops $(OUT)/asan/test_core_pops: CFLAGS += -DFEATURE_UDPFS_POPS
$(OUT)/plain/test_core $(OUT)/asan/test_core $(OUT)/plain/test_core_pops $(OUT)/asan/test_core_pops: CFLAGS += -DFEATURE_UDPFS_IOMAN
$(OUT)/plain/test_core_fhi $(OUT)/asan/test_core_fhi: CFLAGS += -DFEATURE_UDPFS_FHI
$(OUT)/plain/test_core_bd $(OUT)/asan/test_core_bd: CFLAGS += -DFEATURE_UDPFS_BD
CORE_TESTS := $(filter test_core%,$(TESTS))
$(CORE_TESTS:%=$(OUT)/plain/%) $(CORE_TESTS:%=$(OUT)/asan/%): CFLAGS += -Istubs -I$(SRC)/.. -I../../../ministack/include

.PHONY: test plain asan clean
test: plain asan

$(OUT)/plain/test_servers $(OUT)/asan/test_servers: $(COMMON)/ministack_netcfg.h

plain: $(TESTS:%=$(OUT)/plain/%)
	@rc=0; for t in $^; do echo "== $$t"; ./$$t || rc=1; done; exit $$rc

asan: $(TESTS:%=$(OUT)/asan/%)
	@rc=0; for t in $^; do echo "== $$t"; ./$$t || rc=1; done; exit $$rc

.SECONDEXPANSION:
$(OUT)/plain/%: $$(%_SRCS) $$(%_HDRS) check.h $(wildcard $(SRC)/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $($*_SRCS)

$(OUT)/asan/%: $$(%_SRCS) $$(%_HDRS) check.h $(wildcard $(SRC)/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(ASAN) -o $@ $($*_SRCS)

clean:
	rm -rf build
