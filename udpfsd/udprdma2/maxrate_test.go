package udprdma2

import (
	"testing"
	"time"
)

// pumped runs a session with n late retransmissions through one second of
// pacer wakes on a fake clock and returns how many packets left.
func pumped(cfg Config, n int) (sent int) {
	var c collector
	now := time.Unix(1000, 0)
	cfg.Now = func() time.Time { return now }
	s := NewSession(cfg, c.send)
	defer s.Close()
	s.mu.Lock()
	defer s.mu.Unlock()
	for i := 0; i < n; i++ {
		s.rtxq = append(s.rtxq, &txPkt{queued: true, retx: true, queuedAt: now.Add(-time.Hour)})
	}
	for i := 0; i < 1000; i++ {
		var out [][]byte
		s.pump(now, &out)
		sent += len(out)
		now = now.Add(time.Millisecond)
	}
	return sent
}

// MaxRate holds below the pacing floor and for late retransmissions, and 0
// leaves the rate as it was.
func TestMaxRate(t *testing.T) {
	const perSec, burst = 100, 8
	cc := pacedCC{w: 1024, rate: 5000}
	cfg := Config{CC: cc, MaxBurst: burst, MaxRate: perSec * defaultMaxPayload}
	if got := pumped(cfg, 5000); got > perSec+burst || got < perSec*9/10 {
		t.Fatalf("capped: %d packets in a second, want about %d", got, perSec)
	}
	cfg.MaxRate = 0
	if got := pumped(cfg, 5000); got != 5000 {
		t.Fatalf("uncapped: %d packets in a second, want all 5000", got)
	}
	for _, c := range []struct {
		maxRate int
		want    float64
	}{{0, 5000}, {perSec * defaultMaxPayload, perSec}, {1 << 30, 5000}} {
		s := NewSession(Config{CC: cc, MaxRate: c.maxRate}, func([]byte) error { return nil })
		if got := s.pacingRate(); got != c.want {
			t.Errorf("MaxRate %d: pacing rate %v, want %v", c.maxRate, got, c.want)
		}
		s.Close()
	}
}
