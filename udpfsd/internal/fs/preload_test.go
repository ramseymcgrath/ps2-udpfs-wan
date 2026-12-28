package fs

import (
	"bytes"
	"encoding/binary"
	"errors"
	"os"
	"path/filepath"
	"testing"
)

func never() bool { return false }

// preloadBackend serves files, with mem bytes of memory available.
func preloadBackend(t *testing.T, mem int64, files map[string][]byte) *Backend {
	t.Helper()
	root := t.TempDir()
	for name, data := range files {
		if err := os.WriteFile(filepath.Join(root, name), data, 0o644); err != nil {
			t.Fatal(err)
		}
	}
	be, err := NewBackend(WithFSRoot(root), WithCompression())
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(be.Shutdown)
	be.memAvailable = func() (int64, bool) { return mem, true }
	return be
}

func openHandle(t *testing.T, be *Backend, path string, flag int) int32 {
	t.Helper()
	h, _, err := be.Open(path, flag, false)
	if err != nil || h <= 0 {
		t.Fatalf("open %s: handle %d, %v", path, h, err)
	}
	return h
}

func TestPreloadReadsWholeFile(t *testing.T) {
	const size = 2*preloadChunk + 100
	be := preloadBackend(t, 1<<30, map[string][]byte{"game.iso": make([]byte, size)})
	n, err := be.Preload(openHandle(t, be, "game.iso", os.O_RDONLY), false, never)
	if n != size || err != nil {
		t.Fatalf("read %d bytes, %v, want %d", n, err, size)
	}
}

func TestPreloadStops(t *testing.T) {
	be := preloadBackend(t, 1<<30, map[string][]byte{"game.iso": make([]byte, 5*preloadChunk)})
	checks := 0
	n, err := be.Preload(openHandle(t, be, "game.iso", os.O_RDONLY), false, func() bool {
		checks++
		return checks > 2
	})
	if n != 2*preloadChunk || err != nil {
		t.Fatalf("read %d bytes, %v, want %d", n, err, 2*preloadChunk)
	}
}

func TestPreloadSkipsFileOverHalfTheMemory(t *testing.T) {
	be := preloadBackend(t, 2000, map[string][]byte{"fits.iso": make([]byte, 1000), "big.iso": make([]byte, 1001)})
	if n, err := be.Preload(openHandle(t, be, "fits.iso", os.O_RDONLY), false, never); n != 1000 || err != nil {
		t.Errorf("fits.iso: read %d bytes, %v", n, err)
	}
	if n, err := be.Preload(openHandle(t, be, "big.iso", os.O_RDONLY), false, never); n != 0 || err != nil {
		t.Errorf("big.iso: read %d bytes, %v, want it skipped", n, err)
	}
}

// ZFS's cache doesn't count as available memory, so a preloaded file can
// itself bring that below the limit.
func TestPreloadAgainWithLessMemory(t *testing.T) {
	be := preloadBackend(t, 1000, map[string][]byte{"game.iso": make([]byte, 1000)})
	if n, err := be.Preload(openHandle(t, be, "game.iso", os.O_RDONLY), true, never); n != 1000 || err != nil {
		t.Fatalf("read %d bytes, %v", n, err)
	}
}

// Not every system says how much memory it has. The file is read then: it
// only goes to the OS's cache.
func TestPreloadWithUnknownMemory(t *testing.T) {
	be := preloadBackend(t, 0, map[string][]byte{"game.iso": make([]byte, 1000)})
	be.memAvailable = func() (int64, bool) { return 0, false }
	if n, err := be.Preload(openHandle(t, be, "game.iso", os.O_RDONLY), false, never); n != 1000 || err != nil {
		t.Fatalf("read %d bytes, %v", n, err)
	}
}

func TestPreloadLeavesOutWritableFiles(t *testing.T) {
	be := preloadBackend(t, 1<<30, map[string][]byte{"card.bin": make([]byte, 1000)})
	n, err := be.Preload(openHandle(t, be, "card.bin", os.O_RDWR), false, never)
	if n != 0 || !errors.Is(err, os.ErrInvalid) {
		t.Fatalf("read %d bytes, %v, want ErrInvalid", n, err)
	}
}

// A compressed image is read as it is on disk, not decompressed.
func TestPreloadCompressedImage(t *testing.T) {
	// A CSO with one stored block of 2048 bytes.
	var cso bytes.Buffer
	cso.WriteString("CISO")
	le := binary.LittleEndian
	cso.Write(le.AppendUint32(nil, 24))
	cso.Write(le.AppendUint64(nil, 2048))
	cso.Write(le.AppendUint32(nil, 2048))
	cso.Write([]byte{1, 0, 0, 0})
	cso.Write(le.AppendUint32(nil, 32|1<<31))
	cso.Write(le.AppendUint32(nil, 32+2048))
	cso.Write(make([]byte, 2048))
	be := preloadBackend(t, 1<<30, map[string][]byte{"game.cso": cso.Bytes()})
	n, err := be.Preload(openHandle(t, be, "game.cso.iso", os.O_RDONLY), false, never)
	if n != int64(cso.Len()) || err != nil {
		t.Fatalf("read %d bytes, %v, want %d", n, err, cso.Len())
	}
}

func TestParseMemAvailable(t *testing.T) {
	const meminfo = "MemTotal:       65787876 kB\nMemFree:         1000 kB\nMemAvailable:   46137344 kB\nBuffers:  12 kB\n"
	if n, ok := parseMemAvailable([]byte(meminfo)); n != 46137344<<10 || !ok {
		t.Errorf("got %d, %v", n, ok)
	}
	for _, bad := range []string{"", "MemTotal: 1 kB\n", "MemAvailable:\n", "MemAvailable: x kB\n"} {
		if n, ok := parseMemAvailable([]byte(bad)); ok {
			t.Errorf("%q: got %d", bad, n)
		}
	}
}
