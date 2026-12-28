package udprdma2

import (
	"context"
	"slices"
	"testing"
)

// While the peer has holes, an ACK counts one delivery only if it
// acknowledges something new. A repeat of it counts none.
func TestDeliveryDuplicateAckCountsNothing(t *testing.T) {
	cc := &recCC{}
	s, ch := sentSeqs(cc)
	defer s.Close()
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	go s.SendMessage(ctx, 1, nil, make([]byte, 10*defaultMaxPayload))
	recvN(t, ch, 10)
	ack := MarshalAck(Ack{Seq: 2, Cum: 0, Rwnd: MaxWindow, SackLo: 1 << 1})
	s.OnPacket(ack)
	s.OnPacket(ack)
	s.mu.Lock()
	defer s.mu.Unlock()
	if want := []int{1, 0}; !slices.Equal(cc.delivered, want) {
		t.Fatalf("delivered samples %v, want %v", cc.delivered, want)
	}
}
