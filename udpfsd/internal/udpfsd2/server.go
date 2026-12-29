// Package udpfsd2 is the UDPFS server over the UDPRDMA v2 transport:
// sessions keyed by session_id that survive address changes and outages,
// pipelined request handling and exactly-once writes.
package udpfsd2

import (
	"errors"
	"fmt"
	"net"
	"net/netip"
	"sync"
	"sync/atomic"
	"time"

	"github.com/pcm720/udpfsd/internal/metrics"
	"github.com/pcm720/udpfsd/internal/plays"
	"github.com/pcm720/udpfsd/udpfs"
	"github.com/pcm720/udpfsd/udprdma2"
)

// Config configures a Server. Zero values take the defaults noted.
type Config struct {
	DiscoveryAddr string // HELLO listen address, default ":62976"
	DataAddr      string // DATA/ACK (and HELLO) address, default ":62977"
	FS            udpfs.PositionalFS
	// Plays records sessions and serves console summaries. Nil disables both.
	// The server closes it on shutdown.
	Plays *plays.Log
	// Preload reads a whole file into the OS's cache when a game starts
	// reading it, and again while the game runs (see preload.go).
	Preload bool
	// preloadEvery and preloadIdle default to the constants in preload.go.
	preloadEvery, preloadIdle time.Duration
	// MaxPayload caps the negotiated payload: a HELLO probing P is answered
	// only if P <= MaxPayload. Default 1408.
	MaxPayload int
	// WANMaxPayload is the lower cap for clients whose address is not
	// private, loopback or link-local. Such a client may reach us through
	// a tunnel with a smaller MTU, where a 1408-byte payload gets split
	// into two IP fragments. Default 1280, which the PS2 client probes.
	// A DATA packet then takes 1280 + 42 = 1322 bytes of IPv4, well under
	// a WireGuard MTU of 1420. Negative means no lower cap. It never
	// raises MaxPayload.
	WANMaxPayload int
	// DeadPeer is the per-session dead-peer deadline for replies. After it
	// fires, the session (and its handles) stays until IdleTTL, and a HELLO
	// with the same session_id resumes it. Default 60 s.
	DeadPeer time.Duration
	// IdleTTL drops a session, closing the handles it owns, after this long
	// without a packet from its client. Default 1 h.
	IdleTTL time.Duration
	// QueuedReplies bounds replies handed to the transport per session: one
	// streaming, the rest queued behind it so the next starts at once.
	// Default 8. A slot is held until its reply is fully ACKed (R19), so at
	// WAN RTTs this caps pipelined reads at QueuedReplies x size per RTT.
	QueuedReplies int
	// MaxBurst caps DATA packets sent back to back to one client (see
	// udprdma2.Config.MaxBurst). Default 8, negative disables the cap.
	MaxBurst int
	// MaxRate caps what one session is sent, in data bytes per second (see
	// udprdma2.Config.MaxRate). 0 or less is no cap.
	MaxRate int
	// MaxSessions caps live sessions. A HELLO for a new session beyond it
	// evicts the session idle longest. Default 32.
	MaxSessions int
	Verbose     bool
	// Metrics receives per-session metrics, nil means metrics.Nop().
	Metrics metrics.Sink
	// MetricsEvery is the per-session metrics interval, default 1 s.
	MetricsEvery time.Duration
	// StallAfter is how long outstanding requests may go without progress
	// before udpfsd.stall counts an episode. Default 1 s.
	StallAfter time.Duration
	// Keys, when not nil, makes the server answer only HELLOs signed with the
	// key of the device they name (udprdma2.SignHello). All others are
	// ignored without an answer. nil accepts every HELLO (a trusted LAN).
	Keys udprdma2.KeySet
	// AllowPublic, without Keys, answers HELLOs from public addresses too.
	// By default only private, loopback, link-local and 100.64.0.0/10
	// addresses are answered then, as in v1: a spoofed HELLO could otherwise
	// make the server send data to a third party. Unused with Keys.
	AllowPublic bool
	// MaxDevices, with a shared ("*") key in Keys: the shared key works for
	// the first MaxDevices devices that sign in with it and is refused from
	// any other afterwards. Devices with a key line of their own do not
	// count. 0 = no limit.
	MaxDevices int
	// DevicesFile keeps those devices across restarts ("" = memory only).
	DevicesFile string
	// AuthFailLimit, with Keys: after this many refused HELLOs from one IP
	// address within a minute, more of them are dropped without a log line for
	// AuthLockout. A HELLO with the right key is always answered, so a forged
	// source address cannot cut off a console. Default 10, negative disables.
	AuthFailLimit int
	// AuthLockout is how long that lasts, default 10 min.
	AuthLockout time.Duration
	// NSTATAddr, when set, binds a UDP listener forwarding the PS2's NSTAT
	// lines (from IPs with a live session) as ps2.client.<key> gauges.
	NSTATAddr string
}

