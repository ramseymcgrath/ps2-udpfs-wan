package fs

import (
	"crypto/sha256"
	"encoding/binary"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"
	"time"

	"github.com/pcm720/udpfsd/udpfs"
)

// CardsPath is the reserved directory clients use to keep copies of memory
// cards in sync:
//
//   - list.txt has a "template <SHA-256>" line ("-" without a template), then a
//     "<SHA-256> <Unix time of the last change> <path>" line for each game's
//     card with saves on it. The hash is all zeros if the server can't read the
//     card. Opening the list returns EAGAIN until every card that
//     changed has been hashed.
//   - <SHA-256>/<path> reads the card at path as long as it has that hash, also
//     while a session has the card open for writing.
//   - Writing a whole card to <SHA-256>/<path> replaces the card at path when
//     the file is closed, if the hash matches.
const CardsPath = ".udpfs-cards"

// maxEqualCards is how many cards can have the same saves, such as one card
// copied to each version of a game. If more are equal, they are copies of an
// earlier template and have no saves of their own.
const maxEqualCards = 4

var unreadableCard = strings.Repeat("0", 2*sha256.Size)

type cardEntry struct {
	size  int64
	mtime time.Time
	sum   string
	blank bool // a formatted card without saves
}

func (e *cardEntry) current(info os.FileInfo) bool {
	return e != nil && e.size == info.Size() && e.mtime.Equal(info.ModTime())
}

// isCard reports whether hostPath (from resolvePath) is a game's own card.
func (s *Backend) isCard(hostPath string) bool {
	return s.inVMC(hostPath) && gameCardName.MatchString(filepath.Base(hostPath))
}

// openCards opens target, a path below CardsPath.
func (s *Backend) openCards(target string, flag int, isDir bool) (int32, udpfs.StatInfo, error) {
	if isDir {
		return 0, udpfs.StatInfo{}, os.ErrPermission
	}
	sum, name, _ := strings.Cut(target, "/")
	hostPath, ok := s.resolvePath(name)
	upload := flag != os.O_RDONLY
	if sum == "list.txt" && name == "" && !upload {
		return s.openCardList()
	}
	if !ok || !s.isCard(hostPath) {
		if upload {
			s.stats.openRefused.Add(1)
			return 0, udpfs.StatInfo{}, os.ErrPermission
		}
		return 0, udpfs.StatInfo{}, os.ErrNotExist
	}
	if upload {
		return s.openCardUpload(hostPath, sum)
	}

	data, err := s.readAll(s.rel(hostPath))
	if err != nil || fmt.Sprintf("%x", sha256.Sum256(data)) != sum {
		return 0, udpfs.StatInfo{}, os.ErrNotExist
	}
	return s.registerFile(s.newMemoryFile(string(data), target, time.Now()), true)
}

func (s *Backend) newMemoryFile(data, target string, mtime time.Time) *memoryFile {
	return &memoryFile{Reader: strings.NewReader(data), name: filepath.Join(s.fsRoot, CardsPath, target), mtime: mtime}
}

// findCards lists the template, if there is one, and the games' cards.
func (s *Backend) findCards() []string {
	var cards []string
	if s.vmcTemplate != "" {
		cards = append(cards, filepath.Join("VMC", s.vmcTemplate))
	}
	entries, _ := s.readDir(filepath.Join(s.fsRoot, "VMC"))
	for _, e := range entries {
		if name := filepath.Join("VMC", e.Name()); s.isCard(filepath.Join(s.fsRoot, name)) {
			cards = append(cards, name)
		}
	}
	return cards
}

// HashCards starts hashing the cards that changed since they were last hashed,
// and returns false if there are any. The first time takes a while with many
// cards, so the server starts it before a client asks.
func (s *Backend) HashCards() bool {
	if s.fsRoot == "" {
		return true
	}
	type staleCard struct {
		name string
		info os.FileInfo
	}
	var stale []staleCard
	cards := s.findCards()
	s.Lock()
	defer s.Unlock()
	if s.hashingCards {
		return false
	}
	for _, name := range cards {
		if info, err := s.root.Stat(name); err == nil && info.Mode().IsRegular() && !s.cards[name].current(info) {
			stale = append(stale, staleCard{name, info})
		}
	}
	if len(stale) == 0 {
		return true
	}
	s.hashingCards = true
	go func() {
		start := time.Now()
		for _, c := range stale {
			entry, err := s.hashCard(c.name)
			if err != nil {
				logger().Warn("can't hash the card", "path", c.name, "err", err)
				entry = &cardEntry{size: c.info.Size(), mtime: c.info.ModTime(), sum: unreadableCard}
			}
			s.Lock()
			s.cards[c.name] = entry
			s.Unlock()
		}
		if len(stale) > 1 {
			logger().Info("hashed memory cards", "cards", len(stale), "duration", time.Since(start))
		}
		s.Lock()
		s.hashingCards = false
		s.Unlock()
	}()
	return false
}

