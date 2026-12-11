package webapi

import (
	"bytes"
	"sync"
	"time"
)

// LogLine is one line the server logged.
type LogLine struct {
	Seq  uint64    `json:"seq"`
	Time time.Time `json:"ts"`
	Msg  string    `json:"msg"`
}

// LogRing keeps the most recent log lines in memory for the admin UI. It is
// an io.Writer: give it to log.SetOutput through an io.MultiWriter next to
// the real output. Lines are split on '\n'; a write without a trailing
// newline is held until the rest arrives.
type LogRing struct {
	mu      sync.Mutex
	lines   []LogLine
	start   int // index of the oldest line in lines (a circular buffer once full)
	cap     int
	nextSeq uint64
	partial []byte
	now     func() time.Time
}

// maxLineBytes caps one stored line; a longer one is cut.
const maxLineBytes = 4096

// NewLogRing returns a ring holding up to n lines (at least 1).
func NewLogRing(n int) *LogRing {
	return &LogRing{cap: max(n, 1), nextSeq: 1, now: time.Now}
}

// Write stores every complete line in p. It never fails.
func (r *LogRing) Write(p []byte) (int, error) {
	r.mu.Lock()
	defer r.mu.Unlock()
	buf := p
	for len(buf) > 0 {
		i := bytes.IndexByte(buf, '\n')
		if i < 0 {
			if len(r.partial) < maxLineBytes {
				r.partial = append(r.partial, buf[:min(len(buf), maxLineBytes-len(r.partial))]...)
			}
			break
		}
		line := buf[:i]
		if len(r.partial) > 0 {
			line = append(r.partial, line[:min(len(line), max(maxLineBytes-len(r.partial), 0))]...)
			r.partial = nil
		}
		r.addLocked(string(line[:min(len(line), maxLineBytes)]))
		buf = buf[i+1:]
	}
	return len(p), nil
}

func (r *LogRing) addLocked(msg string) {
	l := LogLine{Seq: r.nextSeq, Time: r.now().UTC(), Msg: msg}
	r.nextSeq++
	if len(r.lines) < r.cap {
		r.lines = append(r.lines, l)
		return
	}
	r.lines[r.start] = l
	r.start = (r.start + 1) % r.cap
}

// Since returns up to limit lines with Seq > after, oldest first, and the
// Seq of the newest line stored (0 when empty). limit <= 0 means all.
// When more than limit lines are newer than after, the newest limit are
// returned.
func (r *LogRing) Since(after uint64, limit int) ([]LogLine, uint64) {
	r.mu.Lock()
	defer r.mu.Unlock()
	n := len(r.lines)
	out := make([]LogLine, 0, min(n, max(limit, 0)+1))
	for i := 0; i < n; i++ {
		l := r.lines[(r.start+i)%n]
		if l.Seq > after {
			out = append(out, l)
		}
	}
	if limit > 0 && len(out) > limit {
		out = out[len(out)-limit:]
	}
	return out, r.nextSeq - 1
}
