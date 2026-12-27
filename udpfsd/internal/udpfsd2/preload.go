package udpfsd2

import (
	"os"
	"sync/atomic"
	"time"
)

const (
	// defaultPreloadEvery is the time between two reads of a running game's
	// file. ZFS dropped a file read once within 20 minutes on a busy server,
	// and parts of one read every 5 minutes.
	defaultPreloadEvery = 2 * time.Minute
	// defaultPreloadIdle is how long after its last BREAD a game counts as
	// running. The console can be off with its session still here.
	defaultPreloadIdle = 30 * time.Minute
)

// preloader is implemented by an FS that can read a whole file into the OS's
// cache (fs.Backend does). again is false for the first read of a file.
type preloader interface {
	Preload(handle int32, again bool, stop func() bool) (int64, error)
}

// preload reads the whole file behind h in the background, so later reads
// don't wait for a hard drive, and again every preloadEvery, so the OS keeps
// it in its cache. It runs on every BREAD, which only a running PS2 game
// sends: the menu and PS1 games use READ. A session reads one file at a time.
// Files open for writing (memory cards) are left out. It stops when the file
// is closed, the session ends, another session takes the console's address
// (the console was restarted), or no BREAD came for preloadIdle. The next
// BREAD starts it again. A file is not repeated after a read that got nothing:
// it is too large or gone from the disk.
func (s *Server) preload(p *peer, h int32, e *handleEntry) {
	fsys, ok := s.cfg.FS.(preloader)
	if !ok || e == nil || e.isDir || e.flag != os.O_RDONLY {
		return
	}
	last := new(atomic.Int64) // UnixNano of the last BREAD
	last.Store(time.Now().UnixNano())
	if v, running := p.preloads.LoadOrStore(e, last); running {
		v.(*atomic.Int64).Store(time.Now().UnixNano())
		return
	}
	stop := func() bool {
		return p.ctx.Err() != nil || p.quiet.Load() || !s.handles.holds(p, h, e)
	}
	p.wg.Add(1)
	go func() {
		defer p.wg.Done()
		defer p.preloads.Delete(e)
		again, repeat := false, true
		for {
			p.preloading.Lock()
			var err error
			if repeat && !stop() {
				var n int64
				n, err = fsys.Preload(h, again, stop)
				again, repeat = true, n > 0
			}
			p.preloading.Unlock()
			if stop() {
				return
			}
			if err != nil {
				logger().Warn("preload failed", "session", sessionID(p.id), "path", e.path, "err", err)
			}
			select {
			case <-time.After(s.cfg.preloadEvery):
			case <-p.ctx.Done():
				return
			}
			if time.Since(time.Unix(0, last.Load())) > s.cfg.preloadIdle {
				return
			}
		}
	}()
}

// holds reports whether h is still the file e and p has it open.
func (t *handleTable) holds(p *peer, h int32, e *handleEntry) bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	_, ok := e.owners[p]
	return ok && t.m[h] == e
}
