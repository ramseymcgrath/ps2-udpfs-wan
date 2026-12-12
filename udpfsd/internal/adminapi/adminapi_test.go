package adminapi

import (
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
	"time"

	"github.com/pcm720/udpfsd/internal/fs"
	"github.com/pcm720/udpfsd/internal/udpfsd2"
)

const (
	version     = "20200101-000000.bin"
	token       = "test-token"
	cardsURL    = "/api/v1/cards"
	sessionsURL = "/api/v1/sessions"
	restoreURL  = cardsURL + "/a.bin/restore"
	restoreBody = `{"version":"` + version + `"}`
)

func setup(t *testing.T, opts ...fs.BackendOptFunc) (*fs.Backend, string) {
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
	saved := filepath.Join(root, fs.HistoryDir, "a.bin", version)
	if err := os.WriteFile(saved, []byte("old"), 0644); err != nil {
		t.Fatal(err)
	}
	opts = append([]fs.BackendOptFunc{fs.WithFSRoot(root), fs.WithVMCHistory(3)}, opts...)
	be, err := fs.NewBackend(opts...)
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(be.Shutdown)
	return be, card
}

func checkHeaders(t *testing.T, header http.Header) {
	t.Helper()
	if header.Get("Content-Type") != "application/json" || header.Get("Cache-Control") != "no-store" {
		t.Errorf("unexpected JSON response headers: %v", header)
	}
	for name := range header {
		if strings.HasPrefix(strings.ToLower(name), "access-control-") || strings.EqualFold(name, "Set-Cookie") {
			t.Errorf("unexpected header %s", name)
		}
	}
}

func request(t *testing.T, h http.Handler, r *http.Request, code int) *httptest.ResponseRecorder {
	t.Helper()
	w := httptest.NewRecorder()
	h.ServeHTTP(w, r)
	if w.Code != code {
		t.Fatalf("%s %s: got %d, want %d: %s", r.Method, r.URL, w.Code, code, w.Body.String())
	}
	checkHeaders(t, w.Header())
	if code >= 400 {
		var response map[string]string
		decode(t, w, &response)
		if response["error"] == "" || len(response) != 1 {
			t.Fatalf("unexpected error response: %s", w.Body)
		}
	}
	return w
}

func decode(t *testing.T, w *httptest.ResponseRecorder, dst any) {
	t.Helper()
	if err := json.Unmarshal(w.Body.Bytes(), dst); err != nil {
		t.Fatalf("invalid JSON response %s: %v", w.Body, err)
	}
}

func authenticatedRequest(method, target, body string) *http.Request {
	r := httptest.NewRequest(method, target, strings.NewReader(body))
	r.Header.Set("Authorization", "Bearer "+token)
	r.Header.Set("Origin", "https://example.com")
	if body != "" {
		r.Header.Set("Content-Type", "application/json")
	}
	return r
}

func TestListCards(t *testing.T) {
	be, card := setup(t)
	if err := os.WriteFile(filepath.Join(filepath.Dir(card), "b.bin"), []byte("another"), 0644); err != nil {
		t.Fatal(err)
	}
	h := Handler(Config{Cards: be, Token: token})
	w := request(t, h, authenticatedRequest(http.MethodGet, cardsURL, ""), http.StatusOK)
	var response struct {
		Cards []cardResponse `json:"cards"`
	}
	decode(t, w, &response)
	if len(response.Cards) != 2 {
		t.Fatalf("cards = %+v", response.Cards)
	}
	a, b := response.Cards[0], response.Cards[1]
	if a.Name != "a.bin" || a.Size != 7 || a.Open || a.Modified.IsZero() || len(a.Versions) != 1 {
		t.Fatalf("first card = %+v", a)
	}
	v := a.Versions[0]
	if v.Name != version || v.Size != 3 || v.Modified.IsZero() {
		t.Errorf("version = %+v", v)
	}
	if b.Name != "b.bin" || b.Versions == nil || len(b.Versions) != 0 {
		t.Errorf("second card = %+v", b)
	}
}

