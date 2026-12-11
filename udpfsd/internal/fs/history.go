package fs

import (
	"bytes"
	"io"
	"log"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"time"
)

// HistoryDir is where WithVMCHistory keeps its copies, relative to the FS
// root. It is outside every writable folder, so clients can't change it.
const HistoryDir = ".vmc-history"

// WithVMCHistory keeps the last keep versions of each memory card image in
// the root's VMC folder: before a client opens an existing card there for
// writing, the server copies it to .vmc-history/<card name>/<UTC time>.bin,
// unless it is identical to the newest copy. Each game session opens its
// card for writing once, so a bad session can be undone by copying a
// version back. keep <= 0 turns it off.
func WithVMCHistory(keep int) func(s *Backend) {
	return func(s *Backend) {
		s.vmcHistory = keep
	}
}

// inVMC reports whether hostPath (from resolvePath) is a file directly in
// the root's VMC folder.
func (s *Backend) inVMC(hostPath string) bool {
	if s.fsRoot == "" {
		return false
	}
	return strings.EqualFold(filepath.Dir(s.rel(hostPath)), "VMC")
}

// snapshotVMC copies the card at hostPath into the history, keeping the
// newest s.vmcHistory copies. Failures are logged: they never stop the open.
func (s *Backend) snapshotVMC(hostPath string, now time.Time) {
	name := filepath.Base(hostPath)
	dir := filepath.Join(HistoryDir, name)
	if err := s.root.MkdirAll(dir, 0755); err != nil {
		log.Printf("fs: vmc history: %s: %v", dir, err)
		return
	}
	src, err := s.root.OpenFile(s.rel(hostPath), os.O_RDONLY, 0)
	if err != nil {
		log.Printf("fs: vmc history: %s: %v", hostPath, err)
		return
	}
	defer src.Close()
	data, err := io.ReadAll(src)
	if err != nil {
		log.Printf("fs: vmc history: %s: %v", hostPath, err)
		return
	}

	versions := s.historyVersions(dir)
	if n := len(versions); n > 0 {
		if prev, err := s.readAll(filepath.Join(dir, versions[n-1])); err == nil && bytes.Equal(prev, data) {
			return
		}
	}

	stamp := now.UTC().Format("20060102-150405") + ".bin"
	tmp := filepath.Join(dir, ".tmp-"+stamp)
	if err := s.writeAll(tmp, data); err != nil {
		log.Printf("fs: vmc history: %s: %v", tmp, err)
		s.root.Remove(tmp)
		return
	}
	if err := s.root.Rename(tmp, filepath.Join(dir, stamp)); err != nil {
		log.Printf("fs: vmc history: %s: %v", stamp, err)
		s.root.Remove(tmp)
		return
	}
	log.Printf("fs: vmc history: saved %s as %s", name, stamp)

	versions = s.historyVersions(dir)
	for len(versions) > s.vmcHistory {
		if err := s.root.Remove(filepath.Join(dir, versions[0])); err != nil {
			log.Printf("fs: vmc history: %v", err)
			break
		}
		versions = versions[1:]
	}
}

// historyVersions lists the copies in dir (relative to the root), oldest
// first. The names are UTC times, so they sort by age.
func (s *Backend) historyVersions(dir string) []string {
	d, err := s.root.OpenFile(dir, os.O_RDONLY, 0)
	if err != nil {
		return nil
	}
	defer d.Close()
	names, _ := d.Readdirnames(-1)
	var out []string
	for _, n := range names {
		if strings.HasSuffix(n, ".bin") && !strings.HasPrefix(n, ".") {
			out = append(out, n)
		}
	}
	slices.Sort(out)
	return out
}

func (s *Backend) readAll(name string) ([]byte, error) {
	f, err := s.root.OpenFile(name, os.O_RDONLY, 0)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	return io.ReadAll(f)
}

func (s *Backend) writeAll(name string, data []byte) error {
	f, err := s.root.OpenFile(name, os.O_WRONLY|os.O_CREATE|os.O_TRUNC, 0644)
	if err != nil {
		return err
	}
	if _, err := f.Write(data); err != nil {
		f.Close()
		return err
	}
	if err := f.Sync(); err != nil {
		f.Close()
		return err
	}
	return f.Close()
}
