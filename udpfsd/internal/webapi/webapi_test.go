package webapi

import (
	"encoding/json"
	"errors"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/internal/udpfsd2"
)

type fakeBackend struct {
	sessions []udpfsd2.SessionInfo
	devices  udpfsd2.DevicesView
	dropped  []string
	forgot   []string
}

func (f *fakeBackend) Stats() udpfsd2.Stats {
	return udpfsd2.Stats{Sessions: len(f.sessions), WritesApplied: 7}
}
func (f *fakeBackend) Info() udpfsd2.Info {
	return udpfsd2.Info{DiscoveryAddr: ":62976", DataAddr: ":62977", MaxPayload: 1408, DeadPeer: time.Minute, IdleTTL: time.Hour}
}
func (f *fakeBackend) Sessions() []udpfsd2.SessionInfo { return f.sessions }
func (f *fakeBackend) DropSession(id string) error {
	for _, s := range f.sessions {
		if s.ID == id {
			f.dropped = append(f.dropped, id)
			return nil
		}
	}
	return udpfsd2.ErrNoSession
}
func (f *fakeBackend) Devices() udpfsd2.DevicesView { return f.devices }
func (f *fakeBackend) ForgetDevice(mac string) error {
	if mac == "bad" {
		return errors.New("bad MAC address")
	}
	for _, d := range f.devices.Devices {
		if d.MAC == mac && d.Kind == udpfsd2.DeviceShared {
			f.forgot = append(f.forgot, mac)
			return nil
		}
	}
	return udpfsd2.ErrNoDevice
}

func touch(t *testing.T, root, rel string, size int64) {
	t.Helper()
	p := filepath.Join(root, filepath.FromSlash(rel))
	if err := os.MkdirAll(filepath.Dir(p), 0o755); err != nil {
		t.Fatal(err)
	}
	f, err := os.Create(p)
	if err != nil {
		t.Fatal(err)
	}
	if err := f.Truncate(size); err != nil {
		t.Fatal(err)
	}
	f.Close()
}

func newTestServer(t *testing.T, token string, fb *fakeBackend) (*Server, string) {
	t.Helper()
	root := t.TempDir()
	touch(t, root, "DVD/SLUS_203.12.Tekken Tag Tournament.iso", 4096)
	touch(t, root, "DVD/Series/SCES_500.51.Gran Turismo 3.zso", 2048)
	touch(t, root, "DVD/Demo.chd", 1024)
	touch(t, root, "DVD/readme.txt", 10)
	touch(t, root, "DVD/.hidden.iso", 10)
	touch(t, root, "CD/SLUS_009.71.Final Fantasy VII.iso", 512)
	touch(t, root, "VMC/generic_0.bin", 8192)
	logs := NewLogRing(10)
	logs.Write([]byte("2026/12/11 06:00:00 udpfsd2: hello\n"))
	s, err := New(Config{
		Addr: "127.0.0.1:0", Token: token, Version: "test", Backend: fb, Logs: logs,
		FSRoot: root, Compression: []string{"ZSO", "CSO"}, CompressExt: []string{".zso", ".ziso", ".cso", ".ciso"},
	})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { s.ln.Close() })
	return s, root
}

func do(t *testing.T, h http.Handler, method, target, token, host string) *httptest.ResponseRecorder {
	t.Helper()
	r := httptest.NewRequest(method, target, nil)
	if host != "" {
		r.Host = host
	} else {
		r.Host = "127.0.0.1:8080"
	}
	if token != "" {
		r.Header.Set("Authorization", "Bearer "+token)
	}
	w := httptest.NewRecorder()
	h.ServeHTTP(w, r)
	return w
}

func decode(t *testing.T, w *httptest.ResponseRecorder, v any) {
	t.Helper()
	if err := json.Unmarshal(w.Body.Bytes(), v); err != nil {
		t.Fatalf("decoding %q: %v", w.Body.String(), err)
	}
}

