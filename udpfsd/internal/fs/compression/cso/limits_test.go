package cso

import (
	"os"
	"runtime"
	"testing"

	"github.com/pcm720/udpfsd/internal/fs/compression/common"
)

// A client can upload a short header and leave the rest of the file sparse, so
// an offset table that fits in the file can still be gigabytes.
func TestOpenRejectsHugeTableWithoutAllocating(t *testing.T) {
	cases := map[string]string{
		"too many blocks": writeCSO(t, (common.MaxBlocks+1)*2048, 2048, 0, nil, nil),
		"tiny blocks":     writeCSO(t, 1<<20, 1, 0, nil, nil),
	}
	for name, path := range cases {
		// Sparse, and large enough to hold either table
		if err := os.Truncate(path, 64<<20); err != nil {
			t.Fatal(err)
		}
		var before, after runtime.MemStats
		runtime.ReadMemStats(&before)
		c, err := Open(path)
		runtime.ReadMemStats(&after)
		if err == nil {
			c.Close()
			t.Errorf("%s: Open succeeded", name)
		}
		if n := after.TotalAlloc - before.TotalAlloc; n > 1<<20 {
			t.Errorf("%s: Open allocated %d bytes", name, n)
		}
	}
}
