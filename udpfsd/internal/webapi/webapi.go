// Package webapi serves udpfsd's admin UI and the JSON API behind it: server
// status, live sessions, the game library, devices and recent log lines.
// It listens on its own TCP address, separate from the UDP ports the PS2
// uses, and is off unless -http is set.
package webapi

import (
	"context"
	"crypto/subtle"
	"embed"
	"encoding/json"
	"errors"
	"fmt"
	"io/fs"
	"log"
	"net"
	"net/http"
	"slices"
	"strconv"
	"strings"
	"time"

	"github.com/pcm720/udpfsd/internal/udpfsd2"
)

//go:embed web
var webFiles embed.FS

// Backend is the part of the v2 server the API reads and acts on.
type Backend interface {
	Stats() udpfsd2.Stats
	Info() udpfsd2.Info
	Sessions() []udpfsd2.SessionInfo
	DropSession(id string) error
	Devices() udpfsd2.DevicesView
	ForgetDevice(mac string) error
}

// Config configures the admin server.
type Config struct {
	Addr    string // TCP listen address, e.g. "127.0.0.1:8080"
	Token   string // bearer token; required unless Addr is a loopback address
	Version string
	Backend Backend
	Logs    *LogRing // nil: the logs endpoint returns no lines

	FSRoot      string   // absolute host path of -fsroot; "" when only a block device is served
	BlockDevice string   // -bdpath, if any
	ReadOnly    bool     // -ro
	Writable    []string // -writable folders, relative to FSRoot
	Compression []string // formats decompressed on the fly, e.g. ZSO, CSO, CHD; empty when off
	CompressExt []string // their file extensions, e.g. .zso
}

// Server is the running admin HTTP server.
type Server struct {
	cfg     Config
	started time.Time
	lib     *libraryScanner
	http    *http.Server
	ln      net.Listener
}

// ErrTokenRequired is returned by New when the address is reachable from
// other machines and no token is set.
var ErrTokenRequired = errors.New("the admin UI listens beyond loopback: set -http-token (HTTP_TOKEN)")

// IsLoopback reports whether addr ("host:port") only accepts connections
// from this machine. An empty host or a host name other than localhost is
// not loopback.
func IsLoopback(addr string) bool {
	host, _, err := net.SplitHostPort(addr)
	if err != nil {
		return false
	}
	if strings.EqualFold(host, "localhost") {
		return true
	}
	ip := net.ParseIP(host)
	return ip != nil && ip.IsLoopback()
}

// New validates cfg and binds the listener; Serve starts answering.
func New(cfg Config) (*Server, error) {
	if cfg.Backend == nil {
		return nil, errors.New("webapi: Config.Backend is required")
	}
	if cfg.Token == "" && !IsLoopback(cfg.Addr) {
		return nil, ErrTokenRequired
	}
	if cfg.Token != "" && len(cfg.Token) < 16 {
		return nil, errors.New("the admin UI token is too short: use at least 16 characters (udpfsd -genkey makes one)")
	}
	ln, err := net.Listen("tcp", cfg.Addr)
	if err != nil {
		return nil, fmt.Errorf("admin UI: %w", err)
	}
	s := &Server{cfg: cfg, started: time.Now(), ln: ln}
	if cfg.FSRoot != "" {
		s.lib = &libraryScanner{root: cfg.FSRoot, compressed: cfg.CompressExt, ttl: 15 * time.Second}
	}
	s.http = &http.Server{
		Handler:           s.Handler(),
		ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout:       10 * time.Second,
		WriteTimeout:      30 * time.Second,
		IdleTimeout:       60 * time.Second,
		MaxHeaderBytes:    16 << 10,
		ErrorLog:          log.New(discard{}, "", 0),
	}
	return s, nil
}

type discard struct{}

func (discard) Write(p []byte) (int, error) { return len(p), nil }

// Addr is the bound address.
func (s *Server) Addr() net.Addr { return s.ln.Addr() }

// Serve answers requests until Close. It returns nil after Close.
func (s *Server) Serve() error {
	if err := s.http.Serve(s.ln); !errors.Is(err, http.ErrServerClosed) {
		return err
	}
	return nil
}

// Close stops the server, waiting up to 2 s for requests in flight.
func (s *Server) Close() {
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	if err := s.http.Shutdown(ctx); err != nil {
		s.http.Close()
	}
}