// FIFO bounds per session: past either, the dispatcher stops pulling from
// the transport, whose Incoming queue then fills and drops new requests
// un-ACKed (the client retransmits) instead of the server buffering them.
const (
	maxQueuedRequests = 64
	maxQueuedBytes    = 8 << 20
)

// defaultWANMaxPayload is the default Config.WANMaxPayload. It is the PS2
// client's second probe size, so a WAN client settles on it one HELLO
// interval after its 1408 probe goes unanswered.
const defaultWANMaxPayload = 1280

// minClientPayload is the PS2 client's smallest probe size. A payload cap
// below it answers no probe, so no client could connect.
const minClientPayload = 1152

// Stats are server-wide counters.
type Stats struct {
	Sessions      int    // live sessions
	Resets        uint64 // HELLOs that reset a session to a new epoch
	Rebinds       uint64 // HELLOs that moved a session to a new address
	Resumes       uint64 // HELLOs for an existing session (resumed=0 if it ran no request yet)
	DeadPeers     uint64 // replies abandoned to the dead-peer deadline
	WriteDups     uint64 // re-issued mutating requests answered without re-executing
	WritesApplied uint64 // writes applied to the file system
	// ReissuesDropped counts re-issues not queued because the server still
	// held the original request (its reply goes out once).
	ReissuesDropped uint64
	// MutatingOverlap counts mutating requests that arrived while another
	// from the same session was queued or executing. The client broke R13,
	// but they still run, in arrival order.
	MutatingOverlap uint64
	Evicted         uint64 // sessions evicted by MaxSessions
	AuthRejected    uint64 // HELLOs refused by the key, device and session checks
	TokenRejected   uint64 // client DATA or ACK with a missing or wrong token
	AuthLockouts    uint64 // addresses locked out after AuthFailLimit refusals
	AuthLockedDrops uint64 // refused HELLOs from a locked-out address
}

type counters struct {
	resets, rebinds, resumes, deadPeers, writeDups, writesApplied atomic.Uint64
	reissuesDropped, mutatingOverlap, evicted                     atomic.Uint64
	authRejected, authLockouts, authLockedDrops                   atomic.Uint64
	tokenRejected                                                 atomic.Uint64
	authLogged                                                    atomic.Int64 // UnixNano of the last rejection logged
	capDropped                                                    atomic.Uint64
	capLogged                                                     atomic.Int64 // UnixNano of the last cap drop logged
}

// Server is a v2 UDPFS server.
type Server struct {
	cfg        Config
	disc, data *net.UDPConn

	mu     sync.Mutex
	peers  map[uint32]*peer // by session_id
	byAddr map[string]*peer // by current client address

	devices   *deviceList // nil without MaxDevices
	authMu    sync.Mutex
	authFails map[string]*authFail // by client IP address

	handles handleTable
	nstat   *metrics.NSTATListener
	stats   counters
	done    chan struct{}
	wg      sync.WaitGroup
	once    sync.Once
}

