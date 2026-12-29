package udpfsd2

import (
	"fmt"
	"net"
	"time"

	"github.com/pcm720/udpfsd/internal/metrics"
)

// NSTATAddr is the bound NSTAT listener address, or nil when disabled.
func (s *Server) NSTATAddr() net.Addr {
	if s.nstat == nil {
		return nil
	}
	return s.nstat.Addr()
}

// sessionForIP maps a source IP (port ignored) to the hex session id of a
// live session from that IP, the most recently active one if there are
// several.
func (s *Server) sessionForIP(ip net.IP) (string, bool) {
	s.mu.Lock()
	defer s.mu.Unlock()
	var best *peer
	for _, p := range s.peers {
		if a := p.addr.Load(); a != nil && a.IP.Equal(ip) {
			if best == nil || p.lastRx.Load() > best.lastRx.Load() {
				best = p
			}
		}
	}
	if best == nil {
		return "", false
	}
	return fmt.Sprintf("%08x", best.id), true
}

// setTags tags the session's metrics with its client IP only. A session tag
// would make every session a new series. Sessions from one IP add up.
func (p *peer) setTags(a *net.UDPAddr) {
	t := []string{"peer:" + a.IP.String()}
	p.tagCache.Store(&t)
}

func (p *peer) tags() []string { return *p.tagCache.Load() }

// emitMetrics runs per session: count deltas every MetricsEvery, and one
// udpfsd.stall per episode of more than StallAfter without progress while
// requests are outstanding. Sink calls don't block. The gauges come from the
// server's gaugeLoop instead.
func (p *peer) emitMetrics() {
	defer p.wg.Done()
	sink := p.srv.cfg.Metrics
	t := time.NewTicker(p.srv.cfg.MetricsEvery)
	defer t.Stop()
	var prev struct {
		retx, tx, rebinds uint64
	}
	var marker uint64
	lastProgress := time.Now()
	stalled := false
	for {
		select {
		case <-t.C:
		case <-p.sess.Done():
			return
		case <-p.ctx.Done():
			return
		}
		tags := p.tags()
		st := p.sess.Stats()
		p.mu.Lock()
		outstanding := len(p.pending)
		p.mu.Unlock()
		if dRetx := st.Retransmits - prev.retx; dRetx > 0 {
			sink.Count("udpfsd.retransmits", int64(dRetx), tags...)
		}
		if tx := p.txBytes.Load(); tx > prev.tx {
			sink.Count("udpfsd.tx_bytes", int64(tx-prev.tx), tags...)
			prev.tx = tx
		}
		if rb := p.rebinds.Load(); rb > prev.rebinds {
			sink.Count("udpfsd.rebinds", int64(rb-prev.rebinds), tags...)
			prev.rebinds = rb
		}
		prev.retx = st.Retransmits

		// Progress is ACKs from the client or requests executed. Sending or
		// retransmitting is not: the server keeps retransmitting to a
		// blackholed client until DeadPeer.
		m := st.AcksRecv + p.completed.Load()
		if m != marker || outstanding == 0 {
			marker, lastProgress, stalled = m, time.Now(), false
		} else if !stalled && time.Since(lastProgress) > p.srv.cfg.StallAfter {
			stalled = true
			sink.Count("udpfsd.stall", 1, tags...)
		}
	}
}

// gaugeSample is one tick of a session's gauges, or the sum of several
// sessions from one client IP.
type gaugeSample struct {
	srtt        time.Duration
	cwnd, depth int
	retx, sent  uint64 // retransmits and first transmissions over the tick
}

// gaugeLoop reports the per-session gauges every MetricsEvery. Each tick
// walks the live sessions, so a session that ended, was evicted or went
// quiet is not reported again.
func (s *Server) gaugeLoop() {
	defer s.wg.Done()
	t := time.NewTicker(s.cfg.MetricsEvery)
	defer t.Stop()
	prev := map[*peer]gaugeSample{} // last totals, for the loss deltas
	for {
		select {
		case <-t.C:
		case <-s.done:
			return
		}
		s.mu.Lock()
		live := make([]*peer, 0, len(s.peers))
		for _, p := range s.peers {
			live = append(live, p)
		}
		s.mu.Unlock()

		// A client sends at least a keepalive every 20 s. One silent for
		// longer than DeadPeer is gone, even if its session is kept.
		cutoff := time.Now().Add(-s.cfg.DeadPeer).UnixNano()
		byIP := map[string]gaugeSample{}
		next := make(map[*peer]gaugeSample, len(live))
		for _, p := range live {
			st := p.sess.Stats()
			last := prev[p]
			next[p] = gaugeSample{retx: st.Retransmits, sent: st.DataSent}
			if p.ctx.Err() != nil || p.lastRx.Load() < cutoff {
				continue
			}
			select {
			case <-p.sess.Done():
				continue
			default:
			}
			p.mu.Lock()
			depth := len(p.fifo)
			p.mu.Unlock()
			ip := p.addr.Load().IP.String()
			byIP[ip] = byIP[ip].add(gaugeSample{
				srtt:  st.SRTT,
				cwnd:  p.cc.Window(),
				depth: depth,
				retx:  st.Retransmits - last.retx,
				sent:  st.DataSent - last.sent,
			})
		}
		prev = next
		emitGauges(s.cfg.Metrics, byIP)
	}
}

// add merges the sample of another session from the same IP: the worst
// RTT, and the sum of windows, queues and packets.
func (g gaugeSample) add(o gaugeSample) gaugeSample {
	return gaugeSample{
		srtt:  max(g.srtt, o.srtt),
		cwnd:  g.cwnd + o.cwnd,
		depth: g.depth + o.depth,
		retx:  g.retx + o.retx,
		sent:  g.sent + o.sent,
	}
}

// emitGauges sends one sample per client IP, tagged peer:<ip>.
func emitGauges(sink metrics.Sink, byIP map[string]gaugeSample) {
	for ip, g := range byIP {
		tag := "peer:" + ip
		sink.Gauge("udpfsd.srtt_ms", float64(g.srtt.Microseconds())/1000, tag)
		sink.Gauge("udpfsd.cwnd", float64(g.cwnd), tag)
		sink.Gauge("udpfsd.queue_depth", float64(g.depth), tag)
		// loss_ratio = retransmits / (retransmits + first transmissions)
		// over the tick, so it lies in [0, 1].
		loss := 0.0
		if total := g.retx + g.sent; total > 0 {
			loss = float64(g.retx) / float64(total)
		}
		sink.Gauge("udpfsd.loss_ratio", loss, tag)
	}
}
