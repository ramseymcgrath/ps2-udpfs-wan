package udpfsd2

import (
	"bytes"
	"fmt"
	"slices"
	"testing"

	"github.com/pcm720/udpfsd/udpfs"
	"github.com/pcm720/udpfsd/udpfs2client"
)

func TestDreadPages(t *testing.T) {
	const entrySize = 56 // 44 bytes plus a 12-byte name including NUL.
	e := newEnv(t, Config{})
	for i := range 40 {
		e.file(t, fmt.Sprintf("game-%02d.iso", i), make([]byte, i))
	}
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x218, udpfs2client.Options{})

	open := func(t *testing.T) udpfs2client.Handle {
		t.Helper()
		rh, _, err := c.Raw([]byte{byte(udpfs.MsgOpenReq), 1, 0, 0, 0, 0, 0, 0}, []byte{0, 0, 0, 0}, 0)
		if err != nil || len(rh) < 8 || udpfs.MsgType(rh[0]) != udpfs.MsgOpenReply || int32(le.Uint32(rh[4:])) <= 0 {
			t.Fatalf("directory OPEN: %x, %v", rh, err)
		}
		h := udpfs2client.Handle(le.Uint32(rh[4:]))
		t.Cleanup(func() {
			if err := c.CloseFile(h); err != nil {
				t.Error(err)
			}
		})
		return h
	}
	read := func(t *testing.T, h udpfs2client.Handle, reqLen int, flags byte, maxData uint32) (int32, bool, [][]byte) {
		t.Helper()
		req := make([]byte, udpfs.DreadPageReqLen)
		req[0], req[1] = byte(udpfs.MsgDreadReq), flags
		u32(req, 4, uint32(h))
		u32(req, 8, maxData)
		rh, data, err := c.Raw(req[:reqLen], nil, 4096)
		if err != nil || len(rh) != udpfs.DreadReplyLen || udpfs.MsgType(rh[0]) != udpfs.MsgDreadReply {
			t.Fatalf("DREAD: header %x, error %v", rh, err)
		}
		count := int32(le.Uint32(rh[4:]))
		if reqLen < udpfs.DreadPageReqLen || flags&udpfs.DreadFPage == 0 {
			if rh[1] != 0 || count > 1 {
				t.Fatalf("legacy header %x", rh)
			}
			if count == 1 {
				if le.Uint16(rh[2:]) != 11 || len(data) != 12 || data[11] != 0 {
					t.Fatalf("legacy name %q in %x", data, rh)
				}
				return count, false, [][]byte{append(bytes.Clone(rh[8:]), data...)}
			}
			return count, count == 0, nil
		}
		if rh[1]&^udpfs.DreadFEOF != udpfs.DreadFPage || le.Uint16(rh[2:]) != 0 ||
			!bytes.Equal(rh[8:], make([]byte, 40)) || uint32(len(data)) > maxData || count > udpfs.DreadPageMax {
			t.Fatalf("paged header %x, data length %d, max_data %d", rh, len(data), maxData)
		}
		var entries [][]byte
		for i := int32(0); i < count; i++ {
			if len(data) < entrySize || le.Uint16(data) != 11 || le.Uint16(data[2:]) != 0 || data[entrySize-1] != 0 {
				t.Fatalf("invalid paged entry %x", data)
			}
			entries = append(entries, bytes.Clone(data[4:entrySize]))
			data = data[entrySize:]
		}
		if len(data) != 0 {
			t.Fatalf("trailing page data %x", data)
		}
		return count, rh[1]&udpfs.DreadFEOF != 0, entries
	}

	var legacy [][]byte
	t.Run("legacy", func(t *testing.T) {
		h := open(t)
		for i := range 41 {
			count, eof, entries := read(t, h, 8, 0, 0)
			if i == 40 {
				if count != 0 || !eof {
					t.Fatalf("request 41: count %d, EOF %v", count, eof)
				}
				break
			}
			if count != 1 || eof {
				t.Fatalf("request %d: count %d, EOF %v", i+1, count, eof)
			}
			legacy = append(legacy, entries...)
		}
		seen := make(map[string]bool)
		for _, entry := range legacy {
			seen[string(entry[40:51])] = true
		}
		for i := range 40 {
			if name := fmt.Sprintf("game-%02d.iso", i); !seen[name] {
				t.Errorf("missing %s", name)
			}
		}
	})
	if len(legacy) != 40 {
		t.Fatal("legacy listing did not return 40 entries")
	}
	for _, tc := range []struct {
		name     string
		maxData  uint32
		pageSize int32
		requests int
	}{
		{"two pages", 4096, 32, 2},
		{"entry carried across pages", 4*entrySize - 1, 3, 14},
	} {
		t.Run(tc.name, func(t *testing.T) {
			h := open(t)
			var listing [][]byte
			for i := range tc.requests {
				count, eof, entries := read(t, h, udpfs.DreadPageReqLen, udpfs.DreadFPage, tc.maxData)
				want := min(tc.pageSize, 40-int32(len(listing)))
				if count != want || eof != (i == tc.requests-1) {
					t.Fatalf("request %d: count %d, want %d, EOF %v", i+1, count, want, eof)
				}
				listing = append(listing, entries...)
			}
			if !slices.EqualFunc(listing, legacy, bytes.Equal) {
				t.Fatal("paged names or stats differ from the legacy listing")
			}
		})
	}
	t.Run("stashed entry goes to legacy request", func(t *testing.T) {
		h := open(t)
		count, eof, _ := read(t, h, udpfs.DreadPageReqLen, udpfs.DreadFPage, entrySize-1)
		if count != -udpfs.ENAMETOOLONG || eof {
			t.Fatalf("undersized page: count %d, EOF %v", count, eof)
		}
		// The paging flag alone is insufficient. The request needs max_data.
		_, _, first := read(t, h, 8, udpfs.DreadFPage, 0)
		_, _, second := read(t, h, udpfs.DreadPageReqLen, udpfs.DreadFEOF, 0)
		if !slices.EqualFunc(append(first, second...), legacy[:2], bytes.Equal) {
			t.Fatal("legacy requests did not resume at the stashed entry")
		}
	})
}

