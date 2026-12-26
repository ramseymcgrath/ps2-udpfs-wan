package fs

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"fmt"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/udpfs"
)

const (
	cardID   = "VMC/SLUS_212.69_0.bin"
	cardFlag = os.O_WRONLY | os.O_CREATE | os.O_TRUNC
)

func cardsBackend(t *testing.T, opts ...BackendOptFunc) (*Backend, string) {
	t.Helper()
	be, root := historyBackend(t, 3, append([]BackendOptFunc{WithVMCTemplate("shared.bin")}, opts...)...)
	t.Cleanup(be.Shutdown)
	putCard(t, root, "VMC/shared.bin", []byte("blank"))
	return be, root
}

func putCard(t *testing.T, root, path string, data []byte) {
	t.Helper()
	if err := os.WriteFile(filepath.Join(root, path), data, 0644); err != nil {
		t.Fatal(err)
	}
}

// ps2Card is a formatted PS2 card of 16 KiB with that many entries in its
// root directory, "." and ".." included.
func ps2Card(entries uint32) []byte {
	const cluster, files = 1024, 3
	card := make([]byte, 16*cluster)
	le := binary.LittleEndian
	copy(card, "Sony PS2 Memory Card Format 1.2.0.0")
	le.PutUint16(card[0x28:], 512)   // bytes in a page
	le.PutUint16(card[0x2A:], 2)     // pages in a cluster
	le.PutUint32(card[0x30:], 16)    // clusters on the card
	le.PutUint32(card[0x34:], files) // first cluster of the files
	root := card[files*cluster:]     // the root directory is at their start
	for i, name := range []string{".", ".."} {
		le.PutUint16(root[i*512:], 0x8427)
		copy(root[i*512+0x40:], name)
	}
	le.PutUint32(root[4:], entries)
	return card
}

func hexSum(data []byte) string { return fmt.Sprintf("%x", sha256.Sum256(data)) }

func cardPath(data []byte, path string) string {
	return "/" + CardsPath + "/" + hexSum(data) + "/" + path
}

// cardList reads the list, waiting for the server to hash the cards.
func cardList(t *testing.T, be *Backend) []string {
	t.Helper()
	deadline := time.Now().Add(5 * time.Second)
	for time.Now().Before(deadline) {
		h, st, err := be.Open("/"+CardsPath+"/list.txt", os.O_RDONLY, false)
		if udpfs.ErrnoOf(err) == udpfs.EAGAIN {
			time.Sleep(time.Millisecond)
			continue
		}
		if err != nil {
			t.Fatal(err)
		}
		defer be.Close(h)
		b := make([]byte, st.Size)
		if n, err := be.ReadAt(h, 0, b); err != nil || n != len(b) {
			t.Fatalf("read %d of %d: %v", n, len(b), err)
		}
		return strings.Split(strings.TrimSuffix(string(b), "\n"), "\n")
	}
	t.Fatal("timed out waiting for the card list")
	return nil
}

func listLine(t *testing.T, root, path string, data []byte) string {
	t.Helper()
	st, err := os.Stat(filepath.Join(root, path))
	if err != nil {
		t.Fatal(err)
	}
	return fmt.Sprintf("%s %d %s", hexSum(data), st.ModTime().Unix(), path)
}

func checkList(t *testing.T, got []string, want ...string) {
	t.Helper()
	if strings.Join(got, "\n") != strings.Join(want, "\n") {
		t.Fatalf("list:\n%s\nwant:\n%s", strings.Join(got, "\n"), strings.Join(want, "\n"))
	}
}

func upload(t *testing.T, be *Backend, path string, data []byte) error {
	t.Helper()
	h, _, err := be.Open(path, cardFlag, false)
	if err != nil {
		return err
	}
	// Out of order, as pipelined writes can arrive
	half := len(data) / 2
	for _, off := range []int{half, 0} {
		end := len(data)
		if off == 0 {
			end = half
		}
		if _, err := be.WriteAt(h, int64(off), data[off:end]); err != nil {
			t.Fatal(err)
		}
	}
	return be.Close(h)
}

func TestCardList(t *testing.T) {
	be, root := cardsBackend(t)
	template := "template " + hexSum([]byte("blank"))
	checkList(t, cardList(t, be), template)

	putCard(t, root, "VMC/SLUS_000.01_0.bin", []byte("blank")) // Nothing saved yet
	putCard(t, root, "VMC/other.bin", []byte("not a game's"))
	putCard(t, root, cardID, []byte("save"))
	checkList(t, cardList(t, be), template, listLine(t, root, cardID, []byte("save")))

	// A card that changed is listed with its new contents
	putCard(t, root, cardID, []byte("more saves"))
	checkList(t, cardList(t, be), template, listLine(t, root, cardID, []byte("more saves")))

	for _, flag := range []int{os.O_RDWR, cardFlag} {
		if _, _, err := be.Open(CardsPath+"/list.txt", flag, false); !errors.Is(err, os.ErrPermission) {
			t.Errorf("open for writing: %v", err)
		}
	}
}

