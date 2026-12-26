package udpfsd2

import (
	"io"
	"path"
	"strings"
	"time"

	"github.com/pcm720/udpfsd/udpfs"
)

const playLogDir = ".udpfsd"

// slashPath matches the filesystem's treatment of both kinds of separator.
func slashPath(name string) string {
	return strings.TrimLeft(strings.ReplaceAll(name, "\\", "/"), "/")
}

func sharePath(name string) string {
	return path.Clean(slashPath(name))
}

func privatePath(name string) bool {
	raw := slashPath(name)
	first, _, _ := strings.Cut(raw, "/")
	cleaned, _, _ := strings.Cut(path.Clean(raw), "/")
	return strings.EqualFold(first, playLogDir) || strings.EqualFold(cleaned, playLogDir)
}

func (p *peer) console() string {
	if p.signed {
		return p.dev.String()
	}
	return p.addr.Load().IP.String()
}

func playsStat(size int, now time.Time) udpfs.StatInfo {
	t := udpfs.EncodeTime(now.UTC())
	return udpfs.StatInfo{
		Mode: udpfs.FIO_S_IFREG, Ctime: t, Atime: t, Mtime: t,
		Size: uint32(size), Hisize: uint32(uint64(size) >> 32),
	}
}

func (s *Server) openPlays(p *peer, flags uint16, isDir bool) reply {
	if isDir {
		return errReply(udpfs.MsgOpenReq, -udpfs.ENOTDIR)
	}
	if flags&udpfs.Flag_ReadWrite != udpfs.Flag_ReadOnly || flags&(udpfs.Flag_Append|udpfs.Flag_Create|udpfs.Flag_Truncate) != 0 {
		return errReply(udpfs.MsgOpenReq, -udpfs.EACCES)
	}
	now := time.Now()
	data := s.cfg.Plays.Summary(p.console(), now)

	t := &s.handles
	t.mu.Lock()
	defer t.mu.Unlock()
	const firstVirtual = 1 << 24
	var h int32
	for {
		if t.nextVirtual < firstVirtual {
			t.nextVirtual = firstVirtual
		}
		h = t.nextVirtual
		t.nextVirtual++
		if t.m[h] == nil {
			break
		}
	}
	t.m[h] = &handleEntry{data: data, owners: map[*peer]struct{}{p: {}}}
	return reply{hdr: udpfs.PackOpenReply(h, playsStat(len(data), now))}
}

func (s *Server) readVirtual(e *handleEntry, hdr, fixed []byte) reply {
	size := le.Uint32(fixed[8:])
	if size > MaxRead {
		return errReply(udpfs.MsgReadReq, -udpfs.EINVAL)
	}
	if len(hdr) >= readReqV2Len {
		off := int64(le.Uint64(hdr[12:]))
		if off < 0 {
			return errReply(udpfs.MsgReadReq, -udpfs.EINVAL)
		}
		return virtualReadReply(e.data, off, size)
	}
	s.handles.mu.Lock()
	defer s.handles.mu.Unlock()
	r := virtualReadReply(e.data, e.pos, size)
	e.pos += int64(len(r.data))
	return r
}

func virtualReadReply(data []byte, off int64, size uint32) reply {
	start := min(off, int64(len(data)))
	b := data[start:min(start+int64(size), int64(len(data)))]
	return reply{hdr: udpfs.PackResultReply(int32(len(b))), data: b}
}

func (s *Server) seekVirtual(e *handleEntry, off int64, whence int) reply {
	s.handles.mu.Lock()
	defer s.handles.mu.Unlock()
	var base int64
	switch whence {
	case io.SeekStart:
	case io.SeekCurrent:
		base = e.pos
	case io.SeekEnd:
		base = int64(len(e.data))
	default:
		return errReply(udpfs.MsgLseekReq, -udpfs.EINVAL)
	}
	pos := base + off
	if pos < 0 {
		return errReply(udpfs.MsgLseekReq, -udpfs.EINVAL)
	}
	e.pos = pos
	return reply{hdr: udpfs.PackLseekReply(pos)}
}
