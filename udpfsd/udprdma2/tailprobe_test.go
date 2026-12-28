package udprdma2

import (
	"bytes"
	"context"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/internal/linkemu"
)

// The last packets of every reply are lost once. The probe recovers them well
// before the RTO, which is at least rtoMin.
func TestTailLossProbe(t *testing.T) {
	for _, tail := range []int{1, 2} {
		p := &testPair{}
		var drop bool
		var last map[uint32]int // tail packets dropped per request
		link := linkemu.Config{Delay: time.Millisecond}
		p.c2s = linkemu.New(link, func(b []byte) { p.srv.OnPacket(b) })
		p.s2c = linkemu.New(link, func(b []byte) { p.cli.OnPacket(b) })
		p.cli = NewSession(Config{}, func(b []byte) error { p.c2s.Send(b); return nil })
		size := 20 * defaultMaxPayload
		p.srv = NewSession(Config{CC: pacedCC{w: 64}, MaxBurst: 8}, func(b []byte) error {
			if _, _, v, err := Parse(b); err == nil && drop {
				if d, ok := v.(Data); ok && int(d.Offset) >= size-tail*defaultMaxPayload && last[d.RequestID] < tail {
					last[d.RequestID]++
					return nil
				}
			}
			p.s2c.Send(b)
			return nil
		})
		ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
		data := randBytes(3, size)
		last = map[uint32]int{}
		for id := uint32(1); id <= 6; id++ {
			// The first reply is clean, for an RTT sample. send holds the
			// session's send lock, so drop is set while nothing is sending.
			drop = id > 1
			buf := make([]byte, size)
			ch := p.cli.PostRecv(id, buf, nil)
			start := time.Now()
			if err := p.srv.SendMessage(ctx, id, nil, data); err != nil {
				t.Fatalf("tail %d, reply %d: %v", tail, id, err)
			}
			el := time.Since(start)
			if r := <-ch; r.Err != nil || !bytes.Equal(buf, data) {
				t.Fatalf("tail %d, reply %d corrupted: %v", tail, id, r.Err)
			}
			if el > 100*time.Millisecond {
				t.Errorf("tail %d, reply %d took %v", tail, id, el)
			}
		}
		if st := p.srv.Stats(); st.TailProbes < 5 || st.Timeouts != 0 {
			t.Errorf("tail %d: probes %d, timeouts %d", tail, st.TailProbes, st.Timeouts)
		}
		cancel()
		p.c2s.Close()
		p.s2c.Close()
		p.cli.Close()
		p.srv.Close()
	}
}
