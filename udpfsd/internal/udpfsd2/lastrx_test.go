package udpfsd2

import (
	"net"
	"testing"

	"github.com/pcm720/udpfsd/udprdma2"
)

// Junk and packets of another epoch from a session's address don't keep it
// alive. A packet of its epoch does.
func TestLastRxNeedsCurrentEpoch(t *testing.T) {
	e := newEnv(t, Config{})
	addr := &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1), Port: 40000}
	h := udprdma2.Hello{ServiceID: udprdma2.ServiceID, Version: udprdma2.Version,
		SessionID: 0x7200, MaxPayload: 1280, Epoch: 3, PadLen: 1272}
	e.srv.onHello(h, udprdma2.MarshalHello(h), addr)
	e.srv.mu.Lock()
	p := e.srv.peers[0x7200]
	e.srv.mu.Unlock()
	if p == nil {
		t.Fatal("no session")
	}
	p.lastRx.Store(1)
	for _, b := range [][]byte{
		{udprdma2.TypeData, 0},
		{udprdma2.TypeAck, 0},
		udprdma2.MarshalAck(udprdma2.Ack{Epoch: 2}),
		udprdma2.MarshalData(udprdma2.Data{Seq: 1, Epoch: 4, Flags: udprdma2.FlagFIRST}),
	} {
		e.srv.onPacket(b, addr)
		if got := p.lastRx.Load(); got != 1 {
			t.Fatalf("packet %x refreshed lastRx", b)
		}
	}
	e.srv.onPacket(udprdma2.MarshalAck(udprdma2.Ack{Epoch: 3}), addr)
	if p.lastRx.Load() == 1 {
		t.Fatal("an ACK of the session's epoch did not refresh lastRx")
	}
}
