package fs

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"
)

func TestVMCTemplate(t *testing.T) {
	be, root := historyBackend(t, 3, WithVMCTemplate("shared.bin"))
	shared := bytes.Repeat([]byte{0xAB}, 4096)
	if err := os.WriteFile(filepath.Join(root, "VMC", "shared.bin"), shared, 0644); err != nil {
		t.Fatal(err)
	}

	// A read-only open of a missing game card creates it from the template
	h, st, err := be.Open("VMC/SLUS_214.47_0.bin", os.O_RDONLY, false)
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	be.Close(h)
	if st.Size != uint32(len(shared)) {
		t.Fatalf("size = %d", st.Size)
	}
	if b, _ := os.ReadFile(filepath.Join(root, "VMC", "SLUS_214.47_0.bin")); !bytes.Equal(b, shared) {
		t.Fatal("card isn't a copy of the template")
	}
	// No history copy of a card that was just made from the template
	openRW(t, be, "VMC/SCUS_971.99_0.bin", os.O_RDWR)
	if h := historyFiles(t, root, "SCUS_971.99_0.bin"); len(h) != 0 {
		t.Fatalf("history of a new card: %v", h)
	}
	// No temporary file left behind
	entries, _ := os.ReadDir(filepath.Join(root, "VMC"))
	if len(entries) != 3 {
		t.Fatalf("VMC = %v", entries)
	}

	// An existing card is left alone
	if err := os.WriteFile(filepath.Join(root, "VMC", "SLUS_214.47_0.bin"), []byte("saves"), 0644); err != nil {
		t.Fatal(err)
	}
	openRW(t, be, "VMC/SLUS_214.47_0.bin", os.O_RDONLY)
	if b, _ := os.ReadFile(filepath.Join(root, "VMC", "SLUS_214.47_0.bin")); string(b) != "saves" {
		t.Fatalf("existing card replaced: %q", b)
	}

	// Templates apply to game card names under VMC.
	for _, p := range []string{"VMC/other.bin", "VMC/slus_999.99_0.bin", "nhddl/SLUS_214.47_0.bin"} {
		if h, _, err := be.Open(p, os.O_RDONLY, false); err == nil {
			be.Close(h)
			t.Errorf("%s was created", p)
		}
	}
}

func TestProfileVMCCardCreation(t *testing.T) {
	be, root := historyBackend(t, 3, WithVMCTemplate("template.bin"))
	if err := os.Mkdir(filepath.Join(root, "VMC", "alice"), 0755); err != nil {
		t.Fatal(err)
	}
	for path, content := range map[string]string{
		"VMC/shared.bin":         "shared saves",
		"VMC/SLUS_214.47_0.bin":  "game saves",
		"VMC/template.bin":       "top-level template",
		"VMC/alice/template.bin": "profile template",
	} {
		if err := os.WriteFile(filepath.Join(root, path), []byte(content), 0644); err != nil {
			t.Fatal(err)
		}
	}
	for path, want := range map[string]string{
		"VMC/guests/00-15-c1-00-00-0a/shared.bin": "shared saves",
		"VMC/alice/SLUS_214.47_0.bin":             "game saves",
		"VMC/alice/SCUS_971.99_0.bin":             "profile template",
		"VMC/bob/SCUS_971.99_0.bin":               "top-level template",
	} {
		openRW(t, be, path, os.O_RDWR)
		got, err := os.ReadFile(filepath.Join(root, path))
		if err != nil || string(got) != want {
			t.Errorf("%s = %q, want %q, err %v", path, got, want, err)
		}
		if h := historyFiles(t, root, path[len("VMC/"):]); len(h) != 0 {
			t.Errorf("history of new %s: %v", path, h)
		}
	}
	if got := be.Stats().CardsCreated; got != 4 {
		t.Errorf("CardsCreated = %d, want 4", got)
	}
}

func TestVMCTemplateMissing(t *testing.T) {
	be, root := historyBackend(t, 0, WithVMCTemplate("shared.bin"))
	if _, _, err := be.Open("VMC/SLUS_214.47_0.bin", os.O_RDONLY, false); err == nil {
		t.Fatal("opened a card with no template")
	}
	entries, _ := os.ReadDir(filepath.Join(root, "VMC"))
	if len(entries) != 0 {
		t.Fatalf("VMC = %v", entries)
	}
}

func TestVMCTemplateOff(t *testing.T) {
	be, root := historyBackend(t, 0)
	if err := os.WriteFile(filepath.Join(root, "VMC", "shared.bin"), []byte("x"), 0644); err != nil {
		t.Fatal(err)
	}
	if _, _, err := be.Open("VMC/SLUS_214.47_0.bin", os.O_RDONLY, false); err == nil {
		t.Fatal("card created while off")
	}
}