// New binds the sockets and starts serving.
func New(cfg Config) (*Server, error) {
	if cfg.FS == nil {
		return nil, errors.New("udpfsd2: Config.FS is required")
	}
	if cfg.DiscoveryAddr == "" {
		cfg.DiscoveryAddr = ":62976"
	}
	if cfg.DataAddr == "" {
		cfg.DataAddr = ":62977"
	}
	if cfg.MaxPayload <= 0 {
		cfg.MaxPayload = 1408
	}
	if cfg.WANMaxPayload > 0 && cfg.WANMaxPayload < minClientPayload {
		return nil, fmt.Errorf("udpfsd2: WANMaxPayload %d is below %d, the smallest payload the PS2 probes, so no client at a public address could connect",
			cfg.WANMaxPayload, minClientPayload)
	}
	if cfg.WANMaxPayload == 0 {
		cfg.WANMaxPayload = defaultWANMaxPayload
	}
	if cfg.WANMaxPayload < 0 || cfg.WANMaxPayload > cfg.MaxPayload {
		cfg.WANMaxPayload = cfg.MaxPayload
	}
	if cfg.DeadPeer <= 0 {
		cfg.DeadPeer = 60 * time.Second
	}
	if cfg.IdleTTL <= 0 {
		cfg.IdleTTL = time.Hour
	}
	if cfg.MaxBurst == 0 {
		cfg.MaxBurst = 8
	} else if cfg.MaxBurst < 0 {
		cfg.MaxBurst = 0
	}
	if cfg.QueuedReplies <= 0 {
		cfg.QueuedReplies = 8
	}
	if cfg.MaxSessions <= 0 {
		cfg.MaxSessions = 32
	}
	if cfg.AuthFailLimit == 0 {
		cfg.AuthFailLimit = 10
	}
	if cfg.AuthLockout <= 0 {
		cfg.AuthLockout = 10 * time.Minute
	}
	if cfg.Metrics == nil {
		cfg.Metrics = metrics.Nop()
	}
	if cfg.MetricsEvery <= 0 {
		cfg.MetricsEvery = time.Second
	}
	if cfg.StallAfter <= 0 {
		cfg.StallAfter = time.Second
	}
	if cfg.preloadEvery <= 0 {
		cfg.preloadEvery = defaultPreloadEvery
	}
	if cfg.preloadIdle <= 0 {
		cfg.preloadIdle = defaultPreloadIdle
	}
	s := &Server{
		cfg:       cfg,
		peers:     map[uint32]*peer{},
		byAddr:    map[string]*peer{},
		authFails: map[string]*authFail{},
		handles:   handleTable{m: map[int32]*handleEntry{}},
		done:      make(chan struct{}),
	}
	var err error
	if cfg.MaxDevices > 0 && cfg.Keys != nil {
		if s.devices, err = loadDeviceList(cfg.DevicesFile, cfg.MaxDevices); err != nil {
			return nil, fmt.Errorf("udpfsd2: device list: %w", err)
		}
		if n := len(s.devices.ids); n > 0 {
			logger().Info("shared key devices", "known", n, "max", cfg.MaxDevices)
		}
	}
	if s.disc, err = listen(cfg.DiscoveryAddr); err != nil {
		return nil, err
	}
	if s.data, err = listen(cfg.DataAddr); err != nil {
		s.disc.Close()
		return nil, err
	}
	if cfg.NSTATAddr != "" {
		if s.nstat, err = metrics.ListenNSTAT(cfg.NSTATAddr, s.sessionForIP, cfg.Metrics); err != nil {
			s.disc.Close()
			s.data.Close()
			return nil, err
		}
	}
	s.wg.Add(4)
	go s.readLoop(s.disc)
	go s.readLoop(s.data)
	go s.janitor()
	go s.gaugeLoop()
	logger().Info("v2 server listening", "discovery", s.disc.LocalAddr().String(), "data", s.data.LocalAddr().String(),
		"dead_peer", cfg.DeadPeer.String(), "idle_ttl", cfg.IdleTTL.String())
	return s, nil
}

func listen(addr string) (*net.UDPConn, error) {
	a, err := net.ResolveUDPAddr("udp4", addr)
	if err != nil {
		return nil, err
	}
	c, err := net.ListenUDP("udp4", a)
	if err != nil {
		return nil, err
	}
	c.SetReadBuffer(4 << 20)
	c.SetWriteBuffer(4 << 20)
	return c, nil
}

func (s *Server) DiscoveryAddr() *net.UDPAddr { return s.disc.LocalAddr().(*net.UDPAddr) }
func (s *Server) DataAddr() *net.UDPAddr      { return s.data.LocalAddr().(*net.UDPAddr) }