func TestListSessions(t *testing.T) {
	started := time.Now().UTC().Add(-5 * time.Minute)
	lastSeen := started.Add(time.Minute)
	files := []string{"/vmc/slot1.bin", `DVD\game.iso`, `VMC\slot2.bin`, "DVD/other.iso"}
	h := Handler(Config{
		Token: token,
		Sessions: func() []udpfsd2.SessionInfo {
			return []udpfsd2.SessionInfo{
				{
					ID:          "abcd1234",
					Device:      "aa:bb:cc:dd:ee:ff",
					Addr:        "127.0.0.1:1234",
					Started:     started,
					LastSeen:    lastSeen,
					RTT:         12500 * time.Microsecond,
					Loss:        0.025,
					Retransmits: 1,
					Sent:        39,
					Files:       files,
				},
				{ID: "abcd1235", Started: started, LastSeen: lastSeen},
			}
		},
	})
	w := request(t, h, authenticatedRequest(http.MethodGet, sessionsURL, ""), http.StatusOK)
	var response struct {
		Sessions []sessionResponse `json:"sessions"`
	}
	decode(t, w, &response)
	if len(response.Sessions) != 2 {
		t.Fatalf("sessions = %+v", response.Sessions)
	}
	s := response.Sessions[0]
	if s.ID != "abcd1234" || s.MAC != "aa:bb:cc:dd:ee:ff" || s.Addr != "127.0.0.1:1234" || s.Game != "game.iso" {
		t.Errorf("session identity = %+v", s)
	}
	if !slices.Equal(s.Cards, []string{"slot1.bin", "slot2.bin"}) || !slices.Equal(s.Files, files) {
		t.Errorf("cards = %v, files = %v", s.Cards, s.Files)
	}
	if !s.Started.Equal(started) || !s.LastSeen.Equal(lastSeen) || s.AgeSeconds < 300 {
		t.Errorf("session times = %+v", s)
	}
	if s.RTTMillis != 12.5 || s.Loss != 0.025 || s.Retransmits != 1 || s.Sent != 39 {
		t.Errorf("session transport = %+v", s)
	}
	var fields struct {
		Sessions []map[string]json.RawMessage `json:"sessions"`
	}
	decode(t, w, &fields)
	if _, ok := fields.Sessions[1]["mac"]; ok {
		t.Error("included mac for a session without a device")
	}
	if response.Sessions[1].Files == nil || response.Sessions[1].Cards == nil {
		t.Error("expected empty file and card arrays")
	}
}

func TestEmptyLists(t *testing.T) {
	be, err := fs.NewBackend(fs.WithFSRoot(t.TempDir()))
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(be.Shutdown)
	h := Handler(Config{Cards: be, Token: token, Sessions: func() []udpfsd2.SessionInfo { return nil }})
	for _, endpoint := range []struct{ path, field string }{
		{path: cardsURL, field: "cards"},
		{path: sessionsURL, field: "sessions"},
	} {
		w := request(t, h, authenticatedRequest(http.MethodGet, endpoint.path, ""), http.StatusOK)
		var response map[string][]json.RawMessage
		decode(t, w, &response)
		if items := response[endpoint.field]; items == nil || len(items) != 0 {
			t.Errorf("%s: expected an empty array, got %s", endpoint.path, w.Body)
		}
	}
}

func TestV1Sessions(t *testing.T) {
	h := Handler(Config{Token: token})
	w := request(t, h, authenticatedRequest(http.MethodGet, sessionsURL, ""), http.StatusNotFound)
	var response map[string]string
	decode(t, w, &response)
	if response["error"] != "sessions need the v2 server" {
		t.Errorf("unexpected response: %s", w.Body)
	}
}

func TestRestore(t *testing.T) {
	be, card := setup(t)
	h := Handler(Config{Cards: be, Token: token})
	fd, _, err := be.Open("VMC/a.bin", os.O_RDONLY, false)
	if err != nil {
		t.Fatal(err)
	}
	request(t, h, authenticatedRequest(http.MethodPost, restoreURL, restoreBody), http.StatusConflict)
	if b, err := os.ReadFile(card); err != nil || string(b) != "current" {
		t.Fatalf("open card = %q, %v", b, err)
	}
	if err := be.Close(fd); err != nil {
		t.Fatal(err)
	}
	w := request(t, h, authenticatedRequest(http.MethodPost, restoreURL, restoreBody), http.StatusOK)
	var response struct {
		Card cardResponse `json:"card"`
	}
	decode(t, w, &response)
	c := response.Card
	if c.Name != "a.bin" || c.Size != 3 || c.Open || c.Modified.IsZero() || len(c.Versions) != 2 {
		t.Fatalf("restored card = %+v", c)
	}
	if c.Versions[0].Size != 7 || c.Versions[1].Name != version {
		t.Errorf("versions in newest-first order = %+v", c.Versions)
	}
	if b, err := os.ReadFile(card); err != nil || string(b) != "old" {
		t.Fatalf("restored card content = %q, %v", b, err)
	}
}

