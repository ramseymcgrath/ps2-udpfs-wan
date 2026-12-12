package fs

import (
	"crypto/rand"
	"errors"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"time"
)

// CardVersion is one copy of a card in the history.
type CardVersion struct {
	Name    string
	Size    int64
	ModTime time.Time
}

// Card is a memory card in the VMC folder and the copies of it kept in the history.
type Card struct {
	Name     string
	Size     int64
	ModTime  time.Time
	Open     bool
	Versions []CardVersion // newest first
}

// Errors from RestoreCard.
var (
	ErrReadOnly      = errors.New("the share is read-only")
	ErrCardOpen      = errors.New("the card is open in a session")
	ErrNoSuchCard    = errors.New("no such memory card")
	ErrNoSuchVersion = errors.New("no such card version")
)

// cardFiles finds the VMC folder (any case) and lists it.
func (s *Backend) cardFiles() (string, []os.DirEntry, error) {
	if s.fsRoot == "" {
		return "", nil, nil
	}
	entries, err := s.readDir(s.fsRoot)
	if err != nil {
		return "", nil, err
	}
	for _, e := range entries {
		if e.IsDir() && strings.EqualFold(e.Name(), "VMC") {
			dir := filepath.Join(s.fsRoot, e.Name())
			files, err := s.readDir(dir)
			return dir, files, err
		}
	}
	return "", nil, nil
}

// Cards lists the cards directly in VMC, sorted by name, with their copies newest first.
func (s *Backend) Cards() ([]Card, error) {
	dir, files, err := s.cardFiles()
	if err != nil {
		return nil, err
	}
	var cards []Card
	for _, e := range files {
		name := e.Name()
		if strings.HasPrefix(name, ".") || !e.Type().IsRegular() {
			continue
		}
		info, err := e.Info()
		if err != nil {
			return nil, err
		}
		open, _ := s.getFileState(filepath.Join(dir, name))
		c := Card{Name: name, Size: info.Size(), ModTime: info.ModTime(), Open: open}
		history := filepath.Join(HistoryDir, name)
		for _, v := range slices.Backward(s.historyVersions(history)) {
			st, err := s.root.Stat(filepath.Join(history, v))
			if errors.Is(err, os.ErrNotExist) {
				continue
			}
			if err != nil {
				return nil, err
			}
			c.Versions = append(c.Versions, CardVersion{Name: v, Size: st.Size(), ModTime: st.ModTime()})
		}
		cards = append(cards, c)
	}
	return cards, nil
}

// RestoreCard puts a copy from the history back over a card. It refuses while a handle is open on the card, and saves the card it replaces as a new copy first, so a restore can be undone.
func (s *Backend) RestoreCard(card, version string) error {
	if card == "" || strings.HasPrefix(card, ".") || strings.ContainsAny(card, `/\`) {
		return ErrNoSuchCard
	}
	s.cardMu.Lock()
	defer s.cardMu.Unlock()
	dir, files, err := s.cardFiles()
	if err != nil {
		return err
	}
	if !slices.ContainsFunc(files, func(e os.DirEntry) bool { return e.Name() == card && e.Type().IsRegular() }) {
		return ErrNoSuchCard
	}
	history := filepath.Join(HistoryDir, card)
	if !slices.Contains(s.historyVersions(history), version) {
		return ErrNoSuchVersion
	}
	if s.readOnly {
		return ErrReadOnly
	}
	path := filepath.Join(dir, card)
	if open, _ := s.getFileState(path); open {
		return ErrCardOpen
	}

	// Saving the current card may prune the version we want.
	data, err := s.readAll(filepath.Join(history, version))
	if err != nil {
		return err
	}
	saved, err := s.saveVMC(path, time.Now(), false)
	if err != nil {
		return err
	}
	tmp := filepath.Join(s.rel(dir), ".tmp-"+rand.Text())
	defer s.root.Remove(tmp)
	if err := s.writeAll(tmp, data); err != nil {
		return err
	}
	if err := s.root.Rename(tmp, s.rel(path)); err != nil {
		return err
	}
	s.stats.cardsRestored.Add(1)
	logger().Info("vmc: restored a card", "card", card, "version", version, "copy", saved)
	return nil
}
