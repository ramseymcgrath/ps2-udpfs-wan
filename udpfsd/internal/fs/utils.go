package fs

import (
	"fmt"
	"os"
	"path"
	"path/filepath"
	"strings"

	"github.com/pcm720/udpfsd/internal/fs/compression"
)

// LogBackendInfo logs root dir and block device at startup.
func (s *Backend) PrintFSInfo() {
	s.Lock()
	defer s.Unlock()
	if s.fsRoot != "" {
		logger().Info("serving a folder", "root", s.fsRoot, "read_only", s.readOnly)
		if s.writable != nil && !s.readOnly {
			logger().Info("read-only except below the writable folders", "writable", s.writable, "files", s.writableFiles)
		}
	}
	if s.bdHandle != nil {
		logger().Info("serving a block device", "device", s.blockDevice, "sectors", s.bdHandle.totalSectorCount, "sector_size", s.sectorSize, "read_only", s.readOnly)
	}
	if s.enableCompression {
		formats := compression.GetSupportedFormats()
		logger().Info("decompression on", "formats", formats)
	}
}

func (s *Backend) resolvePath(clientPath string) (string, bool) {
	if s.fsRoot == "" {
		return "", false
	}

	// Normalize client path and join with fs root
	clientPath = strings.TrimLeft(clientPath, "/\\")
	// Convert backslashes to forward slashes before FromSlash
	clientPath = filepath.Clean(filepath.FromSlash(strings.ReplaceAll(clientPath, "\\", "/")))
	joined := filepath.Join(s.fsRoot, clientPath)
	resolved, err := filepath.Abs(joined)
	if err != nil {
		return "", false
	}

	// Ensure resolved path is still under fs root
	cleanFsRoot := filepath.Clean(s.fsRoot)
	// Trim trailing separator for consistent comparison (Clean adds it to roots)
	comparableRoot := strings.TrimSuffix(cleanFsRoot, string(os.PathSeparator))
	if !strings.HasPrefix(resolved, comparableRoot+string(os.PathSeparator)) && resolved != cleanFsRoot {
		return "", false
	}
	return resolved, true
}

// resolveWritable turns the WithWritablePaths names into host paths. A name
// that leaves the FS root (or is the root itself) is an error, because it
// would silently make everything writable. A name with a * in it is a pattern
// and goes to s.writableFiles, relative to the root. So does a name with an
// extension, as a pattern for just that file, unless it is a directory.
func (s *Backend) resolveWritable() error {
	if s.writable == nil {
		return nil
	}
	names := s.writable
	s.writable = []string{}
	root := filepath.Clean(s.fsRoot)
	for _, n := range names {
		r, ok := s.resolvePath(n)
		if !ok || r == root {
			return fmt.Errorf("writable path %q is not a directory below the FS root", n)
		}
		if strings.Contains(n, "*") {
			pattern := filepath.ToSlash(s.rel(r))
			if _, err := path.Match(pattern, ""); err != nil {
				return fmt.Errorf("writable path %q: %w", n, err)
			}
			s.writableFiles = append(s.writableFiles, pattern)
			continue
		}
		if st, err := os.Stat(r); path.Ext(n) != "" && (err != nil || !st.IsDir()) {
			literal := strings.NewReplacer("[", "\\[", "?", "\\?").Replace(filepath.ToSlash(s.rel(r)))
			s.writableFiles = append(s.writableFiles, literal)
			continue
		}
		s.writable = append(s.writable, r)
	}
	return nil
}

// canModify reports whether the file or directory at hostPath (from
// resolvePath) may be created, written or removed.
func (s *Backend) canModify(hostPath string) bool {
	if s.readOnly {
		return false
	}
	if s.writable == nil {
		return true
	}
	for _, w := range s.writable {
		// strictly below w: the writable directory itself stays
		if strings.HasPrefix(hostPath, w+string(os.PathSeparator)) {
			return true
		}
	}
	return false
}

// canWrite reports whether the file at hostPath (from resolvePath) may be
// opened for writing: canModify, or a writable pattern matches it.
func (s *Backend) canWrite(hostPath string) bool {
	return s.canModify(hostPath) || s.matchesWritable(hostPath, func(pattern string) string { return pattern })
}

// canMakeFolder reports whether the folder at hostPath (from resolvePath)
// may be created: canModify, or files a writable pattern matches go in it.
func (s *Backend) canMakeFolder(hostPath string) bool {
	return s.canModify(hostPath) || s.matchesWritable(hostPath, path.Dir)
}

// matchesWritable reports whether part of a writable pattern matches hostPath.
func (s *Backend) matchesWritable(hostPath string, part func(pattern string) string) bool {
	if s.readOnly {
		return false
	}
	for _, p := range s.writableFiles {
		if ok, _ := path.Match(part(p), filepath.ToSlash(s.rel(hostPath))); ok {
			return true
		}
	}
	return false
}