// Stats returns a snapshot of the server counters.
func (s *Server) Stats() Stats {
	s.mu.Lock()
	n := len(s.peers)
	s.mu.Unlock()
	return Stats{
		Sessions:        n,
		Resets:          s.stats.resets.Load(),
		Rebinds:         s.stats.rebinds.Load(),
		AuthRejected:    s.stats.authRejected.Load(),
		TokenRejected:   s.stats.tokenRejected.Load(),
		AuthLockouts:    s.stats.authLockouts.Load(),
		AuthLockedDrops: s.stats.authLockedDrops.Load(),
		Resumes:         s.stats.resumes.Load(),
		DeadPeers:       s.stats.deadPeers.Load(),
		WriteDups:       s.stats.writeDups.Load(),
		WritesApplied:   s.stats.writesApplied.Load(),

		ReissuesDropped: s.stats.reissuesDropped.Load(),
		MutatingOverlap: s.stats.mutatingOverlap.Load(),
		Evicted:         s.stats.evicted.Load(),
	}
}

// Close stops the server and closes every session and handle.
func (s *Server) Close() {
	s.once.Do(func() {
		close(s.done)
		s.disc.Close()
		s.data.Close()
		if s.nstat != nil {
			s.nstat.Close()
		}
		s.wg.Wait()
		s.mu.Lock()
		peers := make([]*peer, 0, len(s.peers))
		for _, p := range s.peers {
			peers = append(peers, p)
		}
		s.peers, s.byAddr = map[uint32]*peer{}, map[string]*peer{}
		s.mu.Unlock()
		for _, p := range peers {
			p.close()
			s.releasePeer(p)
		}
		if s.cfg.Plays != nil {
			if err := s.cfg.Plays.Close(); err != nil {
				logger().Warn("could not close play log", "err", err)
			}
		}
	})
}

func (s *Server) readLoop(c *net.UDPConn) {
	defer s.wg.Done()
	buf := make([]byte, 65536)
	for {
		n, addr, err := c.ReadFromUDP(buf)
		if err != nil {
			select {
			case <-s.done:
				return
			default:
			}
			var ne net.Error
			if errors.As(err, &ne) && ne.Timeout() {
				continue
			}
			if errors.Is(err, net.ErrClosed) {
				return
			}
			continue
		}
		s.onPacket(buf[:n], addr)
	}
}

func (s *Server) onPacket(b []byte, addr *net.UDPAddr) {
	if len(b) < 2 {
		return
	}
	switch b[0] & 0xF {
	case udprdma2.TypeHello:
		typ, _, v, err := udprdma2.Parse(b)
		if err != nil || typ != udprdma2.TypeHello {
			return
		}
		s.onHello(v.(udprdma2.Hello), b, addr)
	case udprdma2.TypeData, udprdma2.TypeAck:
		s.mu.Lock()
		p := s.byAddr[addr.String()]
		s.mu.Unlock()
		if p == nil {
			return
		}
		if s.cfg.Keys != nil {
			// A HELLO must not reset the epoch between verification and delivery.
			p.mu.Lock()
			defer p.mu.Unlock()
			if p.token != nil {
				var ok bool
				if b, ok = p.token.Strip(b); !ok {
					s.stats.tokenRejected.Add(1)
					return
				}
			}
		}
		if p.sess.OnPacket(b) { // copies what it keeps, never blocks
			p.lastRx.Store(time.Now().UnixNano())
		}
	}
}

