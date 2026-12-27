package fs

import (
	"bytes"
	"io"
	"os"
	"strconv"
	"time"
)

const preloadChunk = 1 << 20

// Preload reads the file behind handle once from start to end and throws the
// data away, so the OS has all of it in its cache. A compressed image is read
// as it is on disk. The file is opened again for this, so reads of handle
// don't wait. Preload returns early when stop returns true, which it asks
// before each chunk, and reads nothing of a file larger than half of the
// available memory. It returns the number of bytes read.
func (s *Backend) Preload(handle int32, stop func() bool) (int64, error) {
	fh := s.getFile(handle)
	if fh == nil || fh.source == "" {
		return 0, os.ErrInvalid
	}
	name := s.rel(fh.source)
	f, err := s.root.OpenFile(name, os.O_RDONLY, 0)
	if err != nil {
		return 0, err
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil {
		return 0, err
	}
	if mem, ok := s.memAvailable(); ok && info.Size() > mem/2 {
		logger().Info("not preloading, the file is larger than half of the available memory",
			"path", name, "size", info.Size(), "available", mem)
		return 0, nil
	}
	start := time.Now()
	buf := make([]byte, preloadChunk)
	var total int64
	for !stop() {
		n, err := f.Read(buf)
		total += int64(n)
		if err == io.EOF {
			logger().Info("preloaded", "path", name, "size", total, "took", time.Since(start).String())
			return total, nil
		}
		if err != nil {
			return total, err
		}
	}
	logger().Info("preload stopped", "path", name, "read", total, "size", info.Size())
	return total, nil
}

// memAvailable returns the memory that programs and the OS's cache can still
// take. ok is false on a system without /proc/meminfo.
func memAvailable() (n int64, ok bool) {
	b, err := os.ReadFile("/proc/meminfo")
	if err != nil {
		return 0, false
	}
	return parseMemAvailable(b)
}

func parseMemAvailable(meminfo []byte) (int64, bool) {
	for line := range bytes.Lines(meminfo) {
		if f := bytes.Fields(line); len(f) >= 2 && string(f[0]) == "MemAvailable:" {
			kb, err := strconv.ParseInt(string(f[1]), 10, 64)
			return kb << 10, err == nil
		}
	}
	return 0, false
}
