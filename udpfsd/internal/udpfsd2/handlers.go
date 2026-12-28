package udpfsd2

import (
	"bytes"
	"encoding/binary"
	"io"
	"math"
	"os"
	"strings"
	"sync"
	"time"

	"github.com/pcm720/udpfsd/udpfs"
)

// MaxRead is the largest READ/BREAD reply payload: udprdma2.MaxMessage
// minus the 60-byte app header allowance, i.e. 1 MiB. Larger requests get
// an -EINVAL reply.
const MaxRead = 1 << 20

var le = binary.LittleEndian

// NowPath is a reserved name whose GETSTAT reply carries the server's
// current UTC time in mtime (and ctime/atime). It isn't a real file and
// doesn't show up in directory listings. ps2sync uses it to set the PS2
// clock
const NowPath = ".udpfs-now"

// PlaysPath is a reserved read-only file with the console's play summary.
const PlaysPath = "nhddl/plays.txt"

func nowStat() udpfs.StatInfo {
	t := udpfs.EncodeTime(time.Now().UTC())
	return udpfs.StatInfo{Mode: udpfs.FIO_S_IFREG, Ctime: t, Atime: t, Mtime: t}
}

// reply is one UDPFS reply: the fixed struct goes in the v2 app header,
// the variable part (file bytes, DREAD name) in the message data.
type reply struct {
	hdr, data []byte
}

func splitReply(b []byte, fixed int) reply {
	if len(b) <= fixed {
		return reply{hdr: b}
	}
	return reply{hdr: b[:fixed], data: b[fixed:]}
}

// errReply is the reply to request type t carrying a negative errno code.
func errReply(t udpfs.MsgType, code int32) reply {
	switch t {
	case udpfs.MsgOpenReq:
		return reply{hdr: udpfs.PackOpenReply(code, udpfs.StatInfo{})}
	case udpfs.MsgCloseReq:
		return reply{hdr: udpfs.PackCloseReply(code)}
	case udpfs.MsgWriteReq, udpfs.MsgBwriteReq:
		return reply{hdr: udpfs.PackWriteDone(code)}
	case udpfs.MsgLseekReq:
		return reply{hdr: udpfs.PackLseekReply(-1)}
	case udpfs.MsgDreadReq:
		return reply{hdr: udpfs.PackDreadReply(code, "", udpfs.StatInfo{})}
	case udpfs.MsgGetstatReq:
		return reply{hdr: udpfs.PackGetstatReply(code, udpfs.StatInfo{})}
	}
	return reply{hdr: udpfs.PackResultReply(code)}
}

// msgType is the UDPFS type of a request (first byte of the app header, or
// of the data for a client that sends everything in the data part).
func msgType(hdr, data []byte) udpfs.MsgType {
	if len(hdr) > 0 {
		return udpfs.MsgType(hdr[0])
	}
	if len(data) > 0 {
		return udpfs.MsgType(data[0])
	}
	return 0
}

// isMutating reports whether a request changes server state, so re-executing
// a re-issued copy would be wrong. Replies to these go in the dedupe ring,
// and at most one may be outstanding per session (R13). Offset READ/BREAD and
// GETSTAT are re-executed instead.
func isMutating(t udpfs.MsgType, hdrLen int) bool {
	switch t {
	case udpfs.MsgReadReq:
		return hdrLen < readReqV2Len // legacy READ moves the file position
	case udpfs.MsgBreadReq, udpfs.MsgGetstatReq:
		return false
	}
	return true
}

const (
	readReqV2Len  = 20 // READ_REQ + u64 offset
	writeReqV2Len = 20 // WRITE_REQ + u64 offset
)

// handleEntry tracks a server-wide handle. Handle numbers are global (the EE
// loader opens files and hands the handles to the in-game module, which runs
// its own session). Only the same console can take over a handle without
// opening the file. owners records each session that opened or used the
// handle. Idle GC closes the handle only when no owner is left (see
// releasePeer). Virtual files are private to the peer that opened them.
// Keying by *peer keeps a GC'd session from closing handles of a new session
// that reuses its session_id.
type handleEntry struct {
	path   string
	flag   int
	isDir  bool
	refs   int
	owners map[*peer]struct{}
	data   []byte // non-nil for a virtual file, immutable after open
	pos    int64  // virtual file position, guarded by handleTable.mu

	// dreadMu serializes directory reads and guards dreadPending and dreadErr.
	dreadMu      sync.Mutex
	dreadPending *dirEntry
	dreadErr     int32
}

