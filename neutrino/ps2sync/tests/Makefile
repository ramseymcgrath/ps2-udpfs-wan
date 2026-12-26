# Host unit tests (plain C, no PS2 SDK): make -C ps2sync/tests
CC ?= cc
CFLAGS ?= -std=c99 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer
SRCS = test_main.c fakefs.c ../src/sha256.c ../src/hmac.c ../src/manifest.c ../src/sync.c ../src/yamlcfg.c ../src/clock.c ../src/loglines.c ../src/coverpack.c

all: run

test_ps2sync: $(SRCS) ../src/*.h fakefs.h
	$(CC) $(CFLAGS) -o $@ $(SRCS)

run: test_ps2sync
	./test_ps2sync

clean:
	rm -rf test_ps2sync test_ps2sync.dSYM

.PHONY: all run clean
