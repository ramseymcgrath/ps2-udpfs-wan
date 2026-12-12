package logging

import (
	"bytes"
	"encoding/json"
	"log"
	"log/slog"
	"strings"
	"testing"
	"time"
)

func lines(t *testing.T, buf *bytes.Buffer) []map[string]any {
	t.Helper()
	var out []map[string]any
	for _, l := range strings.Split(strings.TrimSpace(buf.String()), "\n") {
		if l == "" {
			continue
		}
		var m map[string]any
		if err := json.Unmarshal([]byte(l), &m); err != nil {
			t.Fatalf("not JSON: %q: %v", l, err)
		}
		out = append(out, m)
	}
	return out
}

func TestBridgeMakesLogLinesStructured(t *testing.T) {
	timeNow = func() time.Time { return time.Date(2026, 12, 12, 0, 0, 0, 0, time.UTC) }
	t.Cleanup(func() { timeNow = time.Now })
	var buf bytes.Buffer
	if err := Setup(&buf, "json", "info"); err != nil {
		t.Fatal(err)
	}
	log.Printf("udpfsd2: new session %08x", 0x1234)
	log.Printf("fs: refusing to open %s", "/share/x")
	log.Printf("keys required: no component here")
	Component("fs").Debug("hidden at info")
	Component("fs").Info("card made", "path", "VMC/A.bin")

	got := lines(t, &buf)
	if len(got) != 4 {
		t.Fatalf("got %d lines: %s", len(got), buf.String())
	}
	if got[0]["component"] != "udpfsd2" || got[0]["msg"] != "new session 00001234" || got[0]["level"] != "INFO" {
		t.Errorf("line 1: %v", got[0])
	}
	if got[1]["level"] != "WARN" || got[1]["component"] != "fs" {
		t.Errorf("line 2: %v", got[1])
	}
	if _, ok := got[2]["component"]; ok || got[2]["msg"] != "keys required: no component here" {
		t.Errorf("line 3: %v", got[2])
	}
	if got[3]["path"] != "VMC/A.bin" || got[3]["component"] != "fs" {
		t.Errorf("line 4: %v", got[3])
	}
}

func TestSetupRejectsBadValues(t *testing.T) {
	var buf bytes.Buffer
	if Setup(&buf, "xml", "info") == nil || Setup(&buf, "json", "loud") == nil {
		t.Fatal("bad format or level accepted")
	}
	if err := Setup(&buf, "text", "debug"); err != nil {
		t.Fatal(err)
	}
	slog.Debug("shown")
	if !strings.Contains(buf.String(), "shown") {
		t.Fatal("debug not shown at debug level")
	}
}
