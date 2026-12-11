package udpfsd2

import (
	"errors"
	"fmt"
	"log"
	"slices"
	"sort"
	"strings"
	"time"

	"github.com/pcm720/udpfsd/udprdma2"
)

// Read-only views of the server for the admin API (internal/webapi), plus
// the two operator actions it offers: dropping a session and forgetting a
// device that signed in with the shared key.

// SessionState summarizes a session for an operator.
type SessionState string

const (
	// SessionActive: a packet arrived from the client within activeWindow.
	SessionActive SessionState = "active"
	// SessionIdle: no packet for activeWindow; the session waits for the
	// client until IdleTTL.
	SessionIdle SessionState = "idle"
	// SessionUnreachable: a reply hit the dead-peer deadline since the last
	// reset; the session is kept for the client to resume.
	SessionUnreachable SessionState = "unreachable"
	// SessionDisplaced: another session took this one's client address; it
	// sends nothing until its client says HELLO again.
	SessionDisplaced SessionState = "displaced"
)

// activeWindow is how recent the last packet must be for SessionActive. A
// PS2 in a game reads continuously; one in a menu goes quiet.
const activeWindow = 10 * time.Second

// SessionInfo is a snapshot of one client session.
type SessionInfo struct {
	ID         string       `json:"id"`
	Addr       string       `json:"addr"`
	Device     string       `json:"device,omitempty"` // MAC address, with Config.Keys
	State      SessionState `json:"state"`
	Created    time.Time    `json:"created"`
	LastRx     time.Time    `json:"last_rx"`
	Epoch      uint8        `json:"epoch"`
	MaxPayload int          `json:"max_payload"`

	SRTTMillis  float64  `json:"srtt_ms"`
	RTOMillis   float64  `json:"rto_ms"`
	Cwnd        int      `json:"cwnd"`
	TxBytes     uint64   `json:"tx_bytes"`
	DataSent    uint64   `json:"data_sent"`
	Retransmits uint64   `json:"retransmits"`
	Timeouts    uint64   `json:"timeouts"`
	AcksRecv    uint64   `json:"acks_recv"`
	DupData     uint64   `json:"dup_data"`
	StaleEpoch  uint64   `json:"stale_epoch"`
	QueueDepth  int      `json:"queue_depth"`
	Outstanding int      `json:"outstanding"`
	Completed   uint64   `json:"completed"`
	Rebinds     uint64   `json:"rebinds"`
	OpenFiles   []string `json:"open_files"` // client paths of files this session holds open
}

// Sessions returns a snapshot of every live session, most recently active
// first.
func (s *Server) Sessions() []SessionInfo {
	s.mu.Lock()
	peers := make([]*peer, 0, len(s.peers))
	devs := make(map[*peer]udprdma2.DeviceID, len(s.peers))
	for _, p := range s.peers {
		peers = append(peers, p)
		devs[p] = p.dev
	}
	s.mu.Unlock()

	files := s.openFiles()
	now := time.Now()
	out := make([]SessionInfo, 0, len(peers))
	for _, p := range peers {
		st := p.sess.Stats()
		p.mu.Lock()
		depth, outstanding, dead, epoch := len(p.fifo), len(p.pending), p.dead, p.epoch
		p.mu.Unlock()
		lastRx := time.Unix(0, p.lastRx.Load())
		state := SessionIdle
		switch {
		case p.quiet.Load():
			state = SessionDisplaced
		case dead:
			state = SessionUnreachable
		case now.Sub(lastRx) <= activeWindow:
			state = SessionActive
		}
		info := SessionInfo{
			ID:          fmt.Sprintf("%08x", p.id),
			Addr:        p.addr.Load().String(),
			State:       state,
			Created:     p.created,
			LastRx:      lastRx,
			Epoch:       epoch,
			MaxPayload:  int(p.payload.Load()),
			SRTTMillis:  float64(st.SRTT.Microseconds()) / 1000,
			RTOMillis:   float64(st.RTO.Microseconds()) / 1000,
			Cwnd:        p.cc.Window(),
			TxBytes:     p.txBytes.Load(),
			DataSent:    st.DataSent,
			Retransmits: st.Retransmits,
			Timeouts:    st.Timeouts,
			AcksRecv:    st.AcksRecv,
			DupData:     st.DupData,
			StaleEpoch:  st.StaleEpoch,
			QueueDepth:  depth,
			Outstanding: outstanding,
			Completed:   p.completed.Load(),
			Rebinds:     p.rebinds.Load(),
			OpenFiles:   files[p],
		}
		if info.OpenFiles == nil {
			info.OpenFiles = []string{}
		}
		if s.cfg.Keys != nil {
			info.Device = devs[p].String()
		}
		out = append(out, info)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].LastRx.After(out[j].LastRx) })
	return out
}

// openFiles maps each session to the sorted client paths of the files it
// owns (directories left out).
func (s *Server) openFiles() map[*peer][]string {
	t := &s.handles
	t.mu.Lock()
	defer t.mu.Unlock()
	m := map[*peer][]string{}
	for _, e := range t.m {
		if e.isDir {
			continue
		}
		for p := range e.owners {
			if !slices.Contains(m[p], e.path) {
				m[p] = append(m[p], e.path)
			}
		}
	}
	for _, v := range m {
		sort.Strings(v)
	}
	return m
}

// ErrNoSession is returned by DropSession for an unknown session id.
var ErrNoSession = errors.New("no such session")

