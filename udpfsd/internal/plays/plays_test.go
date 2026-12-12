package plays

import (
	"os"
	"path/filepath"
	"testing"
	"time"
)

func openTestLog(t *testing.T, path string, gap time.Duration) *Log {
	t.Helper()
	l, err := Open(path, gap)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		if err := l.Close(); err != nil {
			t.Error(err)
		}
	})
	return l
}

func checkSummary(t *testing.T, l *Log, console string, now time.Time, want string) {
	t.Helper()
	if got := l.Summary(console, now); got == nil || string(got) != want {
		t.Fatalf("summary for %q = %q, want %q", console, got, want)
	}
}

func TestReplayTotals(t *testing.T) {
	f := filepath.Join(t.TempDir(), ".udpfsd", "plays.jsonl")
	l := openTestLog(t, f, time.Minute)
	start := time.Unix(100, 750000000)
	game := "DVD/SLUS-21447.Some Game.iso"
	l.Activity("a", game, start)
	l.Activity("a", game, start.Add(2900*time.Millisecond))
	l.End("a")
	l.Activity("a", game, start.Add(10*time.Second))
	l.Activity("a", game, start.Add(14*time.Second))
	l.Activity("b", game, start)
	l.Activity("a", game, start.Add(14*time.Second))
	if err := l.Close(); err != nil {
		t.Fatal(err)
	}

	reopened := openTestLog(t, f, time.Minute)
	checkSummary(t, reopened, "a", start, "SLUS_214.47 114 6 DVD/SLUS-21447.Some Game.iso\n")
	checkSummary(t, reopened, "b", start, "SLUS_214.47 100 0 DVD/SLUS-21447.Some Game.iso\n")
	if games, consoles := reopened.Counts(); games != 1 || consoles != 2 {
		t.Fatalf("counts = %d games, %d consoles", games, consoles)
	}
}

func TestGapSwitchAndExpiry(t *testing.T) {
	gap := 3 * time.Second
	l := openTestLog(t, "", gap)
	start := time.Unix(100, 0)
	at := func(seconds int) time.Time { return start.Add(time.Duration(seconds) * time.Second) }
	read := func(path string, seconds int) { l.Activity("ps2", path, at(seconds)) }

	read("A.iso", 0)
	read("A.iso", 3)
	read("A.iso", 7)
	read("A.iso", 8)
	checkSummary(t, l, "ps2", at(10), "- 108 4 A.iso\n")
	read("B.iso", 9)
	checkSummary(t, l, "ps2", at(10), "- 109 0 B.iso\n- 108 4 A.iso\n")
	l.Expire(at(12))
	if a, ok := l.active["ps2"]; !ok || a.path != "B.iso" {
		t.Fatal("play expired at the gap boundary")
	}
	l.Expire(at(13))
	if len(l.active) != 0 {
		t.Fatal("idle play not expired")
	}
	checkSummary(t, l, "ps2", at(13), "- 109 0 B.iso\n- 108 4 A.iso\n")
}

func TestSummaryOrderAndFormat(t *testing.T) {
	l := openTestLog(t, "", time.Minute)
	now := time.Unix(250, 0)
	l.Activity("ps2", "DVD/Z Game.iso", now)
	l.Activity("ps2", "DVD/SLUS_214.47.A Game.iso", now)
	l.Activity("ps2", "CD/B Game.iso", now.Add(time.Second))
	checkSummary(t, l, "ps2", now.Add(time.Hour),
		"- 251 0 CD/B Game.iso\nSLUS_214.47 250 0 DVD/SLUS_214.47.A Game.iso\n- 250 0 DVD/Z Game.iso\n")
	checkSummary(t, l, "other", now, "")
}

func TestReplaySkipsMalformedLines(t *testing.T) {
	f := filepath.Join(t.TempDir(), "plays.jsonl")
	data := "{not json}\n" +
		`{"console":"a","path":"missing fields.iso"}` + "\n" +
		`{"console":"a","path":"Some Game.iso","start":40,"seconds":5}` + "\n" +
		`{"console":"a","path":"torn`
	if err := os.WriteFile(f, []byte(data), 0600); err != nil {
		t.Fatal(err)
	}
	now := time.Unix(60, 0)
	l := openTestLog(t, f, time.Minute)
	checkSummary(t, l, "a", now, "- 45 5 Some Game.iso\n")
	l.Activity("a", "New Game.iso", now)
	if err := l.Close(); err != nil {
		t.Fatal(err)
	}
	checkSummary(t, openTestLog(t, f, time.Minute), "a", now, "- 60 0 New Game.iso\n- 45 5 Some Game.iso\n")
}

func TestGameID(t *testing.T) {
	for _, tc := range []struct{ path, want string }{
		{"DVD/SLUS_214.47.Game.iso", "SLUS_214.47"},
		{"DVD/Some Game (SCES-506.65).iso", "SCES_506.65"},
		{"SLES_12345.iso", "SLES_123.45"},
		{"SLPM-01234.ISO", "SLPM_012.34"},
		{"SLUS_214.47/Some Game.iso", ""},
		{"DVD/slus_214.47.iso", ""},
		{"DVD/SLUS_21.47.iso", ""},
		{"DVD/SLUS 214.47.iso", ""},
	} {
		t.Run(tc.path, func(t *testing.T) {
			if got := gameID(tc.path); got != tc.want {
				t.Errorf("game ID = %q, want %q", got, tc.want)
			}
		})
	}
}