// The template can be a card with saves, so a card without any differs from it.
func TestCardListEmptyPS2Card(t *testing.T) {
	be, root := cardsBackend(t)
	putCard(t, root, "VMC/SLUS_000.01_0.bin", ps2Card(2))
	saved := ps2Card(3)
	putCard(t, root, cardID, saved)
	// A card that isn't what an empty one looks like may have saves
	want := []string{"template " + hexSum([]byte("blank"))}
	for i, change := range []func(card []byte) []byte{
		func(card []byte) []byte { return card[:15*1024] },                                       // Part of it is missing
		func(card []byte) []byte { card[0] = 's'; return card },                                  // Not formatted
		func(card []byte) []byte { binary.LittleEndian.PutUint32(card[0x3C:], 13); return card }, // The root directory would be past the end
		func(card []byte) []byte { card[3*1024+1] = 0; return card },                             // It doesn't exist
		func(card []byte) []byte { card[3*1024+0x41] = '.'; return card },                        // It starts with another entry
	} {
		path, card := fmt.Sprintf("VMC/SLUS_000.1%d_0.bin", i), change(ps2Card(2))
		putCard(t, root, path, card)
		want = append(want, listLine(t, root, path, card))
	}
	checkList(t, cardList(t, be), append(want, listLine(t, root, cardID, saved))...)

	// A client's empty card is kept like any other, and isn't one with saves
	if err := upload(t, be, cardPath(ps2Card(2), cardID), ps2Card(2)); err != nil {
		t.Fatal(err)
	}
	if b, _ := os.ReadFile(filepath.Join(root, cardID)); !bytes.Equal(b, ps2Card(2)) {
		t.Fatal("the card wasn't replaced")
	}
	checkList(t, cardList(t, be), want...)
}

func TestCardListWithoutTemplate(t *testing.T) {
	be, root := cardsBackend(t, WithVMCTemplate(""))
	putCard(t, root, cardID, []byte("save"))
	checkList(t, cardList(t, be), "template -", listLine(t, root, cardID, []byte("save")))
}

// Cards made before the template changed are still copies without own saves.
// A few equal cards can be saves someone copied to another version of a game.
func TestCardListOldTemplate(t *testing.T) {
	be, root := cardsBackend(t)
	for i := range 5 {
		putCard(t, root, fmt.Sprintf("VMC/SLUS_000.0%d_0.bin", i), []byte("old template"))
	}
	want := []string{"template " + hexSum([]byte("blank"))}
	for i := range 4 {
		path := fmt.Sprintf("VMC/SLUS_111.1%d_0.bin", i)
		putCard(t, root, path, []byte("copied saves"))
		want = append(want, listLine(t, root, path, []byte("copied saves")))
	}
	checkList(t, cardList(t, be), want...)
}

// Leaving the card out would look like it has no saves.
func TestCardListUnreadable(t *testing.T) {
	if os.Getuid() == 0 {
		t.Skip("root can read every file")
	}
	be, root := cardsBackend(t)
	putCard(t, root, cardID, []byte("save"))
	if err := os.Chmod(filepath.Join(root, cardID), 0); err != nil {
		t.Fatal(err)
	}
	list := cardList(t, be)
	if len(list) != 2 || !strings.HasPrefix(list[1], strings.Repeat("0", 64)+" ") || !strings.HasSuffix(list[1], " "+cardID) {
		t.Fatalf("list = %q", list)
	}
}

func TestCardRead(t *testing.T) {
	be, root := cardsBackend(t)
	putCard(t, root, cardID, []byte("save"))
	// A game session that is gone can still hold the card
	game, _, err := be.Open(cardID, os.O_RDWR, false)
	if err != nil {
		t.Fatal(err)
	}
	h, st, err := be.Open(cardPath([]byte("save"), cardID), os.O_RDONLY, false)
	if err != nil || st.Size != 4 {
		t.Fatalf("open: size %d, %v", st.Size, err)
	}
	// The reader keeps the version it asked for
	if _, err := be.WriteAt(game, 0, []byte("SAVE")); err != nil {
		t.Fatal(err)
	}
	b := make([]byte, 8)
	if n, err := be.ReadAt(h, 0, b); err != nil || string(b[:n]) != "save" {
		t.Fatalf("read %q, %v", b[:n], err)
	}
	be.Close(h)
	be.Close(game)
	for _, path := range []string{
		cardPath([]byte("save"), cardID),                   // Changed since
		cardPath([]byte("blank"), "VMC/shared.bin"),        // Not a game's card
		cardPath([]byte("SAVE"), "VMC/../"+cardID+"/../x"), // Not there
		CardsPath + "/" + cardID,
		CardsPath,
	} {
		if _, _, err := be.Open(path, os.O_RDONLY, false); !errors.Is(err, os.ErrNotExist) {
			t.Errorf("open %s: %v", path, err)
		}
	}
	if entries, _ := os.ReadDir(filepath.Join(root, "VMC")); len(entries) != 2 {
		t.Fatalf("VMC = %v", entries)
	}
}

