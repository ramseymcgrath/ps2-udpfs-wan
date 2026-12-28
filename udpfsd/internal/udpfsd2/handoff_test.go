package udpfsd2

import (
	"bytes"
	"net"
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/internal/fs"
	"github.com/pcm720/udpfsd/udpfs"
	"github.com/pcm720/udpfsd/udpfs2client"
	"github.com/pcm720/udpfsd/udprdma2"
)

func TestConsoleHandleOwnership(t *testing.T) {
	for _, keyed := range []bool{false, true} {
		name := "source IP"
		if keyed {
			name = "device ID"
		}
		t.Run(name, func(t *testing.T) {
			root := t.TempDir()
			be, err := fs.NewBackend(fs.WithFSRoot(root))
			if err != nil {
				t.Fatal(err)
			}
			s := &Server{cfg: Config{FS: be}, handles: handleTable{m: map[int32]*handleEntry{}}}
			gameIP, otherIP := byte(1), byte(2)
			if keyed {
				s.cfg.Keys = udprdma2.KeySet{devA: keyA, devB: keyB}
				gameIP, otherIP = 2, 1 // A moved and B shares A's old address
			}
			client := func(dev udprdma2.DeviceID, ip byte, port int) *peer {
				p := &peer{srv: s, dev: dev, signed: true}
				p.addr.Store(&net.UDPAddr{IP: net.IPv4(192, 168, 1, ip), Port: port})
				return p
			}
			loader := client(devA, 1, 1000)
			game := client(devA, gameIP, 2000)
			other := client(devB, otherIP, 3000)
			if !keyed {
				other.dev = devA // unverified device IDs carry no authority
			}
			s.peers = map[uint32]*peer{2: game, 3: other}
			open := func(p *peer, path string) int32 {
				req := make([]byte, 8)
				req[0] = byte(udpfs.MsgOpenReq)
				le.PutUint16(req[2:], oRDWR)
				r := s.execute(p, req, []byte(path))
				h := int32(le.Uint32(r.hdr[4:]))
				if h <= 0 {
					t.Fatalf("open %s: %d", path, h)
				}
				return h
			}
			check := func(p *peer, h int32, op udpfs.MsgType, want int32) {
				t.Helper()
				req := make([]byte, 20)
				req[0] = byte(op)
				le.PutUint32(req[4:], uint32(h))
				le.PutUint32(req[8:], 4)
				r := s.execute(p, req, nil)
				if got := int32(le.Uint32(r.hdr[4:])); got != want {
					t.Fatalf("op %d on %d returned %d, want %d", op, h, got, want)
				}
				if op == udpfs.MsgReadReq && want == 4 && string(r.data) != "save" {
					t.Fatalf("read %q", r.data)
				}
			}
			for _, path := range []string{"card", "idle"} {
				if err := os.WriteFile(filepath.Join(root, path), []byte("save"), 0644); err != nil {
					t.Fatal(err)
				}
			}
			h := open(loader, "card")
			for _, op := range []udpfs.MsgType{udpfs.MsgReadReq, udpfs.MsgWriteReq, udpfs.MsgDreadReq, udpfs.MsgCloseReq} {
				check(other, h, op, -udpfs.EBADF)
			}
			check(game, h, udpfs.MsgReadReq, 4)
			if open(other, "card") != h {
				t.Fatal("OPEN did not share the handle")
			}
			check(other, h, udpfs.MsgReadReq, 4)
			check(loader, h, udpfs.MsgReadReq, 4)
			check(other, h, udpfs.MsgCloseReq, 0)
			idle := open(loader, "idle")
			s.releasePeer(loader)
			check(other, idle, udpfs.MsgReadReq, -udpfs.EBADF)
			check(other, idle, udpfs.MsgCloseReq, -udpfs.EBADF)
			check(game, idle, udpfs.MsgReadReq, 4)
			check(game, idle, udpfs.MsgCloseReq, 0)
			check(game, h, udpfs.MsgCloseReq, 0)
		})
	}
}

