# Host unit tests for ministack's pure-logic modules.
#   make test   builds and runs all tests, plain and with ASan/UBSan
SRC     := ../../src
INC     := ../../include
CC      ?= cc
CFLAGS  := -Wall -Wextra -Werror -std=c99 -O2 -g -I$(INC) -I../../../udpfs/tests/host
ASAN    := -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer
TESTS   := test_dhcp test_dhcp_client test_ip_route test_dns test_dns_client test_arp test_ip_rx
OUT     := build

test_dhcp_SRCS := test_dhcp.c $(SRC)/dhcp_proto.c
test_ip_route_SRCS := test_ip_route.c
test_dns_SRCS := test_dns.c $(SRC)/dns_proto.c
# dhcp.c against faked IOP/ministack calls: stubs/ shadows the IOP headers
test_dhcp_client_SRCS := test_dhcp_client.c $(SRC)/dhcp.c $(SRC)/dhcp_proto.c $(SRC)/ms_xfer.c
$(OUT)/plain/test_dhcp_client $(OUT)/asan/test_dhcp_client: CFLAGS := -Istubs $(CFLAGS)
# ministack_arp.c against fakes for the MAC, our address and the wire
test_arp_SRCS := test_arp.c $(SRC)/ministack_arp.c
$(OUT)/plain/test_arp $(OUT)/asan/test_arp: CFLAGS := -Istubs $(CFLAGS)
# the receive path of ministack_ip.c and ministack_udp.c
test_ip_rx_SRCS := test_ip_rx.c $(SRC)/ministack_ip.c $(SRC)/ministack_udp.c
$(OUT)/plain/test_ip_rx $(OUT)/asan/test_ip_rx: CFLAGS := -Istubs $(CFLAGS)
test_dns_client_SRCS := test_dns_client.c $(SRC)/dns.c $(SRC)/dns_proto.c $(SRC)/ms_xfer.c
$(OUT)/plain/test_dns_client $(OUT)/asan/test_dns_client: CFLAGS := -Istubs $(CFLAGS)

.PHONY: test plain asan clean
test: plain asan

plain: $(TESTS:%=$(OUT)/plain/%)
	@rc=0; for t in $^; do echo "== $$t"; ./$$t || rc=1; done; exit $$rc

asan: $(TESTS:%=$(OUT)/asan/%)
	@rc=0; for t in $^; do echo "== $$t"; ./$$t || rc=1; done; exit $$rc

.SECONDEXPANSION:
$(OUT)/plain/%: $$(%_SRCS) $(wildcard $(INC)/*.h stubs/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -o $@ $($*_SRCS)

$(OUT)/asan/%: $$(%_SRCS) $(wildcard $(INC)/*.h stubs/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) $(ASAN) -o $@ $($*_SRCS)

clean:
	rm -rf build