func TestRestoreUnknownCardOrVersion(t *testing.T) {
	be, _ := setup(t)
	h := Handler(Config{Cards: be, Token: token})
	request(t, h, authenticatedRequest(http.MethodPost, cardsURL+"/missing.bin/restore", restoreBody), http.StatusNotFound)
	request(t, h, authenticatedRequest(http.MethodPost, restoreURL, `{"version":"missing.bin"}`), http.StatusNotFound)
}

func TestRestoreBadBody(t *testing.T) {
	h := Handler(Config{Token: token})
	for _, tc := range []struct{ name, body string }{
		{name: "invalid JSON", body: `{"version":`},
		{name: "unknown field", body: `{"version":"sample.bin","other":1}`},
		{name: "missing version", body: `{}`},
		{name: "empty version", body: `{"version":""}`},
		{name: "second object", body: restoreBody + `{}`},
		{name: "over 8 KiB", body: restoreBody + strings.Repeat(" ", 8<<10)},
	} {
		t.Run(tc.name, func(t *testing.T) {
			request(t, h, authenticatedRequest(http.MethodPost, restoreURL, tc.body), http.StatusBadRequest)
		})
	}
}

func TestRestoreReadOnly(t *testing.T) {
	be, card := setup(t, fs.WithReadOnly())
	h := Handler(Config{Cards: be, Token: token})
	request(t, h, authenticatedRequest(http.MethodPost, restoreURL, restoreBody), http.StatusConflict)
	if b, err := os.ReadFile(card); err != nil || string(b) != "current" {
		t.Fatalf("read-only card content = %q, %v", b, err)
	}
}

func TestBearerAuthentication(t *testing.T) {
	h := Handler(Config{Token: token})
	for _, auth := range []string{"", "Bearer wrong", "Bearer test-tokex", "Bearer " + token + "x", "Basic " + token} {
		r := httptest.NewRequest(http.MethodGet, cardsURL, nil)
		if auth != "" {
			r.Header.Set("Authorization", auth)
		}
		w := request(t, h, r, http.StatusUnauthorized)
		if w.Header().Get("WWW-Authenticate") != "Bearer" {
			t.Errorf("missing bearer challenge for %q", auth)
		}
	}
	r := httptest.NewRequest(http.MethodGet, "/unknown", nil)
	request(t, h, r, http.StatusUnauthorized)
}

func TestUnknownRoute(t *testing.T) {
	h := Handler(Config{Token: token})
	for _, target := range []string{"/", "/unknown", "/api/v1//cards", "/api/v1/cards/"} {
		request(t, h, authenticatedRequest(http.MethodGet, target, ""), http.StatusNotFound)
	}
	request(t, h, authenticatedRequest(http.MethodPost, cardsURL, restoreBody), http.StatusNotFound)
	request(t, h, authenticatedRequest(http.MethodOptions, "*", ""), http.StatusNotFound)
}

func TestServe(t *testing.T) {
	be, _ := setup(t)
	if srv, ln, err := Serve("127.0.0.1:0", Config{Cards: be}); err == nil {
		ln.Close()
		srv.Close()
		t.Fatal("started without a token on loopback")
	}
	srv, ln, err := Serve("127.0.0.1:0", Config{Cards: be, Token: token})
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { srv.Close() })
	r, err := http.NewRequest(http.MethodGet, "http://"+ln.Addr().String()+cardsURL, nil)
	if err != nil {
		t.Fatal(err)
	}
	r.Header.Set("Authorization", "Bearer "+token)
	client := http.Client{Timeout: 5 * time.Second}
	resp, err := client.Do(r)
	if err != nil {
		t.Fatal(err)
	}
	defer resp.Body.Close()
	if resp.StatusCode != http.StatusOK {
		t.Fatal(resp.Status)
	}
	checkHeaders(t, resp.Header)
	var response struct {
		Cards []cardResponse `json:"cards"`
	}
	if err := json.NewDecoder(resp.Body).Decode(&response); err != nil {
		t.Fatal(err)
	}
	if len(response.Cards) != 1 || response.Cards[0].Name != "a.bin" {
		t.Fatalf("cards over TCP = %+v", response.Cards)
	}
}

func TestReadTokenFile(t *testing.T) {
	file := filepath.Join(t.TempDir(), "token")
	if err := os.WriteFile(file, []byte("  two words\n"), 0600); err != nil {
		t.Fatal(err)
	}
	if got, err := ReadTokenFile(file); err != nil || got != "two words" {
		t.Fatalf("token = %q, %v", got, err)
	}
	if err := os.WriteFile(file, []byte(" \n"), 0600); err != nil {
		t.Fatal(err)
	}
	if _, err := ReadTokenFile(file); err == nil {
		t.Error("accepted empty token")
	}
}