// Handler returns the router: the UI's static files, /healthz and the
// token-protected /api/v1.
func (s *Server) Handler() http.Handler {
	mux := http.NewServeMux()
	static, err := fs.Sub(webFiles, "web")
	if err != nil {
		panic(err) // the embed directive guarantees "web" exists
	}
	files := http.FileServerFS(static)
	mux.HandleFunc("/", func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodGet && r.Method != http.MethodHead {
			w.Header().Set("Allow", "GET, HEAD")
			writeError(w, http.StatusMethodNotAllowed, "method not allowed")
			return
		}
		files.ServeHTTP(w, r)
	})
	mux.HandleFunc("GET /healthz", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "text/plain; charset=utf-8")
		w.Write([]byte("ok\n"))
	})

	api := http.NewServeMux()
	api.HandleFunc("GET /api/v1/status", s.handleStatus)
	api.HandleFunc("GET /api/v1/sessions", s.handleSessions)
	api.HandleFunc("DELETE /api/v1/sessions/{id}", s.handleDropSession)
	api.HandleFunc("GET /api/v1/library", s.handleLibrary)
	api.HandleFunc("GET /api/v1/devices", s.handleDevices)
	api.HandleFunc("DELETE /api/v1/devices/{mac}", s.handleForgetDevice)
	api.HandleFunc("GET /api/v1/logs", s.handleLogs)
	api.HandleFunc("/api/", func(w http.ResponseWriter, r *http.Request) {
		writeError(w, http.StatusNotFound, "no such endpoint")
	})
	mux.Handle("/api/", s.authenticate(api))
	return s.secure(mux)
}

// secure adds headers every response carries and, without a token, refuses
// requests whose Host is not a loopback name (a DNS-rebinding page in the
// operator's browser could otherwise reach the API).
func (s *Server) secure(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		h := w.Header()
		h.Set("X-Content-Type-Options", "nosniff")
		h.Set("Referrer-Policy", "no-referrer")
		h.Set("X-Frame-Options", "DENY")
		h.Set("Content-Security-Policy", "default-src 'self'; script-src 'self'; "+
			"style-src 'self'; font-src 'self'; "+
			"img-src 'self' data:; connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'none'")
		if s.cfg.Token == "" && !loopbackHost(r.Host) {
			writeError(w, http.StatusForbidden, "without a token the admin UI only answers on localhost")
			return
		}
		next.ServeHTTP(w, r)
	})
}

func loopbackHost(hostport string) bool {
	host := hostport
	if h, _, err := net.SplitHostPort(hostport); err == nil {
		host = h
	}
	host = strings.Trim(host, "[]")
	if strings.EqualFold(host, "localhost") {
		return true
	}
	ip := net.ParseIP(host)
	return ip != nil && ip.IsLoopback()
}

// authenticate checks "Authorization: Bearer <token>" when a token is set.
func (s *Server) authenticate(next http.Handler) http.Handler {
	want := []byte(s.cfg.Token)
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Cache-Control", "no-store")
		if len(want) > 0 {
			got, ok := strings.CutPrefix(r.Header.Get("Authorization"), "Bearer ")
			if !ok || subtle.ConstantTimeCompare([]byte(strings.TrimSpace(got)), want) != 1 {
				w.Header().Set("WWW-Authenticate", `Bearer realm="udpfsd"`)
				writeError(w, http.StatusUnauthorized, "missing or wrong token")
				return
			}
		}
		next.ServeHTTP(w, r)
	})
}

type apiError struct {
	Error string `json:"error"`
}

func writeJSON(w http.ResponseWriter, status int, v any) {
	w.Header().Set("Content-Type", "application/json; charset=utf-8")
	w.WriteHeader(status)
	enc := json.NewEncoder(w)
	enc.SetEscapeHTML(true)
	if err := enc.Encode(v); err != nil {
		log.Printf("webapi: encoding a response: %v", err)
	}
}

func writeError(w http.ResponseWriter, status int, msg string) {
	writeJSON(w, status, apiError{Error: msg})
}

// statusView is GET /api/v1/status.
type statusView struct {
	Version       string       `json:"version"`
	Started       time.Time    `json:"started"`
	UptimeSeconds int64        `json:"uptime_s"`
	Now           time.Time    `json:"now"`
	Server        serverView   `json:"server"`
	Counters      countersView `json:"counters"`
	FS            fsView       `json:"fs"`
	Storage       *storageView `json:"storage,omitempty"`
	TokenRequired bool         `json:"token_required"`
}

