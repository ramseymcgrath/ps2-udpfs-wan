# MINISTACK_LITE=1: ministack_lite.irx, the in-game build. No DHCP client and
# no DNS resolver (ms_dns_resolve is a stub that fails): the EE loader starts
# it only with a static address and a numeric udpfs server=, and starts the
# full ministack.irx in-game otherwise (ee/loader/src/main.c).
MINISTACK_LITE ?= 0

IOP_CFLAGS  += -mno-check-zero-division -I../smap/include
IOP_OBJS     = main.o ministack_eth.o ministack_arp.o ministack_ip.o ministack_udp.o udptty.o exports.o imports.o

ifeq ($(MINISTACK_LITE),1)
  IOP_CFLAGS  += -DMINISTACK_LITE
  IOP_OBJS_DIR = obj.lite/
  IOP_BIN      = ministack_lite.irx
else
  IOP_OBJS    += dhcp.o dhcp_proto.o dns.o dns_proto.o ms_xfer.o
  IOP_OBJS_DIR = obj/
  IOP_BIN      = ministack.irx
endif

IOP_GC_SECTIONS = 1

include ../Rules.make
