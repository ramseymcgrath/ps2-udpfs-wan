package fs

import (
	"errors"
	"os"
	"path/filepath"
	"regexp"
)

// gameCardName matches a per-game memory card as NHDDL names it,
// <title ID>_<slot>.bin, e.g. SLUS_214.47_0.bin
var gameCardName = regexp.MustCompile(`^[A-Z]{4}_[0-9]{3}\.[0-9]{2}_[0-9]\.bin$`)

// WithVMCTemplate makes the server create a game's memory card on first
// open: when a client opens VMC/<title ID>_<slot>.bin and it doesn't exist,
// the server copies VMC/<name> to it first. Saves on the template carry
// over, and the PS2 doesn't have to copy 8 MB over the network. An empty
// name turns it off.
func WithVMCTemplate(name string) func(s *Backend) {
	return func(s *Backend) {
		s.vmcTemplate = name
	}
}

// createGameCard makes the missing card at hostPath from the template.
// It copies to a temporary name and renames, so a client never sees half a
// card. Returns whether the card now exists.
func (s *Backend) createGameCard(hostPath string) bool {
	if !s.inVMC(hostPath) {
		return false
	}
	rel := s.rel(hostPath)
	s.cardMake.Lock()
	defer s.cardMake.Unlock()
	// Only a card that isn't there: one the server can't read, or a symlink to
	// one, has saves the template must not replace.
	if info, err := s.root.Lstat(rel); err == nil && info.Mode().IsRegular() {
		return true // made by another open while this one waited
	} else if !errors.Is(err, os.ErrNotExist) {
		logger().Warn("vmc: can't read the card", "path", rel, "err", err)
		return false
	}
	if s.vmcTemplate == "" || !gameCardName.MatchString(filepath.Base(hostPath)) {
		logger().Info("vmc: card doesn't exist and isn't made", "path", rel,
			"why", map[bool]string{true: "no -vmc-template", false: "not a <title ID>_<slot>.bin name"}[s.vmcTemplate == ""])
		return false
	}
	if !s.canWrite(hostPath) {
		logger().Warn("vmc: can't make the card: not in a writable folder", "path", rel)
		return false
	}
	template := filepath.Join(filepath.Dir(rel), s.vmcTemplate)
	data, err := s.readAll(template)
	if err != nil {
		logger().Warn("vmc: can't make the card: template unreadable", "path", rel, "template", s.vmcTemplate, "err", err)
		return false
	}
	tmp := filepath.Join(filepath.Dir(rel), ".tmp-"+filepath.Base(rel))
	if err := s.writeAll(tmp, data); err != nil {
		logger().Warn("vmc: can't make the card", "path", rel, "err", err)
		s.root.Remove(tmp)
		return false
	}
	if err := s.root.Rename(tmp, rel); err != nil {
		logger().Warn("vmc: can't make the card", "path", rel, "err", err)
		s.root.Remove(tmp)
		return false
	}
	logger().Info("vmc: made the card from the template", "path", rel, "template", s.vmcTemplate)
	s.stats.cardsCreated.Add(1)
	return true
}