func TestNewNeedsTokenBeyondLoopback(t *testing.T) {
	_, err := New(Config{Addr: "0.0.0.0:0", Backend: &fakeBackend{}})
	if !errors.Is(err, ErrTokenRequired) {
		t.Fatalf("got %v, want ErrTokenRequired", err)
	}
	if _, err := New(Config{Addr: "127.0.0.1:0", Token: "short", Backend: &fakeBackend{}}); err == nil {
		t.Fatal("a short token was accepted")
	}
	for addr, want := range map[string]bool{
		"127.0.0.1:80": true, "[::1]:80": true, "localhost:80": true,
		":80": false, "0.0.0.0:80": false, "192.168.1.2:80": false, "example.com:80": false, "bad": false,
	} {
		if got := IsLoopback(addr); got != want {
			t.Errorf("IsLoopback(%q) = %v, want %v", addr, got, want)
		}
	}
}

func TestAuth(t *testing.T) {
	const tok = "0123456789abcdef0123456789abcdef"
	s, _ := newTestServer(t, tok, &fakeBackend{})
	h := s.Handler()
	if w := do(t, h, "GET", "/api/v1/status", "", ""); w.Code != http.StatusUnauthorized {
		t.Fatalf("no token: %d", w.Code)
	}
	if w := do(t, h, "GET", "/api/v1/status", tok+"x", ""); w.Code != http.StatusUnauthorized {
		t.Fatalf("wrong token: %d", w.Code)
	}
	w := do(t, h, "GET", "/api/v1/status", tok, "udpfs.example.net")
	if w.Code != http.StatusOK {
		t.Fatalf("right token from any host: %d %s", w.Code, w.Body)
	}
	if got := w.Header().Get("Cache-Control"); got != "no-store" {
		t.Errorf("Cache-Control %q", got)
	}
	// The page itself and the health check need no token.
	if w := do(t, h, "GET", "/", "", ""); w.Code != http.StatusOK || !strings.Contains(w.Body.String(), "app.js") {
		t.Fatalf("index: %d", w.Code)
	}
	if w := do(t, h, "GET", "/healthz", "", ""); w.Code != http.StatusOK {
		t.Fatalf("healthz: %d", w.Code)
	}
	if w := do(t, h, "POST", "/", "", ""); w.Code != http.StatusMethodNotAllowed {
		t.Fatalf("POST /: %d", w.Code)
	}
}

func TestNoTokenOnlyLocalhost(t *testing.T) {
	s, _ := newTestServer(t, "", &fakeBackend{})
	h := s.Handler()
	for _, host := range []string{"127.0.0.1:8080", "localhost:8080", "[::1]:8080", "localhost"} {
		if w := do(t, h, "GET", "/api/v1/status", "", host); w.Code != http.StatusOK {
			t.Errorf("host %s: %d", host, w.Code)
		}
	}
	for _, host := range []string{"evil.example", "evil.example:8080", "192.168.1.5:8080"} {
		if w := do(t, h, "GET", "/api/v1/status", "", host); w.Code != http.StatusForbidden {
			t.Errorf("host %s: %d, want 403", host, w.Code)
		}
	}
}

func TestStatus(t *testing.T) {
	s, root := newTestServer(t, "", &fakeBackend{})
	w := do(t, s.Handler(), "GET", "/api/v1/status", "", "")
	var v statusView
	decode(t, w, &v)
	if v.Version != "test" || v.Server.DeadPeerSeconds != 60 || v.Counters.WritesApplied != 7 || v.FS.Root != root {
		t.Fatalf("status %+v", v)
	}
	if v.Storage == nil || (v.Storage.Error == "" && v.Storage.TotalBytes == 0) {
		t.Fatalf("storage %+v", v.Storage)
	}
	if v.FS.Writable == nil || len(v.FS.Compression) != 2 {
		t.Fatalf("fs %+v", v.FS)
	}
	if csp := w.Header().Get("Content-Security-Policy"); !strings.Contains(csp, "script-src 'self'") {
		t.Errorf("CSP %q", csp)
	}
}

