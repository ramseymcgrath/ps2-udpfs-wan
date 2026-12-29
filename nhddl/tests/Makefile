# Host tests (no PS2 SDK). Run with make -C nhddl/tests.
# test_nhddl, test_cards, test_ps1, test_sync, test_covers, test_cheats, test_root, test_modules and test_titles run against temporary directories standing in for PS2 devices.
CC ?= cc
CFLAGS ?= -std=gnu99 -O1 -g -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer -Wno-calloc-transposed-args
# Link GCC's sanitizer first even on hosts with preloaded libraries.
ifneq ($(wildcard $(shell $(CC) -print-file-name=libasan.a)),)
ifeq ($(findstring clang,$(shell $(CC) --version)),)
LDFLAGS += -static-libasan -no-pie
endif
endif
DROP_UNUSED = -Wl,$(if $(filter Darwin,$(shell uname)),-dead_strip,--gc-sections)
SYNC = ../../neutrino/ps2sync/src
SRCS = test_main.c ../src/common.c ../src/localcopy.c ../src/target.c ../src/pops.c ../src/vmc.c ../src/ui/copy.c $(SYNC)/sha256.c
CARD_SRCS = test_cards.c ../src/cardsync.c ../src/common.c ../src/localcopy.c ../src/target.c ../src/plays.c ../src/vmc.c ../src/ui/copy.c $(SYNC)/sha256.c
PS1_SRCS = test_ps1.c ../src/discid.c
COVER_SRCS = test_covers.c ../src/covers.c ../src/ui/copy.c $(SYNC)/coverpack.c $(SYNC)/sha256.c
CHEAT_SRCS = test_cheats.c ../src/cheats.c
SYNC_SRCS = test_sync.c ../src/syncprogram.c ../src/ui/copy.c $(SYNC)/sha256.c

all: run

test_plays: test_plays.c ../src/plays.c ../include/plays.h
	$(CC) $(CFLAGS) $(LDFLAGS) -I../include -o $@ test_plays.c ../src/plays.c

test_nhddl: $(SRCS) ../include/*.h ../include/ui/copy.h stubs/*.h $(SYNC)/sha256.h
	$(CC) $(CFLAGS) $(LDFLAGS) -Istubs -I../include -I$(SYNC) -o $@ $(SRCS)

test_cards: $(CARD_SRCS) ../include/*.h ../include/ui/copy.h stubs/*.h $(SYNC)/sha256.h
	$(CC) $(CFLAGS) $(LDFLAGS) -Istubs -I../include -I$(SYNC) -o $@ $(CARD_SRCS)

test_ps1: $(PS1_SRCS) ../include/discid.h stubs/*.h
	$(CC) $(CFLAGS) $(LDFLAGS) -Istubs -I../include -o $@ $(PS1_SRCS)

# These use the file helpers of copy.c only.
test_sync: $(SYNC_SRCS) ../include/*.h ../include/ui/copy.h stubs/*.h $(SYNC)/sha256.h
	$(CC) $(CFLAGS) -ffunction-sections -fdata-sections $(LDFLAGS) $(DROP_UNUSED) -Istubs -I../include -I$(SYNC) -o $@ $(SYNC_SRCS)

test_covers: $(COVER_SRCS) ../include/*.h ../include/ui/copy.h stubs/*.h $(SYNC)/*.h
	$(CC) $(CFLAGS) -ffunction-sections -fdata-sections $(LDFLAGS) $(DROP_UNUSED) -Istubs -I../include -I$(SYNC) -o $@ $(COVER_SRCS)

test_cheats: $(CHEAT_SRCS) ../include/*.h stubs/*.h
	$(CC) $(CFLAGS) $(LDFLAGS) -Istubs -I../include -o $@ $(CHEAT_SRCS)

# Includes main.c. Only the functions it calls are linked, so the rest of NHDDL isn't needed.
test_root: test_root.c ../src/main.c ../include/*.h stubs/*.h
	$(CC) $(CFLAGS) -Wno-sign-compare -Wno-unused-result -Wno-unused-variable -ffunction-sections -fdata-sections \
	  $(LDFLAGS) $(DROP_UNUSED) -Istubs -I../include -o $@ test_root.c

# Includes init.c
test_modules: test_modules.c ../src/devices/init.c ../include/*.h ../include/*/*.h stubs/*.h
	$(CC) $(CFLAGS) -Wno-sign-compare -Wno-unused-parameter -ffunction-sections -fdata-sections $(LDFLAGS) $(DROP_UNUSED) \
	  -Istubs -I../include -o $@ test_modules.c

# Includes iso.c and options.c
test_titles: test_titles.c ../src/devices/iso.c ../src/options.c ../include/*.h ../include/*/*.h stubs/*.h
	$(CC) $(CFLAGS) -Wno-sign-compare -Wno-unused-result -U_FORTIFY_SOURCE -Wno-empty-body -Wno-unterminated-string-initialization -ffunction-sections -fdata-sections $(LDFLAGS) $(DROP_UNUSED) \
	  -Istubs -I../include -o $@ test_titles.c

run: test_plays test_nhddl test_cards test_ps1 test_sync test_covers test_cheats test_root test_modules test_titles
	./test_plays
	@for test in test_nhddl test_cards test_ps1 test_sync test_covers test_cheats test_root test_modules test_titles; do \
	  dir=$$(mktemp -d) && (cd "$$dir" && "$(CURDIR)/$$test"); res=$$?; rm -rf "$$dir"; [ $$res = 0 ] || exit 1; \
	done

clean:
	rm -rf test_plays test_nhddl test_cards test_ps1 test_sync test_covers test_cheats test_root test_modules test_titles *.dSYM

.PHONY: all run clean