func TestCardUpload(t *testing.T) {
	be, root := cardsBackend(t)
	for _, content := range []string{"first save", "second one"} {
		if err := upload(t, be, cardPath([]byte(content), cardID), []byte(content)); err != nil {
			t.Fatal(err)
		}
		if b, _ := os.ReadFile(filepath.Join(root, cardID)); string(b) != content {
			t.Fatalf("card = %q", b)
		}
	}
	// The replaced version stays in the history
	dir := filepath.Base(cardID)
	h := historyFiles(t, root, dir)
	if len(h) != 1 {
		t.Fatalf("history = %v", h)
	}
	if b, _ := os.ReadFile(filepath.Join(root, HistoryDir, dir, h[0])); string(b) != "first save" {
		t.Fatalf("history has %q", b)
	}
	checkList(t, cardList(t, be)[1:], listLine(t, root, cardID, []byte("second one")))
}

func TestCardUploadIncomplete(t *testing.T) {
	be, root := cardsBackend(t)
	putCard(t, root, cardID, []byte("save"))
	if err := upload(t, be, cardPath([]byte("whole card"), cardID), []byte("whole")); err == nil {
		t.Fatal("a card with the wrong contents was accepted")
	}
	// The session or the server went away
	h, _, err := be.Open(cardPath([]byte("whole card"), cardID), cardFlag, false)
	if err != nil {
		t.Fatal(err)
	}
	if _, _, err := be.Open(cardPath([]byte("whole card"), cardID), cardFlag, false); !errors.Is(err, os.ErrPermission) {
		t.Fatalf("second upload at the same time: %v", err)
	}
	if _, err := be.WriteAt(h, 0, []byte("wh")); err != nil {
		t.Fatal(err)
	}
	be.freeHandle(h)
	if b, _ := os.ReadFile(filepath.Join(root, cardID)); string(b) != "save" {
		t.Fatalf("card = %q", b)
	}
	if entries, _ := os.ReadDir(filepath.Join(root, "VMC")); len(entries) != 2 {
		t.Fatalf("VMC = %v", entries)
	}
	if h := historyFiles(t, root, filepath.Base(cardID)); len(h) != 0 {
		t.Fatalf("history = %v", h)
	}
}

// A session that still has the replaced card open can't lose saves in it
// without an error, and doesn't keep the new card from being opened.
func TestCardUploadReplacesOpenCard(t *testing.T) {
	be, root := cardsBackend(t)
	putCard(t, root, cardID, []byte("save"))
	old, _, err := be.Open(cardID, os.O_RDWR, false)
	if err != nil {
		t.Fatal(err)
	}
	defer be.Close(old)
	if err := upload(t, be, cardPath([]byte("new save"), cardID), []byte("new save")); err != nil {
		t.Fatal(err)
	}
	if _, err := be.WriteAt(old, 0, []byte("lost")); !errors.Is(err, os.ErrPermission) {
		t.Fatalf("write to the replaced card: %v", err)
	}
	if _, err := be.WriteCur(old, []byte("lost")); !errors.Is(err, os.ErrPermission) {
		t.Fatalf("write to the replaced card: %v", err)
	}
	h, _, err := be.Open(cardID, os.O_RDWR, false)
	if err != nil {
		t.Fatalf("open the new card: %v", err)
	}
	defer be.Close(h)
	if _, err := be.WriteAt(h, 0, []byte("NEW")); err != nil {
		t.Fatal(err)
	}
	if b, _ := os.ReadFile(filepath.Join(root, cardID)); string(b) != "NEW save" {
		t.Fatalf("card = %q", b)
	}
}

func TestCardUploadRefused(t *testing.T) {
	be, root := cardsBackend(t)
	data := []byte("save")
	if err := os.Mkdir(filepath.Join(root, "DVD"), 0755); err != nil {
		t.Fatal(err)
	}
	for _, path := range []string{"VMC/shared.bin", "VMC/x.bin", "nhddl/SLUS_212.69_0.bin", "DVD/game.iso", "../" + cardID + "/x"} {
		if err := upload(t, be, cardPath(data, path), data); err == nil {
			t.Errorf("%s was accepted", path)
		}
	}
	ro, root := historyBackend(t, 3, WithReadOnly())
	if err := upload(t, ro, cardPath(data, cardID), data); !errors.Is(err, os.ErrPermission) {
		t.Errorf("upload to a read-only share: %v", err)
	}
	if _, err := os.Stat(filepath.Join(root, cardID)); err == nil {
		t.Error("the card was made on a read-only share")
	}
	be, err := NewBackend(WithFSRoot(root), WithWritablePaths([]string{"nhddl"}))
	if err != nil {
		t.Fatal(err)
	}
	if err := upload(t, be, cardPath(data, cardID), data); !errors.Is(err, os.ErrPermission) {
		t.Errorf("upload to a folder that isn't writable: %v", err)
	}
}