// R27 (I2): the loader session opens the VMC and goes idle, and the in-game
// session from the same IP never touches it. Idle GC of the loader must not
// close the handle: it passes to the live session, and the next save works.
func TestHandleInheritedBySameIPSession(t *testing.T) {
	e := newEnv(t, Config{IdleTTL: 400 * time.Millisecond})
	e.file(t, "vmc.bin", make([]byte, 8192))
	e.file(t, "game.iso", randBytes(21, 4096))
	addr := e.srv.DiscoveryAddr().String()
	loader := dial(t, addr, 0x5001, udpfs2client.Options{})
	vmc, err := loader.Open("vmc.bin", oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	game := dial(t, addr, 0x5002, udpfs2client.Options{})
	iso, err := game.Open("game.iso", oRDONLY)
	if err != nil {
		t.Fatal(err)
	}
	loader.Close()
	// The game session stays live (reads its own file only) past the
	// loader's expiry and several more GC passes.
	deadline := time.Now().Add(3 * time.Second)
	for e.srv.Stats().Sessions != 1 {
		if time.Now().After(deadline) {
			t.Fatal("loader session not expired")
		}
		if _, err := game.Read(iso, 0, 16); err != nil {
			t.Fatal(err)
		}
		time.Sleep(50 * time.Millisecond)
	}
	for end := time.Now().Add(time.Second); time.Now().Before(end); time.Sleep(50 * time.Millisecond) {
		if _, err := game.Read(iso, 0, 16); err != nil {
			t.Fatal(err)
		}
	}
	if !e.fs.IsOpen(int32(vmc)) {
		t.Fatal("VMC handle closed by the loader's idle GC")
	}
	save := bytes.Repeat([]byte{0x5A}, 512)
	if err := game.Write(vmc, 1024, save); err != nil {
		t.Fatalf("save after loader GC: %v", err)
	}
	if b, err := game.Read(vmc, 1024, 512); err != nil || !bytes.Equal(b, save) {
		t.Fatalf("read back: %v", err)
	}
	// Once the heir expires too (no live session from the IP), it closes.
	game.Close()
	waitFor(t, "game session GC", 3*time.Second, func() bool { return e.srv.Stats().Sessions == 0 })
	// The session leaves the count just before its handles close
	waitFor(t, "VMC handle to close", time.Second, func() bool { return !e.fs.IsOpen(int32(vmc)) })
}

// A session from another IP does not inherit (needs a second loopback
// address: Linux has all of 127/8, macOS only 127.0.0.1).
func TestHandleNotInheritedByOtherIP(t *testing.T) {
	probe, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 2)})
	if err != nil {
		t.Skipf("no second loopback address: %v", err)
	}
	probe.Close()
	e := newEnv(t, Config{IdleTTL: 400 * time.Millisecond})
	e.file(t, "vmc.bin", make([]byte, 4096))
	addr := e.srv.DiscoveryAddr().String()
	loader := dial(t, addr, 0x5101, udpfs2client.Options{})
	vmc, err := loader.Open("vmc.bin", oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	other := dial(t, addr, 0x5102, udpfs2client.Options{LocalAddr: "127.0.0.2:0"})
	loader.Close()
	deadline := time.Now().Add(3 * time.Second)
	for e.srv.Stats().Sessions != 1 {
		if time.Now().After(deadline) {
			t.Fatal("loader session not expired")
		}
		other.Open("vmc.bin", oRDONLY) // keep the other session live
		time.Sleep(50 * time.Millisecond)
	}
	if e.fs.IsOpen(int32(vmc)) {
		t.Fatal("handle inherited by a session from another IP")
	}
}

