# Host unit tests for the loader's pure helpers.
#   make test   builds and runs all tests, plain and with ASan/UBSan
SRC     := ../../src
CC      ?= cc
CFLAGS  := -Wall -Wextra -Werror -std=c99 -O2 -g -I$(SRC) -I../../../../iop/udpfs/tests/host
ASAN    := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
TESTS   := test_ministack_args test_config
OUT     := build

test_ministack_args_SRCS := test_ministack_args.c $(SRC)/ministack_args.c
# config.c with the real TOML parser: stubs/ shadows the ps2sdk headers.
# The warnings turned off come from building 32-bit PS2 code on a 64-bit host
test_config_SRCS := test_config.c $(SRC)/config.c $(SRC)/tomlc17.c
$(OUT)/plain/test_config $(OUT)/asan/test_config: CFLAGS := -Istubs $(CFLAGS) -Wno-format \
	-Wno-address-of-packed-member -Wno-int-to-pointer-cast -Wno-int-to-void-pointer-cast

.PHONY: test plain asan clean
test: plain asan

plain: $(TESTS:%=$(OUT)/plain/%)
	@rc=0; for t in $^; do echo "== $$t"; ./$$t || rc=1; done; exit $$rc

asan: $(TESTS:%=$(OUT)/asan/%)
	@rc=0; for t in $^; do echo "== $$t"; ./$$t || rc=1; done; exit $$rc

.SECONDEXPANSION:
$(OUT)/plain/%: $$(%_SRCS) $(wildcard $(SRC)/*.h stubs/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $($*_SRCS)

$(OUT)/asan/%: $$(%_SRCS) $(wildcard $(SRC)/*.h stubs/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(ASAN) -o $@ $($*_SRCS)

clean:
	rm -rf build
