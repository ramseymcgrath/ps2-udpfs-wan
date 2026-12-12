// Package logging sets up the server's structured logs (log/slog).
//
// Code that still uses the standard log package goes through the same
// handler: a "component: message" line becomes a record with that component
// as an attribute, so every line comes out structured.
package logging

import (
	"context"
	"fmt"
	"io"
	"log"
	"log/slog"
	"regexp"
	"strings"
)

// Setup makes slog's default logger, and the standard log package, write
// records to w in format "json" or "text" at level (debug, info, warn,
// error) and above.
func Setup(w io.Writer, format, level string) error {
	var lv slog.Level
	if err := lv.UnmarshalText([]byte(level)); err != nil {
		return fmt.Errorf("log level %q: want debug, info, warn or error", level)
	}
	opts := &slog.HandlerOptions{Level: lv}
	var h slog.Handler
	switch strings.ToLower(format) {
	case "json":
		h = slog.NewJSONHandler(w, opts)
	case "text", "":
		h = slog.NewTextHandler(w, opts)
	default:
		return fmt.Errorf("log format %q: want json or text", format)
	}
	slog.SetDefault(slog.New(h))
	// slog.SetDefault already routes the log package to h at Info; replace
	// that bridge with one that turns "component: message" into an attribute
	log.SetFlags(0)
	log.SetPrefix("")
	log.SetOutput(bridge{h})
	return nil
}

// Component returns a logger for one part of the server.
func Component(name string) *slog.Logger {
	return slog.Default().With("component", name)
}

// A component is one lowercase word ("fs", "udpfsd2"): a longer prefix,
// like "keys required: ...", is part of the message
var prefix = regexp.MustCompile(`^([a-z][a-z0-9_-]*[a-z0-9]): `)

// bridge writes standard log package lines as slog records.
type bridge struct{ h slog.Handler }

func (b bridge) Write(p []byte) (int, error) {
	msg := strings.TrimRight(string(p), "\n")
	level := slog.LevelInfo
	var attrs []slog.Attr
	if m := prefix.FindStringSubmatch(msg); m != nil {
		attrs = append(attrs, slog.String("component", m[1]))
		msg = msg[len(m[0]):]
	}
	if lower := strings.ToLower(msg); strings.Contains(lower, "fail") || strings.Contains(lower, "error") ||
		strings.Contains(lower, "refus") || strings.Contains(lower, "panic") {
		level = slog.LevelWarn
	}
	ctx := context.Background()
	if !b.h.Enabled(ctx, level) {
		return len(p), nil
	}
	r := slog.NewRecord(timeNow(), level, msg, 0)
	r.AddAttrs(attrs...)
	return len(p), b.h.Handle(ctx, r)
}
