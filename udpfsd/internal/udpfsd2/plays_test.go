package udpfsd2

import (
	"bytes"
	"errors"
	"io"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/internal/plays"
	"github.com/pcm720/udpfsd/udpfs"
	"github.com/pcm720/udpfsd/udpfs2client"
	"github.com/pcm720/udpfsd/udprdma2"
)

func newPlayLog(t *testing.T) *plays.Log {
	t.Helper()
	l, err := plays.Open("", time.Minute)
	if err != nil {
		t.Fatal(err)
	}
	return l
}

func openFile(t *testing.T, c *udpfs2client.Client, path string) udpfs2client.Handle {
	t.Helper()
	h, err := c.Open(path, oRDONLY)
	if err != nil {
		t.Fatal(err)
	}
	return h
}

func getPlays(t *testing.T, c *udpfs2client.Client) string {
	t.Helper()
	h := openFile(t, c, "//NHDDL/PlAyS.TxT")
	b, err := c.Read(h, 0, 4096)
	if err != nil {
		t.Fatal(err)
	}
	if err := c.CloseFile(h); err != nil {
		t.Fatal(err)
	}
	return string(b)
}

func playRequest(t *testing.T, c *udpfs2client.Client, hdr, data []byte) ([]byte, []byte, int32) {
	t.Helper()
	rh, b, err := c.Raw(hdr, data, 4096)
	if err != nil || len(rh) < 8 {
		t.Fatalf("request %x: reply %x, error %v", hdr, rh, err)
	}
	return rh, b, int32(le.Uint32(rh[4:]))
}

func sectorRead(t *testing.T, c *udpfs2client.Client, h udpfs2client.Handle, want int32) string {
	t.Helper()
	hdr := make([]byte, 16)
	hdr[0] = byte(udpfs.MsgBreadReq)
	le.PutUint16(hdr[2:], 1)
	le.PutUint32(hdr[4:], uint32(h))
	_, b, result := playRequest(t, c, hdr, nil)
	if result != want || int(result) != len(b) {
		t.Fatalf("BREAD result = %d, payload length = %d, want %d", result, len(b), want)
	}
	return string(b)
}

func TestPlaysLoaderHandoff(t *testing.T) {
	e := newEnv(t, Config{Plays: newPlayLog(t)})
	gamePath := "DVD/SLUS_214.47.Game.iso"
	if err := os.Mkdir(filepath.Join(e.root, "DVD"), 0755); err != nil {
		t.Fatal(err)
	}
	e.file(t, gamePath, make([]byte, 1024))
	addr := e.srv.DiscoveryAddr().String()
	loader := dial(t, addr, 0x7101, udpfs2client.Options{})
	h := openFile(t, loader, "/"+gamePath)
	if _, err := loader.Read(h, 0, 512); err != nil {
		t.Fatal(err)
	}
	if got := getPlays(t, loader); got != "" {
		t.Fatalf("loader READ recorded a play: %q", got)
	}

	game := dial(t, addr, 0x7102, udpfs2client.Options{})
	start := time.Now()
	sectorRead(t, game, h, 512)
	time.Sleep(500 * time.Millisecond)
	sectorRead(t, game, h, 512)
	time.Sleep(550 * time.Millisecond)
	sectorRead(t, game, h, 512)
	end := time.Now()
	got := getPlays(t, loader)
	line := strings.SplitN(strings.TrimSuffix(got, "\n"), " ", 4)
	if strings.Count(got, "\n") != 1 || len(line) != 4 || line[0] != "SLUS_214.47" || line[3] != gamePath {
		t.Fatalf("summary after handoff = %q", got)
	}
	last, err := strconv.ParseInt(line[1], 10, 64)
	if err != nil || last < start.Unix() || last > end.Unix() {
		t.Fatalf("last played outside read window: %q", got)
	}
	seconds, err := strconv.ParseInt(line[2], 10, 64)
	if err != nil || seconds < 1 || seconds > int64(end.Sub(start)/time.Second) {
		t.Fatalf("unexpected play time: %q", got)
	}
}

