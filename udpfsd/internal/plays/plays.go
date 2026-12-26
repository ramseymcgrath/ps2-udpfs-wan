// Package plays records game sessions and summarizes them per console.
package plays

import (
	"bufio"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log/slog"
	"math"
	"os"
	"path"
	"path/filepath"
	"regexp"
	"sort"
	"strings"
	"sync"
	"time"

	"github.com/pcm720/udpfsd/internal/logging"
)

func logger() *slog.Logger { return logging.Component("plays") }

// Play is one completed session. Path is relative to the share root.
type Play struct {
	Console string `json:"console"`
	Path    string `json:"path"`
	GameID  string `json:"game_id,omitempty"`
	Start   int64  `json:"start"`
	Seconds int64  `json:"seconds"`
}

type activePlay struct {
	path       string
	start      time.Time
	lastActive time.Time
}

func (a activePlay) play(console string) Play {
	return Play{
		Console: console,
		Path:    a.path,
		GameID:  gameID(a.path),
		Start:   a.start.Unix(),
		Seconds: int64(a.lastActive.Sub(a.start) / time.Second),
	}
}

type total struct {
	last    int64
	seconds int64
	gameID  string
}

func (t total) add(p Play) total {
	t.seconds += p.Seconds
	end := p.Start + p.Seconds
	if end >= t.last {
		t.last = end
		t.gameID = p.GameID
	}
	return t
}

// Log keeps completed totals and at most one active session per console.
type Log struct {
	mu           sync.Mutex
	gap          time.Duration
	file         *os.File
	needsNewline bool
	active       map[string]activePlay
	totals       map[string]map[string]total
}

// Open loads the JSON Lines log and opens it for appending. An empty path
// keeps the log in memory.
func Open(path string, gap time.Duration) (*Log, error) {
	l := &Log{
		gap:    gap,
		active: make(map[string]activePlay),
		totals: make(map[string]map[string]total),
	}
	if path == "" {
		return l, nil
	}
	if err := os.MkdirAll(filepath.Dir(path), 0700); err != nil {
		return nil, err
	}
	f, err := os.OpenFile(path, os.O_RDWR|os.O_CREATE|os.O_APPEND, 0600)
	if err != nil {
		return nil, err
	}
	l.file = f
	r := bufio.NewReader(f)
	for line := 1; ; line++ {
		b, err := r.ReadBytes('\n')
		if err != nil && !errors.Is(err, io.EOF) {
			f.Close()
			return nil, err
		}
		if len(b) > 0 {
			l.needsNewline = b[len(b)-1] != '\n'
			p := Play{Start: math.MinInt64, Seconds: -1}
			if err := json.Unmarshal(b, &p); err != nil || p.Console == "" || p.Path == "" ||
				p.Seconds < 0 || p.Start == math.MinInt64 || p.Start > math.MaxInt64-p.Seconds {
				logger().Warn("skipping malformed play", "path", path, "line", line, "err", err)
			} else {
				l.add(p)
			}
		}
		if err != nil {
			return l, nil
		}
	}
}

// Counts returns the numbers of distinct games and consoles in the completed log.
func (l *Log) Counts() (games, consoles int) {
	l.mu.Lock()
	defer l.mu.Unlock()
	paths := make(map[string]struct{})
	for _, totals := range l.totals {
		for path := range totals {
			paths[path] = struct{}{}
		}
	}
	return len(paths), len(l.totals)
}

// Activity records a read of a game at a share-relative path.
func (l *Log) Activity(console, path string, now time.Time) {
	l.mu.Lock()
	defer l.mu.Unlock()
	if a, ok := l.active[console]; ok && a.path == path && now.Sub(a.lastActive) <= l.gap {
		if now.After(a.lastActive) {
			a.lastActive = now
			l.active[console] = a
		}
		return
	}
	l.end(console)
	l.active[console] = activePlay{path: path, start: now, lastActive: now}
}

// End finishes the console's active play, if any.
func (l *Log) End(console string) {
	l.mu.Lock()
	defer l.mu.Unlock()
	l.end(console)
}

// Expire finishes plays with no activity for longer than the gap.
func (l *Log) Expire(now time.Time) {
	l.mu.Lock()
	defer l.mu.Unlock()
	for console, a := range l.active {
		if now.Sub(a.lastActive) > l.gap {
			l.end(console)
		}
	}
}

// Close finishes all active plays and closes the log file.
func (l *Log) Close() error {
	l.mu.Lock()
	defer l.mu.Unlock()
	for console := range l.active {
		l.end(console)
	}
	if l.file == nil {
		return nil
	}
	err := l.file.Close()
	l.file = nil
	return err
}

func (l *Log) end(console string) {
	a, ok := l.active[console]
	if !ok {
		return
	}
	delete(l.active, console)
	p := a.play(console)
	if l.file != nil {
		b, _ := json.Marshal(p)
		b = append(b, '\n')
		if l.needsNewline {
			b = append([]byte{'\n'}, b...)
		}
		n, err := l.file.Write(b)
		if n > 0 {
			l.needsNewline = b[n-1] != '\n'
		}
		if err != nil {
			logger().Warn("could not append play", "path", l.file.Name(), "err", err)
		}
	}
	l.add(p)
}

func (l *Log) add(p Play) {
	totals := l.totals[p.Console]
	if totals == nil {
		totals = make(map[string]total)
		l.totals[p.Console] = totals
	}
	totals[p.Path] = totalFor(totals, p.Path).add(p)
}

func totalFor(totals map[string]total, path string) total {
	t, ok := totals[path]
	if !ok {
		t.last = math.MinInt64
	}
	return t
}

// Summary returns a snapshot sorted by most recent play, then by path.
// An active play contributes time only through its last activity.
func (l *Log) Summary(console string, _ time.Time) []byte {
	type row struct {
		path string
		total
	}
	l.mu.Lock()
	totals := l.totals[console]
	active, hasActive := l.active[console]
	rows := make([]row, 0, len(totals)+1)
	for path, t := range totals {
		if !hasActive || path != active.path {
			rows = append(rows, row{path, t})
		}
	}
	if hasActive {
		t := totalFor(totals, active.path).add(active.play(console))
		rows = append(rows, row{active.path, t})
	}
	l.mu.Unlock()

	sort.Slice(rows, func(i, j int) bool {
		if rows[i].last == rows[j].last {
			return rows[i].path < rows[j].path
		}
		return rows[i].last > rows[j].last
	})
	b := []byte{}
	for _, r := range rows {
		id := r.gameID
		if id == "" {
			id = "-"
		}
		b = fmt.Appendf(b, "%s %d %d %s\n", id, r.last, r.seconds, r.path)
	}
	return b
}

var gameIDPattern = regexp.MustCompile(`[A-Z]{4}[_-][0-9]{3}\.?[0-9]{2}`)

func gameID(imagePath string) string {
	id := gameIDPattern.FindString(path.Base(imagePath))
	if id == "" {
		return ""
	}
	return id[:4] + "_" + id[5:8] + "." + strings.TrimPrefix(id[8:], ".")
}