func (s *Backend) hashCard(name string) (*cardEntry, error) {
	f, err := s.root.OpenFile(name, os.O_RDONLY, 0)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil {
		return nil, err
	}
	// A sparse file costs nothing to make, but hashing it would stall the
	// card list for every console.
	if info.Size() > maxCardSize {
		return nil, errCardTooBig
	}
	head := make([]byte, 0x40)
	n, err := io.ReadFull(f, head)
	if err != nil && err != io.EOF && err != io.ErrUnexpectedEOF {
		return nil, err
	}
	h := sha256.New()
	h.Write(head[:n])
	if _, err := io.Copy(h, f); err != nil {
		return nil, err
	}
	blank := emptyPS2Card(f, head[:n], info.Size())
	return &cardEntry{size: info.Size(), mtime: info.ModTime(), sum: fmt.Sprintf("%x", h.Sum(nil)), blank: blank}, nil
}

// emptyPS2Card reports whether the card, which starts with head, is a formatted
// PS2 card with nothing but "." and ".." in its root directory. A card that
// isn't in that format may have saves.
func emptyPS2Card(card io.ReaderAt, head []byte, size int64) bool {
	const magic = "Sony PS2 Memory Card Format "
	if len(head) < 0x40 || string(head[:len(magic)]) != magic {
		return false
	}
	le := binary.LittleEndian
	cluster := int64(le.Uint16(head[0x28:])) * int64(le.Uint16(head[0x2A:])) // page size, pages in a cluster
	clusters := int64(le.Uint32(head[0x30:]))
	root := int64(le.Uint32(head[0x34:])) + int64(le.Uint32(head[0x3C:])) // first cluster of the files, the root's among them
	if cluster == 0 || size != clusters*cluster || root >= clusters {
		return false
	}
	var dir [0x42]byte // the "." entry: flags, length of the directory, name
	if _, err := card.ReadAt(dir[:], root*cluster); err != nil {
		return false
	}
	return le.Uint16(dir[:])&0x8020 == 0x8020 && string(dir[0x40:]) == ".\x00" && le.Uint32(dir[4:]) == 2
}

func (s *Backend) openCardList() (int32, udpfs.StatInfo, error) {
	if !s.HashCards() {
		return 0, udpfs.StatInfo{}, udpfs.Errno(-udpfs.EAGAIN)
	}
	cards := s.findCards()
	template := "-"
	var lines strings.Builder
	s.Lock()
	if s.vmcTemplate != "" {
		if e := s.cards[cards[0]]; e != nil && e.sum != unreadableCard {
			template = e.sum
		}
		cards = cards[1:]
	}
	equal := make(map[string]int)
	for _, name := range cards {
		if e := s.cards[name]; e != nil {
			equal[e.sum]++
		}
	}
	for _, name := range cards {
		if e := s.cards[name]; e != nil && !e.blank && e.sum != template && (equal[e.sum] <= maxEqualCards || e.sum == unreadableCard) {
			fmt.Fprintf(&lines, "%s %d %s\n", e.sum, e.mtime.Unix(), filepath.ToSlash(name))
		}
	}
	s.Unlock()
	return s.registerFile(s.newMemoryFile("template "+template+"\n"+lines.String(), "list.txt", time.Now()), true)
}

// cardUpload is a card's next version, in a temporary file next to the card.
type cardUpload struct {
	*os.File
	root      rootFS
	card, tmp string // host path of the card, and the file relative to the root
	sum       string
	done      bool
}

// Sync does nothing: commitCard syncs the whole file once.
func (u *cardUpload) Sync() error { return nil }

func (s *Backend) openCardUpload(hostPath, sum string) (int32, udpfs.StatInfo, error) {
	tmp := hostPath + ".tmp"
	if open, _ := s.getFileState(tmp); open || !s.canWrite(hostPath) {
		logger().Warn("refusing to replace the card: it is being replaced, or not in a writable folder", "path", s.rel(hostPath))
		s.stats.openRefused.Add(1)
		return 0, udpfs.StatInfo{}, os.ErrPermission
	}
	f, err := s.root.OpenFile(s.rel(tmp), os.O_RDWR|os.O_CREATE|os.O_TRUNC, 0644)
	if err != nil {
		return 0, udpfs.StatInfo{}, err
	}
	return s.registerFile(&cardUpload{File: f, root: s.root, card: hostPath, tmp: s.rel(tmp), sum: sum}, false)
}

// Close drops the file unless commitCard has made it the card.
func (u *cardUpload) Close() error {
	err := u.File.Close()
	if !u.done {
		u.root.Remove(u.tmp)
	}
	return err
}

// commitCard replaces the card with the upload if all of it has arrived.
func (s *Backend) commitCard(u *cardUpload) error {
	name := s.rel(u.card)
	if err := u.File.Sync(); err != nil {
		return err
	}
	entry, err := s.hashCard(u.tmp)
	if err != nil {
		return err
	}
	if entry.sum != u.sum {
		logger().Warn("not replacing the card: the upload is incomplete or damaged", "path", name)
		return udpfs.Errno(-udpfs.EIO)
	}
	if _, err := s.root.Stat(name); err == nil && s.vmcHistory > 0 {
		s.snapshotVMC(u.card, time.Now())
	}
	if err := s.root.Rename(u.tmp, name); err != nil {
		return err
	}
	u.done = true
	logger().Info("replaced the card with a client's copy", "path", name)

	// Writes to the old file would be lost without an error
	s.Lock()
	defer s.Unlock()
	s.cards[name] = entry
	for _, h := range s.handles {
		if f, ok := h.(*fileHandle); ok && f.Name() == u.card {
			f.replaced.Store(true)
		}
	}
	return nil
}