func TestLibrary(t *testing.T) {
	fb := &fakeBackend{sessions: []udpfsd2.SessionInfo{
		{ID: "0000000a", OpenFiles: []string{"/dvd/slus_203.12.tekken tag tournament.iso", "VMC/generic_0.bin"}},
		{ID: "0000000b", OpenFiles: []string{`DVD\Series\SCES_500.51.Gran Turismo 3.zso.iso`, "DVD/other.bin"}},
	}}
	s, _ := newTestServer(t, "", fb)
	h := s.Handler()
	var lib libraryView
	decode(t, do(t, h, "GET", "/api/v1/library", "", ""), &lib)
	if len(lib.Games) != 4 || len(lib.MemoryCards) != 1 || !lib.Available {
		t.Fatalf("library %+v", lib)
	}
	byPath := map[string]Game{}
	for _, g := range lib.Games {
		byPath[g.Path] = g
	}
	tk := byPath["DVD/SLUS_203.12.Tekken Tag Tournament.iso"]
	if tk.Title != "Tekken Tag Tournament" || tk.TitleID != "SLUS_203.12" || tk.Media != "DVD" || !tk.Playable || tk.Size != 4096 {
		t.Errorf("tekken %+v", tk)
	}
	if g := byPath["DVD/Series/SCES_500.51.Gran Turismo 3.zso"]; g.Format != "ZSO" || !g.Playable {
		t.Errorf("gt3 %+v", g)
	}
	if g := byPath["DVD/Demo.chd"]; g.Format != "CHD" || g.Playable || g.TitleID != "" {
		t.Errorf("chd %+v", g)
	}
	if g := byPath["CD/SLUS_009.71.Final Fantasy VII.iso"]; g.Media != "CD" {
		t.Errorf("ff7 %+v", g)
	}
	if lib.GameBytes != 4096+2048+1024+512 {
		t.Errorf("game bytes %d", lib.GameBytes)
	}
	want := map[string][]string{
		"DVD/SLUS_203.12.Tekken Tag Tournament.iso": {"0000000a"},
		"VMC/generic_0.bin":                         {"0000000a"},
		"DVD/Series/SCES_500.51.Gran Turismo 3.zso": {"0000000b"},
	}
	if len(lib.InUse) != len(want) {
		t.Fatalf("in use %v", lib.InUse)
	}
	for k, v := range want {
		if strings.Join(lib.InUse[k], ",") != strings.Join(v, ",") {
			t.Errorf("in use %s: %v, want %v", k, lib.InUse[k], v)
		}
	}

	var sv struct {
		Sessions []sessionView `json:"sessions"`
	}
	decode(t, do(t, h, "GET", "/api/v1/sessions", "", ""), &sv)
	if len(sv.Sessions) != 2 {
		t.Fatalf("sessions %+v", sv)
	}
	p := sv.Sessions[1].Playing
	if len(p) != 2 || p[0].Kind != "game" || p[0].Title != "Gran Turismo 3" || p[1].Kind != "file" {
		t.Errorf("playing %+v", p)
	}
}

func TestSplitTitle(t *testing.T) {
	for in, want := range map[string][2]string{
		"SLUS_203.12.Tekken Tag Tournament": {"Tekken Tag Tournament", "SLUS_203.12"},
		"SCES-500.51 Gran Turismo 3":        {"Gran Turismo 3", "SCES_500.51"},
		"SLPM_123.45":                       {"SLPM_123.45", "SLPM_123.45"},
		"Homebrew Demo":                     {"Homebrew Demo", ""},
		"slus_203.12.lowercase":             {"slus_203.12.lowercase", ""},
	} {
		title, id := splitTitle(in)
		if title != want[0] || id != want[1] {
			t.Errorf("splitTitle(%q) = %q, %q; want %q, %q", in, title, id, want[0], want[1])
		}
	}
}

func TestNoFSRoot(t *testing.T) {
	s, err := New(Config{Addr: "127.0.0.1:0", Backend: &fakeBackend{}, BlockDevice: "/dev/sdb"})
	if err != nil {
		t.Fatal(err)
	}
	defer s.ln.Close()
	var lib libraryView
	decode(t, do(t, s.Handler(), "GET", "/api/v1/library", "", ""), &lib)
	if lib.Available || lib.Games == nil {
		t.Fatalf("library %+v", lib)
	}
	var st statusView
	decode(t, do(t, s.Handler(), "GET", "/api/v1/status", "", ""), &st)
	if st.Storage != nil || st.FS.BlockDevice != "/dev/sdb" {
		t.Fatalf("status %+v", st)
	}
}

