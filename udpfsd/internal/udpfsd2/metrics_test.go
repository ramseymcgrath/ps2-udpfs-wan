package udpfsd2

import (
	"fmt"
	"net"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/internal/linkemu"
	"github.com/pcm720/udpfsd/udpfs2client"
	"github.com/pcm720/udpfsd/udprdma2"
)

type recSink struct {
	mu sync.Mutex
	ev []string // "kind name value tags"
}

func (r *recSink) add(kind, name string, v float64, tags []string) {
	r.mu.Lock()
	r.ev = append(r.ev, fmt.Sprintf("%s %s %v %s", kind, name, v, strings.Join(tags, ",")))
	r.mu.Unlock()
}
func (r *recSink) Gauge(n string, v float64, t ...string)     { r.add("g", n, v, t) }
func (r *recSink) Count(n string, v int64, t ...string)       { r.add("c", n, float64(v), t) }
func (r *recSink) Histogram(n string, v float64, t ...string) { r.add("h", n, v, t) }

// find returns the events of kind and metric name.
func (r *recSink) find(kind, name string) []string {
	r.mu.Lock()
	defer r.mu.Unlock()
	var out []string
	for _, e := range r.ev {
		if strings.HasPrefix(e, kind+" "+name+" ") {
			out = append(out, e)
		}
	}
	return out
}

func (r *recSink) waitFor(t *testing.T, kind, name string) []string {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		if got := r.find(kind, name); len(got) > 0 {
			return got
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatalf("no %s %s emitted; have %v", kind, name, r.ev)
	return nil
}

func TestMetricsEmitted(t *testing.T) {
	rs := &recSink{}
	e := newEnv(t, Config{Metrics: rs, MetricsEvery: 30 * time.Millisecond, NSTATAddr: "127.0.0.1:0"})
	data := randBytes(9, 1<<20)
	e.file(t, "m.bin", data)
	c := dial(t, e.srv.DiscoveryAddr().String(), 0xa1b2c3d4, udpfs2client.Options{})
	h, err := c.Open("m.bin", oRDONLY)
	if err != nil {
		t.Fatal(err)
	}
	readPipelined(t, c, h, len(data), 64<<10, 4)

	for _, n := range []string{"udpfsd.srtt_ms", "udpfsd.cwnd", "udpfsd.queue_depth", "udpfsd.loss_ratio"} {
		got := rs.waitFor(t, "g", n)
		if !strings.HasSuffix(got[0], " peer:127.0.0.1") {
			t.Fatalf("%s tags: %q", n, got[0])
		}
	}
	rs.waitFor(t, "h", "udpfsd.request_ms")
	rs.waitFor(t, "c", "udpfsd.tx_bytes")
	if cw := rs.find("g", "udpfsd.cwnd"); strings.Contains(cw[len(cw)-1], " 0 ") {
		t.Fatalf("cwnd zero: %q", cw[len(cw)-1])
	}

	// NSTAT from the live session's IP is forwarded under its peer tag.
	nc, err := net.Dial("udp4", e.srv.NSTATAddr().String())
	if err != nil {
		t.Fatal(err)
	}
	defer nc.Close()
	nc.Write([]byte("NSTAT srtt=81 hit=120\n"))
	got := rs.waitFor(t, "g", "ps2.client.srtt")
	if got[0] != "g ps2.client.srtt 81 peer:127.0.0.1" {
		t.Fatalf("nstat: %q", got[0])
	}
	rs.noSessionTag(t)
}

// noSessionTag fails if any metric carries a session tag.
func (r *recSink) noSessionTag(t *testing.T) {
	t.Helper()
	r.mu.Lock()
	defer r.mu.Unlock()
	for _, e := range r.ev {
		if strings.Contains(e, "session") {
			t.Fatalf("metric with a session tag: %q", e)
		}
	}
}

// count is the number of events of kind and metric name so far.
func (r *recSink) count(kind, name string) int { return len(r.find(kind, name)) }

// A session dropped from the server is not reported again.
func TestMetricsStopWhenSessionEnds(t *testing.T) {
	rs := &recSink{}
	every := 20 * time.Millisecond
	e := newEnv(t, Config{Metrics: rs, MetricsEvery: every, IdleTTL: 300 * time.Millisecond})
	e.file(t, "m.bin", randBytes(3, 256<<10))
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x1234, udpfs2client.Options{})
	h, err := c.Open("m.bin", oRDONLY)
	if err != nil {
		t.Fatal(err)
	}
	readPipelined(t, c, h, 256<<10, 64<<10, 4)
	rs.waitFor(t, "g", "udpfsd.srtt_ms")
	c.Close()

	deadline := time.Now().Add(5 * time.Second)
	for e.srv.Stats().Sessions != 0 {
		if time.Now().After(deadline) {
			t.Fatal("idle session not dropped")
		}
		time.Sleep(10 * time.Millisecond)
	}
	time.Sleep(3 * every) // a tick that had already walked the sessions
	n := rs.count("g", "udpfsd.srtt_ms")
	time.Sleep(10 * every)
	for _, g := range []string{"udpfsd.srtt_ms", "udpfsd.cwnd", "udpfsd.queue_depth", "udpfsd.loss_ratio"} {
		if got := rs.find("g", g); len(got) > n {
			t.Fatalf("%s still reported after the session ended: %q", g, got[n:])
		}
	}
	rs.noSessionTag(t)
}