type dirEntry struct {
	name string
	stat udpfs.StatInfo
}

type handleTable struct {
	mu          sync.Mutex
	m           map[int32]*handleEntry
	nextVirtual int32
}

func (p *peer) sameConsole(q *peer) bool {
	if p.srv.cfg.Keys != nil {
		return p.dev == q.dev
	}
	return p.addr.Load().IP.Equal(q.addr.Load().IP)
}

// use validates handle h for peer p and records p as an owner. Handle 0 is
// the block device and always passes (the backend rejects it if there is
// none). Any other handle must have been opened through this server, and a
// virtual file by p itself.
func (t *handleTable) use(h int32, p *peer) (*handleEntry, bool) {
	if h == udpfs.BlockDeviceHandle {
		return nil, true
	}
	t.mu.Lock()
	defer t.mu.Unlock()
	e := t.m[h]
	if e == nil {
		return nil, false
	}
	if _, owns := e.owners[p]; owns {
		return e, true
	}
	if e.data == nil {
		for owner := range e.owners {
			if p.sameConsole(owner) {
				e.owners[p] = struct{}{}
				return e, true
			}
		}
	}
	return nil, false
}

// execute runs one request for peer p and builds its reply.
func (s *Server) execute(p *peer, hdr, data []byte) reply {
	t := msgType(hdr, data)
	// fixed is the request struct. Requests with a path may spill it into the
	// data part, so those parse hdr+data as one buffer. WRITE/BWRITE data is
	// never copied.
	fixed := hdr
	if len(fixed) == 0 {
		fixed = data
	}
	withPath := func() []byte {
		if len(hdr) == 0 || len(data) == 0 {
			return fixed
		}
		return append(append(make([]byte, 0, len(hdr)+len(data)), hdr...), data...)
	}
	fsys := s.cfg.FS
	handle := func(at int) (int32, *handleEntry, bool) {
		if len(fixed) < at+4 {
			return 0, nil, false
		}
		h := int32(le.Uint32(fixed[at:]))
		e, ok := s.handles.use(h, p)
		return h, e, ok
	}
	switch t {
	case udpfs.MsgOpenReq:
		return s.handleOpen(p, withPath())
	case udpfs.MsgCloseReq:
		if len(fixed) < 8 {
			return errReply(t, -udpfs.EINVAL)
		}
		return reply{hdr: udpfs.PackCloseReply(s.closeHandle(p, int32(le.Uint32(fixed[4:]))))}
	case udpfs.MsgReadReq:
		if len(fixed) < 12 {
			return errReply(t, -udpfs.EINVAL)
		}
		h, e, ok := handle(4)
		if !ok {
			return errReply(t, -udpfs.EBADF)
		}
		if e != nil && e.data != nil {
			return s.readVirtual(e, hdr, fixed)
		}
		return s.handleRead(h, hdr, fixed)
	case udpfs.MsgWriteReq:
		if len(hdr) < 12 {
			return errReply(t, -udpfs.EINVAL)
		}
		h, e, ok := handle(4)
		if !ok {
			return errReply(t, -udpfs.EBADF)
		}
		if e != nil && e.data != nil {
			return errReply(t, -udpfs.EACCES)
		}
		return s.handleWrite(h, hdr, data)
	case udpfs.MsgBreadReq:
		if len(fixed) < 16 {
			return errReply(t, -udpfs.EINVAL)
		}
		h, e, ok := handle(4)
		if !ok {
			return errReply(t, -udpfs.EBADF)
		}
		count := int(le.Uint16(fixed[2:]))
		sector := int64(le.Uint64(fixed[8:]))
		var r reply
		if e != nil && e.data != nil {
			const sectorSize = 512
			if count > MaxRead/sectorSize || sector < 0 || sector > math.MaxInt64/sectorSize-int64(count) {
				return errReply(t, -udpfs.EINVAL)
			}
			r = virtualReadReply(e.data, sector*sectorSize, uint32(count*sectorSize))
		} else {
			if err := fsys.CheckSectors(h, sector, count, false); err != nil {
				return errReply(t, -udpfs.ErrnoOf(err))
			}
			ss := fsys.SectorSize(h)
			r = s.readAt(h, sector*int64(ss), count*ss)
			if s.cfg.Plays != nil && len(r.data) > 0 && e != nil && !e.isDir &&
				strings.HasSuffix(strings.ToLower(e.path), ".iso") {
				s.cfg.Plays.Activity(p.console(), sharePath(e.path), time.Now())
			}
			if s.cfg.Preload && len(r.data) > 0 {
				s.preload(p, h, e)
			}
		}
		if fixed[1]&udpfs.BreadWantSum != 0 && len(r.data) > 0 {
			r.hdr = udpfs.PackResultReplySum(int32(len(r.data)), r.data)
		}
		return r
	case udpfs.MsgBwriteReq:
		if len(hdr) < 16 {
			return errReply(t, -udpfs.EINVAL)
		}
		h, e, ok := handle(4)
		if !ok {
			return errReply(t, -udpfs.EBADF)
		}
		if e != nil && e.data != nil {
			return errReply(t, -udpfs.EACCES)
		}
		count := int(le.Uint16(hdr[2:]))
		sector := int64(le.Uint32(hdr[12:]))<<32 | int64(le.Uint32(hdr[8:]))
		ss := fsys.SectorSize(h)
		if count*ss != len(data) {
			return errReply(t, -udpfs.EINVAL)
		}
		if err := fsys.CheckSectors(h, sector, count, true); err != nil {
			return errReply(t, -udpfs.ErrnoOf(err))
		}
		return s.writeAt(h, sector*int64(ss), data)
	case udpfs.MsgLseekReq:
		if len(fixed) < 16 {
			return errReply(t, -udpfs.EINVAL)
		}
		h, e, ok := handle(4)
		if !ok {
			return errReply(t, -udpfs.EBADF)
		}
		off := int64(le.Uint32(fixed[12:]))<<32 | int64(le.Uint32(fixed[8:]))
		if e != nil && e.data != nil {
			return s.seekVirtual(e, off, int(fixed[1]))
		}
		pos, err := fsys.Lseek(h, off, int(fixed[1]))
		if err != nil {
			return errReply(t, -udpfs.EIO)
		}
		return reply{hdr: udpfs.PackLseekReply(pos)}
	case udpfs.MsgDreadReq:
		if len(fixed) < 8 {
			return errReply(t, -udpfs.EINVAL)
		}
		return s.handleDread(p, fixed)
	case udpfs.MsgGetstatReq:
		path, ok := pathAt(withPath(), 4)
		if !ok {
			return errReply(t, -udpfs.EINVAL)
		}
		if privatePath(path) {
			return errReply(t, -udpfs.ENOENT)
		}
		if s.cfg.Plays != nil && strings.EqualFold(sharePath(path), PlaysPath) {
			now := time.Now()
			st := playsStat(len(s.cfg.Plays.Summary(p.console(), now)), now)
			return reply{hdr: udpfs.PackGetstatReply(0, st)}
		}
		if strings.TrimLeft(path, "/") == NowPath {
			return reply{hdr: udpfs.PackGetstatReply(0, nowStat())}
		}
		st, err := fsys.Getstat(path)
		if err != nil {
			return errReply(t, -udpfs.ErrnoOf(err))
		}
		return reply{hdr: udpfs.PackGetstatReply(0, st)}
	case udpfs.MsgMkdirReq, udpfs.MsgRemoveReq, udpfs.MsgRmdirReq:
		path, ok := pathAt(withPath(), 4)
		if !ok {
			return errReply(t, -udpfs.EINVAL)
		}
		if privatePath(path) {
			return errReply(t, -udpfs.ENOENT)
		}
		if s.cfg.Plays != nil && strings.EqualFold(sharePath(path), PlaysPath) {
			return errReply(t, -udpfs.EACCES)
		}
		var err error
		switch t {
		case udpfs.MsgMkdirReq:
			err = fsys.Mkdir(path)
		case udpfs.MsgRemoveReq:
			err = fsys.Remove(path)
		default:
			err = fsys.Rmdir(path)
		}
		if err != nil {
			return errReply(t, -udpfs.ErrnoOf(err))
		}
		return reply{hdr: udpfs.PackResultReply(0)}
	}
	return errReply(t, -udpfs.EINVAL)
}

