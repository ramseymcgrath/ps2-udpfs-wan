package udprdma2

import (
	"testing"
	"time"
)

// Packets declared lost together become late together. They still leave at
// most MaxBurst per pacer wake.
func TestLateRetransmitsKeepMaxBurst(t *testing.T) {
	const burst, lost = 8, 30
	var c collector
	s := NewSession(Config{MaxBurst: burst}, c.send)
	defer s.Close()
	s.mu.Lock()
	defer s.mu.Unlock()
	now := time.Now()
	for i := 0; i < lost; i++ {
		s.rtxq = append(s.rtxq, &txPkt{queued: true, retx: true, queuedAt: now.Add(-time.Hour)})
	}
	for left := lost; left > 0; {
		var out [][]byte
		s.pump(now, &out)
		want := min(left, burst)
		if len(out) != want {
			t.Fatalf("%d packets in one pump with %d queued, want %d", len(out), left, want)
		}
		if left -= want; left > 0 && !s.paceAt.After(now) {
			t.Fatalf("no pacer wake with %d still queued", left)
		}
		now = now.Add(time.Millisecond)
	}
}