// DropSession closes the session with the given id (8 hex digits) and the
// handles nobody else holds, as the idle janitor does. A console that is
// still running opens a new session with its next HELLO.
func (s *Server) DropSession(id string) error {
	var n uint32
	if _, err := fmt.Sscanf(strings.TrimSpace(id), "%x", &n); err != nil || len(strings.TrimSpace(id)) != 8 {
		return ErrNoSession
	}
	s.mu.Lock()
	p := s.peers[n]
	if p == nil {
		s.mu.Unlock()
		return ErrNoSession
	}
	s.dropLocked(p)
	s.mu.Unlock()
	log.Printf("udpfsd2: session %08x closed by an operator", p.id)
	p.close()
	s.releasePeer(p)
	return nil
}

// DeviceKind says how a device is allowed in.
type DeviceKind string

const (
	DeviceOwnKey DeviceKind = "own_key" // a line of its own in the keys file
	DeviceShared DeviceKind = "shared"  // admitted with the shared (*) key under MaxDevices
)

// DeviceInfo is one device the server knows. Keys are never included.
type DeviceInfo struct {
	MAC      string     `json:"mac"`
	Kind     DeviceKind `json:"kind"`
	Note     string     `json:"note,omitempty"`
	Sessions []string   `json:"sessions"` // ids of its live sessions
}

// DevicesView is the device side of the server's access control.
type DevicesView struct {
	KeysRequired bool         `json:"keys_required"`
	SharedKey    bool         `json:"shared_key"`
	MaxDevices   int          `json:"max_devices"` // shared-key device cap; 0 = no cap
	Remembered   bool         `json:"remembered"`  // shared-key devices survive restarts (DevicesFile set)
	Devices      []DeviceInfo `json:"devices"`
}

// Devices lists the devices with a key of their own and, with MaxDevices,
// those admitted with the shared key, each with its live sessions.
func (s *Server) Devices() DevicesView {
	v := DevicesView{Devices: []DeviceInfo{}}
	if s.cfg.Keys == nil {
		return v
	}
	v.KeysRequired = true
	_, v.SharedKey = s.cfg.Keys[udprdma2.AnyDevice]
	if s.devices != nil {
		v.MaxDevices = s.devices.max
		v.Remembered = s.devices.path != ""
	}

	live := map[string][]string{}
	s.mu.Lock()
	for _, p := range s.peers {
		mac := p.dev.String()
		live[mac] = append(live[mac], fmt.Sprintf("%08x", p.id))
	}
	s.mu.Unlock()

	own := make([]DeviceInfo, 0, len(s.cfg.Keys))
	for id := range s.cfg.Keys {
		if id == udprdma2.AnyDevice {
			continue
		}
		own = append(own, DeviceInfo{MAC: id.String(), Kind: DeviceOwnKey})
	}
	sort.Slice(own, func(i, j int) bool { return own[i].MAC < own[j].MAC })
	v.Devices = append(v.Devices, own...)
	if s.devices != nil {
		v.Devices = append(v.Devices, s.devices.list()...)
	}
	seen := map[string]bool{}
	for i := range v.Devices {
		d := &v.Devices[i]
		seen[d.MAC] = true
		d.Sessions = live[d.MAC]
		if d.Sessions == nil {
			d.Sessions = []string{}
		}
		sort.Strings(d.Sessions)
	}
	// With a shared key and no MaxDevices, devices are not tracked: list
	// the ones connected now so the operator still sees who is in.
	for mac, ids := range live {
		if !seen[mac] {
			sort.Strings(ids)
			v.Devices = append(v.Devices, DeviceInfo{MAC: mac, Kind: DeviceShared, Note: "connected now, not remembered", Sessions: ids})
		}
	}
	return v
}

// ErrNoDevice is returned by ForgetDevice for a MAC address that is not in
// the shared-key device list.
var ErrNoDevice = errors.New("device is not in the shared-key device list")

// ForgetDevice removes a device from the shared-key device list (and its
// file), freeing its place under MaxDevices. Its live sessions are not
// closed; while the list has room, the device is admitted again at its
// next HELLO.
func (s *Server) ForgetDevice(mac string) error {
	if s.devices == nil {
		return ErrNoDevice
	}
	id, err := udprdma2.DeviceIDFromMAC(mac)
	if err != nil {
		return err
	}
	ok, err := s.devices.forget(id)
	if !ok {
		return ErrNoDevice
	}
	return err
}

// Info describes the running server's effective configuration.
type Info struct {
	DiscoveryAddr string
	DataAddr      string
	NSTATAddr     string
	MaxPayload    int
	MaxSessions   int
	QueuedReplies int
	MaxBurst      int // 0 = no cap
	DeadPeer      time.Duration
	IdleTTL       time.Duration
	KeysRequired  bool
	AuthFailLimit int // negative = never lock out
	AuthLockout   time.Duration
}

// Info returns the server's configuration after defaults were applied.
func (s *Server) Info() Info {
	i := Info{
		DiscoveryAddr: s.disc.LocalAddr().String(),
		DataAddr:      s.data.LocalAddr().String(),
		MaxPayload:    s.cfg.MaxPayload,
		MaxSessions:   s.cfg.MaxSessions,
		QueuedReplies: s.cfg.QueuedReplies,
		MaxBurst:      s.cfg.MaxBurst,
		DeadPeer:      s.cfg.DeadPeer,
		IdleTTL:       s.cfg.IdleTTL,
		KeysRequired:  s.cfg.Keys != nil,
		AuthFailLimit: s.cfg.AuthFailLimit,
		AuthLockout:   s.cfg.AuthLockout,
	}
	if s.nstat != nil {
		i.NSTATAddr = s.nstat.Addr().String()
	}
	return i
}
