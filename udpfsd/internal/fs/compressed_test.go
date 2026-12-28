package fs

import (
	"bytes"
	"encoding/binary"
	"os"
	"path/filepath"
	"testing"
)

// csoImage is a CSO of data with every 2048-byte block stored as it is.
func csoImage(data []byte) []byte {
	const block, plain = 2048, 0x80000000
	blocks := len(data) / block
	var b bytes.Buffer
	b.WriteString("CISO")
	binary.Write(&b, binary.LittleEndian, uint32(24))
	binary.Write(&b, binary.LittleEndian, uint64(len(data)))
	binary.Write(&b, binary.LittleEndian, uint32(block))
	b.Write([]byte{1, 0, 0, 0})
	body := 24 + 4*(blocks+1)
	for i := 0; i <= blocks; i++ {
		binary.Write(&b, binary.LittleEndian, uint32(body+i*block)|plain)
	}
	b.Write(data)
	return b.Bytes()
}

// The v2 client takes a file's size from the OPEN reply, and the server shares
// a handle only while HandleIsCurrent says the path still names its file.
func TestCompressedImageSize(t *testing.T) {
	root := t.TempDir()
	data := bytes.Repeat([]byte{0x42}, 8*2048)
	image := filepath.Join(root, "game.cso")
	if err := os.WriteFile(image, csoImage(data), 0o644); err != nil {
		t.Fatal(err)
	}
	be, err := NewBackend(WithFSRoot(root), WithCompression())
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(be.Shutdown)

	h, st, err := be.Open("game.cso.iso", os.O_RDONLY, false)
	if err != nil || h <= 0 {
		t.Fatalf("open: %d %v", h, err)
	}
	if st.Size != uint32(len(data)) {
		t.Errorf("OPEN size = %d, want %d", st.Size, len(data))
	}
	got := make([]byte, len(data))
	if n, err := be.ReadAt(h, 0, got); err != nil || n != len(data) || !bytes.Equal(got, data) {
		t.Errorf("read %d bytes: %v", n, err)
	}
	if st, err := be.Getstat("game.cso.iso"); err != nil || st.Size != uint32(len(data)) {
		t.Errorf("GETSTAT = %d, %v, want size %d", st.Size, err, len(data))
	}
	if !be.HandleIsCurrent(h, "game.cso.iso") {
		t.Error("handle on an unchanged image isn't current")
	}

	tmp := filepath.Join(root, "new")
	if err := os.WriteFile(tmp, csoImage(data[:4*2048]), 0o644); err != nil {
		t.Fatal(err)
	}
	if err := os.Rename(tmp, image); err != nil {
		t.Fatal(err)
	}
	if be.HandleIsCurrent(h, "game.cso.iso") {
		t.Error("handle on a replaced image is still current")
	}
}

// DREAD must list an image under the name OPEN serves it as, whatever the case
// of its extension.
func TestUpperCaseImageListed(t *testing.T) {
	root := t.TempDir()
	if err := os.WriteFile(filepath.Join(root, "UPPER.CSO"), csoImage(make([]byte, 2048)), 0o644); err != nil {
		t.Fatal(err)
	}
	be, err := NewBackend(WithFSRoot(root), WithCompression())
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(be.Shutdown)
	d, _, err := be.Open("", os.O_RDONLY, true)
	if err != nil || d <= 0 {
		t.Fatal(d, err)
	}
	ok, name, st, err := be.Dread(d)
	if !ok || err != nil || name != "UPPER.CSO.iso" || st.Size != 2048 {
		t.Fatalf("listed %q, size %d (%v, %v)", name, st.Size, ok, err)
	}
}
