package fs

import (
	"crypto/sha256"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/pcm720/udpfsd/udpfs"
)

// ChecksumPath is the reserved directory for SHA-256 checksums. Opening
// a file below it returns EAGAIN until the checksum is ready to read.
const ChecksumPath = ".udpfs-sha256"

type checksumEntry struct {
	size  int64
	mtime time.Time
	sum   string
	err   error
}

func (e *checksumEntry) pending() bool {
	return e != nil && e.sum == "" && e.err == nil
}

func (s *Backend) openChecksum(src readSource, info os.FileInfo, fullPath string) (*memoryFile, error) {
	s.Lock()
	defer s.Unlock()

	entry := s.checksums[src]
	if entry.pending() {
		return nil, udpfs.Errno(-udpfs.EAGAIN)
	}
	if entry != nil && entry.size == info.Size() && entry.mtime.Equal(info.ModTime()) {
		if entry.err != nil {
			delete(s.checksums, src)
			return nil, udpfs.Errno(-udpfs.EIO)
		}
		name := filepath.Join(s.fsRoot, ChecksumPath, s.rel(fullPath))
		return &memoryFile{Reader: strings.NewReader(entry.sum), name: name, mtime: entry.mtime}, nil
	}

	// The raw image and its ISO view have different sums but share a disk file.
	other := readSource{path: src.path, compressed: !src.compressed}
	if !s.checksums[other].pending() {
		entry = &checksumEntry{size: info.Size(), mtime: info.ModTime()}
		s.checksums[src] = entry
		go s.hashFile(src, entry)
	}
	return nil, udpfs.Errno(-udpfs.EAGAIN)
}

func (s *Backend) hashFile(src readSource, entry *checksumEntry) {
	start := time.Now()
	path := s.rel(src.path)
	logger().Info("hashing file", "path", path, "size", entry.size)
	h := sha256.New()
	f, err := s.openReadOnly(src)
	if err == nil {
		_, err = io.Copy(h, f)
		f.Close()
	}
	logger().Info("finished hashing file", "path", path, "size", entry.size, "duration", time.Since(start), "err", err)

	s.Lock()
	defer s.Unlock()
	entry.err = err
	if err == nil {
		entry.sum = fmt.Sprintf("%x\n", h.Sum(nil))
		s.stats.hashesDone.Add(1)
	}
}

// memoryFile is a read-only file with contents the server generated.
type memoryFile struct {
	*strings.Reader
	name  string
	mtime time.Time
}

func (f *memoryFile) Name() string               { return f.name }
func (f *memoryFile) Close() error               { return nil }
func (f *memoryFile) Write([]byte) (int, error)  { return 0, os.ErrPermission }
func (f *memoryFile) Stat() (os.FileInfo, error) { return f, nil }
func (f *memoryFile) Mode() os.FileMode          { return 0444 }
func (f *memoryFile) ModTime() time.Time         { return f.mtime }
func (f *memoryFile) IsDir() bool                { return false }
func (f *memoryFile) Sys() any                   { return nil }
