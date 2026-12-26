package udpfsd2

import (
	"bytes"
	"crypto/sha256"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/internal/fs"
	"github.com/pcm720/udpfsd/udpfs"
	"github.com/pcm720/udpfsd/udpfs2client"
)

// NHDDL reads the list, uploads the card of a copy on the PS2's drive and finds
// it in the list, all while the session of the last game still has it open.
func TestCardSync(t *testing.T) {
	e := newEnv(t, Config{})
	if err := os.Mkdir(filepath.Join(e.root, "VMC"), 0755); err != nil {
		t.Fatal(err)
	}
	const card = "VMC/SLUS_212.69_0.bin"
	server, local := randBytes(31, 3<<20), randBytes(32, 3<<20)
	e.file(t, card, server)
	addr := e.srv.DiscoveryAddr().String()
	game := dial(t, addr, 0x7601, udpfs2client.Options{})
	held, err := game.Open(card, oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	c := dial(t, addr, 0x7602, udpfs2client.Options{})
	list := func() string {
		t.Helper()
		for end := time.Now().Add(5 * time.Second); time.Now().Before(end); time.Sleep(10 * time.Millisecond) {
			h, err := c.Open(fs.CardsPath+"/list.txt", oRDONLY)
			if errors.Is(err, udpfs.Errno(-udpfs.EAGAIN)) {
				continue
			}
			if err != nil {
				t.Fatal(err)
			}
			b, err := c.Read(h, 0, 4096)
			if err != nil {
				t.Fatal(err)
			}
			if err := c.CloseFile(h); err != nil {
				t.Fatal(err)
			}
			return string(b)
		}
		t.Fatal("no card list")
		return ""
	}
	sum := func(b []byte) string { return fmt.Sprintf("%x", sha256.Sum256(b)) }
	if l := list(); !strings.HasPrefix(l, "template -\n"+sum(server)+" ") || !strings.HasSuffix(l, " "+card+"\n") {
		t.Fatalf("list = %q", l)
	}

	h := openFile(t, c, fs.CardsPath+"/"+sum(server)+"/"+card)
	b, err := c.Read(h, 1<<20, 65536)
	if err != nil || !bytes.Equal(b, server[1<<20:1<<20+65536]) {
		t.Fatalf("read of the server's card: %v", err)
	}
	c.CloseFile(h)

	h, err = c.Open(fs.CardsPath+"/"+sum(local)+"/"+card, udpfs.Flag_WriteOnly|udpfs.Flag_Create|udpfs.Flag_Truncate)
	if err != nil {
		t.Fatal(err)
	}
	for off := 0; off < len(local); off += 32768 {
		if err := c.Write(h, int64(off), local[off:off+32768]); err != nil {
			t.Fatal(err)
		}
	}
	if err := c.CloseFile(h); err != nil {
		t.Fatal(err)
	}
	if l := list(); !strings.HasPrefix(l, "template -\n"+sum(local)+" ") {
		t.Fatalf("list after the upload = %q", l)
	}
	if err := game.Write(held, 0, []byte("late")); err == nil {
		t.Fatal("a write to the replaced card didn't fail")
	}
	// The next game opens the new card as Neutrino does
	h, err = c.Open(card, oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	if b, err := c.Read(h, 0, 512); err != nil || !bytes.Equal(b, local[:512]) {
		t.Fatalf("read of the new card: %v", err)
	}
}

// An upload the client never closed doesn't become the card when its session
// expires: the card may have newer saves by then. It doesn't block the next
// upload either.
func TestAbandonedUploadDropped(t *testing.T) {
	e := newEnv(t, Config{IdleTTL: 600 * time.Millisecond})
	if err := os.Mkdir(filepath.Join(e.root, "VMC"), 0755); err != nil {
		t.Fatal(err)
	}
	const card = "VMC/SLUS_212.69_0.bin"
	e.file(t, card, make([]byte, 8192))
	addr := e.srv.DiscoveryAddr().String()
	upload := func(c *udpfs2client.Client, data []byte) udpfs2client.Handle {
		t.Helper()
		h, err := c.Open(fmt.Sprintf("%s/%x/%s", fs.CardsPath, sha256.Sum256(data), card), udpfs.Flag_WriteOnly|udpfs.Flag_Create|udpfs.Flag_Truncate)
		if err != nil {
			t.Fatal(err)
		}
		if err := c.Write(h, 0, data); err != nil {
			t.Fatal(err)
		}
		return h
	}
	lost := dial(t, addr, 0x7603, udpfs2client.Options{})
	upload(lost, bytes.Repeat([]byte("u"), 8192))
	lost.Close()

	c := dial(t, addr, 0x7604, udpfs2client.Options{})
	h, err := c.Open(card, oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	if err := c.Write(h, 0, []byte("newer save")); err != nil {
		t.Fatal(err)
	}
	waitFor(t, "the first session to expire", 5*time.Second, func() bool {
		c.Read(h, 0, 16)
		return e.srv.Stats().Sessions == 1
	})
	time.Sleep(50 * time.Millisecond)
	if b, _ := os.ReadFile(filepath.Join(e.root, card)); !bytes.HasPrefix(b, []byte("newer save")) {
		t.Fatalf("card = %q...", b[:10])
	}
	next := bytes.Repeat([]byte("n"), 8192)
	if err := c.CloseFile(upload(c, next)); err != nil {
		t.Fatal(err)
	}
	if b, _ := os.ReadFile(filepath.Join(e.root, card)); !bytes.Equal(b, next) {
		t.Fatal("the next upload didn't become the card")
	}
}

// Nor does one that is still open when the server stops.
func TestUploadDroppedAtShutdown(t *testing.T) {
	e := newEnv(t, Config{})
	if err := os.Mkdir(filepath.Join(e.root, "VMC"), 0755); err != nil {
		t.Fatal(err)
	}
	const card = "VMC/SLUS_212.69_0.bin"
	e.file(t, card, []byte("saves"))
	data := []byte("upload")
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x7605, udpfs2client.Options{})
	h, err := c.Open(fmt.Sprintf("%s/%x/%s", fs.CardsPath, sha256.Sum256(data), card), udpfs.Flag_WriteOnly|udpfs.Flag_Create|udpfs.Flag_Truncate)
	if err != nil {
		t.Fatal(err)
	}
	if err := c.Write(h, 0, data); err != nil {
		t.Fatal(err)
	}
	e.srv.Close()
	if b, _ := os.ReadFile(filepath.Join(e.root, card)); string(b) != "saves" {
		t.Fatalf("card = %q", b)
	}
}
