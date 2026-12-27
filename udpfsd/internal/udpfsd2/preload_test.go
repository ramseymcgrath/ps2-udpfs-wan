package udpfsd2

import (
	"testing"
	"time"

	"github.com/pcm720/udpfsd/udpfs"
	"github.com/pcm720/udpfsd/udpfs2client"
)

// preloads records the preloads the server asks for. Each one runs until
// the server stops it or the test sends to finish.
type preloads struct {
	started chan int32
	stopped chan int32
	finish  chan struct{}
}

func (f *preloads) run(h int32, stop func() bool) (int64, error) {
	f.started <- h
	for {
		select {
		case <-f.finish:
			return 0, nil
		case <-time.After(time.Millisecond):
			if stop() {
				f.stopped <- h
				return 0, nil
			}
		}
	}
}

func preloadEnv(t *testing.T, on bool) (*env, *preloads) {
	t.Helper()
	pf := &preloads{started: make(chan int32, 8), stopped: make(chan int32, 8), finish: make(chan struct{})}
	e := newEnv(t, Config{Preload: on})
	e.fs.preloads.Store(pf)
	for _, name := range []string{"a.iso", "b.iso", "card.bin"} {
		e.file(t, name, make([]byte, 4096))
	}
	return e, pf
}

func wantHandle(t *testing.T, c chan int32, h udpfs2client.Handle, what string) {
	t.Helper()
	select {
	case got := <-c:
		if got != int32(h) {
			t.Fatalf("%s: handle %d, want %d", what, got, h)
		}
	case <-time.After(5 * time.Second):
		t.Fatalf("%s: nothing happened", what)
	}
}

func wantNone(t *testing.T, c chan int32, what string) {
	t.Helper()
	select {
	case got := <-c:
		t.Fatalf("%s: handle %d", what, got)
	case <-time.After(50 * time.Millisecond):
	}
}

func TestPreloadStartsOnFirstBread(t *testing.T) {
	e, pf := preloadEnv(t, true)
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8101, udpfs2client.Options{})
	a, b := openFile(t, c, "a.iso"), openFile(t, c, "b.iso")
	if _, err := c.Read(a, 0, 512); err != nil {
		t.Fatal(err)
	}
	wantNone(t, pf.started, "READ started a preload")
	sectorRead(t, c, a, 512)
	wantHandle(t, pf.started, a, "first BREAD")

	sectorRead(t, c, a, 512)
	sectorRead(t, c, b, 512)
	wantNone(t, pf.started, "a second preload at the same time")

	pf.finish <- struct{}{}
	for deadline := time.Now().Add(5 * time.Second); len(pf.started) == 0 && time.Now().Before(deadline); {
		sectorRead(t, c, a, 512)
		sectorRead(t, c, b, 512)
	}
	wantHandle(t, pf.started, b, "the other file, after the first one")
	pf.finish <- struct{}{}
	time.Sleep(20 * time.Millisecond)
	sectorRead(t, c, a, 512)
	wantNone(t, pf.started, "a file was preloaded twice in a session")
}

func TestPreloadStopsWithTheFile(t *testing.T) {
	e, pf := preloadEnv(t, true)
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8201, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "first BREAD")
	wantNone(t, pf.stopped, "stopped with the file open")
	if err := c.CloseFile(h); err != nil {
		t.Fatal(err)
	}
	wantHandle(t, pf.stopped, h, "CLOSE")
}

// A console that was restarted has a new session at the same address. The
// old session's file stays open, but nobody plays it now.
func TestPreloadStopsWhenTheConsoleRestarts(t *testing.T) {
	e, pf := preloadEnv(t, true)
	addr := e.srv.DiscoveryAddr().String()
	c := dial(t, addr, 0x8301, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "first BREAD")
	e.srv.mu.Lock()
	p := e.srv.peers[0x8301]
	e.srv.mu.Unlock()
	p.quiesce()
	wantHandle(t, pf.stopped, h, "displaced session")
}

func TestPreloadStopsWithTheServer(t *testing.T) {
	e, pf := preloadEnv(t, true)
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8401, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "first BREAD")
	e.srv.Close()
	wantHandle(t, pf.stopped, h, "server shutdown")
}

func TestPreloadLeavesOutFilesOpenForWriting(t *testing.T) {
	e, pf := preloadEnv(t, true)
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8501, udpfs2client.Options{})
	h, err := c.Open("card.bin", oRDWR)
	if err != nil {
		t.Fatal(err)
	}
	sectorRead(t, c, h, 512)
	wantNone(t, pf.started, "a memory card was preloaded")
}

// The block device has no handleEntry.
func TestPreloadLeavesOutTheBlockDevice(t *testing.T) {
	e, pf := preloadEnv(t, true)
	e.srv.preload(&peer{}, udpfs.BlockDeviceHandle, nil)
	wantNone(t, pf.started, "the block device was preloaded")
}

func TestPreloadOffByDefault(t *testing.T) {
	e, pf := preloadEnv(t, false)
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8601, udpfs2client.Options{})
	sectorRead(t, c, openFile(t, c, "a.iso"), 512)
	wantNone(t, pf.started, "preload without the option")
}
