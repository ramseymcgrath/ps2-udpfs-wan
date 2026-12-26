# udpfs_pops.irx: POPStarter's "mass" device on a UDPFS server. One module,
# with dev9, smap, ministack and udpfs built in (see src/main.c).

IOP_CFLAGS += -mno-check-zero-division
IOP_CFLAGS += -DUDPRDMA_MAX_SOCKETS=1 -DFEATURE_UDPFS_IOMAN -DFEATURE_UDPFS_POPS
IOP_CFLAGS += -DDEV9_PSX_SUPPORT=1 -DDEV9_GAMESTAR_WORKAROUND=1
# Lower priority than the threads of POPS, as in UDPFS Assault
IOP_CFLAGS += -DSMAP_THREAD_PRIO=0x28 -DNET_THREAD_PRIO=0x26

IOP_OBJS  = main.o card.o mass.o power.o bdm_stub.o imports.o exports.o
IOP_OBJS += dev9/ps2dev9.o smap/smap.o smap/xfer.o
IOP_OBJS += ministack/ministack_eth.o ministack/ministack_arp.o ministack/ministack_ip.o ministack/ministack_udp.o
IOP_OBJS += udpfs/udprdma.o udpfs/udpfs_core.o
IOP_OBJS += $(addprefix udpfs/v2/,conn.o wire2.o rxmap.o rto.o stats.o hmac_sha256.o netargs.o servers.o)
IOP_OBJS_DIR = obj/
IOP_BIN = udpfs_pops.irx

IOP_GC_SECTIONS = 1

# Each module's own headers come first: they all have a main.h
MODULE_COMPILE = $(IOP_CC) $(1:%=-I../%/include) $(IOP_CFLAGS) -c $< -o $@

$(IOP_OBJS_DIR)dev9/%.o: ../dev9/src/%.c
	$(DIR_GUARD)
	$(call MODULE_COMPILE,dev9) -D_start=dev9_start -D_irx_id=dev9_irx_id

$(IOP_OBJS_DIR)smap/%.o: ../smap/src/%.c
	$(DIR_GUARD)
	$(call MODULE_COMPILE,smap dev9)

$(IOP_OBJS_DIR)ministack/%.o: ../ministack/src/%.c
	$(DIR_GUARD)
	$(call MODULE_COMPILE,ministack smap)

$(IOP_OBJS_DIR)udpfs/%.o: ../udpfs/src/%.c
	$(DIR_GUARD)
	$(call MODULE_COMPILE,udpfs ministack smap)

$(IOP_OBJS_DIR)main.o: IOP_CFLAGS += -I../ministack/include -I../smap/include -I../udpfs/src
$(IOP_OBJS_DIR)mass.o: IOP_CFLAGS += -I../ministack/include -I../udpfs/src
# It uses the kernel's interrupt table, which is at a fixed address
$(IOP_OBJS_DIR)power.o: IOP_CFLAGS += -Wno-array-bounds

all::

include ../Rules.make
