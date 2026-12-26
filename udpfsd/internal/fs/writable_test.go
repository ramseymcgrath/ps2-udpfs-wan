package fs

import (
	"errors"
	"os"
	"path/filepath"
	"testing"
)

func writableBackend(t *testing.T, dirs ...string) (*Backend, string) {
	t.Helper()
	root := t.TempDir()
	for _, d := range []string{"DVD", "VMC", "VMCX"} {
		if err := os.Mkdir(filepath.Join(root, d), 0755); err != nil {
			t.Fatal(err)
		}
	}
	if err := os.WriteFile(filepath.Join(root, "DVD", "game.iso"), []byte("game"), 0644); err != nil {
		t.Fatal(err)
	}
	be, err := NewBackend(WithFSRoot(root), WithWritablePaths(dirs))
	if err != nil {
		t.Fatal(err)
	}
	return be, root
}

func TestWritablePaths(t *testing.T) {
	be, root := writableBackend(t, "VMC", " nhddl ")
	denied := func(what string, err error) {
		t.Helper()
		if !errors.Is(err, os.ErrPermission) {
			t.Fatalf("%s: got %v, want permission denied", what, err)
		}
	}
	// Reading is unaffected
	h, _, err := be.Open("DVD/game.iso", os.O_RDONLY, false)
	if err != nil {
		t.Fatalf("read open: %v", err)
	}
	be.Close(h)

	// Outside the writable directories: no write, create, truncate, remove
	_, _, err = be.Open("DVD/game.iso", os.O_RDWR, false)
	denied("open for writing", err)
	_, _, err = be.Open("DVD/game.iso", os.O_RDONLY|os.O_TRUNC, false)
	denied("truncate", err)
	_, _, err = be.Open("DVD/new.iso", os.O_RDONLY|os.O_CREATE, false)
	denied("create with a read-only mode", err)
	_, _, err = be.Open("new/dir/file", os.O_RDWR|os.O_CREATE, false)
	denied("create with new directories", err)
	denied("remove", be.Remove("DVD/game.iso"))
	denied("rmdir", be.Rmdir("DVD"))
	denied("mkdir", be.Mkdir("CFG"))
	// Not by a path that only starts like, or climbs out of, a writable one
	_, _, err = be.Open("VMCX/a.bin", os.O_RDWR|os.O_CREATE, false)
	denied("VMCX is not VMC", err)
	_, _, err = be.Open("VMC/../DVD/game.iso", os.O_RDWR, false)
	denied("../ out of VMC", err)
	_, _, err = be.Open("VMC\\..\\DVD\\game.iso", os.O_RDWR, false)
	denied("..\\ out of VMC", err)
	// The writable directory itself stays
	denied("rmdir VMC", be.Rmdir("VMC"))
	denied("remove VMC", be.Remove("VMC"))
	for _, p := range []string{"DVD/new.iso", "new", "CFG", "VMCX/a.bin"} {
		if _, err := os.Stat(filepath.Join(root, p)); err == nil {
			t.Fatalf("%s was created", p)
		}
	}
	if b, _ := os.ReadFile(filepath.Join(root, "DVD", "game.iso")); string(b) != "game" {
		t.Fatalf("game.iso changed: %q", b)
	}

	// Inside: everything works, also in a directory made on demand
	h, _, err = be.Open("VMC/card.bin", os.O_RDWR|os.O_CREATE, false)
	if err != nil {
		t.Fatalf("create in VMC: %v", err)
	}
	if _, err := be.WriteAt(h, 0, []byte("save")); err != nil {
		t.Fatalf("write in VMC: %v", err)
	}
	be.Close(h)
	if b, _ := os.ReadFile(filepath.Join(root, "VMC", "card.bin")); string(b) != "save" {
		t.Fatalf("card.bin = %q", b)
	}
	if err := be.Mkdir("VMC/sub"); err != nil {
		t.Fatalf("mkdir in VMC: %v", err)
	}
	if err := be.Rmdir("VMC/sub"); err != nil {
		t.Fatalf("rmdir in VMC: %v", err)
	}
	h, _, err = be.Open("nhddl/last.txt", os.O_WRONLY|os.O_CREATE, false) // nhddl/ does not exist yet
	if err != nil {
		t.Fatalf("create in a writable directory that is made on demand: %v", err)
	}
	be.Close(h)
	if err := be.Remove("VMC/card.bin"); err != nil {
		t.Fatalf("remove in VMC: %v", err)
	}
}

