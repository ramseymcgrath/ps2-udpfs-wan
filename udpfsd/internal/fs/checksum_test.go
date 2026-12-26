package fs

import (
	"crypto/sha256"
	"fmt"
	"os"
	"path/filepath"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/udpfs"
)

func pollChecksum(t *testing.T, be *Backend, path string) (int32, error) {
	t.Helper()
	path = "/" + ChecksumPath + "/" + path
	if _, _, err := be.Open(path, os.O_RDONLY, false); udpfs.ErrnoOf(err) != udpfs.EAGAIN {
		t.Fatalf("first open of %s: got %v, want EAGAIN", path, err)
	}
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		h, st, err := be.Open(path, os.O_RDONLY, false)
		if udpfs.ErrnoOf(err) != udpfs.EAGAIN {
			if err == nil && st.Size != 65 {
				t.Fatalf("checksum size = %d, want 65", st.Size)
			}
			return h, err
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("timed out waiting for %s", path)
	return 0, nil
}

func checkChecksum(t *testing.T, be *Backend, path string, data []byte) {
	t.Helper()
	h, err := pollChecksum(t, be, path)
	if err != nil {
		t.Fatal(err)
	}
	defer be.Close(h)
	_, got, err := be.Read(h, 128, make([]byte, 128))
	want := fmt.Sprintf("%x\n", sha256.Sum256(data))
	if err != nil || string(got) != want {
		t.Fatalf("checksum of %s = %q, %v, want %q", path, got, err, want)
	}
	if err := be.WriteStart(h); !os.IsPermission(err) {
		t.Fatalf("write to checksum: %v", err)
	}
}

func TestChecksum(t *testing.T) {
	be, root := writableBackend(t)
	defer be.Shutdown()
	const path = "DVD/game.iso"
	checkChecksum(t, be, path, []byte("game"))
	h, _, err := be.Open(ChecksumPath+"/"+path, os.O_RDONLY, false)
	if err != nil {
		t.Fatalf("cached open: %v", err)
	}
	be.Close(h)

	file := filepath.Join(root, path)
	if err := os.WriteFile(file, []byte("edit"), 0644); err != nil {
		t.Fatal(err)
	}
	mtime := time.Now().Add(time.Hour)
	if err := os.Chtimes(file, mtime, mtime); err != nil {
		t.Fatal(err)
	}
	checkChecksum(t, be, path, []byte("edit"))
	if got := be.Stats().HashesDone; got != 2 {
		t.Fatalf("computed %d hashes, want 2", got)
	}
}

func TestChecksumRefused(t *testing.T) {
	be, root := writableBackend(t)
	defer be.Shutdown()
	const prefix = "/" + ChecksumPath + "/"
	if _, _, err := be.Open(prefix+"missing", os.O_RDONLY, false); udpfs.ErrnoOf(err) != udpfs.ENOENT {
		t.Fatalf("missing file: %v", err)
	}
	if _, _, err := be.Open(prefix+"DVD/game.iso", os.O_WRONLY, false); !os.IsPermission(err) {
		t.Fatalf("write open: %v", err)
	}
	if _, _, err := be.Open(prefix+"DVD", os.O_RDONLY, false); err == nil {
		t.Fatal("accepted directory")
	}
	if err := os.Mkdir(filepath.Join(root, ChecksumPath), 0755); err != nil {
		t.Fatal(err)
	}
	entries, err := be.readDir(root)
	if err != nil {
		t.Fatal(err)
	}
	for _, e := range entries {
		if e.Name() == ChecksumPath {
			t.Fatal("listed reserved name")
		}
	}
}

func TestChecksumSymlinks(t *testing.T) {
	be, _, _ := symlinkRoot(t)
	for _, path := range []string{"DVD/x.txt", "DVD/linked.cso.iso", "../outside"} {
		if _, _, err := be.Open(ChecksumPath+"/"+path, os.O_RDONLY, false); udpfs.ErrnoOf(err) != udpfs.ENOENT {
			t.Fatalf("open %s: got %v, want ENOENT", path, err)
		}
	}
	checkChecksum(t, be, "DVD/inside/ok.txt", []byte("inside"))
	follow, _, _ := symlinkRoot(t, WithFollowSymlinks())
	checkChecksum(t, follow, "DVD/x.txt", []byte("host secret"))
}

func TestChecksumCompressed(t *testing.T) {
	root := filepath.Join("compression", "test")
	be, err := NewBackend(WithFSRoot(root), WithCompression())
	if err != nil {
		t.Fatal(err)
	}
	defer be.Shutdown()
	for path, fixture := range map[string]string{"test.cso": "test.cso", "test.cso.iso": "test.iso"} {
		data, err := os.ReadFile(filepath.Join(root, fixture))
		if err != nil {
			t.Fatal(err)
		}
		checkChecksum(t, be, path, data)
	}
}

func TestChecksumRetry(t *testing.T) {
	root := t.TempDir()
	if err := os.WriteFile(filepath.Join(root, "bad.cso"), make([]byte, 64), 0644); err != nil {
		t.Fatal(err)
	}
	be, err := NewBackend(WithFSRoot(root), WithCompression())
	if err != nil {
		t.Fatal(err)
	}
	defer be.Shutdown()
	for range 2 {
		if _, err := pollChecksum(t, be, "bad.cso.iso"); udpfs.ErrnoOf(err) != udpfs.EIO {
			t.Fatalf("bad image: got %v, want EIO", err)
		}
	}
}
