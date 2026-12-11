package webapi

import (
	"errors"
	"io/fs"
	"os"
	"path"
	"path/filepath"
	"regexp"
	"slices"
	"sort"
	"strings"
	"sync"
	"time"
)

// Game is one disc image under DVD/ or CD/.
type Game struct {
	Path     string    `json:"path"`               // relative to the FS root, forward slashes
	Title    string    `json:"title"`              // file name without the title ID and extension
	TitleID  string    `json:"title_id,omitempty"` // e.g. SLUS_203.12, when the name carries one
	Media    string    `json:"media"`              // DVD or CD
	Format   string    `json:"format"`             // ISO, ZSO, CSO or CHD
	Size     int64     `json:"size"`               // bytes on disk
	Modified time.Time `json:"modified"`
	// Playable is false for a compressed format this build does not
	// decompress (CHD without cgo, or -no-compression).
	Playable bool `json:"playable"`
}

// MemoryCard is one virtual memory card image under VMC/.
type MemoryCard struct {
	Path     string    `json:"path"`
	Name     string    `json:"name"`
	Size     int64     `json:"size"`
	Modified time.Time `json:"modified"`
}

// Library is a scan of the served directory.
type Library struct {
	ScannedAt   time.Time    `json:"scanned_at"`
	ScanMillis  int64        `json:"scan_ms"`
	Games       []Game       `json:"games"`
	MemoryCards []MemoryCard `json:"memory_cards"`
	GameBytes   int64        `json:"game_bytes"`
	// Errors lists folders that could not be read (missing folders are
	// not errors: a library may have no CD/ or VMC/).
	Errors []string `json:"errors"`
}

// titleIDRe matches the OPL naming convention "SLUS_203.12.Name" (also with
// a dash, space or no separator after the ID, as NHDDL accepts).
var titleIDRe = regexp.MustCompile(`^([A-Z]{4})[_-](\d{3})\.(\d{2})[ ._-]?(.*)$`)

// splitTitle turns a file name without its extension into title and ID.
func splitTitle(stem string) (title, id string) {
	if m := titleIDRe.FindStringSubmatch(stem); m != nil {
		title = strings.TrimSpace(m[4])
		if title == "" {
			title = stem
		}
		return title, m[1] + "_" + m[2] + "." + m[3]
	}
	return stem, ""
}

// scanDepth is how many folder levels below DVD/ and CD/ are searched.
const scanDepth = 3

// libraryScanner scans the FS root, caching the result for ttl.
type libraryScanner struct {
	root        string
	compressed  []string // extensions this build decompresses, e.g. ".zso"
	ttl         time.Duration
	mu          sync.Mutex
	cached      *Library
	scanRunning chan struct{}
}

var imageFormats = map[string]string{
	".iso": "ISO", ".zso": "ZSO", ".ziso": "ZSO", ".cso": "CSO", ".ciso": "CSO", ".chd": "CHD",
}

func (l *libraryScanner) get(force bool) *Library {
	l.mu.Lock()
	if !force && l.cached != nil && time.Since(l.cached.ScannedAt) < l.ttl {
		c := l.cached
		l.mu.Unlock()
		return c
	}
	if ch := l.scanRunning; ch != nil {
		// Someone else is scanning: wait for that result.
		l.mu.Unlock()
		<-ch
		l.mu.Lock()
		c := l.cached
		l.mu.Unlock()
		return c
	}
	ch := make(chan struct{})
	l.scanRunning = ch
	l.mu.Unlock()

	lib := l.scan()

	l.mu.Lock()
	l.cached = lib
	l.scanRunning = nil
	l.mu.Unlock()
	close(ch)
	return lib
}

func (l *libraryScanner) scan() *Library {
	t0 := time.Now()
	lib := &Library{ScannedAt: t0.UTC(), Games: []Game{}, MemoryCards: []MemoryCard{}, Errors: []string{}}
	for _, media := range []string{"DVD", "CD"} {
		l.scanGames(lib, media)
	}
	l.scanCards(lib)
	sort.Slice(lib.Games, func(i, j int) bool {
		a, b := strings.ToLower(lib.Games[i].Title), strings.ToLower(lib.Games[j].Title)
		if a != b {
			return a < b
		}
		return lib.Games[i].Path < lib.Games[j].Path
	})
	sort.Slice(lib.MemoryCards, func(i, j int) bool { return lib.MemoryCards[i].Path < lib.MemoryCards[j].Path })
	lib.ScanMillis = time.Since(t0).Milliseconds()
	return lib
}

