package fs

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"
	"time"
)

func historyBackend(t *testing.T, keep int, opts ...BackendOptFunc) (*Backend, string) {
	t.Helper()
	root := t.TempDir()
	for _, d := range []string{"VMC", "nhddl"} {
		if err := os.Mkdir(filepath.Join(root, d), 0755); err != nil {
			t.Fatal(err)
		}
	}
	be, err := NewBackend(append([]BackendOptFunc{WithFSRoot(root), WithWritablePaths([]string{"VMC", "nhddl"}), WithVMCHistory(keep)}, opts...)...)
	if err != nil {
		t.Fatal(err)
	}
	return be, root
}

func historyFiles(t *testing.T, root, card string) []string {
	t.Helper()
	entries, err := os.ReadDir(filepath.Join(root, HistoryDir, card))
	if err != nil {
		if os.IsNotExist(err) {
			return nil
		}
		t.Fatal(err)
	}
	var out []string
	for _, e := range entries {
		out = append(out, e.Name())
	}
	return out
}

func openRW(t *testing.T, be *Backend, path string, flag int) {
	t.Helper()
	h, _, err := be.Open(path, flag, false)
	if err != nil {
		t.Fatalf("open %s: %v", path, err)
	}
	be.Close(h)
}

func TestVMCHistory(t *testing.T) {
	be, root := historyBackend(t, 2)
	card := filepath.Join(root, "VMC", "SLUS_123.45_0.bin")

	// Creating a card: nothing to keep yet
	openRW(t, be, "VMC/SLUS_123.45_0.bin", os.O_RDWR|os.O_CREATE)
	if h := historyFiles(t, root, "SLUS_123.45_0.bin"); len(h) != 0 {
		t.Fatalf("history after create: %v", h)
	}

	// Each write open of a changed card keeps a copy. Reads never do
	base := time.Date(2026, 12, 11, 20, 0, 0, 0, time.UTC)
	for i, content := range []string{"one", "one", "two", "three"} {
		if err := os.WriteFile(card, []byte(content), 0644); err != nil {
			t.Fatal(err)
		}
		be.snapshotVMC(card, base.Add(time.Duration(i)*time.Minute))
		openRW(t, be, "VMC/SLUS_123.45_0.bin", os.O_RDONLY)
	}
	h := historyFiles(t, root, "SLUS_123.45_0.bin")
	// "one" twice is one copy, and keep 2 drops it
	want := []string{"20261211-200200.bin", "20261211-200300.bin"}
	if len(h) != 2 || h[0] != want[0] || h[1] != want[1] {
		t.Fatalf("history = %v, want %v", h, want)
	}
	if b, _ := os.ReadFile(filepath.Join(root, HistoryDir, "SLUS_123.45_0.bin", h[1])); !bytes.Equal(b, []byte("three")) {
		t.Fatalf("newest copy = %q", b)
	}

	// Through Open: the copy is taken before the client can change the card
	if err := os.WriteFile(card, []byte("four"), 0644); err != nil {
		t.Fatal(err)
	}
	openRW(t, be, "VMC/SLUS_123.45_0.bin", os.O_RDWR)
	h = historyFiles(t, root, "SLUS_123.45_0.bin")
	if len(h) != 2 {
		t.Fatalf("history after open = %v", h)
	}
	if b, _ := os.ReadFile(filepath.Join(root, HistoryDir, "SLUS_123.45_0.bin", h[1])); !bytes.Equal(b, []byte("four")) {
		t.Fatalf("copy taken on open = %q", b)
	}

	// Only cards under VMC.
	if err := os.WriteFile(filepath.Join(root, "nhddl", "lastTitle.bin"), []byte("x"), 0644); err != nil {
		t.Fatal(err)
	}
	openRW(t, be, "nhddl/lastTitle.bin", os.O_RDWR)
	if h := historyFiles(t, root, "lastTitle.bin"); len(h) != 0 {
		t.Fatalf("nhddl file kept: %v", h)
	}

	// Clients can't touch the history
	if _, _, err := be.Open(HistoryDir+"/SLUS_123.45_0.bin/"+h[0], os.O_RDWR, false); err == nil {
		t.Fatal("history writable by clients")
	}
}

