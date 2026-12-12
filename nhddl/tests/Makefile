# Host tests run against temporary directories standing in for PS2 devices.
CC ?= cc
CFLAGS ?= -std=gnu99 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer
# Link GCC's sanitizer first even on hosts with preloaded libraries.
ifneq ($(wildcard $(shell $(CC) -print-file-name=libasan.a)),)
ifeq ($(findstring clang,$(shell $(CC) --version)),)
LDFLAGS += -static-libasan -no-pie
endif
endif
SYNC = ../../neutrino/ps2sync/src
SRCS = test_main.c ../src/localcopy.c ../src/target.c ../src/vmc.c ../src/ui/copy.c $(SYNC)/sha256.c

all: run

test_nhddl: $(SRCS) ../include/*.h ../include/ui/copy.h stubs/*.h $(SYNC)/sha256.h
	$(CC) $(CFLAGS) $(LDFLAGS) -Istubs -I../include -I$(SYNC) -o $@ $(SRCS)

run: test_nhddl
	@dir=$$(mktemp -d) && trap 'rm -rf "$$dir"' EXIT && cd "$$dir" && "$(CURDIR)/test_nhddl"

clean:
	rm -rf test_nhddl test_nhddl.dSYM

.PHONY: all run clean
