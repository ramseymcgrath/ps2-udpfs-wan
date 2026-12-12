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
// the server copies the template to it first. It looks for the template in
// the card's own folder, then in VMC. Saves on the template carry over, and
// the PS2 doesn't have to copy 8 MB over the network. An empty name turns
// it off.
func WithVMCTemplate(name string) func(s *Backend) {
	return func(s *Backend) {
		s.vmcTemplate = name
	}
}

// createVMCCard makes the missing card at hostPath. A card in a profile's
// folder below VMC starts as a copy of the card with the same name in VMC,
// so existing saves carry over. Otherwise a per-game card is copied from
// the template. It copies to a temporary name and renames, so a client
// never sees half a card. Returns whether the card now exists.
func (s *Backend) createVMCCard(hostPath string) bool {
	if !s.inVMC(hostPath) {
		return false
	}
	rel := s.rel(hostPath)
	folder, name := filepath.Dir(rel), filepath.Base(rel)
	vmc, _, _ := splitVMC(rel)
	nested := folder != vmc

	var data []byte
	var err error
	source := filepath.Join(vmc, name)
	if nested {
		if err := s.root.MkdirAll(folder, 0755); err != nil {
			logger().Warn("vmc: can't make the card folder", "path", folder, "err", err)
			return false
		}
		data, err = s.readAll(source)
	}
	fromTemplate := !nested || errors.Is(err, os.ErrNotExist)
	if fromTemplate {
		if s.vmcTemplate == "" || !gameCardName.MatchString(name) {
			logger().Info("vmc: card doesn't exist and isn't made", "path", rel,
				"why", map[bool]string{true: "no -vmc-template", false: "not a <title ID>_<slot>.bin name"}[s.vmcTemplate == ""])
			return false
		}
		source = filepath.Join(folder, s.vmcTemplate)
		data, err = s.readAll(source)
		if nested && errors.Is(err, os.ErrNotExist) {
			source = filepath.Join(vmc, s.vmcTemplate)
			data, err = s.readAll(source)
		}
	}
	if err != nil {
		if fromTemplate {
			logger().Warn("vmc: can't make the card: template unreadable", "path", rel, "template", s.vmcTemplate, "err", err)
		} else {
			logger().Warn("vmc: can't read the source card", "path", rel, "source", source, "err", err)
		}
		return false
	}
	tmp := filepath.Join(folder, ".tmp-"+name)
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
	if fromTemplate {
		logger().Info("vmc: made the card from the template", "path", rel, "template", s.vmcTemplate)
	} else {
		logger().Info("vmc: copied the top-level card", "path", rel, "source", source)
	}
	s.stats.cardsCreated.Add(1)
	return true
}
