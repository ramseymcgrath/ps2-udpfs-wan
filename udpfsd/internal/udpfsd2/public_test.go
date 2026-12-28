package udpfsd2

import (
	"net"
	"testing"

	"github.com/pcm720/udpfsd/udprdma2"
)

func TestIsLocalAddr(t *testing.T) {
	for ip, want := range map[string]bool{
		"192.168.3.20": true, "10.0.0.1": true, "127.0.0.1": true, "169.254.1.2": true,
		"100.64.0.1": true, "fd00::5": true, "::ffff:192.168.1.5": true,
		"203.0.113.7": false, "8.8.8.8": false, "100.128.0.1": false, "2001:db8::1": false,
	} {
		if got := isLocalAddr(&net.UDPAddr{IP: net.ParseIP(ip), Port: 1}); got != want {
			t.Errorf("isLocalAddr(%s) = %v, want %v", ip, got, want)
		}
	}
}

// Without keys a HELLO from a public address opens no session unless
// AllowPublic is set. With keys a signed HELLO is answered from anywhere.
func TestKeylessPublicRefused(t *testing.T) {
	pub := net.IPv4(203, 0, 113, 7)
	lan := net.IPv4(192, 168, 3, 20)
	dev := udprdma2.DeviceID{1, 2, 3, 4, 5, 6}
	key := make([]byte, udprdma2.AuthKeyLen)
	for _, c := range []struct {
		name string
		cfg  Config
		ip   net.IP
		want int
	}{
		{"no keys, public", Config{}, pub, 0},
		{"no keys, private", Config{}, lan, 1},
		{"no keys, public allowed", Config{AllowPublic: true}, pub, 1},
		{"keys, public", Config{Keys: udprdma2.KeySet{dev: key}}, pub, 1},
	} {
		t.Run(c.name, func(t *testing.T) {
			e := newEnv(t, c.cfg)
			h := udprdma2.Hello{ServiceID: udprdma2.ServiceID, Version: udprdma2.Version,
				SessionID: 0x7100, MaxPayload: 1280, Epoch: 1, PadLen: 1272}
			pkt := udprdma2.MarshalHello(h)
			if c.cfg.Keys != nil {
				if err := udprdma2.SignHello(pkt, key, dev); err != nil {
					t.Fatal(err)
				}
			}
			e.srv.onHello(h, pkt, &net.UDPAddr{IP: c.ip, Port: 40000})
			if got := e.srv.Stats().Sessions; got != c.want {
				t.Fatalf("%d sessions, want %d", got, c.want)
			}
		})
	}
}