func (s *Server) handleDread(p *peer, req []byte) reply {
	h := int32(le.Uint32(req[4:]))
	paged := len(req) >= udpfs.DreadPageReqLen && req[1]&udpfs.DreadFPage != 0
	header := func(result int32, eof bool) reply {
		if paged {
			return reply{hdr: udpfs.PackDreadPage(result, eof)}
		}
		return reply{hdr: udpfs.PackDreadReply(result, "", udpfs.StatInfo{})}
	}

	if h == udpfs.BlockDeviceHandle {
		return header(-udpfs.EIO, false)
	}
	e, ok := s.handles.use(h, p)
	if !ok {
		return header(-udpfs.EBADF, false)
	}
	if e.data != nil {
		return header(-udpfs.ENOTDIR, false)
	}
	root := e.isDir && sharePath(e.path) == "."

	e.dreadMu.Lock()
	defer e.dreadMu.Unlock()
	if e.dreadErr != 0 {
		code := e.dreadErr
		e.dreadErr = 0
		return header(code, false)
	}

	var maxData uint32
	if paged {
		maxData = min(le.Uint32(req[8:]), MaxRead)
	}
	var data []byte
	var count int32
	eof := false
	for count < udpfs.DreadPageMax {
		var entry dirEntry
		if e.dreadPending != nil {
			entry = *e.dreadPending
		} else {
			ok, name, st, err := s.cfg.FS.Dread(h)
			if err != nil {
				code := -udpfs.ErrnoOf(err)
				if count == 0 {
					return header(code, false)
				}
				e.dreadErr = code
				break
			}
			if !ok {
				eof = true
				break
			}
			if root && strings.EqualFold(name, playLogDir) {
				continue
			}
			entry = dirEntry{name: name, stat: st}
		}
		if !paged {
			e.dreadPending = nil
			return splitReply(udpfs.PackDreadReply(1, entry.name, entry.stat), udpfs.DreadReplyLen)
		}
		if len(entry.name) > 0xffff || uint32(udpfs.DreadEntrySize(entry.name)) > maxData-uint32(len(data)) {
			e.dreadPending = &dirEntry{name: entry.name, stat: entry.stat}
			if count == 0 {
				return header(-udpfs.ENAMETOOLONG, false)
			}
			break
		}
		e.dreadPending = nil
		data = udpfs.AppendDreadEntry(data, entry.name, entry.stat)
		count++
	}
	r := header(count, eof)
	r.data = data
	return r
}