type serverView struct {
	DiscoveryAddr      string  `json:"discovery_addr"`
	DataAddr           string  `json:"data_addr"`
	NSTATAddr          string  `json:"nstat_addr,omitempty"`
	MaxPayload         int     `json:"max_payload"`
	MaxSessions        int     `json:"max_sessions"`
	QueuedReplies      int     `json:"queued_replies"`
	MaxBurst           int     `json:"max_burst"`
	DeadPeerSeconds    float64 `json:"dead_peer_s"`
	IdleTTLSeconds     float64 `json:"idle_ttl_s"`
	KeysRequired       bool    `json:"keys_required"`
	AuthFailLimit      int     `json:"auth_fail_limit"`
	AuthLockoutSeconds float64 `json:"auth_lockout_s"`
}

type countersView struct {
	Sessions        int    `json:"sessions"`
	Resets          uint64 `json:"resets"`
	Rebinds         uint64 `json:"rebinds"`
	Resumes         uint64 `json:"resumes"`
	DeadPeers       uint64 `json:"dead_peers"`
	WriteDups       uint64 `json:"write_dups"`
	WritesApplied   uint64 `json:"writes_applied"`
	ReissuesDropped uint64 `json:"reissues_dropped"`
	MutatingOverlap uint64 `json:"mutating_overlap"`
	Evicted         uint64 `json:"evicted"`
	AuthRejected    uint64 `json:"auth_rejected"`
	AuthLockouts    uint64 `json:"auth_lockouts"`
	AuthLockedDrops uint64 `json:"auth_locked_drops"`
}

type fsView struct {
	Root        string   `json:"root,omitempty"`
	BlockDevice string   `json:"block_device,omitempty"`
	ReadOnly    bool     `json:"read_only"`
	Writable    []string `json:"writable"`
	Compression []string `json:"compression"`
}

type storageView struct {
	TotalBytes uint64 `json:"total_bytes"`
	FreeBytes  uint64 `json:"free_bytes"`
	UsedBytes  uint64 `json:"used_bytes"`
	Error      string `json:"error,omitempty"`
}

func (s *Server) handleStatus(w http.ResponseWriter, r *http.Request) {
	info, st := s.cfg.Backend.Info(), s.cfg.Backend.Stats()
	now := time.Now()
	v := statusView{
		Version:       s.cfg.Version,
		Started:       s.started.UTC(),
		UptimeSeconds: int64(now.Sub(s.started).Seconds()),
		Now:           now.UTC(),
		TokenRequired: s.cfg.Token != "",
		Server: serverView{
			DiscoveryAddr:      info.DiscoveryAddr,
			DataAddr:           info.DataAddr,
			NSTATAddr:          info.NSTATAddr,
			MaxPayload:         info.MaxPayload,
			MaxSessions:        info.MaxSessions,
			QueuedReplies:      info.QueuedReplies,
			MaxBurst:           info.MaxBurst,
			DeadPeerSeconds:    info.DeadPeer.Seconds(),
			IdleTTLSeconds:     info.IdleTTL.Seconds(),
			KeysRequired:       info.KeysRequired,
			AuthFailLimit:      info.AuthFailLimit,
			AuthLockoutSeconds: info.AuthLockout.Seconds(),
		},
		Counters: countersView{
			Sessions:        st.Sessions,
			Resets:          st.Resets,
			Rebinds:         st.Rebinds,
			Resumes:         st.Resumes,
			DeadPeers:       st.DeadPeers,
			WriteDups:       st.WriteDups,
			WritesApplied:   st.WritesApplied,
			ReissuesDropped: st.ReissuesDropped,
			MutatingOverlap: st.MutatingOverlap,
			Evicted:         st.Evicted,
			AuthRejected:    st.AuthRejected,
			AuthLockouts:    st.AuthLockouts,
			AuthLockedDrops: st.AuthLockedDrops,
		},
		FS: fsView{
			Root:        s.cfg.FSRoot,
			BlockDevice: s.cfg.BlockDevice,
			ReadOnly:    s.cfg.ReadOnly,
			Writable:    nonNil(s.cfg.Writable),
			Compression: nonNil(s.cfg.Compression),
		},
	}
	if s.cfg.FSRoot != "" {
		sv := &storageView{}
		if total, free, err := diskUsage(s.cfg.FSRoot); err != nil {
			sv.Error = err.Error()
		} else {
			sv.TotalBytes, sv.FreeBytes = total, free
			if total > free {
				sv.UsedBytes = total - free
			}
		}
		v.Storage = sv
	}
	writeJSON(w, http.StatusOK, v)
}

func nonNil(v []string) []string {
	if v == nil {
		return []string{}
	}
	return v
}

