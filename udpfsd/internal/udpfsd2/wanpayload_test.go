package udpfsd2

import (
	"net"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/internal/fs"
	"github.com/pcm720/udpfsd/udprdma2"
)

func TestIsLANAddr(t *testing.T) {
	for _, c := range []struct {
		ip  string
		lan bool
	}{
		{"192.168.3.20", true},
		{"10.78.0.3", true},
		{"172.16.0.1", true},
		{"127.0.0.1", true},
		{"169.254.1.2", true},
		{"::1", true},
		{"fe80::1", true},
		{"fd00::5", true},
		{"::ffff:192.168.1.5", true},
		{"203.0.113.7", false},
		{"8.8.8.8", false},
		{"172.32.0.1", false},
		{"100.64.0.1", false}, // CGNAT and Tailscale: not LAN
		{"2001:db8::1", false},
		{"::ffff:203.0.113.7", false},
	} {
		if got := isLANAddr(net.ParseIP(c.ip)); got != c.lan {
			t.Errorf("isLANAddr(%s) = %v, want %v", c.ip, got, c.lan)
		}
	}
}

func TestWANMaxPayloadConfig(t *testing.T) {
	for _, c := range []struct {
		name          string
		max, wan      int
		wantLAN, want int
	}{
		{"defaults", 0, 0, 1408, 1280},
		{"set", 0, 1152, 1408, 1152},
		{"negative means no lower cap", 0, -1, 1408, 1408},
		{"never above MaxPayload", 1152, 1280, 1152, 1152},
	} {
		t.Run(c.name, func(t *testing.T) {
			e := newEnv(t, Config{MaxPayload: c.max, WANMaxPayload: c.wan})
			lan := &net.UDPAddr{IP: net.IPv4(192, 168, 3, 20), Port: 1}
			pub := &net.UDPAddr{IP: net.IPv4(203, 0, 113, 7), Port: 1}
			if got := e.srv.payloadCap(lan); got != c.wantLAN {
				t.Errorf("LAN cap %d, want %d", got, c.wantLAN)
			}
			if got := e.srv.payloadCap(pub); got != c.want {
				t.Errorf("WAN cap %d, want %d", got, c.want)
			}
		})
	}
}

// A cap below the smallest PS2 probe would lock out every WAN client, so
// New refuses it instead of starting.
func TestWANMaxPayloadBelowSmallestProbe(t *testing.T) {
	be, err := fs.NewBackend(fs.WithFSRoot(t.TempDir()))
	if err != nil {
		t.Fatal(err)
	}
	for _, wan := range []int{1, 1000, minClientPayload - 1} {
		srv, err := New(Config{FS: be, DiscoveryAddr: "127.0.0.1:0", DataAddr: "127.0.0.1:0", WANMaxPayload: wan})
		if err == nil {
			srv.Close()
			t.Errorf("WANMaxPayload %d: New succeeded, want an error", wan)
		}
	}
}

// A client at a public address probing 1408 gets no answer and no session.
// Its 1280 probe opens the session at 1280. A LAN client keeps 1408.
func TestWANHelloCapped(t *testing.T) {
	e := newEnv(t, Config{AllowPublic: true})
	probe := func(sid uint32, p int, epoch uint8, addr *net.UDPAddr) {
		h := udprdma2.Hello{ServiceID: udprdma2.ServiceID, Version: udprdma2.Version,
			SessionID: sid, MaxPayload: uint16(p), Epoch: epoch, PadLen: uint32(p - 8)}
		e.srv.onHello(h, udprdma2.MarshalHello(h), addr)
	}
	payload := func(sid uint32) int {
		e.srv.mu.Lock()
		defer e.srv.mu.Unlock()
		if pr := e.srv.peers[sid]; pr != nil {
			return pr.sess.MaxPayload()
		}
		return 0
	}

	pub := &net.UDPAddr{IP: net.IPv4(203, 0, 113, 7), Port: 40000}
	probe(0x7001, 1408, 1, pub)
	if got := payload(0x7001); got != 0 {
		t.Fatalf("1408 probe from a public address opened a session at %d", got)
	}
	probe(0x7001, 1280, 2, pub)
	if got := payload(0x7001); got != 1280 {
		t.Fatalf("public session payload %d, want 1280", got)
	}
	// A later 1408 probe in the same epoch must not raise it.
	probe(0x7001, 1408, 2, pub)
	if got := payload(0x7001); got != 1280 {
		t.Fatalf("public session payload after a 1408 probe: %d", got)
	}

	lan := &net.UDPAddr{IP: net.IPv4(192, 168, 3, 20), Port: 40000}
	probe(0x7002, 1408, 1, lan)
	if got := payload(0x7002); got != 1408 {
		t.Fatalf("LAN session payload %d, want 1408", got)
	}
}

// Over loopback, a real exchange still settles on 1408: the LAN path is
// unchanged.
func TestLoopbackHelloUncapped(t *testing.T) {
	e := newEnv(t, Config{})
	conn, err := net.ListenUDP("udp", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	conn.WriteToUDP(udprdma2.MarshalHello(udprdma2.Hello{ServiceID: udprdma2.ServiceID,
		Version: udprdma2.Version, SessionID: 0x7003, MaxPayload: 1408, Epoch: 1, PadLen: 1400}),
		e.srv.DiscoveryAddr())
	conn.SetReadDeadline(time.Now().Add(2 * time.Second))
	buf := make([]byte, 2048)
	n, _, err := conn.ReadFromUDP(buf)
	if err != nil {
		t.Fatalf("no HELLO_ACK for 1408 over loopback: %v", err)
	}
	_, _, v, err := udprdma2.Parse(buf[:n])
	if err != nil {
		t.Fatal(err)
	}
	if h := v.(udprdma2.Hello); h.MaxPayload != 1408 {
		t.Fatalf("HELLO_ACK payload %d, want 1408", h.MaxPayload)
	}
}