// onHello creates, resumes or rebinds a session (see the wire spec,
// "Transport rules" and "UDPFS over v2").
func (s *Server) onHello(h udprdma2.Hello, pkt []byte, addr *net.UDPAddr) {
	if h.ServiceID != udprdma2.ServiceID || h.Version != udprdma2.Version {
		return
	}
	pktLen := len(pkt)
	dev, signed := udprdma2.HelloDevice(pkt)
	if s.cfg.Keys == nil && !s.cfg.AllowPublic && !isLocalAddr(addr) {
		s.rejectHello(addr, "public address and no keys configured")
		return
	}
	if s.cfg.Keys != nil {
		// No answer of any kind: a stranger learns nothing, not even that
		// a server is here.
		why := ""
		if !signed {
			why = "not signed"
		} else if key := s.cfg.Keys.Lookup(dev); key == nil || dev == udprdma2.AnyDevice {
			why = "unknown device " + dev.String()
		} else if !udprdma2.VerifyHello(pkt, key) {
			why = "wrong key for device " + dev.String()
		} else if _, own := s.cfg.Keys[dev]; !own && s.devices != nil && !s.devices.admit(dev, addr) {
			why = fmt.Sprintf("new device %s, and the shared key's %d device(s) are taken", dev, s.cfg.MaxDevices)
		}
		if why != "" {
			// A HELLO with the right key gets through a lockout: the
			// refused ones may have had a forged source address.
			if s.authLocked(addr) {
				s.stats.authLockedDrops.Add(1)
				return
			}
			s.rejectHello(addr, why)
			s.authFailed(addr)
			return
		}
	}
	// MTU probe: answer only if the payload fits our cap for this address
	// and the padding really arrived (pktLen, not pad_len, is what crossed
	// the path). The cap check matters even when the padding arrives: a
	// tunnel fragments and reassembles an oversized probe, so it gets
	// through, but every DATA packet at that size would be fragmented too.
	p := int(h.MaxPayload)
	if p < 64 || pktLen < udprdma2.DataHdrLen+p {
		return
	}
	if limit := s.payloadCap(addr); p > limit {
		s.logCapDrop(addr, p, limit)
		return
	}
	a := *addr
	tokens := s.cfg.Keys != nil && h.Flags&udprdma2.HelloFlagToken != 0
	var flags uint16
	if tokens {
		flags = udprdma2.HelloAckFlagToken
	}
	var evict, displaced *peer
	s.mu.Lock()
	pr, existed := s.peers[h.SessionID]
	resumed := false // a new session is fresh (R22)
	if existed && s.cfg.Keys != nil && pr.dev != dev {
		// A session stays with the device that opened it: another
		// device's key does not let it take the session over.
		s.mu.Unlock()
		s.rejectHello(addr, fmt.Sprintf("session %08x belongs to device %s, not %s", h.SessionID, pr.dev, dev))
		return
	}
	if existed && s.cfg.Keys != nil && pr.addr.Load().String() != a.String() && pr.sameEpoch(h.Epoch) {
		// A session only moves to a new address for a HELLO of a newer
		// epoch, which a client's resume always is. One of the current
		// epoch from elsewhere is a copy of a HELLO already seen (anyone
		// who recorded it could send it), not our client.
		s.mu.Unlock()
		s.rejectHello(addr, fmt.Sprintf("session %08x: HELLO of the current epoch from a new address", h.SessionID))
		return
	}
	if !existed {
		if len(s.peers) >= s.cfg.MaxSessions {
			evict = s.oldestLocked()
			s.dropLocked(evict)
		}
		pr = s.newPeer(h.SessionID, &a, h.Epoch, p, dev, signed)
		pr.setToken(tokens)
		s.peers[h.SessionID] = pr
		displaced = s.takeAddrLocked(pr, &a)
		pr.lastRx.Store(time.Now().UnixNano())
		s.mu.Unlock()
		// Always logged (one line per connection): who connected and when.
		attrs := []any{"session", sessionID(h.SessionID), "addr", a.String(), "payload", p, "epoch", h.Epoch}
		if s.cfg.Keys != nil {
			attrs = append(attrs, "device", dev.String())
		}
		logger().Info("new session", attrs...)
	} else {
		// Epochs only move forward (serial arithmetic, half window 128):
		// a delayed HELLO from an older epoch is ignored, not answered.
		var ok bool
		if ok, resumed = pr.hello(h.Epoch, p, tokens); !ok {
			s.mu.Unlock()
			return
		}
		old := pr.addr.Load()
		if old.String() != a.String() {
			if s.byAddr[old.String()] == pr {
				delete(s.byAddr, old.String())
			}
			pr.addr.Store(&a)
			pr.setTags(&a)
			pr.rebinds.Add(1)
			s.stats.rebinds.Add(1)
			logger().Info("session moved to a new address", "session", sessionID(h.SessionID), "from", old.String(), "to", a.String())
		}
		displaced = s.takeAddrLocked(pr, &a)
		pr.lastRx.Store(time.Now().UnixNano())
		s.mu.Unlock()
		s.stats.resumes.Add(1)
	}
	if displaced != nil {
		// The address now belongs to another session: stop the old one
		// from sending there (M4). It keeps its handles (R27) and resumes
		// with its next HELLO.
		logger().Info("session displaced by a newer one from its address", "session", sessionID(displaced.id), "addr", a.String(), "by", sessionID(h.SessionID))
		displaced.quiesce()
	}
	if evict != nil {
		s.stats.evicted.Add(1)
		logger().Warn("too many sessions, evicting an idle one", "session", sessionID(evict.id), "max_sessions", s.cfg.MaxSessions)
		evict.quiet.Store(true) // its address may be the new session's now
	}
	// HELLO_ACK is padded to 14 + P like the probe, so its arrival proves
	// the downlink carries P-byte payloads too.
	ack := udprdma2.MarshalHello(udprdma2.Hello{
		Ack:          true,
		ServiceID:    udprdma2.ServiceID,
		Version:      udprdma2.Version,
		SessionID:    h.SessionID,
		MaxPayload:   uint16(p),
		Flags:        flags | boolFlag(resumed),
		ServerWindow: udprdma2.MaxWindow,
		Epoch:        h.Epoch,
		PadLen:       uint32(p - 8),
	})
	s.data.WriteToUDP(ack, &a)
	if evict != nil {
		// close waits for the request the session is running, and this is
		// the read loop of every console.
		s.wg.Add(1)
		go func() {
			defer s.wg.Done()
			evict.close()
			s.releasePeer(evict)
		}()
	}
}