// sessionView adds what the library knows about a session's open files.
type sessionView struct {
	udpfsd2.SessionInfo
	Playing []playingView `json:"playing"`
}

type playingView struct {
	Path    string `json:"path"`
	Title   string `json:"title"`
	TitleID string `json:"title_id,omitempty"`
	Kind    string `json:"kind"` // game, memory_card or file
}

func (s *Server) handleSessions(w http.ResponseWriter, r *http.Request) {
	sessions := s.cfg.Backend.Sessions()
	var idx map[string]libEntry
	if s.lib != nil {
		idx = s.lib.get(false).index()
	}
	out := make([]sessionView, 0, len(sessions))
	for _, ss := range sessions {
		v := sessionView{SessionInfo: ss, Playing: []playingView{}}
		for _, p := range ss.OpenFiles {
			if e, ok := idx[clientPathKey(p)]; ok {
				v.Playing = append(v.Playing, playingView{Path: e.Path, Title: e.Title, TitleID: e.TitleID, Kind: e.Kind})
			} else {
				v.Playing = append(v.Playing, playingView{Path: p, Title: p, Kind: "file"})
			}
		}
		out = append(out, v)
	}
	writeJSON(w, http.StatusOK, map[string]any{"sessions": out, "now": time.Now().UTC()})
}

func (s *Server) handleDropSession(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("id")
	if err := s.cfg.Backend.DropSession(id); err != nil {
		if errors.Is(err, udpfsd2.ErrNoSession) {
			writeError(w, http.StatusNotFound, "no session "+id+": it may have closed already")
			return
		}
		writeError(w, http.StatusInternalServerError, err.Error())
		return
	}
	w.WriteHeader(http.StatusNoContent)
}

// libraryView is GET /api/v1/library: the scan plus which sessions hold
// each game or card open.
type libraryView struct {
	*Library
	Available bool                `json:"available"` // false when only a block device is served
	InUse     map[string][]string `json:"in_use"`    // library path -> session ids
}

func (s *Server) handleLibrary(w http.ResponseWriter, r *http.Request) {
	if s.lib == nil {
		writeJSON(w, http.StatusOK, libraryView{
			Library:   &Library{Games: []Game{}, MemoryCards: []MemoryCard{}, Errors: []string{}},
			Available: false,
			InUse:     map[string][]string{},
		})
		return
	}
	force := r.URL.Query().Get("refresh") == "1"
	lib := s.lib.get(force)
	idx := lib.index()
	inUse := map[string][]string{}
	for _, ss := range s.cfg.Backend.Sessions() {
		for _, p := range ss.OpenFiles {
			if e, ok := idx[clientPathKey(p)]; ok && !slices.Contains(inUse[e.Path], ss.ID) {
				inUse[e.Path] = append(inUse[e.Path], ss.ID)
			}
		}
	}
	writeJSON(w, http.StatusOK, libraryView{Library: lib, Available: true, InUse: inUse})
}

func (s *Server) handleDevices(w http.ResponseWriter, r *http.Request) {
	writeJSON(w, http.StatusOK, s.cfg.Backend.Devices())
}

func (s *Server) handleForgetDevice(w http.ResponseWriter, r *http.Request) {
	mac := r.PathValue("mac")
	if err := s.cfg.Backend.ForgetDevice(mac); err != nil {
		if errors.Is(err, udpfsd2.ErrNoDevice) {
			writeError(w, http.StatusNotFound, mac+" is not in the shared-key device list")
			return
		}
		writeError(w, http.StatusBadRequest, err.Error())
		return
	}
	w.WriteHeader(http.StatusNoContent)
}

// maxLogLines caps one logs response.
const maxLogLines = 1000

func (s *Server) handleLogs(w http.ResponseWriter, r *http.Request) {
	q := r.URL.Query()
	var after uint64
	if v := q.Get("after"); v != "" {
		n, err := strconv.ParseUint(v, 10, 64)
		if err != nil {
			writeError(w, http.StatusBadRequest, "after must be a line number")
			return
		}
		after = n
	}
	limit := 500
	if v := q.Get("limit"); v != "" {
		n, err := strconv.Atoi(v)
		if err != nil || n <= 0 {
			writeError(w, http.StatusBadRequest, "limit must be a positive number")
			return
		}
		limit = min(n, maxLogLines)
	}
	lines, last := []LogLine{}, uint64(0)
	if s.cfg.Logs != nil {
		lines, last = s.cfg.Logs.Since(after, limit)
	}
	writeJSON(w, http.StatusOK, map[string]any{"lines": lines, "last": last})
}