func pathAt(b []byte, at int) (string, bool) {
	if len(b) < at {
		return "", false
	}
	p := b[at:]
	if i := bytes.IndexByte(p, 0); i >= 0 {
		p = p[:i]
	}
	return string(p), true
}

// handleCurrency is implemented by an FS that can tell whether an open
// handle still refers to the file now at its path, and stat the file a handle
// holds (fs.Backend does).
type handleCurrency interface {
	HandleIsCurrent(handle int32, path string) bool
	HandleStat(handle int32) (udpfs.StatInfo, error)
}

func (s *Server) handleOpen(p *peer, full []byte) reply {
	if len(full) < 8 {
		return errReply(udpfs.MsgOpenReq, -udpfs.EINVAL)
	}
	path, _ := pathAt(full, 8)
	isDir := full[1] != 0
	flags := le.Uint16(full[2:])
	if privatePath(path) {
		return errReply(udpfs.MsgOpenReq, -udpfs.ENOENT)
	}
	if s.cfg.Plays != nil && strings.EqualFold(sharePath(path), PlaysPath) {
		return s.openPlays(p, flags, isDir)
	}
	flag := udpfs.OSFlags(flags)

	t := &s.handles
	if !isDir {
		// A file another session holds with the same flags is shared rather
		// than reopened: the EE loader's handles live on in the game's
		// session, and a rebooted console must be able to reopen its VMC
		// while the old session still holds it open for writing.
		// Only while the path still names the file the handle holds: one
		// replaced on disk since (re-signed manifest, re-synced file) is
		// opened anew, or the new session reads the old contents.
		// With O_TRUNC the client writes the file from the start, so it gets a
		// handle of its own and the other one is closed.
		cur, _ := s.cfg.FS.(handleCurrency)
		t.mu.Lock()
		for h, e := range t.m {
			if _, mine := e.owners[p]; e.data != nil || e.isDir || e.path != path || e.flag != flag || mine {
				continue
			}
			if flag&os.O_TRUNC != 0 {
				delete(t.m, h)
				s.cfg.FS.Discard(h)
			} else if cur == nil || cur.HandleIsCurrent(h, path) {
				e.refs++
				e.owners[p] = struct{}{}
				t.mu.Unlock()
				// The reply describes this handle. A lookup by path could
				// find an older one still open on a replaced file.
				var st udpfs.StatInfo
				if cur != nil {
					st, _ = cur.HandleStat(h)
				} else {
					st, _ = s.cfg.FS.Getstat(path)
				}
				return reply{hdr: udpfs.PackOpenReply(h, st)}
			}
		}
		t.mu.Unlock()
		s.closeReplaced(p, path, flag)
	}
	// Go refuses writes at an offset to a file opened with O_APPEND. The
	// client sends offsets from the end, so start there instead.
	h, st, err := s.cfg.FS.Open(path, flag&^os.O_APPEND, isDir)
	if err == nil && h > udpfs.BlockDeviceHandle && flag&os.O_APPEND != 0 {
		s.cfg.FS.Lseek(h, 0, io.SeekEnd)
	}
	if err != nil {
		return reply{hdr: udpfs.PackOpenReply(-udpfs.ErrnoOf(err), st)}
	}
	if h > udpfs.BlockDeviceHandle {
		t.mu.Lock()
		t.m[h] = &handleEntry{path: path, flag: flag, isDir: isDir, refs: 1, owners: map[*peer]struct{}{p: {}}}
		t.mu.Unlock()
	}
	return reply{hdr: udpfs.PackOpenReply(h, st)}
}