// Without the option the whole root stays writable, and -ro wins over it.
func TestWritablePathsDefaultsAndReadOnly(t *testing.T) {
	be, _ := writableBackend(t)
	if err := be.Mkdir("CFG"); err != nil {
		t.Fatalf("no writable list: %v", err)
	}
	root := t.TempDir()
	os.Mkdir(filepath.Join(root, "VMC"), 0755)
	ro, err := NewBackend(WithFSRoot(root), WithWritablePaths([]string{"VMC"}), WithReadOnly())
	if err != nil {
		t.Fatal(err)
	}
	if _, _, err := ro.Open("VMC/card.bin", os.O_RDWR|os.O_CREATE, false); !errors.Is(err, os.ErrPermission) {
		t.Fatalf("read-only server wrote to VMC: %v", err)
	}
}

// A name that would make the whole root (or something outside it) writable
// is refused at startup.
func TestWritablePathsRejected(t *testing.T) {
	root := t.TempDir()
	for _, bad := range []string{".", "..", "../x", "/", "VMC/.."} {
		if _, err := NewBackend(WithFSRoot(root), WithWritablePaths([]string{bad})); err == nil {
			t.Fatalf("writable path %q accepted", bad)
		}
	}
}

// An entry with a * lets clients write the files it matches and nothing else
// in their folder, such as the memory cards of PS1 games in POPS.
func TestWritablePattern(t *testing.T) {
	be, root := writableBackend(t, "VMC", "POPS/*/*.VMC")
	game := filepath.Join(root, "POPS", "Game (USA)")
	if err := os.MkdirAll(filepath.Join(game, "sub"), 0755); err != nil {
		t.Fatal(err)
	}
	for _, f := range []string{"Game.bin", "Game.cue", "SLOT1.VMC"} {
		if err := os.WriteFile(filepath.Join(game, f), []byte("old"), 0644); err != nil {
			t.Fatal(err)
		}
	}

	// A new card and an existing one
	for _, c := range []string{"SLOT0.VMC", "SLOT1.VMC"} {
		h, _, err := be.Open("POPS/Game (USA)/"+c, os.O_RDWR|os.O_CREATE, false)
		if err != nil {
			t.Fatalf("open %s for writing: %v", c, err)
		}
		if _, err := be.WriteAt(h, 0, []byte("save")); err != nil {
			t.Fatalf("write %s: %v", c, err)
		}
		be.Close(h)
		if b, _ := os.ReadFile(filepath.Join(game, c)); string(b) != "save" {
			t.Fatalf("%s = %q", c, b)
		}
	}

	for _, p := range []string{
		"POPS/Game (USA)/Game.bin",
		"POPS/Game (USA)/Game.cue",
		"POPS/Game (USA)/new.bin",
		"POPS/Game (USA)/sub/SLOT0.VMC",
		"POPS/SLOT0.VMC",
		"POPS/Game (USA)/x.VMC/../Game.bin",
		"DVD/game.iso",
	} {
		if _, _, err := be.Open(p, os.O_RDWR|os.O_CREATE, false); !errors.Is(err, os.ErrPermission) {
			t.Errorf("%s opened for writing: %v", p, err)
		}
	}
	// Opening a card doesn't make its folder, but clients can make it first
	if _, _, err := be.Open("POPS/New/SLOT0.VMC", os.O_RDWR|os.O_CREATE, false); err == nil {
		t.Error("card made in a folder that doesn't exist")
	}
	if _, err := os.Stat(filepath.Join(root, "POPS", "New")); err == nil {
		t.Error("game folder made")
	}
	if err := be.Mkdir("POPS/New"); err != nil {
		t.Fatalf("make a game's folder: %v", err)
	}
	h, _, err := be.Open("POPS/New/SLOT0.VMC", os.O_RDWR|os.O_CREATE, false)
	if err != nil {
		t.Fatalf("card in the new folder: %v", err)
	}
	be.Close(h)
	// They can't make other folders, or remove anything
	for what, err := range map[string]error{
		"mkdir":       be.Mkdir("POPS/Game (USA)/dir.VMC"),
		"mkdir deep":  be.Mkdir("POPS/Game (USA)/new"),
		"mkdir root":  be.Mkdir("New"),
		"rmdir game":  be.Rmdir("POPS/New"),
		"remove card": be.Remove("POPS/Game (USA)/SLOT0.VMC"),
		"rmdir":       be.Rmdir("POPS/Game (USA)/sub"),
	} {
		if !errors.Is(err, os.ErrPermission) {
			t.Errorf("%s: got %v, want permission denied", what, err)
		}
	}
	if b, _ := os.ReadFile(filepath.Join(game, "Game.bin")); string(b) != "old" {
		t.Errorf("Game.bin changed: %q", b)
	}
}