func TestPlaySummariesBySignedConsole(t *testing.T) {
	e := newEnv(t, Config{Plays: newPlayLog(t), Keys: udprdma2.KeySet{devA: keyA, devB: keyB}})
	e.file(t, "SLUS_214.47.ISO", make([]byte, 512))
	e.file(t, "SLES_123.45.iso", make([]byte, 512))
	addr := e.srv.DiscoveryAddr().String()
	a := dial(t, addr, 0x7201, udpfs2client.Options{Key: keyA, Device: devA})
	b := dial(t, addr, 0x7202, udpfs2client.Options{Key: keyB, Device: devB})
	sectorRead(t, a, openFile(t, a, "SLUS_214.47.ISO"), 512)
	sectorRead(t, b, openFile(t, b, "SLES_123.45.iso"), 512)
	for _, tc := range []struct {
		client *udpfs2client.Client
		id     string
	}{{a, "SLUS_214.47"}, {b, "SLES_123.45"}} {
		if got := getPlays(t, tc.client); strings.Count(got, "\n") != 1 || !strings.HasPrefix(got, tc.id+" ") {
			t.Fatalf("summary for %s = %q", tc.id, got)
		}
	}
	h := openFile(t, a, PlaysPath)
	hdr := make([]byte, 12)
	hdr[0] = byte(udpfs.MsgReadReq)
	le.PutUint32(hdr[4:], uint32(h))
	le.PutUint32(hdr[8:], 512)
	if _, _, r := playRequest(t, b, hdr, nil); r != -udpfs.EBADF {
		t.Fatalf("other console's handle read returned %d", r)
	}
}

func TestPrivatePlayLogPaths(t *testing.T) {
	e := newEnv(t, Config{})
	if err := os.Mkdir(filepath.Join(e.root, ".udpfsd"), 0755); err != nil {
		t.Fatal(err)
	}
	e.file(t, ".udpfsd/plays.jsonl", []byte("private"))
	e.file(t, "visible.txt", nil)
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x7301, udpfs2client.Options{})

	for _, name := range []string{".udpfsd", "//.UDPfsD/plays.jsonl", "./.udpfsd/plays.jsonl", `.udpfsd\plays.jsonl`} {
		if _, err := c.Open(name, oRDONLY); !errors.Is(err, udpfs.Errno(-udpfs.ENOENT)) {
			t.Errorf("OPEN %q = %v", name, err)
		}
		for _, typ := range []udpfs.MsgType{udpfs.MsgGetstatReq, udpfs.MsgMkdirReq, udpfs.MsgRemoveReq, udpfs.MsgRmdirReq} {
			if _, _, r := playRequest(t, c, []byte{byte(typ), 0, 0, 0}, append([]byte(name), 0)); r != -udpfs.ENOENT {
				t.Errorf("request %d for %q = %d", typ, name, r)
			}
		}
	}
	open := make([]byte, 8)
	open[0], open[1] = byte(udpfs.MsgOpenReq), 1
	if _, _, r := playRequest(t, c, open, []byte(".udpfsd\x00")); r != -udpfs.ENOENT {
		t.Fatalf("directory OPEN of .udpfsd = %d", r)
	}
	_, _, dir := playRequest(t, c, open, []byte("/\x00"))
	if dir < 0 {
		t.Fatalf("open root = %d", dir)
	}
	dread := make([]byte, 8)
	dread[0] = byte(udpfs.MsgDreadReq)
	le.PutUint32(dread[4:], uint32(dir))
	rh, b, r := playRequest(t, c, dread, nil)
	if r != 1 || string(b[:le.Uint16(rh[2:])]) != "visible.txt" {
		t.Fatalf("root entry = %q, result = %d", b, r)
	}
	if _, _, r := playRequest(t, c, dread, nil); r != 0 {
		t.Fatalf("expected end of root listing, got %d", r)
	}

	_, _, dir = playRequest(t, c, open, []byte("/\x00"))
	page := make([]byte, udpfs.DreadPageReqLen)
	page[0], page[1] = byte(udpfs.MsgDreadReq), udpfs.DreadFPage
	le.PutUint32(page[4:], uint32(dir))
	le.PutUint32(page[8:], 4096)
	rh, b, err := c.Raw(page, nil, 4096)
	if err != nil || int32(le.Uint32(rh[4:])) != 1 || rh[1]&udpfs.DreadFEOF == 0 ||
		bytes.Contains(bytes.ToLower(b), []byte(playLogDir)) || !bytes.Contains(b, []byte("visible.txt")) {
		t.Fatalf("paged root listing: %x %q, %v", rh, b, err)
	}
}

func TestPlaysDisabledUsesRealFile(t *testing.T) {
	e := newEnv(t, Config{})
	if err := os.Mkdir(filepath.Join(e.root, "nhddl"), 0755); err != nil {
		t.Fatal(err)
	}
	e.file(t, PlaysPath, []byte("on disk"))
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x7401, udpfs2client.Options{})
	h, err := c.Open(PlaysPath, oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	b, err := c.Read(h, 0, 64)
	if err != nil || string(b) != "on disk" {
		t.Fatalf("read = %q, %v", b, err)
	}
}