// M4: a new session that takes an address (an IOP reboot: same IP and
// port, new session_id) quiesces the old session's transport, so it stops
// retransmitting its un-ACKed reply there. The old session keeps its
// handles and resumes with its own HELLO.
func TestDisplacedSessionQuiesced(t *testing.T) {
	e := newEnv(t, Config{})
	e.file(t, "a.bin", []byte("data"))
	conn, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	defer conn.Close()
	go func() { // drain: never ACK anything
		buf := make([]byte, 2048)
		for {
			if _, _, err := conn.ReadFromUDP(buf); err != nil {
				return
			}
		}
	}()
	hello := func(sid uint32, epoch uint8) {
		conn.WriteToUDP(udprdma2.MarshalHello(udprdma2.Hello{ServiceID: udprdma2.ServiceID,
			Version: udprdma2.Version, SessionID: sid, MaxPayload: 1152, Epoch: epoch, PadLen: 1144}),
			e.srv.DiscoveryAddr())
	}
	peerOf := func(sid uint32) *peer {
		e.srv.mu.Lock()
		defer e.srv.mu.Unlock()
		return e.srv.peers[sid]
	}
	hello(0x6001, 7)
	waitFor(t, "session A", 2*time.Second, func() bool { return peerOf(0x6001) != nil })
	a := peerOf(0x6001)
	// One request (CLOSE of an unknown handle: a one-packet -EBADF reply)
	// whose reply we never ACK: A retransmits it on RTO.
	req := make([]byte, 8)
	req[0] = byte(udpfs.MsgCloseReq)
	le.PutUint32(req[4:], 12345)
	conn.WriteToUDP(udprdma2.MarshalData(udprdma2.Data{Seq: 1, RequestID: 1, Epoch: 7,
		Flags: udprdma2.FlagFIRST | udprdma2.FlagFIN, AppHdr: req}), e.srv.DataAddr())
	waitFor(t, "first reply", 2*time.Second, func() bool { return a.txBytes.Load() > 0 })
	first := a.txBytes.Load()
	waitFor(t, "a retransmission", 5*time.Second, func() bool { return a.txBytes.Load() > first })

	hello(0x6002, 40) // new session, same address
	waitFor(t, "session B", 2*time.Second, func() bool { return peerOf(0x6002) != nil })
	time.Sleep(50 * time.Millisecond)
	before := a.txBytes.Load()
	time.Sleep(2500 * time.Millisecond) // > several RTOs at the backed-off rate
	if got := a.txBytes.Load(); got != before {
		t.Fatalf("displaced session kept sending: %d -> %d bytes", before, got)
	}
	if peerOf(0x6001) == nil {
		t.Fatal("displaced session dropped (it must keep its handles)")
	}
	// A's client comes back (its own HELLO, next epoch): A sends again.
	hello(0x6001, 8)
	waitFor(t, "A un-quiesced", 2*time.Second, func() bool { return !a.quiet.Load() })
	conn.WriteToUDP(udprdma2.MarshalData(udprdma2.Data{Seq: 1, RequestID: 2, Epoch: 8,
		Flags: udprdma2.FlagFIRST | udprdma2.FlagFIN, AppHdr: req}), e.srv.DataAddr())
	waitFor(t, "A replies after resume", 2*time.Second, func() bool { return a.txBytes.Load() > before })
}

// A file replaced on disk while another session holds it open (a re-signed
// MANIFEST.txt) must be opened anew: sharing the old handle served the old
// contents next to the new MANIFEST.sha256.
func TestOpenAfterReplaceGetsNewFile(t *testing.T) {
	e := newEnv(t, Config{})
	oldData, newData := []byte("old manifest\n"), []byte("new manifest!\n")
	e.file(t, "m.txt", oldData)
	addr := e.srv.DiscoveryAddr().String()
	holder := dial(t, addr, 0x6001, udpfs2client.Options{})
	if _, err := holder.Open("m.txt", oRDONLY); err != nil { // never closed
		t.Fatal(err)
	}
	tmp := filepath.Join(e.root, "m.txt.tmp")
	if err := os.WriteFile(tmp, newData, 0644); err != nil {
		t.Fatal(err)
	}
	if err := os.Rename(tmp, filepath.Join(e.root, "m.txt")); err != nil {
		t.Fatal(err)
	}
	reader := dial(t, addr, 0x6002, udpfs2client.Options{})
	h, err := reader.Open("m.txt", oRDONLY)
	if err != nil {
		t.Fatal(err)
	}
	b, err := reader.Read(h, 0, len(newData))
	if err != nil || !bytes.Equal(b, newData) {
		t.Fatalf("read %q (%v), want the replaced file %q", b, err, newData)
	}

	// A third session shares the new file's handle while the old one is still
	// open: the size in its OPEN reply must be the new file's too.
	third := dial(t, addr, 0x6003, udpfs2client.Options{})
	req := make([]byte, 8)
	req[0] = byte(udpfs.MsgOpenReq)
	le.PutUint16(req[2:], oRDONLY)
	rh, _, err := third.Raw(req, append([]byte("m.txt"), 0, 0, 0), 64)
	if err != nil || len(rh) < 16 {
		t.Fatalf("open: %x %v", rh, err)
	}
	shared := udpfs2client.Handle(int32(le.Uint32(rh[4:])))
	if shared != h {
		t.Fatalf("third open got handle %d, want the shared %d", shared, h)
	}
	if size := le.Uint32(rh[12:]); size != uint32(len(newData)) {
		t.Fatalf("OPEN size = %d, want %d", size, len(newData))
	}
	if b, err := third.Read(shared, 0, len(newData)); err != nil || !bytes.Equal(b, newData) {
		t.Fatalf("third read %q (%v), want %q", b, err, newData)
	}
}