func TestWritablePatternReadOnlyAndRejected(t *testing.T) {
	root := t.TempDir()
	os.MkdirAll(filepath.Join(root, "POPS", "G"), 0755)
	ro, err := NewBackend(WithFSRoot(root), WithWritablePaths([]string{"POPS/*/*.VMC"}), WithReadOnly())
	if err != nil {
		t.Fatal(err)
	}
	if _, _, err := ro.Open("POPS/G/SLOT0.VMC", os.O_RDWR|os.O_CREATE, false); !errors.Is(err, os.ErrPermission) {
		t.Fatalf("read-only server wrote a card: %v", err)
	}
	if err := ro.Mkdir("POPS/New"); !errors.Is(err, os.ErrPermission) {
		t.Fatalf("read-only server made a folder: %v", err)
	}
	for _, bad := range []string{"../*/x.VMC", "POPS/*/[.VMC"} {
		if _, err := NewBackend(WithFSRoot(root), WithWritablePaths([]string{bad})); err == nil {
			t.Errorf("writable pattern %q accepted", bad)
		}
	}
}

// An entry that names a file makes just that file writable, whether or not it
// exists yet.
func TestWritableSingleFile(t *testing.T) {
	for _, exists := range []bool{false, true} {
		be, root := writableBackend(t, "VMC", "APPS/settings.txt", "APPS/a[1].txt")
		if err := os.Mkdir(filepath.Join(root, "APPS"), 0755); err != nil {
			t.Fatal(err)
		}
		for _, f := range []string{"app.elf", "bios.bin"} {
			if err := os.WriteFile(filepath.Join(root, "APPS", f), []byte("old"), 0644); err != nil {
				t.Fatal(err)
			}
		}
		if exists {
			if err := os.WriteFile(filepath.Join(root, "APPS", "settings.txt"), []byte("display: 480p"), 0644); err != nil {
				t.Fatal(err)
			}
		}
		h, _, err := be.Open("APPS/settings.txt", os.O_WRONLY|os.O_CREATE|os.O_TRUNC, false)
		if err != nil {
			t.Fatalf("exists %v: open settings.txt for writing: %v", exists, err)
		}
		if _, err := be.WriteAt(h, 0, []byte("menu: on")); err != nil {
			t.Fatalf("write settings.txt: %v", err)
		}
		be.Close(h)
		if b, _ := os.ReadFile(filepath.Join(root, "APPS", "settings.txt")); string(b) != "menu: on" {
			t.Fatalf("settings.txt = %q", b)
		}
		for _, p := range []string{"APPS/app.elf", "APPS/bios.bin", "APPS/settings.txt2", "APPS/a1.txt", "settings.txt", "APPS/settings.txt/x"} {
			if _, _, err := be.Open(p, os.O_RDWR|os.O_CREATE, false); err == nil {
				t.Errorf("%s opened for writing", p)
			}
		}
		for what, err := range map[string]error{
			"remove": be.Remove("APPS/settings.txt"),
			"mkdir":  be.Mkdir("APPS/settings.txt"),
			"rmdir":  be.Rmdir("APPS"),
		} {
			if !errors.Is(err, os.ErrPermission) {
				t.Errorf("%s: got %v, want permission denied", what, err)
			}
		}
	}
}

// A folder that exists stays a folder, also with a dot in its name.
func TestWritableFolderWithDot(t *testing.T) {
	root := t.TempDir()
	if err := os.Mkdir(filepath.Join(root, "v1.0"), 0755); err != nil {
		t.Fatal(err)
	}
	be, err := NewBackend(WithFSRoot(root), WithWritablePaths([]string{"v1.0"}))
	if err != nil {
		t.Fatal(err)
	}
	h, _, err := be.Open("v1.0/x", os.O_RDWR|os.O_CREATE, false)
	if err != nil {
		t.Fatalf("create in v1.0: %v", err)
	}
	be.Close(h)
}