func TestDropAndForget(t *testing.T) {
	fb := &fakeBackend{
		sessions: []udpfsd2.SessionInfo{{ID: "0000000a"}},
		devices: udpfsd2.DevicesView{KeysRequired: true, SharedKey: true, Devices: []udpfsd2.DeviceInfo{
			{MAC: "00:11:22:33:44:55", Kind: udpfsd2.DeviceShared, Sessions: []string{}},
		}},
	}
	s, _ := newTestServer(t, "", fb)
	h := s.Handler()
	if w := do(t, h, "DELETE", "/api/v1/sessions/0000000a", "", ""); w.Code != http.StatusNoContent {
		t.Fatalf("drop: %d", w.Code)
	}
	if w := do(t, h, "DELETE", "/api/v1/sessions/0000000b", "", ""); w.Code != http.StatusNotFound {
		t.Fatalf("drop unknown: %d", w.Code)
	}
	if w := do(t, h, "GET", "/api/v1/sessions/0000000a", "", ""); w.Code != http.StatusNotFound {
		t.Fatalf("GET one session: %d", w.Code)
	}
	if w := do(t, h, "DELETE", "/api/v1/devices/00:11:22:33:44:55", "", ""); w.Code != http.StatusNoContent {
		t.Fatalf("forget: %d", w.Code)
	}
	if w := do(t, h, "DELETE", "/api/v1/devices/00:11:22:33:44:66", "", ""); w.Code != http.StatusNotFound {
		t.Fatalf("forget unknown: %d", w.Code)
	}
	if w := do(t, h, "DELETE", "/api/v1/devices/bad", "", ""); w.Code != http.StatusBadRequest {
		t.Fatalf("forget bad: %d", w.Code)
	}
	if strings.Join(fb.dropped, ",") != "0000000a" || strings.Join(fb.forgot, ",") != "00:11:22:33:44:55" {
		t.Fatalf("dropped %v forgot %v", fb.dropped, fb.forgot)
	}
	var dv udpfsd2.DevicesView
	decode(t, do(t, h, "GET", "/api/v1/devices", "", ""), &dv)
	if !dv.KeysRequired || len(dv.Devices) != 1 {
		t.Fatalf("devices %+v", dv)
	}
}

func TestLogsEndpoint(t *testing.T) {
	s, _ := newTestServer(t, "", &fakeBackend{})
	h := s.Handler()
	var v struct {
		Lines []LogLine `json:"lines"`
		Last  uint64    `json:"last"`
	}
	decode(t, do(t, h, "GET", "/api/v1/logs", "", ""), &v)
	if len(v.Lines) != 1 || v.Last != 1 || !strings.HasSuffix(v.Lines[0].Msg, "udpfsd2: hello") {
		t.Fatalf("logs %+v", v)
	}
	decode(t, do(t, h, "GET", "/api/v1/logs?after=1", "", ""), &v)
	if len(v.Lines) != 0 || v.Last != 1 {
		t.Fatalf("logs after 1 %+v", v)
	}
	for _, q := range []string{"after=x", "limit=0", "limit=-3"} {
		if w := do(t, h, "GET", "/api/v1/logs?"+q, "", ""); w.Code != http.StatusBadRequest {
			t.Errorf("%s: %d", q, w.Code)
		}
	}
}

func TestLogRing(t *testing.T) {
	r := NewLogRing(3)
	r.Write([]byte("one\ntw"))
	r.Write([]byte("o\nthree\nfour\n"))
	lines, last := r.Since(0, 0)
	if last != 4 || len(lines) != 3 || lines[0].Msg != "two" || lines[2].Msg != "four" || lines[0].Seq != 2 {
		t.Fatalf("lines %+v last %d", lines, last)
	}
	lines, _ = r.Since(2, 1)
	if len(lines) != 1 || lines[0].Msg != "four" {
		t.Fatalf("limit: %+v", lines)
	}
	long := strings.Repeat("x", maxLineBytes*2)
	r.Write([]byte(long + "\n"))
	lines, _ = r.Since(4, 0)
	if len(lines) != 1 || len(lines[0].Msg) != maxLineBytes {
		t.Fatalf("long line kept %d bytes", len(lines[0].Msg))
	}
}

func TestLibraryCache(t *testing.T) {
	root := t.TempDir()
	touch(t, root, "DVD/A.iso", 1)
	l := &libraryScanner{root: root, ttl: time.Hour}
	if n := len(l.get(false).Games); n != 1 {
		t.Fatalf("%d games", n)
	}
	touch(t, root, "DVD/B.iso", 1)
	if n := len(l.get(false).Games); n != 1 {
		t.Fatalf("cache not used: %d games", n)
	}
	if n := len(l.get(true).Games); n != 2 {
		t.Fatalf("refresh: %d games", n)
	}
}
