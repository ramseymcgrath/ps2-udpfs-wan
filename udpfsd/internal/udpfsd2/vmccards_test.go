package udpfsd2

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"

	"github.com/pcm720/udpfsd/internal/fs"
	"github.com/pcm720/udpfsd/udpfs"
	"github.com/pcm720/udpfsd/udpfs2client"
)

// A client that opens a missing per-game card for reading and writing, as
// NHDDL does before a launch, gets a copy of the template.
func TestOpenCreatesGameCard(t *testing.T) {
	root := t.TempDir()
	if err := os.Mkdir(filepath.Join(root, "VMC"), 0755); err != nil {
		t.Fatal(err)
	}
	shared := bytes.Repeat([]byte{0x5A}, 8192)
	if err := os.WriteFile(filepath.Join(root, "VMC", "shared.bin"), shared, 0644); err != nil {
		t.Fatal(err)
	}
	be, err := fs.NewBackend(fs.WithFSRoot(root), fs.WithWritablePaths([]string{"VMC"}),
		fs.WithVMCTemplate("shared.bin"), fs.WithVMCHistory(3))
	if err != nil {
		t.Fatal(err)
	}
	srv, err := New(Config{FS: be, AuthFailLimit: -1, DiscoveryAddr: "127.0.0.1:0", DataAddr: "127.0.0.1:0"})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(srv.Close)
	c := dial(t, srv.DiscoveryAddr().String(), 0x2001, udpfs2client.Options{})

	for _, path := range []string{"/VMC/SLUS_204.97_0.bin", "VMC/SLUS_212.69_0.bin"} {
		h, err := c.Open(path, udpfs.Flag_ReadWrite)
		if err != nil {
			t.Fatalf("open %s: %v", path, err)
		}
		if err := c.CloseFile(h); err != nil {
			t.Fatal(err)
		}
		got, err := os.ReadFile(filepath.Join(root, path))
		if err != nil || !bytes.Equal(got, shared) {
			t.Fatalf("%s isn't a copy of the template: %v", path, err)
		}
	}
}