func TestVirtualPlaysFile(t *testing.T) {
	l := newPlayLog(t)
	now := time.Now()
	l.Activity("127.0.0.1", "A Game.iso", now)
	e := newEnv(t, Config{Plays: l})
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x7501, udpfs2client.Options{})

	for _, flags := range []int{oRDWR, udpfs.Flag_WriteOnly, oRDONLY | udpfs.Flag_Create, oRDONLY | udpfs.Flag_Append, oRDONLY | udpfs.Flag_Truncate} {
		if _, err := c.Open(PlaysPath, flags); !errors.Is(err, udpfs.Errno(-udpfs.EACCES)) {
			t.Errorf("open flags %#x = %v", flags, err)
		}
	}
	open := make([]byte, 8)
	open[0], open[1] = byte(udpfs.MsgOpenReq), 1
	if _, _, r := playRequest(t, c, open, []byte(PlaysPath)); r != -udpfs.ENOTDIR {
		t.Fatalf("directory OPEN = %d", r)
	}
	h := openFile(t, c, PlaysPath)
	snapshot := string(l.Summary("127.0.0.1", now))
	l.Activity("127.0.0.1", "B Game.iso", now.Add(time.Second))
	current := string(l.Summary("127.0.0.1", now))
	statHdr := []byte{byte(udpfs.MsgGetstatReq), 0, 0, 0}
	rh, _, r := playRequest(t, c, statHdr, []byte("/NHDDL/Plays.txt"))
	if r != 0 || len(rh) != 48 || le.Uint32(rh[8:]) != udpfs.FIO_S_IFREG || int(le.Uint32(rh[16:])) != len(current) {
		t.Fatalf("GETSTAT = %x, want regular file of size %d", rh, len(current))
	}
	b, err := c.Read(h, 2, 4096)
	if err != nil || string(b) != snapshot[2:] {
		t.Fatalf("offset read = %q, %v", b, err)
	}
	if got := sectorRead(t, c, h, int32(len(snapshot))); got != snapshot {
		t.Fatalf("virtual BREAD = %q, want %q", got, snapshot)
	}
	if err := c.Write(h, 0, []byte("x")); !errors.Is(err, udpfs.Errno(-udpfs.EACCES)) {
		t.Fatalf("WRITE = %v", err)
	}
	req := func(typ udpfs.MsgType, n int) []byte {
		hdr := make([]byte, n)
		hdr[0] = byte(typ)
		le.PutUint32(hdr[4:], uint32(h))
		return hdr
	}
	bw := req(udpfs.MsgBwriteReq, 16)
	le.PutUint16(bw[2:], 1)
	if _, _, r := playRequest(t, c, bw, make([]byte, 512)); r != -udpfs.EACCES {
		t.Fatalf("BWRITE = %d", r)
	}
	if _, _, r := playRequest(t, c, req(udpfs.MsgDreadReq, 8), nil); r != -udpfs.ENOTDIR {
		t.Fatalf("DREAD = %d", r)
	}
	seek := func(whence byte, off, want int64) {
		t.Helper()
		hdr := req(udpfs.MsgLseekReq, 16)
		hdr[1] = whence
		le.PutUint64(hdr[8:], uint64(off))
		rh, _, _ := playRequest(t, c, hdr, nil)
		if got := int64(le.Uint64(rh[4:])); got != want {
			t.Fatalf("LSEEK (%d, %d) = %d, want %d", whence, off, got, want)
		}
	}
	curRead := func(size uint32, want string) {
		t.Helper()
		hdr := req(udpfs.MsgReadReq, 12)
		le.PutUint32(hdr[8:], size)
		_, b, r := playRequest(t, c, hdr, nil)
		if int(r) != len(want) || string(b) != want {
			t.Fatalf("legacy READ = %q (%d), want %q", b, r, want)
		}
	}
	curRead(2, snapshot[:2])
	seek(io.SeekCurrent, 1, 3)
	curRead(2, snapshot[3:5])
	seek(io.SeekEnd, -2, int64(len(snapshot)-2))
	curRead(4, snapshot[len(snapshot)-2:])
	curRead(4, "")
	seek(io.SeekStart, 0, 0)
	seek(io.SeekCurrent, -1, -1)
	curRead(2, snapshot[:2])
	if err := c.CloseFile(h); err != nil {
		t.Fatal(err)
	}
	if _, _, r := playRequest(t, c, req(udpfs.MsgReadReq, 12), nil); r != -udpfs.EBADF {
		t.Fatalf("READ after CLOSE = %d", r)
	}
}