// payloadCap is the largest payload we answer a HELLO from addr with.
// Private, loopback and link-local addresses are on the LAN and get
// MaxPayload. Any other address gets WANMaxPayload.
func (s *Server) payloadCap(addr *net.UDPAddr) int {
	if isLANAddr(addr.IP) {
		return s.cfg.MaxPayload
	}
	return s.cfg.WANMaxPayload
}

// isLANAddr reports whether ip is private (RFC 1918 or IPv6 ULA),
// loopback or link-local. CGNAT space (100.64.0.0/10) is not LAN. That is
// on purpose, since overlays like Tailscale use it with small MTUs.
func isLANAddr(ip net.IP) bool {
	return ip.IsPrivate() || ip.IsLoopback() || ip.IsLinkLocalUnicast()
}

// cgnat is 100.64.0.0/10 (RFC 6598), used by carrier NAT and Tailscale.
var cgnat = netip.MustParsePrefix("100.64.0.0/10")

// isLocalAddr reports whether a server without keys may answer addr. It is
// v1's rule, wider than isLANAddr, which only picks the payload cap.
func isLocalAddr(addr *net.UDPAddr) bool {
	ip := addr.AddrPort().Addr().Unmap()
	return ip.IsPrivate() || ip.IsLoopback() || ip.IsLinkLocalUnicast() || cgnat.Contains(ip)
}

// rejectHello counts an ignored HELLO and logs it, at most one line per 10 s
// (the port may face the internet).
func (s *Server) rejectHello(addr *net.UDPAddr, why string) {
	n := s.stats.authRejected.Add(1)
	now := time.Now().UnixNano()
	last := s.stats.authLogged.Load()
	if now-last < int64(10*time.Second) || !s.stats.authLogged.CompareAndSwap(last, now) {
		return
	}
	logger().Warn("ignored HELLO", "addr", addr.String(), "why", why, "ignored_total", n)
}

// logCapDrop logs a HELLO probe above the payload cap for its address, at
// most once a minute. A WAN client's 1408 probe lands here on every connect,
// so a console that never connects at all shows up here too.
func (s *Server) logCapDrop(addr *net.UDPAddr, payload, limit int) {
	n := s.stats.capDropped.Add(1)
	now := time.Now().UnixNano()
	last := s.stats.capLogged.Load()
	if now-last < int64(time.Minute) || !s.stats.capLogged.CompareAndSwap(last, now) {
		return
	}
	logger().Info("ignored HELLO probe above the payload cap", "addr", addr.String(), "payload", payload,
		"cap", limit, "ignored_total", n)
}

