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

func TestBwriteErasesVMCBlock(t *testing.T) {
	const (
		sectorSize = 512
		blockPages = 16
		blockStart = blockPages
		blockSize  = blockPages * sectorSize
	)
	e := newEnv(t, Config{})
	if err := os.Mkdir(filepath.Join(e.root, "VMC"), 0755); err != nil {
		t.Fatal(err)
	}
	const blockCard = "VMC/SLUS_204.97_0.bin"
	const pageCard = "VMC/SLUS_204.97_1.bin"
	original := randBytes(217, 3*blockSize)
	e.file(t, blockCard, original)
	e.file(t, pageCard, original)
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x2002, udpfs2client.Options{})
	blockHandle, err := c.Open(blockCard, udpfs.Flag_ReadWrite)
	if err != nil {
		t.Fatal(err)
	}
	pageHandle, err := c.Open(pageCard, udpfs.Flag_ReadWrite)
	if err != nil {
		t.Fatal(err)
	}
	bwrite := func(h udpfs2client.Handle, sector uint32, count uint16, data []byte) {
		t.Helper()
		hdr := make([]byte, 16)
		hdr[0] = byte(udpfs.MsgBwriteReq)
		le.PutUint16(hdr[2:], count)
		u32(hdr, 4, uint32(h))
		u32(hdr, 8, sector)
		reply, _, err := c.Raw(hdr, data, 0)
		if err != nil {
			t.Fatalf("BWRITE at sector %d with count %d: %v", sector, count, err)
		}
		if len(reply) != 8 || reply[0] != byte(udpfs.MsgWriteDone) || le.Uint32(reply[4:]) != uint32(len(data)) {
			t.Fatalf("BWRITE at sector %d: reply %x, want WRITE_DONE with result %d", sector, reply, len(data))
		}
	}

	block := bytes.Repeat([]byte{0xFF}, blockSize)
	before := e.srv.Stats().WritesApplied
	bwrite(blockHandle, blockStart, blockPages, block)
	if applied := e.srv.Stats().WritesApplied - before; applied != 1 {
		t.Fatalf("applied %d block writes, want 1", applied)
	}
	for i := uint32(0); i < blockPages; i++ {
		bwrite(pageHandle, blockStart+i, 1, block[:sectorSize])
	}

	got, err := os.ReadFile(filepath.Join(e.root, blockCard))
	if err != nil {
		t.Fatal(err)
	}
	pageWrites, err := os.ReadFile(filepath.Join(e.root, pageCard))
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(got, pageWrites) {
		t.Fatal("block and page writes produced different card images")
	}
	copy(original[blockStart*sectorSize:], block)
	if !bytes.Equal(got, original) {
		t.Fatal("card image differs from the expected erased image")
	}
}
