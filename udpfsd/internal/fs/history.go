package fs

import (
	"bytes"
	"crypto/rand"
	"io"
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
	if _, err := s.saveVMC(hostPath, now, true); err != nil {
		logger().Warn("vmc history: can't save a copy", "path", s.rel(hostPath), "err", err)
	}
}

// saveVMC copies the card at hostPath into the history and returns the
// copy's name. With skipUnchanged it saves nothing when the newest copy is
// the same. A copy is never named earlier than the newest one, so the
// newest stays last.
func (s *Backend) saveVMC(hostPath string, now time.Time, skipUnchanged bool) (string, error) {
	name := filepath.Base(hostPath)
	dir := filepath.Join(HistoryDir, name)
	if err := s.root.MkdirAll(dir, 0755); err != nil {
		return "", err
	}
	data, err := s.readAll(s.rel(hostPath))
	if err != nil {
		return "", err
	}

	const layout = "20060102-150405.bin"
	versions := s.historyVersions(dir)
	if n := len(versions); skipUnchanged && n > 0 {
		last := versions[n-1]
		if prev, err := s.readAll(filepath.Join(dir, last)); err == nil && bytes.Equal(prev, data) {
			return last, nil
		}
	}

	// Several copies can be made in one second. Keep the newest last
	// even if pruning has freed an earlier name.
	for _, name := range slices.Backward(versions) {
		if t, err := time.Parse(layout, name); err == nil {
			if now.Before(t.Add(time.Second)) {
				now = t.Add(time.Second)
			}
			break
		}
	}
	stamp := now.UTC().Format(layout)
	tmp := filepath.Join(dir, ".tmp-"+rand.Text())
	if err := s.writeAll(tmp, data); err != nil {
		s.root.Remove(tmp)
		return "", err
	}
	if err := s.root.Rename(tmp, filepath.Join(dir, stamp)); err != nil {
		s.root.Remove(tmp)
		return "", err
	}
	logger().Info("vmc history: saved a copy", "card", name, "copy", stamp)
	s.stats.historySaved.Add(1)

	// Only prune older copies, never the one we just saved.
	for s.vmcHistory > 0 && len(versions) >= s.vmcHistory {
		if err := s.root.Remove(filepath.Join(dir, versions[0])); err != nil {
			logger().Warn("vmc history: can't remove an old copy", "err", err)
			break
		}
		versions = versions[1:]
	}
	return stamp, nil
}

// historyVersions lists the copies in dir (relative to the root), oldest
// first. The names are UTC times, so they sort by age.
func (s *Backend) historyVersions(dir string) []string {
	d, err := s.root.OpenFile(dir, os.O_RDONLY, 0)
	if err != nil {
		return nil
	}
	defer d.Close()
	entries, _ := d.ReadDir(-1)
	var out []string
	for _, e := range entries {
		n := e.Name()
		if e.Type().IsRegular() && strings.HasSuffix(n, ".bin") && !strings.HasPrefix(n, ".") {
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