// authFail counts refused HELLOs from one IP address.
type authFail struct {
	n      int
	since  time.Time // start of the window n counts
	locked time.Time // refused HELLOs are only counted until then (zero: not locked)
}

const (
	authFailWindow = time.Minute
	authFailMax    = 4096 // addresses tracked, new ones past it are not
)

// authLocked reports whether addr is locked out.
func (s *Server) authLocked(addr *net.UDPAddr) bool {
	s.authMu.Lock()
	defer s.authMu.Unlock()
	f := s.authFails[addr.IP.String()]
	return f != nil && time.Now().Before(f.locked)
}

// authFailed counts a refused HELLO from addr and locks the address out
// when it reaches the limit.
func (s *Server) authFailed(addr *net.UDPAddr) {
	if s.cfg.AuthFailLimit < 0 {
		return
	}
	ip, now := addr.IP.String(), time.Now()
	s.authMu.Lock()
	defer s.authMu.Unlock()
	f := s.authFails[ip]
	if f == nil {
		if len(s.authFails) >= authFailMax {
			for k, v := range s.authFails { // forget the ones that ran out
				if now.Sub(v.since) > authFailWindow && now.After(v.locked) {
					delete(s.authFails, k)
				}
			}
			if len(s.authFails) >= authFailMax {
				return
			}
		}
		f = &authFail{since: now}
		s.authFails[ip] = f
	}
	if now.Sub(f.since) > authFailWindow {
		f.n, f.since = 0, now
	}
	f.n++
	if f.n >= s.cfg.AuthFailLimit && !now.Before(f.locked) {
		f.locked = now.Add(s.cfg.AuthLockout)
		f.n = 0
		s.stats.authLockouts.Add(1)
		logger().Warn("address locked out after refused HELLOs", "ip", ip, "refused", s.cfg.AuthFailLimit, "window", authFailWindow.String(), "lockout", s.cfg.AuthLockout.String())
	}
}

// takeAddrLocked maps a to pr and returns the session that held a before
// (nil if none or pr itself). s.mu held.
func (s *Server) takeAddrLocked(pr *peer, a *net.UDPAddr) *peer {
	k := a.String()
	old := s.byAddr[k]
	s.byAddr[k] = pr
	if old == pr {
		return nil
	}
	return old
}

// oldestLocked returns the session idle longest. s.mu held.
func (s *Server) oldestLocked() *peer {
	var o *peer
	for _, p := range s.peers {
		if o == nil || p.lastRx.Load() < o.lastRx.Load() {
			o = p
		}
	}
	return o
}

// dropLocked removes p from the maps. s.mu held, the caller closes it.
func (s *Server) dropLocked(p *peer) {
	if s.peers[p.id] == p {
		delete(s.peers, p.id)
	}
	if a := p.addr.Load(); s.byAddr[a.String()] == p {
		delete(s.byAddr, a.String())
	}
}

func boolFlag(b bool) uint16 {
	if b {
		return 1
	}
	return 0
}

// janitor drops sessions idle for longer than IdleTTL.
func (s *Server) janitor() {
	defer s.wg.Done()
	every := s.cfg.IdleTTL / 4
	every = max(min(every, 30*time.Second), 10*time.Millisecond)
	t := time.NewTicker(every)
	defer t.Stop()
	for {
		select {
		case <-s.done:
			return
		case <-t.C:
		}
		now := time.Now()
		if s.cfg.Plays != nil {
			s.cfg.Plays.Expire(now)
		}
		cutoff := now.Add(-s.cfg.IdleTTL).UnixNano()
		var idle []*peer
		s.mu.Lock()
		for _, p := range s.peers {
			if p.lastRx.Load() < cutoff {
				idle = append(idle, p)
			}
		}
		for _, p := range idle {
			s.dropLocked(p)
		}
		s.mu.Unlock()
		for _, p := range idle {
			logger().Info("closing an idle session and its handles", "session", sessionID(p.id), "idle", s.cfg.IdleTTL.String())
			p.close()
			s.releasePeer(p)
		}
	}
}
