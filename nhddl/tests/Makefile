# Host unit tests (plain C, no PS2 SDK). Run with make -C nhddl/tests.
CC ?= cc
CFLAGS ?= -std=c99 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer

all: run

test_plays: test_plays.c ../src/plays.c ../include/plays.h
	$(CC) $(CFLAGS) $(LDFLAGS) -I../include -o $@ test_plays.c ../src/plays.c

run: test_plays
	./test_plays

clean:
	rm -f test_plays

.PHONY: all run clean
