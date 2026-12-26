# Host unit tests for the POPStarter driver.
#   make test   builds and runs all tests, plain and with ASan/UBSan
SRC    := ../../src
UDPFS  := ../../../udpfs
CC     ?= cc
CFLAGS := -Wall -Wextra -Werror -std=c99 -O2 -g -Istubs -I$(SRC) -I$(UDPFS)/src -I$(UDPFS)/tests/host
ASAN   := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
TESTS  := test_card test_mass test_main test_power
OUT    := build

.PHONY: test clean
test: $(TESTS:%=$(OUT)/plain/%) $(TESTS:%=$(OUT)/asan/%)
	@rc=0; for t in $^; do echo "== $$t"; ./$$t || rc=1; done; exit $$rc

$(OUT)/plain/test_%: test_%.c $(SRC)/%.c $(SRC)/%.h $(wildcard stubs/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) -o $@ $< $(SRC)/$*.c $(EXTRA)

$(OUT)/asan/test_%: test_%.c $(SRC)/%.c $(SRC)/%.h $(wildcard stubs/*.h)
	@mkdir -p $(@D)
	$(CC) $(CFLAGS) $(ASAN) -o $@ $< $(SRC)/$*.c $(EXTRA)

$(OUT)/plain/test_card $(OUT)/asan/test_card: CFLAGS += '-DKEPT_WINDOW(i)=(test_windows + (i) * 256)' -include stubs/windows.h
$(OUT)/plain/test_power $(OUT)/asan/test_power: CFLAGS += '-DINTR_TABLE=test_handlers' '-DCDVD_READ=test_cdvd_read' '-DCDVD_WRITE=test_cdvd_write' -include stubs/cdvd_regs.h

MAIN_EXTRA := $(SRC)/bdm_stub.c $(UDPFS)/src/v2/netargs.c
$(OUT)/plain/test_main $(OUT)/asan/test_main: $(MAIN_EXTRA)
$(OUT)/plain/test_main $(OUT)/asan/test_main: EXTRA = $(MAIN_EXTRA)
$(OUT)/plain/test_main $(OUT)/asan/test_main: CFLAGS += -D_start=module_start -I../../../ministack/include -I../../../smap/include

clean:
	rm -rf build
