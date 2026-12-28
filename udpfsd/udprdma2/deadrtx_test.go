package udprdma2

import (
	"testing"
	"time"
)

// A dead peer leaves no retransmission queued for a later pacer wake.
func TestDeadPeerClearsRetransmitQueue(t *testing.T) {
	var c collector
	s := NewSession(Config{DeadPeer: time.Millisecond}, c.send)
	defer s.Close()
	s.SendMessageAsync(1, nil, make([]byte, 100))
	s.mu.Lock()
	s.rtxq = append(s.rtxq, &txPkt{queued: true})
	s.lastProgress = time.Now().Add(-time.Hour)
	s.mu.Unlock()
	s.onTimer()
	s.mu.Lock()
	defer s.mu.Unlock()
	if !s.dead || len(s.rtxq) != 0 {
		t.Fatalf("dead %v, %d retransmissions queued", s.dead, len(s.rtxq))
	}
}
