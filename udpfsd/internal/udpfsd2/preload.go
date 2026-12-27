package udpfsd2

import "os"

// preloader is implemented by an FS that can read a whole file into the OS's
// cache (fs.Backend does).
type preloader interface {
	Preload(handle int32, stop func() bool) (int64, error)
}

// preload starts reading the whole file behind h in the background, so later
// reads don't wait for a hard drive. It runs on every BREAD, which only a
// running PS2 game sends: the menu and PS1 games use READ. A session preloads
// one file at a time and each file once. Files open for writing (memory
// cards) are left out. It stops when the file is closed, the session ends, or
// another session takes the console's address (the console was restarted).
func (s *Server) preload(p *peer, h int32, e *handleEntry) {
	fsys, ok := s.cfg.FS.(preloader)
	if !ok || e == nil || e.isDir || e.flag != os.O_RDONLY || p.preloading.Load() {
		return
	}
	if _, done := p.preloaded[e.path]; done {
		return
	}
	p.preloaded[e.path] = struct{}{}
	p.preloading.Store(true)
	p.wg.Add(1)
	go func() {
		defer p.wg.Done()
		defer p.preloading.Store(false)
		_, err := fsys.Preload(h, func() bool {
			return p.ctx.Err() != nil || p.quiet.Load() || !s.handles.holds(h, e)
		})
		if err != nil {
			logger().Warn("preload failed", "session", sessionID(p.id), "path", e.path, "err", err)
		}
	}()
}

// holds reports whether h is still the open file e.
func (t *handleTable) holds(h int32, e *handleEntry) bool {
	t.mu.Lock()
	defer t.mu.Unlock()
	return t.m[h] == e
}