func TestProfileVMCHistory(t *testing.T) {
	be, root := historyBackend(t, 2)
	for card, want := range map[string]string{
		"alice/SLUS_123.45_0.bin":                    "alice saves",
		"guests/00-15-c1-00-00-0a/SLUS_123.45_0.bin": "guest saves",
	} {
		path := filepath.Join("VMC", card)
		full := filepath.Join(root, path)
		if err := os.MkdirAll(filepath.Dir(full), 0755); err != nil {
			t.Fatal(err)
		}
		if err := os.WriteFile(full, []byte(want), 0644); err != nil {
			t.Fatal(err)
		}
		openRW(t, be, path, os.O_RDWR)
		h := historyFiles(t, root, card)
		if len(h) != 1 {
			t.Fatalf("history of %s = %v", card, h)
		}
		got, err := os.ReadFile(filepath.Join(root, HistoryDir, card, h[0]))
		if err != nil || string(got) != want {
			t.Errorf("history of %s = %q, want %q, err %v", card, got, want, err)
		}
	}
	if h := historyFiles(t, root, "SLUS_123.45_0.bin"); len(h) != 0 {
		t.Fatalf("top-level history = %v", h)
	}
}

func TestVMCHistoryOff(t *testing.T) {
	be, root := historyBackend(t, 0)
	if err := os.WriteFile(filepath.Join(root, "VMC", "a.bin"), []byte("a"), 0644); err != nil {
		t.Fatal(err)
	}
	openRW(t, be, "VMC/a.bin", os.O_RDWR)
	if _, err := os.Stat(filepath.Join(root, HistoryDir)); !os.IsNotExist(err) {
		t.Fatalf("history made while off: %v", err)
	}
}

func TestVMCHistoryBeforeBlockWrite(t *testing.T) {
	be, root := historyBackend(t, 2)
	const name = "SLUS_123.45_0.bin"
	const path = "VMC/" + name
	const blockSize = 16 * 512
	card := filepath.Join(root, path)
	original := bytes.Repeat([]byte{0x5A}, 2*blockSize)
	if err := os.WriteFile(card, original, 0644); err != nil {
		t.Fatal(err)
	}
	h, _, err := be.Open(path, os.O_RDWR, false)
	if err != nil {
		t.Fatal(err)
	}
	defer be.Close(h)
	block := bytes.Repeat([]byte{0xFF}, blockSize)
	if n, err := be.WriteAt(h, blockSize, block); n != len(block) || err != nil {
		t.Fatalf("block write: wrote %d bytes, want %d: %v", n, len(block), err)
	}
	versions := historyFiles(t, root, name)
	if len(versions) != 1 {
		t.Fatalf("history = %v, want one snapshot", versions)
	}
	snapshot, err := os.ReadFile(filepath.Join(root, HistoryDir, name, versions[0]))
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(snapshot, original) {
		t.Fatal("snapshot differs from the original card image")
	}
	got, err := os.ReadFile(card)
	if err != nil {
		t.Fatal(err)
	}
	copy(original[blockSize:], block)
	if !bytes.Equal(got, original) {
		t.Fatal("card image differs from the expected erased image")
	}
}

func TestVMCHistoryFollowSymlinks(t *testing.T) {
	be, root := historyBackend(t, 3, WithFollowSymlinks())
	if err := os.WriteFile(filepath.Join(root, "VMC", "a.bin"), []byte("a"), 0644); err != nil {
		t.Fatal(err)
	}
	openRW(t, be, "VMC/a.bin", os.O_RDWR)
	if h := historyFiles(t, root, "a.bin"); len(h) != 1 {
		t.Fatalf("history = %v", h)
	}
}
