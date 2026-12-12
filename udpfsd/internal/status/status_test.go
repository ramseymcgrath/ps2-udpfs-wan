package status

import (
	"net/http"
	"net/http/httptest"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/internal/fs"
	"github.com/pcm720/udpfsd/internal/udpfsd2"
)

const version = "20200101-000000.bin"

func setup(t *testing.T) (*fs.Backend, string) {
	t.Helper()
	root := t.TempDir()
	for _, dir := range []string{"VMC", filepath.Join(fs.HistoryDir, "a.bin")} {
		if err := os.MkdirAll(filepath.Join(root, dir), 0755); err != nil {
			t.Fatal(err)
		}
	}
	card := filepath.Join(root, "VMC", "a.bin")
	if err := os.WriteFile(card, []byte("current"), 0644); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(root, fs.HistoryDir, "a.bin", version), []byte("old"), 0644); err != nil {
		t.Fatal(err)
	}
	be, err := fs.NewBackend(fs.WithFSRoot(root), fs.WithVMCHistory(3))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(be.Shutdown)
	return be, card
}

func request(t *testing.T, h http.Handler, r *http.Request, code int) *httptest.ResponseRecorder {
	t.Helper()
	w := httptest.NewRecorder()
	h.ServeHTTP(w, r)
	if w.Code != code {
		t.Fatalf("%s %s: got %d, want %d: %s", r.Method, r.URL, w.Code, code, w.Body.String())
	}
	return w
}

func restoreRequest(v string) *http.Request {
	form := url.Values{"card": {"a.bin"}, "version": {v}}
	r := httptest.NewRequest("POST", "http://localhost/restore", strings.NewReader(form.Encode()))
	r.Header.Set("Content-Type", "application/x-www-form-urlencoded")
	return r
}

func TestPage(t *testing.T) {
	be, _ := setup(t)
	cfg := Config{Cards: be}
	w := request(t, Handler(cfg), httptest.NewRequest("GET", "http://localhost/?msg=%3Cscript%3E", nil), 200)
	for _, want := range []string{"a.bin", version, "Restore", "needs the v2 server", "&lt;script&gt;"} {
		if !strings.Contains(w.Body.String(), want) {
			t.Errorf("missing %q", want)
		}
	}
	if w.Header().Get("X-Frame-Options") != "DENY" || w.Header().Get("Cache-Control") != "no-store" || !strings.Contains(w.Header().Get("Content-Security-Policy"), "default-src 'none'") {
		t.Errorf("headers = %v", w.Header())
	}
	cfg.Sessions = func() []udpfsd2.SessionInfo {
		return []udpfsd2.SessionInfo{{
			Device: "aa:bb:cc:dd:ee:ff", Addr: "127.0.0.1:1234", Started: time.Now(), RTT: 12500 * time.Microsecond, Loss: 0.025,
			Files: []string{"/vmc/slot1.bin", "DVD/game.iso", `VMC\slot2.bin`},
		}}
	}
	w = request(t, Handler(cfg), httptest.NewRequest("GET", "http://localhost/", nil), 200)
	for _, want := range []string{"aa:bb:cc:dd:ee:ff", "127.0.0.1:1234", "game.iso", "slot1.bin, slot2.bin", "12.50", "2.50%"} {
		if !strings.Contains(w.Body.String(), want) {
			t.Errorf("missing %q", want)
		}
	}
}

func TestRestore(t *testing.T) {
	be, card := setup(t)
	h := Handler(Config{Cards: be})
	request(t, h, restoreRequest("missing.bin"), 404)
	fd, _, err := be.Open("VMC/a.bin", os.O_RDONLY, false)
	if err != nil {
		t.Fatal(err)
	}
	w := request(t, h, restoreRequest(version), 409)
	if !strings.Contains(w.Body.String(), "disabled") || !strings.Contains(w.Body.String(), fs.ErrCardOpen.Error()) {
		t.Error("missing open card warning or disabled button")
	}
	if b, err := os.ReadFile(card); err != nil || string(b) != "current" {
		t.Fatalf("open card = %q, %v", b, err)
	}
	if err := be.Close(fd); err != nil {
		t.Fatal(err)
	}
	w = request(t, h, restoreRequest(version), 303)
	if b, err := os.ReadFile(card); err != nil || string(b) != "old" {
		t.Fatalf("restored card = %q, %v", b, err)
	}
	cards, err := be.Cards()
	if err != nil || len(cards) != 1 || len(cards[0].Versions) != 2 {
		t.Fatalf("cards = %+v, %v", cards, err)
	}
	w = request(t, h, httptest.NewRequest("GET", "http://localhost"+w.Header().Get("Location"), nil), 200)
	if !strings.Contains(w.Body.String(), "Restored a.bin") {
		t.Error("missing success message")
	}
}

func TestAccess(t *testing.T) {
	be, _ := setup(t)
	h := Handler(Config{Cards: be})
	for _, host := range []string{"localhost:8080", "127.1.2.3", "::1", "[::1]", "[::1]:8080"} {
		r := httptest.NewRequest("GET", "/", nil)
		r.Host = host
		request(t, h, r, 200)
	}
	request(t, h, httptest.NewRequest("GET", "http://example.com/", nil), 403)
	request(t, h, httptest.NewRequest("GET", "http://localhost/restore", nil), 404)
	request(t, h, httptest.NewRequest("GET", "http://localhost/VMC/a.bin", nil), 404)
	r := restoreRequest(version)
	r.Header.Set("Sec-Fetch-Site", "cross-site")
	request(t, h, r, 403)
	h = Handler(Config{Cards: be, Password: "secret"})
	r = httptest.NewRequest("GET", "http://example.com/", nil)
	w := request(t, h, r, 401)
	if w.Header().Get("WWW-Authenticate") != `Basic realm="udpfsd"` {
		t.Error("missing basic auth challenge")
	}
	r.SetBasicAuth("any", "wrong")
	request(t, h, r, 401)
	r.SetBasicAuth("any", "secret")
	request(t, h, r, 200)
}

func TestServe(t *testing.T) {
	be, _ := setup(t)
	for _, addr := range []string{"0.0.0.0:0", ":0"} {
		if srv, _, err := Serve(addr, Config{Cards: be}); err == nil {
			srv.Close()
			t.Fatalf("accepted %s", addr)
		} else if !strings.Contains(err.Error(), "-http-password-file") {
			t.Fatal(err)
		}
	}
	srv, ln, err := Serve("127.0.0.1:0", Config{Cards: be})
	if err != nil {
		t.Fatal(err)
	}
	defer srv.Close()
	client := http.Client{Timeout: 5 * time.Second}
	resp, err := client.Get("http://" + ln.Addr().String() + "/")
	if err != nil {
		t.Fatal(err)
	}
	resp.Body.Close()
	if resp.StatusCode != 200 {
		t.Fatal(resp.Status)
	}
}

func TestReadPasswordFile(t *testing.T) {
	file := filepath.Join(t.TempDir(), "password")
	if err := os.WriteFile(file, []byte("  two words\n"), 0600); err != nil {
		t.Fatal(err)
	}
	if p, err := ReadPasswordFile(file); err != nil || p != "two words" {
		t.Fatalf("password = %q, %v", p, err)
	}
	if err := os.WriteFile(file, []byte(" \n"), 0600); err != nil {
		t.Fatal(err)
	}
	if _, err := ReadPasswordFile(file); err == nil {
		t.Error("accepted empty password")
	}
}
