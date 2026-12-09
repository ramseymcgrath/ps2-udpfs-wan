# Host unit tests for the loader's pure helpers.
#   make test   builds and runs all tests, plain and with ASan/UBSan
SRC     := ../../src
CC      ?= cc
CFLAGS  := -Wall -Wextra -Werror -std=c99 -O2 -g -I$(SRC) -I../../../../iop/udpfs/tests/host
ASAN    := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
TESTS   := test_ministack_args
OUT     := build

test_ministack_args_SRCS := test_ministack_args.c $(SRC)/ministack_args.c

.PHONY: test plain asan clean
test: plain asan

plain: $(TESTS:%=$(OUT)/plain/%)
	@rc=0; for t in $^; do echo "== $$t"; ./$$t || rc=1; done; exit $$rc

asan: $(TESTS:%=$(OUT)/asan/%)
	@rc=0; for t in $^; do echo "== $$t"; ./$$t || rc=1; done; exit $$rc

.SECONDEXPANSION:
$(OUT)/plain/%: $$(%_SRCS) $(SRC)/ministack_args.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $($*_SRCS)

$(OUT)/asan/%: $$(%_SRCS) $(SRC)/ministack_args.h
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(ASAN) -o $@ $($*_SRCS)

clean:
	rm -rf build