type dreadErrorFS struct {
	udpfs.PositionalFS
	reads int
}

func (fs *dreadErrorFS) Dread(int32) (bool, string, udpfs.StatInfo, error) {
	fs.reads++
	switch fs.reads {
	case 1:
		return true, "first", udpfs.StatInfo{}, nil
	case 2:
		return false, "", udpfs.StatInfo{}, udpfs.Errno(-udpfs.EIO)
	default:
		return false, "", udpfs.StatInfo{}, nil
	}
}

func TestDreadPageDefersError(t *testing.T) {
	fs := &dreadErrorFS{}
	s := &Server{cfg: Config{FS: fs}}
	p := &peer{}
	s.handles.m = map[int32]*handleEntry{1: {owners: map[*peer]struct{}{p: {}}}}
	req := make([]byte, udpfs.DreadPageReqLen)
	req[0], req[1] = byte(udpfs.MsgDreadReq), udpfs.DreadFPage
	u32(req, 4, 1)
	u32(req, 8, 4096)

	r := s.execute(p, req, nil)
	if r.hdr[1] != udpfs.DreadFPage || int32(le.Uint32(r.hdr[4:])) != 1 ||
		string(r.data[udpfs.DreadEntryLen:]) != "first\x00\x00\x00" {
		t.Fatalf("partial page: %x %x", r.hdr, r.data)
	}
	req[1] = 0
	r = s.execute(p, req[:8], nil)
	if r.hdr[1] != 0 || int32(le.Uint32(r.hdr[4:])) != -udpfs.EIO || fs.reads != 2 {
		t.Fatalf("deferred error: %x, backend reads %d", r.hdr, fs.reads)
	}
	req[1] = udpfs.DreadFPage
	r = s.execute(p, req, nil)
	if r.hdr[1] != udpfs.DreadFPage|udpfs.DreadFEOF || int32(le.Uint32(r.hdr[4:])) != 0 {
		t.Fatalf("end of directory: %x", r.hdr)
	}
}
