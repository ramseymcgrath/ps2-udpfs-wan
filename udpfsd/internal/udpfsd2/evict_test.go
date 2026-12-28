package udpfsd2

import (
	"testing"
	"time"

	"github.com/pcm720/udpfsd/udpfs2client"
)

// Evicting a session that sits in a slow filesystem call does not delay the
// HELLO_ACK of the session that replaces it.
func TestEvictDoesNotWaitForSlowRequest(t *testing.T) {
	const slow = 3 * time.Second
	e := newEnv(t, Config{MaxSessions: 1})
	suf := "slow.bin"
	e.fs.slowSuffix.Store(&suf)
	e.fs.slowFor.Store(int64(slow))
	e.file(t, "slow.bin", randBytes(1, 4096))
	addr := e.srv.DiscoveryAddr().String()
	c := dial(t, addr, 0x8101, udpfs2client.Options{})
	h, err := c.Open("slow.bin", oRDONLY)
	if err != nil {
		t.Fatal(err)
	}
	e.srv.mu.Lock()
	pr := e.srv.peers[0x8101]
	e.srv.mu.Unlock()
	done := pr.completed.Load()
	c.ReadAsync(h, 0, 4096)
	waitFor(t, "the read to start", 2*time.Second, func() bool {
		pr.mu.Lock()
		defer pr.mu.Unlock()
		return len(pr.pending) > 0 && len(pr.fifo) == 0 && pr.completed.Load() == done
	})
	start := time.Now()
	dial(t, addr, 0x8102, udpfs2client.Options{})
	if el := time.Since(start); el > slow/2 {
		t.Fatalf("the new session waited %v for the evicted one", el)
	}
}
