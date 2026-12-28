package fs

import (
	"io"
	"os"
	"path/filepath"
	"testing"

	"github.com/pcm720/udpfsd/udpfs"
)

// One write at a large offset makes a sparse file of any size, which the server
// would then have to hash.
func TestCardWriteLimit(t *testing.T) {
	be, root := writableBackend(t, "VMC", "DVD")
	h, _, err := be.Open("VMC/a.bin", os.O_RDWR|os.O_CREATE, false)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := be.WriteAt(h, maxCardSize-1, []byte("x")); err != nil {
		t.Fatalf("write up to the limit: %v", err)
	}
	if _, err := be.WriteAt(h, maxCardSize, []byte("x")); udpfs.ErrnoOf(err) != udpfs.EFBIG {
		t.Errorf("write past the limit: %v, want EFBIG", err)
	}
	if _, err := be.Lseek(h, 3<<30, io.SeekStart); err != nil {
		t.Fatal(err)
	}
	if _, err := be.WriteCur(h, []byte("x")); udpfs.ErrnoOf(err) != udpfs.EFBIG {
		t.Errorf("write at a position past the limit: %v, want EFBIG", err)
	}
	if st, err := os.Stat(filepath.Join(root, "VMC", "a.bin")); err != nil || st.Size() != maxCardSize {
		t.Fatalf("card is %v (%v), want %d bytes", st.Size(), err, maxCardSize)
	}
	// Other writable folders have no limit
	other, _, err := be.Open("DVD/big.bin", os.O_RDWR|os.O_CREATE, false)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := be.WriteAt(other, maxCardSize, []byte("x")); err != nil {
		t.Errorf("write outside VMC: %v", err)
	}
}

func TestOversizedCardNotHashed(t *testing.T) {
	be, root := cardsBackend(t)
	putCard(t, root, cardID, nil)
	if err := os.Truncate(filepath.Join(root, cardID), maxCardSize+1); err != nil {
		t.Fatal(err)
	}
	if _, err := be.hashCard(cardID); err != errCardTooBig {
		t.Fatalf("hashing an oversized card: %v", err)
	}
	lines := cardList(t, be)
	if len(lines) != 2 || lines[1][:len(unreadableCard)] != unreadableCard {
		t.Fatalf("list = %q, want the card as unreadable", lines)
	}
}