// statEntry returns the size and time of a directory entry, following a
// symlink to a regular file. ok is false for anything that is not a file.
func statEntry(full string, d fs.DirEntry) (size int64, mod time.Time, ok bool) {
	info, err := d.Info()
	if err != nil {
		return 0, time.Time{}, false
	}
	if info.Mode()&fs.ModeSymlink != 0 {
		if info, err = os.Stat(full); err != nil {
			return 0, time.Time{}, false
		}
	}
	if !info.Mode().IsRegular() {
		return 0, time.Time{}, false
	}
	return info.Size(), info.ModTime().UTC(), true
}

func (l *libraryScanner) scanGames(lib *Library, media string) {
	base := filepath.Join(l.root, media)
	err := filepath.WalkDir(base, func(full string, d fs.DirEntry, err error) error {
		if err != nil {
			if full == base && os.IsNotExist(err) {
				return filepath.SkipAll
			}
			lib.Errors = append(lib.Errors, l.rel(full)+": "+errText(err))
			if d != nil && d.IsDir() {
				return filepath.SkipDir
			}
			return nil
		}
		name := d.Name()
		if d.IsDir() {
			if full != base && (strings.HasPrefix(name, ".") || strings.Count(l.rel(full), "/") > scanDepth) {
				return filepath.SkipDir
			}
			return nil
		}
		if strings.HasPrefix(name, ".") {
			return nil
		}
		ext := strings.ToLower(filepath.Ext(name))
		format, ok := imageFormats[ext]
		if !ok {
			return nil
		}
		size, mod, ok := statEntry(full, d)
		if !ok {
			return nil
		}
		title, id := splitTitle(strings.TrimSuffix(name, filepath.Ext(name)))
		lib.Games = append(lib.Games, Game{
			Path:     l.rel(full),
			Title:    title,
			TitleID:  id,
			Media:    media,
			Format:   format,
			Size:     size,
			Modified: mod,
			Playable: ext == ".iso" || slices.Contains(l.compressed, ext),
		})
		lib.GameBytes += size
		return nil
	})
	if err != nil {
		lib.Errors = append(lib.Errors, media+": "+errText(err))
	}
}

func (l *libraryScanner) scanCards(lib *Library) {
	base := filepath.Join(l.root, "VMC")
	entries, err := os.ReadDir(base)
	if err != nil {
		if !os.IsNotExist(err) {
			lib.Errors = append(lib.Errors, "VMC: "+errText(err))
		}
		return
	}
	for _, d := range entries {
		name := d.Name()
		if d.IsDir() || strings.HasPrefix(name, ".") {
			continue
		}
		full := filepath.Join(base, name)
		size, mod, ok := statEntry(full, d)
		if !ok {
			continue
		}
		lib.MemoryCards = append(lib.MemoryCards, MemoryCard{
			Path:     l.rel(full),
			Name:     strings.TrimSuffix(name, filepath.Ext(name)),
			Size:     size,
			Modified: mod,
		})
	}
}

// rel turns a host path below the root into a forward-slash relative path.
func (l *libraryScanner) rel(full string) string {
	r, err := filepath.Rel(l.root, full)
	if err != nil {
		return filepath.ToSlash(full)
	}
	return filepath.ToSlash(r)
}

// errText is an error message without the host path os errors carry.
func errText(err error) string {
	var pe *fs.PathError
	if errors.As(err, &pe) {
		return pe.Err.Error()
	}
	return err.Error()
}

// libEntry is what a client path resolves to in the library.
type libEntry struct {
	Path    string // library path
	Title   string
	TitleID string
	Kind    string // game or memory_card
}

// index maps client path keys to library entries. A compressed image is
// also listed under the name the server shows clients for it: the file
// name with ".iso" appended (DVD/Game.zso is opened as DVD/Game.zso.iso).
func (lib *Library) index() map[string]libEntry {
	m := make(map[string]libEntry, len(lib.Games)*2+len(lib.MemoryCards))
	for _, g := range lib.Games {
		e := libEntry{Path: g.Path, Title: g.Title, TitleID: g.TitleID, Kind: "game"}
		m[clientPathKey(g.Path)] = e
		if g.Format != "ISO" {
			m[clientPathKey(g.Path+".iso")] = e
		}
	}
	for _, c := range lib.MemoryCards {
		m[clientPathKey(c.Path)] = libEntry{Path: c.Path, Title: c.Name, Kind: "memory_card"}
	}
	return m
}

// clientPathKey normalizes a path a PS2 sent (leading slashes, backslashes,
// any case) to compare it with library paths.
func clientPathKey(p string) string {
	p = strings.ReplaceAll(p, "\\", "/")
	p = strings.TrimLeft(p, "/")
	return strings.ToLower(path.Clean(p))
}
