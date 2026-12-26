package fs

import (
	"errors"
	"os"
	"testing"

	"github.com/pcm720/udpfsd/udpfs"
)

// Getstat has to work for files and folders that no client has open.
func TestGetstat(t *testing.T) {
	be, _ := writableBackend(t, "VMC")
	for path, want := range map[string]udpfs.StatInfo{
		"/DVD/game.iso": {Mode: udpfs.FIO_S_IFREG, Size: 4},
		"DVD":           {Mode: udpfs.FIO_S_IFDIR},
	} {
		st, err := be.Getstat(path)
		if err != nil || st.Mode != want.Mode || (want.Size != 0 && st.Size != want.Size) {
			t.Errorf("Getstat(%q) = %+v, %v, want mode %x and size %d", path, st, err, want.Mode, want.Size)
		}
	}
	if _, err := be.Getstat("DVD/none.iso"); !errors.Is(err, os.ErrNotExist) {
		t.Errorf("missing file: got %v, want not exist", err)
	}
	if _, err := be.Getstat("../x"); err == nil {
		t.Error("a path outside the root was answered")
	}
}
