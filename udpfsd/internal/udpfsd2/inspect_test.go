package udpfsd2

import (
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/udpfs2client"
	"github.com/pcm720/udpfsd/udprdma2"
)

func TestSessionsSnapshot(t *testing.T) {
	e := newEnv(t, Config{})
	e.file(t, "game.iso", randBytes(31, 64<<10))
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x6001, udpfs2client.Options{})
	h, err := c.Open("game.iso", oRDONLY)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := c.Read(h, 0, 32<<10); err != nil {
		t.Fatal(err)
	}
	ss := e.srv.Sessions()
	if len(ss) != 1 {
		t.Fatalf("got %d sessions, want 1", len(ss))
	}
	s := ss[0]
	if s.ID != "00006001" {
		t.Errorf("id %q", s.ID)
	}
	if s.State != SessionActive {
		t.Errorf("state %q, want active", s.State)
	}
	if !slices.Equal(s.OpenFiles, []string{"game.iso"}) {
		t.Errorf("open files %v", s.OpenFiles)
	}
	if s.MaxPayload <= 0 || s.TxBytes < 32<<10 || s.Completed < 2 || s.DataSent == 0 {
		t.Errorf("counters not filled: %+v", s)
	}
	if s.Device != "" {
		t.Errorf("device %q without keys", s.Device)
	}
	if s.Created.IsZero() || s.Created.After(s.LastRx) {
		t.Errorf("created %v, last rx %v", s.Created, s.LastRx)
	}
	if err := c.CloseFile(h); err != nil {
		t.Fatal(err)
	}
	if got := e.srv.Sessions()[0].OpenFiles; len(got) != 0 {
		t.Errorf("open files after close: %v", got)
	}
}

func TestDropSession(t *testing.T) {
	e := newEnv(t, Config{})
	e.file(t, "game.iso", randBytes(32, 4096))
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x6002, udpfs2client.Options{})
	h, err := c.Open("game.iso", oRDONLY)
	if err != nil {
		t.Fatal(err)
	}
	if err := e.srv.DropSession("deadbeef"); !errors.Is(err, ErrNoSession) {
		t.Fatalf("unknown session: %v", err)
	}
	if err := e.srv.DropSession("6002"); !errors.Is(err, ErrNoSession) {
		t.Fatalf("short id: %v", err)
	}
	if err := e.srv.DropSession("00006002"); err != nil {
		t.Fatal(err)
	}
	if n := e.srv.Stats().Sessions; n != 0 {
		t.Fatalf("%d sessions after drop", n)
	}
	if e.fs.IsOpen(int32(h)) {
		t.Fatal("handle still open after its only session was dropped")
	}
}

func TestDevicesViewAndForget(t *testing.T) {
	file := filepath.Join(t.TempDir(), "devices")
	keys := udprdma2.KeySet{udprdma2.AnyDevice: keyA, devB: keyB}
	devC := udprdma2.DeviceID{0x00, 0x15, 0xc1, 0, 0, 0xC}
	e := newEnv(t, Config{Keys: keys, MaxDevices: 1, DevicesFile: file})

	a, err := tryDial(e, 0x900, udpfs2client.Options{Key: keyA, Device: devA})
	if err != nil {
		t.Fatalf("shared-key device: %v", err)
	}
	defer a.Close()

	v := e.srv.Devices()
	if !v.KeysRequired || !v.SharedKey || v.MaxDevices != 1 || !v.Remembered {
		t.Fatalf("view flags: %+v", v)
	}
	byMAC := map[string]DeviceInfo{}
	for _, d := range v.Devices {
		byMAC[d.MAC] = d
	}
	if d := byMAC[devB.String()]; d.Kind != DeviceOwnKey || len(d.Sessions) != 0 {
		t.Errorf("own-key device: %+v", d)
	}
	if d := byMAC[devA.String()]; d.Kind != DeviceShared || !slices.Equal(d.Sessions, []string{"00000900"}) {
		t.Errorf("shared device: %+v", d)
	}
	if s := e.srv.Sessions(); len(s) != 1 || s[0].Device != devA.String() {
		t.Errorf("session device: %+v", s)
	}

	if err := e.srv.ForgetDevice(devC.String()); !errors.Is(err, ErrNoDevice) {
		t.Fatalf("forget unknown: %v", err)
	}
	if err := e.srv.ForgetDevice(devB.String()); !errors.Is(err, ErrNoDevice) {
		t.Fatalf("forget own-key device: %v", err)
	}
	if err := e.srv.ForgetDevice(devA.String()); err != nil {
		t.Fatal(err)
	}
	if b, _ := os.ReadFile(file); strings.Contains(string(b), devA.String()) {
		t.Fatalf("devices file still lists the forgotten device:\n%s", b)
	}
	// The freed place goes to the next device that signs in.
	c, err := tryDial(e, 0x901, udpfs2client.Options{Key: keyA, Device: devC})
	if err != nil {
		t.Fatalf("new device after forget: %v", err)
	}
	c.Close()
}

func TestInfoDefaults(t *testing.T) {
	e := newEnv(t, Config{})
	i := e.srv.Info()
	if i.DataAddr != e.srv.DataAddr().String() || i.DiscoveryAddr != e.srv.DiscoveryAddr().String() {
		t.Errorf("addresses: %+v", i)
	}
	if i.MaxPayload != 1408 || i.MaxSessions != 32 || i.DeadPeer != 60*time.Second || i.KeysRequired {
		t.Errorf("defaults: %+v", i)
	}
	if got := fmt.Sprint(e.srv.Devices().Devices); got != "[]" {
		t.Errorf("devices without keys: %s", got)
	}
}
