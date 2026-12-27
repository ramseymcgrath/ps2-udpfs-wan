package udpfsd2

import (
	"sync/atomic"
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
	firsts  atomic.Int32 // not repeats
	nothing atomic.Bool  // read nothing, as for a file that is too large
}

func (f *preloads) run(h int32, again bool, stop func() bool) (int64, error) {
	if !again {
		f.firsts.Add(1)
	}
	f.started <- h
	for {
		select {
		case <-f.finish:
			if f.nothing.Load() {
				return 0, nil
			}
			return 1, nil
		case <-time.After(time.Millisecond):
			if stop() {
				f.stopped <- h
				return 0, nil
			}
		}
	}
}

func preloadEnv(t *testing.T, cfg Config) (*env, *preloads) {
	t.Helper()
	pf := &preloads{started: make(chan int32, 8), stopped: make(chan int32, 8), finish: make(chan struct{})}
	e := newEnv(t, cfg)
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
	e, pf := preloadEnv(t, Config{Preload: true})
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
	wantHandle(t, pf.started, b, "the other file, after the first one")
	pf.finish <- struct{}{}
	time.Sleep(20 * time.Millisecond)
	sectorRead(t, c, a, 512)
	wantNone(t, pf.started, "repeated before the interval was over")
}

func TestPreloadStopsWithTheFile(t *testing.T) {
	e, pf := preloadEnv(t, Config{Preload: true, preloadEvery: time.Millisecond})
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8201, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "first BREAD")
	wantNone(t, pf.stopped, "stopped with the file open")
	if err := c.CloseFile(h); err != nil {
		t.Fatal(err)
	}
	wantHandle(t, pf.stopped, h, "CLOSE")
	wantNone(t, pf.started, "repeated after CLOSE")
}

// A console that was restarted has a new session at the same address. The
// old session's file stays open, but nobody plays it now.
func TestPreloadStopsWhenTheConsoleRestarts(t *testing.T) {
	e, pf := preloadEnv(t, Config{Preload: true, preloadEvery: time.Millisecond})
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
	wantNone(t, pf.started, "repeated for a displaced session")

	p.quiet.Store(false) // its client is back
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "BREAD after the client is back")
}

// The restarted console's session shares the file the old one has open.
func TestPreloadStartsAgainAfterTheConsoleRestarts(t *testing.T) {
	e, pf := preloadEnv(t, Config{Preload: true})
	addr := e.srv.DiscoveryAddr().String()
	c := dial(t, addr, 0x8701, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "first BREAD")
	pf.finish <- struct{}{}

	c2 := dial(t, addr, 0x8702, udpfs2client.Options{})
	h2 := openFile(t, c2, "a.iso")
	if h2 != h {
		t.Fatalf("handle %d, want the shared %d", h2, h)
	}
	sectorRead(t, c2, h2, 512)
	wantHandle(t, pf.started, h, "first BREAD of the new session")
}

// The OS drops cached data that nothing reads, so the file is read again
// while the game has it open, also when the game itself reads nothing.
func TestPreloadRepeats(t *testing.T) {
	e, pf := preloadEnv(t, Config{Preload: true, preloadEvery: 10 * time.Millisecond})
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8801, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	sectorRead(t, c, h, 512)
	for range 3 {
		wantHandle(t, pf.started, h, "preload")
		pf.finish <- struct{}{}
	}
	if n := pf.firsts.Load(); n != 1 {
		t.Errorf("%d first reads, want 1", n)
	}
}

func TestPreloadKeepsRepeatingWhileTheGameReads(t *testing.T) {
	const idle = 500 * time.Millisecond
	e, pf := preloadEnv(t, Config{Preload: true, preloadEvery: 10 * time.Millisecond, preloadIdle: idle})
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8b01, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	close(pf.finish)
	for end := time.Now().Add(2 * idle); time.Now().Before(end); time.Sleep(5 * time.Millisecond) {
		sectorRead(t, c, h, 512)
		for len(pf.started) > 0 {
			<-pf.started
		}
	}
	wantHandle(t, pf.started, h, "repeat")
	if n := pf.firsts.Load(); n != 1 {
		t.Errorf("%d first reads, want 1", n)
	}
}

// A file that is too large, or gone from the disk, is not tried every time.
func TestPreloadDoesNotRepeatWhenNothingWasRead(t *testing.T) {
	e, pf := preloadEnv(t, Config{Preload: true, preloadEvery: time.Millisecond})
	pf.nothing.Store(true)
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8c01, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "first BREAD")
	pf.finish <- struct{}{}
	wantNone(t, pf.started, "repeated")
	sectorRead(t, c, h, 512)
	wantNone(t, pf.started, "the next BREAD tried again")
}

// Another console can have the same file open.
func TestPreloadStopsWhenItsSessionClosesASharedFile(t *testing.T) {
	e, pf := preloadEnv(t, Config{Preload: true})
	addr := e.srv.DiscoveryAddr().String()
	c := dial(t, addr, 0x8d01, udpfs2client.Options{})
	c2 := dial(t, addr, 0x8d02, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	if h2 := openFile(t, c2, "a.iso"); h2 != h {
		t.Fatalf("handle %d, want the shared %d", h2, h)
	}
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "first BREAD")
	if err := c.CloseFile(h); err != nil {
		t.Fatal(err)
	}
	wantHandle(t, pf.stopped, h, "CLOSE")
}

func TestPreloadStopsRepeatingForAnIdleGame(t *testing.T) {
	e, pf := preloadEnv(t, Config{Preload: true, preloadEvery: 10 * time.Millisecond, preloadIdle: time.Nanosecond})
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8901, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "first BREAD")
	pf.finish <- struct{}{}
	wantNone(t, pf.started, "repeated for an idle game")
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "BREAD after the pause")
}

func TestPreloadWaitDoesNotHoldUpTheServer(t *testing.T) {
	e, pf := preloadEnv(t, Config{Preload: true, preloadEvery: time.Hour})
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8a01, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "first BREAD")
	pf.finish <- struct{}{}
	closed := make(chan struct{})
	go func() { e.srv.Close(); close(closed) }()
	select {
	case <-closed:
	case <-time.After(5 * time.Second):
		t.Fatal("Close waits for the next repeat")
	}
}

func TestPreloadStopsWithTheServer(t *testing.T) {
	e, pf := preloadEnv(t, Config{Preload: true})
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8401, udpfs2client.Options{})
	h := openFile(t, c, "a.iso")
	sectorRead(t, c, h, 512)
	wantHandle(t, pf.started, h, "first BREAD")
	e.srv.Close()
	wantHandle(t, pf.stopped, h, "server shutdown")
}

func TestPreloadLeavesOutFilesOpenForWriting(t *testing.T) {
	e, pf := preloadEnv(t, Config{Preload: true})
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
	e, pf := preloadEnv(t, Config{Preload: true})
	e.srv.preload(&peer{}, udpfs.BlockDeviceHandle, nil)
	wantNone(t, pf.started, "the block device was preloaded")
}

func TestPreloadOffByDefault(t *testing.T) {
	e, pf := preloadEnv(t, Config{})
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x8601, udpfs2client.Options{})
	sectorRead(t, c, openFile(t, c, "a.iso"), 512)
	wantNone(t, pf.started, "preload without the option")
}
