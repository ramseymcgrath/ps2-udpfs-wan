package fs

import (
	"errors"
	"os"
	"path/filepath"
	"slices"
	"testing"
	"time"
)

func putCard(t *testing.T, path, data string) {
	t.Helper()
	if err := os.WriteFile(path, []byte(data), 0644); err != nil {
		t.Fatal(err)
	}
}

func checkCard(t *testing.T, path, want string) {
	t.Helper()
	got, err := os.ReadFile(path)
	if err != nil || string(got) != want {
		t.Fatalf("%s = %q, %v, want %q", path, got, err, want)
	}
}

func TestCards(t *testing.T) {
	be, root := historyBackend(t, 3)
	t.Cleanup(be.Shutdown)
	dir := filepath.Join(root, "VMC")
	if err := os.Rename(dir, filepath.Join(root, "vmc")); err != nil {
		t.Fatal(err)
	}
	dir = filepath.Join(root, "vmc")
	putCard(t, filepath.Join(dir, "z"), "z")
	putCard(t, filepath.Join(dir, ".hidden"), "hidden")
	if err := os.Mkdir(filepath.Join(dir, "folder"), 0755); err != nil {
		t.Fatal(err)
	}
	card := filepath.Join(dir, "a")
	now := time.Date(2025, 1, 2, 3, 4, 5, 0, time.UTC)
	for _, v := range []string{"one", "second"} {
		putCard(t, card, v)
		be.snapshotVMC(card, now)
	}
	h, _, err := be.Open("vmc/a", os.O_RDONLY, false)
	if err != nil {
		t.Fatal(err)
	}
	cards, err := be.Cards()
	if err != nil || len(cards) != 2 || cards[0].Name != "a" || !cards[0].Open || cards[0].Size != 6 || cards[0].ModTime.IsZero() || cards[1].Name != "z" || cards[1].Open {
		t.Fatalf("cards = %+v, %v", cards, err)
	}
	versions := cards[0].Versions
	if len(versions) != 2 || versions[0].Name != "20250102-030406.bin" || versions[0].Size != 6 || versions[0].ModTime.IsZero() || versions[1].Name != "20250102-030405.bin" || versions[1].Size != 3 {
		t.Fatalf("versions = %+v", versions)
	}
	if err := be.RestoreCard("a", versions[1].Name); !errors.Is(err, ErrCardOpen) {
		t.Fatalf("restore open card: %v", err)
	}
	checkCard(t, card, "second")
	if err := be.Close(h); err != nil {
		t.Fatal(err)
	}
	cards, err = be.Cards()
	if err != nil || cards[0].Open {
		t.Fatalf("after close = %+v, %v", cards, err)
	}
}

func TestRestoreCard(t *testing.T) {
	for _, tc := range []struct {
		name   string
		keep   int
		pruned int
	}{{"history off", 0, 0}, {"history full", 2, 1}} {
		t.Run(tc.name, func(t *testing.T) {
			be, root := historyBackend(t, tc.keep)
			t.Cleanup(be.Shutdown)
			card := filepath.Join(root, "VMC", "a.bin")
			for _, v := range []string{"oldest", "next"} {
				putCard(t, card, v)
				be.snapshotVMC(card, time.Unix(1, 0))
			}
			putCard(t, card, "current")
			before := historyFiles(t, root, "a.bin")
			if err := be.RestoreCard("a.bin", before[0]); err != nil {
				t.Fatal(err)
			}
			checkCard(t, card, "oldest")
			after := historyFiles(t, root, "a.bin")
			if len(after) == 0 || !slices.Equal(after[:len(after)-1], before[tc.pruned:]) {
				t.Fatalf("history %v became %v", before, after)
			}
			checkCard(t, filepath.Join(root, HistoryDir, "a.bin", after[len(after)-1]), "current")
			if be.Stats().CardsRestored != 1 {
				t.Fatalf("stats = %+v", be.Stats())
			}
		})
	}
}

func TestRestoreCardRefused(t *testing.T) {
	be, root := historyBackend(t, 2, WithReadOnly())
	t.Cleanup(be.Shutdown)
	card := filepath.Join(root, "VMC", "x")
	putCard(t, card, "old")
	be.snapshotVMC(card, time.Unix(1, 0))
	putCard(t, card, "current")
	v := historyFiles(t, root, "x")[0]
	for _, name := range []string{"../x", ".hidden", "VMC/x", `VMC\x`, "missing"} {
		if err := be.RestoreCard(name, v); !errors.Is(err, ErrNoSuchCard) {
			t.Errorf("card %q: %v", name, err)
		}
	}
	if err := be.RestoreCard("x", "unknown.bin"); !errors.Is(err, ErrNoSuchVersion) {
		t.Errorf("unknown version: %v", err)
	}
	if err := be.RestoreCard("x", v); err == nil {
		t.Error("restored on a read-only share")
	}
	checkCard(t, card, "current")
}

type refuseSnapshot struct{ rootFS }

func (r refuseSnapshot) Rename(from, to string) error {
	if filepath.Dir(filepath.Dir(to)) == HistoryDir {
		return os.ErrPermission
	}
	return r.rootFS.Rename(from, to)
}

func TestRestoreNeedsUndoCopy(t *testing.T) {
	be, root := historyBackend(t, 1)
	t.Cleanup(be.Shutdown)
	card := filepath.Join(root, "VMC", "a.bin")
	putCard(t, card, "old")
	be.snapshotVMC(card, time.Unix(1, 0))
	putCard(t, card, "current")
	version := historyFiles(t, root, "a.bin")[0]
	original := be.root
	be.root = refuseSnapshot{original}
	defer func() { be.root = original }()
	if err := be.RestoreCard("a.bin", version); !errors.Is(err, os.ErrPermission) {
		t.Fatalf("restore: %v", err)
	}
	checkCard(t, card, "current")
	if got := historyFiles(t, root, "a.bin"); !slices.Equal(got, []string{version}) {
		t.Fatalf("history = %v", got)
	}
	openRW(t, be, "VMC/a.bin", os.O_RDWR)
}