// A session kept by the server but silent for longer than DeadPeer is not
// reported either. Its client is gone.
func TestMetricsStopWhenClientGoesQuiet(t *testing.T) {
	rs := &recSink{}
	every := 20 * time.Millisecond
	e := newEnv(t, Config{Metrics: rs, MetricsEvery: every, DeadPeer: 300 * time.Millisecond})
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x5678, udpfs2client.Options{})
	rs.waitFor(t, "g", "udpfsd.srtt_ms")
	c.Close()

	time.Sleep(300*time.Millisecond + 3*every)
	n := rs.count("g", "udpfsd.srtt_ms")
	time.Sleep(10 * every)
	if got := rs.find("g", "udpfsd.srtt_ms"); len(got) > n {
		t.Fatalf("srtt still reported for a silent client: %q", got[n:])
	}
	if s := e.srv.Stats().Sessions; s != 1 {
		t.Fatalf("sessions = %d, want the silent one kept", s)
	}
}

// Two sessions from one IP make one series per gauge: the worst RTT, and
// the sum of windows, queues and packets.
func TestGaugesAggregateByIP(t *testing.T) {
	byIP := map[string]gaugeSample{}
	for _, s := range []struct {
		ip string
		g  gaugeSample
	}{
		{"10.0.0.2", gaugeSample{srtt: 10 * time.Millisecond, cwnd: 8, depth: 1, retx: 1, sent: 5}},
		{"10.0.0.2", gaugeSample{srtt: 30 * time.Millisecond, cwnd: 16, depth: 2, retx: 3, sent: 11}},
		{"10.0.0.3", gaugeSample{srtt: 5 * time.Millisecond, cwnd: 4}},
	} {
		byIP[s.ip] = byIP[s.ip].add(s.g)
	}
	rs := &recSink{}
	emitGauges(rs, byIP)
	want := map[string]bool{
		"g udpfsd.srtt_ms 30 peer:10.0.0.2":     true,
		"g udpfsd.cwnd 24 peer:10.0.0.2":        true,
		"g udpfsd.queue_depth 3 peer:10.0.0.2":  true,
		"g udpfsd.loss_ratio 0.2 peer:10.0.0.2": true,
		"g udpfsd.srtt_ms 5 peer:10.0.0.3":      true,
		"g udpfsd.cwnd 4 peer:10.0.0.3":         true,
		"g udpfsd.queue_depth 0 peer:10.0.0.3":  true,
		"g udpfsd.loss_ratio 0 peer:10.0.0.3":   true,
	}
	if len(rs.ev) != len(want) {
		t.Fatalf("events: %q", rs.ev)
	}
	for _, e := range rs.ev {
		if !want[e] {
			t.Fatalf("unexpected %q in %q", e, rs.ev)
		}
	}
}

func TestMetricsStallOncePerEpisode(t *testing.T) {
	rs := &recSink{}
	e := newEnv(t, Config{Metrics: rs, MetricsEvery: 30 * time.Millisecond, StallAfter: 150 * time.Millisecond})
	e.file(t, "slow.bin", randBytes(1, 4096))
	suf := "slow.bin"
	e.fs.slowSuffix.Store(&suf)
	e.fs.slowFor.Store(int64(900 * time.Millisecond))
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x77, udpfs2client.Options{})
	h, err := c.Open("slow.bin", oRDONLY)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := c.Read(h, 0, 1024); err != nil {
		t.Fatal(err)
	}
	time.Sleep(100 * time.Millisecond)
	if n := len(rs.find("c", "udpfsd.stall")); n != 1 {
		t.Fatalf("stall episodes = %d, want exactly 1 (%v)", n, rs.find("c", "udpfsd.stall"))
	}
}

func TestNSTATDisabledByDefault(t *testing.T) {
	e := newEnv(t, Config{})
	if e.srv.NSTATAddr() != nil {
		t.Fatal("NSTAT listener running without NSTATAddr")
	}
}

// A client whose ACKs never arrive is a network stall: one episode, even
// though the server keeps retransmitting.
func TestMetricsStallBlackholedClient(t *testing.T) {
	rs := &recSink{}
	e := newEnv(t, Config{Metrics: rs, MetricsEvery: 30 * time.Millisecond, StallAfter: 150 * time.Millisecond})
	e.file(t, "big.bin", randBytes(5, 8<<20))
	px := newProxy(t, e.srv, linkemu.Config{}, linkemu.Config{})
	c := dial(t, px.Disc(), 0x55, udpfs2client.Options{})
	h, err := c.Open("big.bin", oRDONLY)
	if err != nil {
		t.Fatal(err)
	}
	// From now on no ACK or HELLO reaches the server, only DATA (requests).
	px.setDrop(func(b []byte) bool {
		typ := b[0] & 0xF
		return typ == udprdma2.TypeAck || typ == udprdma2.TypeHello
	}, nil)
	c.ReadAsync(h, 0, 8<<20)
	rs.waitFor(t, "c", "udpfsd.stall")
	time.Sleep(600 * time.Millisecond)
	if n := len(rs.find("c", "udpfsd.stall")); n != 1 {
		t.Fatalf("stall episodes = %d, want 1", n)
	}
	// The RTO may be long. The server must be retransmitting to the
	// blackholed client without that counting as progress.
	rs.waitFor(t, "c", "udpfsd.retransmits")
	time.Sleep(300 * time.Millisecond)
	if n := len(rs.find("c", "udpfsd.stall")); n != 1 {
		t.Fatalf("stall episodes after retransmits = %d, want 1", n)
	}
}