// closeReplaced closes the handles that would keep p from opening path only
// because its console was restarted: every owner is an earlier session whose
// address p has now.
func (s *Server) closeReplaced(p *peer, path string, flag int) {
	const write = os.O_WRONLY | os.O_RDWR
	addr := p.addr.Load().String()
	t := &s.handles
	var hs []int32
	t.mu.Lock()
	for h, e := range t.m {
		if e.data != nil || e.isDir || e.path != path || (flag|e.flag)&write == 0 {
			continue
		}
		replaced := true
		for o := range e.owners {
			replaced = replaced && o != p && o.quiet.Load() && o.addr.Load().String() == addr
		}
		if replaced {
			hs = append(hs, h)
			delete(t.m, h)
		}
	}
	t.mu.Unlock()
	for _, h := range hs {
		logger().Info("closing a file the console had open before it restarted", "path", path)
		s.cfg.FS.Discard(h)
	}
}

// closeHandle handles CLOSE: the handle is closed when its last open is, or
// when no other session owns it. Only an owner may close it (-EBADF for
// anyone else), so one console can't close another's file by its number.
// A handle this server does not know is -EBADF (never passed to the FS,
// which may have reused the slot for another file).
func (s *Server) closeHandle(p *peer, h int32) int32 {
	if h == udpfs.BlockDeviceHandle {
		return 0
	}
	t := &s.handles
	t.mu.Lock()
	e := t.m[h]
	if e == nil {
		t.mu.Unlock()
		return -udpfs.EBADF
	}
	if _, owns := e.owners[p]; !owns {
		t.mu.Unlock()
		return -udpfs.EBADF
	}
	if e.data != nil {
		delete(t.m, h)
		t.mu.Unlock()
		return 0
	}
	e.refs--
	// p can open the file again and share this handle. The opens of expired
	// sessions still count in refs, so also close it when no owner is left.
	delete(e.owners, p)
	if e.refs > 0 && len(e.owners) > 0 {
		t.mu.Unlock()
		return 0
	}
	delete(t.m, h)
	t.mu.Unlock()
	if err := s.cfg.FS.Close(h); err != nil {
		return -udpfs.ErrnoOf(err)
	}
	return 0
}