// An unchanged file is still shared (the reboot/VMC case), not reopened.
func TestOpenUnchangedFileStillShared(t *testing.T) {
	e := newEnv(t, Config{})
	e.file(t, "vmc.bin", make([]byte, 4096))
	addr := e.srv.DiscoveryAddr().String()
	a := dial(t, addr, 0x6101, udpfs2client.Options{})
	ha, err := a.Open("vmc.bin", oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	b := dial(t, addr, 0x6102, udpfs2client.Options{})
	hb, err := b.Open("vmc.bin", oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	if ha != hb {
		t.Fatalf("second open got handle %d, want the shared %d", hb, ha)
	}
}

// A console switched off in a PS1 game leaves its memory card open for
// writing. After the restart, POPStarter may open it another way, which must
// not fail until the old session expires.
func TestOpenAfterRebootClosesOldHandle(t *testing.T) {
	probe, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	console := udpfs2client.Options{LocalAddr: probe.LocalAddr().String()}
	probe.Close()

	e := newEnv(t, Config{})
	e.file(t, "SLOT0.VMC", make([]byte, 4096))
	addr := e.srv.DiscoveryAddr().String()
	before := dial(t, addr, 0x6201, console)
	old, err := before.Open("SLOT0.VMC", oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	// Another client can't take the card from a running game
	other := dial(t, addr, 0x6202, udpfs2client.Options{})
	if _, err := other.Open("SLOT0.VMC", oRDONLY); err == nil {
		t.Fatal("card in use opened by another client")
	}
	before.Close()

	after := dial(t, addr, 0x6203, console)
	if _, err := other.Open("SLOT0.VMC", oRDONLY); err == nil {
		t.Fatal("card opened by a client other than the restarted console")
	}
	h, err := after.Open("SLOT0.VMC", oRDONLY)
	if err != nil {
		t.Fatalf("open after the restart: %v", err)
	}
	if h == old {
		t.Fatal("got the old handle, which is open for writing")
	}
	if _, err := after.Read(h, 0, 16); err != nil {
		t.Fatal(err)
	}
}

// A restarted console shares the card its old session still holds open. It can
// close the card and open it again while that session is alive.
func TestReopenSharedCardAfterClose(t *testing.T) {
	e := newEnv(t, Config{})
	e.file(t, "card.bin", make([]byte, 8192))
	addr := e.srv.DiscoveryAddr().String()
	old := dial(t, addr, 0x7101, udpfs2client.Options{})
	if _, err := old.Open("card.bin", oRDWR); err != nil {
		t.Fatal(err)
	}
	c := dial(t, addr, 0x7102, udpfs2client.Options{})
	for i := 0; i < 3; i++ {
		h, err := c.Open("card.bin", oRDWR)
		if err != nil {
			t.Fatalf("open %d: %v", i+1, err)
		}
		if err := c.Write(h, 0, []byte("save")); err != nil {
			t.Fatalf("write %d: %v", i+1, err)
		}
		if err := c.CloseFile(h); err != nil {
			t.Fatalf("close %d: %v", i+1, err)
		}
	}
}

// A shared handle is closed once the session that opened it first has expired
// and the other one closes it.
func TestSharedHandleClosedAfterOwnerExpires(t *testing.T) {
	e := newEnv(t, Config{IdleTTL: 400 * time.Millisecond})
	e.file(t, "card.bin", make([]byte, 8192))
	addr := e.srv.DiscoveryAddr().String()
	old := dial(t, addr, 0x7201, udpfs2client.Options{})
	if _, err := old.Open("card.bin", oRDWR); err != nil {
		t.Fatal(err)
	}
	c := dial(t, addr, 0x7202, udpfs2client.Options{})
	h, err := c.Open("card.bin", oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	old.Close()
	waitFor(t, "the first session to expire", 3*time.Second, func() bool {
		if _, err := c.Read(h, 0, 10); err != nil {
			t.Fatal(err)
		}
		return e.srv.Stats().Sessions == 1
	})
	if err := c.CloseFile(h); err != nil {
		t.Fatal(err)
	}
	if e.fs.IsOpen(int32(h)) {
		t.Fatal("handle still open with no session left that uses it")
	}
}

// The in-game session keeps the card its loader opened when another console
// shares the card and closes it after the loader has expired.
func TestInheritedCardSurvivesOtherConsoleClosing(t *testing.T) {
	probe, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 2)})
	if err != nil {
		t.Skipf("no second loopback address: %v", err)
	}
	probe.Close()
	e := newEnv(t, Config{IdleTTL: 500 * time.Millisecond})
	e.file(t, "card.bin", make([]byte, 8192))
	e.file(t, "game.iso", make([]byte, 4096))
	addr := e.srv.DiscoveryAddr().String()
	console := udpfs2client.Options{LocalAddr: "127.0.0.2:0"}
	loader := dial(t, addr, 0x7301, console)
	card, err := loader.Open("card.bin", oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	game := dial(t, addr, 0x7302, console)
	iso := openFile(t, game, "game.iso")
	other := dial(t, addr, 0x7303, udpfs2client.Options{})
	h, err := other.Open("card.bin", oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	loader.Close()
	waitFor(t, "the loader's session to expire", 5*time.Second, func() bool {
		game.Read(iso, 0, 16)
		other.Read(h, 0, 16)
		return e.srv.Stats().Sessions == 2
	})
	time.Sleep(50 * time.Millisecond)
	if err := other.CloseFile(h); err != nil {
		t.Fatal(err)
	}
	if err := game.Write(card, 0, []byte("save")); err != nil {
		t.Fatalf("save after the other console closed the card: %v", err)
	}
}

// Opening a file to replace it empties it, also when a session that is gone
// still has it open the same way.
func TestTruncatingOpenIsNotShared(t *testing.T) {
	e := newEnv(t, Config{})
	addr := e.srv.DiscoveryAddr().String()
	for i, text := range []string{"a long first version", "short"} {
		c := dial(t, addr, 0x7401+uint32(i), udpfs2client.Options{})
		h, err := c.Open("options.yaml", udpfs.Flag_WriteOnly|udpfs.Flag_Create|udpfs.Flag_Truncate)
		if err != nil {
			t.Fatal(err)
		}
		if err := c.Write(h, 0, []byte(text)); err != nil {
			t.Fatal(err)
		}
		if b, _ := os.ReadFile(filepath.Join(e.root, "options.yaml")); string(b) != text {
			t.Fatalf("file = %q, want %q", b, text)
		}
	}
}

func TestAppend(t *testing.T) {
	e := newEnv(t, Config{})
	e.file(t, "log.txt", []byte("abc"))
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x7501, udpfs2client.Options{})
	h, err := c.Open("log.txt", udpfs.Flag_WriteOnly|udpfs.Flag_Append)
	if err != nil {
		t.Fatal(err)
	}
	if err := c.Write(h, 3, []byte("def")); err != nil {
		t.Fatal(err)
	}
	if b, _ := os.ReadFile(filepath.Join(e.root, "log.txt")); string(b) != "abcdef" {
		t.Fatalf("file = %q", b)
	}
}

// A session that never opened or used a handle can't close it: that would
// take another console's file away in the middle of a game.
func TestCloseByNonOwnerRefused(t *testing.T) {
	e := newEnv(t, Config{})
	data := randBytes(31, 4096)
	e.file(t, "a.iso", data)
	addr := e.srv.DiscoveryAddr().String()
	a := dial(t, addr, 0x7601, udpfs2client.Options{})
	h := openFile(t, a, "a.iso")
	b := dial(t, addr, 0x7602, udpfs2client.Options{})
	if err := b.CloseFile(h); udpfs.ErrnoOf(err) != udpfs.EBADF {
		t.Fatalf("close by a non-owner: %v, want EBADF", err)
	}
	got, err := a.Read(h, 0, len(data))
	if err != nil || !bytes.Equal(got, data) {
		t.Fatalf("owner read after the refused close: %v", err)
	}
	if err := a.CloseFile(h); err != nil {
		t.Fatalf("close by the owner: %v", err)
	}
}
