package udpfsd2

import (
	"os"
	"path/filepath"
	"testing"

	"github.com/pcm720/udpfsd/udpfs"
	"github.com/pcm720/udpfsd/udpfs2client"
	"github.com/pcm720/udpfsd/udprdma2"
)

func TestProfilePath(t *testing.T) {
	for _, tt := range []struct{ profile, path, want string }{
		{"", `/vmc\a/../x`, `/vmc\a/../x`},
		{"ramsey", "/VMC/x", "VMC/ramsey/x"},
		{"ramsey", `vmc\x`, "VMC/ramsey/x"},
		{"ramsey", "VMC", "VMC/ramsey"},
		{"ramsey", "VMC/../VMC/x", "VMC/ramsey/x"},
		{"ramsey", "VMC/a/../../VMC/x", "VMC/ramsey/x"},
		{"ramsey", "VMC/a/../../x", "VMC/a/../../x"},
		{"ramsey", `/DVD\x`, `/DVD\x`},
		{"ramsey", "VMC2/x", "VMC2/x"},
	} {
		if got := profilePath(tt.profile, tt.path); got != tt.want {
			t.Errorf("profilePath(%q, %q) = %q, want %q", tt.profile, tt.path, got, tt.want)
		}
	}
}

func TestConsoleVMCCards(t *testing.T) {
	type console struct {
		dev    udprdma2.DeviceID
		key    []byte
		folder string
	}
	devC := udprdma2.DeviceID{0x00, 0x15, 0xc1, 0, 0, 0xc}
	for _, tt := range []struct {
		name     string
		cfg      Config
		consoles []console
	}{
		{
			name: "own keys",
			cfg: Config{
				Keys:     udprdma2.KeySet{devA: keyA, devB: keyB, devC: keyA, udprdma2.AnyDevice: keyA},
				Profiles: udprdma2.Profiles{devA: "alice", devB: "bob", udprdma2.AnyDevice: "guests"},
			},
			consoles: []console{{devA, keyA, "alice"}, {devB, keyB, "bob"}, {devC, keyA, ""}},
		},
		{
			name: "shared key with device limit",
			cfg: Config{
				Keys:       udprdma2.KeySet{udprdma2.AnyDevice: keyA},
				Profiles:   udprdma2.Profiles{udprdma2.AnyDevice: "guests"},
				MaxDevices: 2,
			},
			consoles: []console{{devA, keyA, "guests/00-15-c1-00-00-0a"}, {devB, keyA, "guests/00-15-c1-00-00-0b"}},
		},
		{
			name:     "without keys",
			cfg:      Config{Profiles: udprdma2.Profiles{udprdma2.AnyDevice: "guests"}},
			consoles: []console{{devA, keyA, ""}},
		},
	} {
		t.Run(tt.name, func(t *testing.T) {
			e := newEnv(t, tt.cfg)
			const card = "SLUS_212.69_0.bin"
			const initial = "seed"
			if err := os.Mkdir(filepath.Join(e.root, "VMC"), 0755); err != nil {
				t.Fatal(err)
			}
			e.file(t, "VMC/"+card, []byte(initial))

			addr := e.srv.DiscoveryAddr().String()
			clients := make([]*udpfs2client.Client, len(tt.consoles))
			handles := make([]udpfs2client.Handle, len(tt.consoles))
			for i, dev := range tt.consoles {
				clients[i] = dial(t, addr, uint32(0x2100+i), udpfs2client.Options{Key: dev.key, Device: dev.dev})
				h, err := clients[i].Open("VMC/"+card, udpfs.Flag_ReadWrite)
				if err != nil {
					t.Fatalf("open for %s: %v", dev.dev, err)
				}
				handles[i] = h
				if got, err := clients[i].Read(h, 0, len(initial)); err != nil || string(got) != initial {
					t.Fatalf("initial card for %s = %q, err %v", dev.dev, got, err)
				}
			}
			for i, c := range clients {
				if err := c.Write(handles[i], 0, []byte{byte('A' + i)}); err != nil {
					t.Fatal(err)
				}
			}
			for i, dev := range tt.consoles {
				want := string(rune('A'+i)) + initial[1:]
				got, err := clients[i].Read(handles[i], 0, len(want))
				if err != nil || string(got) != want {
					t.Fatalf("read for %s = %q, want %q, err %v", dev.dev, got, want, err)
				}
				path := filepath.Join(e.root, "VMC", dev.folder, card)
				if got, err := os.ReadFile(path); err != nil || string(got) != want {
					t.Fatalf("%s = %q, want %q, err %v", path, got, want, err)
				}
			}
		})
	}
}

func TestProfilePathRequests(t *testing.T) {
	e := newEnv(t, Config{
		Keys:     udprdma2.KeySet{devA: keyA},
		Profiles: udprdma2.Profiles{devA: "alice"},
	})
	if err := os.Mkdir(filepath.Join(e.root, "VMC"), 0755); err != nil {
		t.Fatal(err)
	}
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x2200, udpfs2client.Options{Key: keyA, Device: devA})
	request := func(msg udpfs.MsgType, path string) {
		t.Helper()
		rh, _, err := c.Raw([]byte{byte(msg), 0, 0, 0}, append([]byte(path), 0), 64)
		if err != nil || len(rh) < 8 || le.Uint32(rh[4:]) != 0 {
			t.Fatalf("request %v for %s: reply %x, err %v", msg, path, rh, err)
		}
	}
	request(udpfs.MsgMkdirReq, "/vmc")
	e.file(t, "VMC/alice/test.bin", []byte("profile"))
	h, err := c.Open("VMC/test.bin", udpfs.Flag_ReadOnly)
	if err != nil {
		t.Fatal(err)
	}
	request(udpfs.MsgGetstatReq, `vmc\test.bin`)
	request(udpfs.MsgGetstatReq, "/"+NowPath)
	if err := c.CloseFile(h); err != nil {
		t.Fatal(err)
	}
	e.file(t, "VMC/test.bin", []byte("top level"))
	request(udpfs.MsgRemoveReq, "VMC/test.bin")
	request(udpfs.MsgRmdirReq, "VMC")
	if _, err := os.Stat(filepath.Join(e.root, "VMC", "alice")); !os.IsNotExist(err) {
		t.Fatalf("profile directory after rmdir: %v", err)
	}
	if got, err := os.ReadFile(filepath.Join(e.root, "VMC", "test.bin")); err != nil || string(got) != "top level" {
		t.Fatalf("top-level file after remove = %q, err %v", got, err)
	}
}