// releasePeer removes p from every handle's owners (session idle GC,
// eviction) and closes the handles nobody else owns. R27: its handles pass to
// every live session from the same console, except for files it was
// replacing, which that session has to start over. The EE loader's session (udpfs_ioman) opens the ISO and
// the VMC, then goes quiet once the game runs. The in-game session
// (udpfs_fhi) may not touch the VMC for longer than IdleTTL, and the next
// save must not hit -EBADF. s.mu is held across the transfer so a live
// session is not dropped (and released) half way through it.
func (s *Server) releasePeer(p *peer) {
	t := &s.handles
	var hs []int32
	s.mu.Lock()
	var heirs []*peer
	for _, q := range s.peers {
		if q != p && p.sameConsole(q) {
			heirs = append(heirs, q)
		}
	}
	t.mu.Lock()
	for h, e := range t.m {
		if _, ok := e.owners[p]; !ok {
			continue
		}
		if e.data != nil {
			delete(t.m, h)
			continue
		}
		delete(e.owners, p)
		if e.flag&os.O_TRUNC == 0 {
			for _, q := range heirs {
				e.owners[q] = struct{}{}
			}
		}
		if len(e.owners) == 0 {
			hs = append(hs, h)
			delete(t.m, h)
		}
	}
	t.mu.Unlock()
	s.mu.Unlock()
	for _, h := range hs {
		s.cfg.FS.Discard(h)
	}
}

func (s *Server) handleRead(h int32, hdr, fixed []byte) reply {
	size := le.Uint32(fixed[8:])
	if len(hdr) >= readReqV2Len {
		off := int64(le.Uint64(hdr[12:]))
		return s.readAt(h, off, int(min(size, MaxRead+1)))
	}
	// Legacy READ at the handle's file position.
	if size > MaxRead {
		return errReply(udpfs.MsgReadReq, -udpfs.EINVAL)
	}
	buf := make([]byte, size)
	n, b, err := s.cfg.FS.Read(h, size, buf)
	if err != nil {
		return errReply(udpfs.MsgReadReq, -udpfs.ErrnoOf(err))
	}
	return reply{hdr: udpfs.PackResultReply(int32(n)), data: b[:n]}
}

func (s *Server) readAt(h int32, off int64, n int) reply {
	if n < 0 || n > MaxRead || off < 0 {
		return errReply(udpfs.MsgReadReq, -udpfs.EINVAL)
	}
	buf := make([]byte, n)
	got, err := s.cfg.FS.ReadAt(h, off, buf)
	if err != nil {
		return errReply(udpfs.MsgReadReq, -udpfs.ErrnoOf(err))
	}
	return reply{hdr: udpfs.PackResultReply(int32(got)), data: buf[:got]}
}

func (s *Server) handleWrite(h int32, hdr, data []byte) reply {
	if int(le.Uint32(hdr[8:])) != len(data) {
		return errReply(udpfs.MsgWriteReq, -udpfs.EINVAL)
	}
	if len(hdr) >= writeReqV2Len {
		return s.writeAt(h, int64(le.Uint64(hdr[12:])), data)
	}
	n, err := s.cfg.FS.WriteCur(h, data)
	if err != nil {
		return errReply(udpfs.MsgWriteReq, -udpfs.ErrnoOf(err))
	}
	s.stats.writesApplied.Add(1)
	return reply{hdr: udpfs.PackWriteDone(int32(n))}
}

func (s *Server) writeAt(h int32, off int64, data []byte) reply {
	if off < 0 {
		return errReply(udpfs.MsgWriteReq, -udpfs.EINVAL)
	}
	n, err := s.cfg.FS.WriteAt(h, off, data)
	if err != nil {
		return errReply(udpfs.MsgWriteReq, -udpfs.ErrnoOf(err))
	}
	s.stats.writesApplied.Add(1)
	return reply{hdr: udpfs.PackWriteDone(int32(n))}
}
