package fs

import (
	"bytes"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"sync"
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

	// Only game card names in VMC
	for _, p := range []string{"VMC/other.bin", "VMC/slus_999.99_0.bin", "nhddl/SLUS_214.47_0.bin", "VMC/sub/SLUS_214.47_0.bin"} {
		if h, _, err := be.Open(p, os.O_RDONLY, false); err == nil {
			be.Close(h)
			t.Errorf("%s was created", p)
		}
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

const gameCard = "VMC/SLUS_214.47_0.bin"

// templateBackend has a template and, unless it is "", a game card.
func templateBackend(t *testing.T, card string, opts ...BackendOptFunc) (*Backend, string) {
	t.Helper()
	be, root := historyBackend(t, 3, append(opts, WithVMCTemplate("shared.bin"))...)
	if err := os.WriteFile(filepath.Join(root, "VMC", "shared.bin"), []byte("template"), 0644); err != nil {
		t.Fatal(err)
	}
	if card != "" {
		if err := os.WriteFile(filepath.Join(root, gameCard), []byte(card), 0644); err != nil {
			t.Fatal(err)
		}
	}
	return be, root
}

// statErrorRoot fails the first Stat of a file, like a network mount might.
type statErrorRoot struct {
	rootFS
	name string
}

func (r *statErrorRoot) Stat(name string) (os.FileInfo, error) {
	if name == r.name {
		r.name = ""
		return nil, &os.PathError{Op: "stat", Path: name, Err: errors.New("input/output error")}
	}
	return r.rootFS.Stat(name)
}

// A card the server can't stat isn't missing, so the template must not replace it.
func TestVMCTemplateKeepsUnreadableCard(t *testing.T) {
	be, root := templateBackend(t, "saves")
	be.root = &statErrorRoot{be.root, filepath.FromSlash(gameCard)}
	be.Open(gameCard, os.O_RDWR, false)
	if b, _ := os.ReadFile(filepath.Join(root, gameCard)); string(b) != "saves" {
		t.Fatalf("card = %q", b)
	}
}

// Nor may it replace a symlink, even one whose target is missing.
func TestVMCTemplateKeepsSymlink(t *testing.T) {
	for _, target := range []string{filepath.Join(t.TempDir(), "outside.bin"), "missing.bin"} {
		be, root := templateBackend(t, "")
		if filepath.IsAbs(target) {
			if err := os.WriteFile(target, []byte("saves"), 0644); err != nil {
				t.Fatal(err)
			}
		}
		if err := os.Symlink(target, filepath.Join(root, gameCard)); err != nil {
			t.Skip(err)
		}
		be.Open(gameCard, os.O_RDWR, false)
		if st, err := os.Lstat(filepath.Join(root, gameCard)); err != nil || st.Mode()&os.ModeSymlink == 0 {
			t.Errorf("symlink to %s was replaced", target)
		}
	}
}

func TestVMCTemplateNeedsWritableCard(t *testing.T) {
	onlyNHDDL := func(s *Backend) { s.writable = []string{"nhddl"} }
	for name, opt := range map[string]BackendOptFunc{"read-only": WithReadOnly(), "not in -writable": onlyNHDDL} {
		be, root := templateBackend(t, "", opt)
		if _, _, err := be.Open(gameCard, os.O_RDONLY, false); !errors.Is(err, os.ErrNotExist) {
			t.Errorf("%s: open: %v", name, err)
		}
		if _, err := os.Lstat(filepath.Join(root, gameCard)); err == nil {
			t.Errorf("%s: card was created", name)
		}
	}
}

// Two consoles can open the same missing card at once. Both must get it.
func TestVMCTemplateConcurrentOpen(t *testing.T) {
	be, root := historyBackend(t, 0, WithVMCTemplate("shared.bin"))
	t.Cleanup(be.Shutdown)
	putCard(t, root, "VMC/shared.bin", bytes.Repeat([]byte{0xAB}, 1<<16))
	for i := range 20 {
		name := fmt.Sprintf("VMC/SLUS_200.%02d_0.bin", i)
		var wg sync.WaitGroup
		start := make(chan struct{})
		for range 8 {
			wg.Add(1)
			go func() {
				defer wg.Done()
				<-start
				h, st, err := be.Open(name, os.O_RDONLY, false)
				if err != nil || st.Size != 1<<16 {
					t.Errorf("open %s: size %d, %v", name, st.Size, err)
					return
				}
				be.Close(h)
			}()
		}
		close(start)
		wg.Wait()
	}
}
