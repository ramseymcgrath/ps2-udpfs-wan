// Package adminapi serves session and memory card administration over HTTP.
package adminapi

import (
	"crypto/sha256"
	"crypto/subtle"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"os"
	"path"
	"strings"
	"time"

	"github.com/pcm720/udpfsd/internal/fs"
	"github.com/pcm720/udpfsd/internal/logging"
	"github.com/pcm720/udpfsd/internal/udpfsd2"
)

// CardStore lists and restores memory cards.
type CardStore interface {
	Cards() ([]fs.Card, error)
	RestoreCard(card, version string) error
}

// Config configures the admin API.
type Config struct {
	Cards    CardStore
	Sessions func() []udpfsd2.SessionInfo // nil for v1, which has no session list
	Token    string
}

type sessionResponse struct {
	ID          string    `json:"id"`
	Addr        string    `json:"addr"`
	MAC         string    `json:"mac,omitempty"`
	Game        string    `json:"game"`
	Cards       []string  `json:"cards"`
	Files       []string  `json:"files"`
	Started     time.Time `json:"started"`
	AgeSeconds  int       `json:"age_seconds"`
	LastSeen    time.Time `json:"last_seen"`
	RTTMillis   float64   `json:"rtt_ms"`
	Retransmits uint64    `json:"retransmits"`
	Sent        uint64    `json:"sent"`
	Loss        float64   `json:"loss"`
}

type cardResponse struct {
	Name     string            `json:"name"`
	Size     int64             `json:"size"`
	Modified time.Time         `json:"modified"`
	Open     bool              `json:"open"`
	Versions []versionResponse `json:"versions"`
}

type versionResponse struct {
	Name     string    `json:"name"`
	Size     int64     `json:"size"`
	Modified time.Time `json:"modified"`
}

// ReadTokenFile reads the whole file and trims surrounding whitespace.
func ReadTokenFile(path string) (string, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return "", err
	}
	token := strings.TrimSpace(string(data))
	if token == "" {
		return "", errors.New("empty admin API token")
	}
	return token, nil
}

// Serve starts the admin API on addr. A token is required on every address.
func Serve(addr string, cfg Config) (*http.Server, net.Listener, error) {
	if cfg.Token == "" {
		return nil, nil, errors.New("the admin API requires a token")
	}
	ln, err := net.Listen("tcp", addr)
	if err != nil {
		return nil, nil, err
	}
	server := &http.Server{
		Handler:                      Handler(cfg),
		DisableGeneralOptionsHandler: true,
		ReadHeaderTimeout:            5 * time.Second,
		ReadTimeout:                  10 * time.Second,
		WriteTimeout:                 time.Minute,
		IdleTimeout:                  time.Minute,
	}
	go func() {
		if err := server.Serve(ln); err != nil && !errors.Is(err, http.ErrServerClosed) {
			logging.Component("adminapi").Error("admin API stopped", "err", err)
		}
	}()
	return server, ln, nil
}

// Handler serves the authenticated admin API.
func Handler(cfg Config) http.Handler {
	mux := http.NewServeMux()
	mux.HandleFunc("GET /api/v1/sessions", cfg.listSessions)
	mux.HandleFunc("GET /api/v1/cards", cfg.listCards)
	mux.HandleFunc("POST /api/v1/cards/{card}/restore", cfg.restore)
	mux.HandleFunc("/", notFound)

	want := sha256.Sum256([]byte(cfg.Token))
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		scheme, token, _ := strings.Cut(r.Header.Get("Authorization"), " ")
		got := sha256.Sum256([]byte(token))
		validToken := subtle.ConstantTimeCompare(got[:], want[:]) == 1
		if cfg.Token == "" || !strings.EqualFold(scheme, "Bearer") || !validToken {
			w.Header().Set("WWW-Authenticate", "Bearer")
			writeError(w, http.StatusUnauthorized, "valid bearer token required")
			return
		}

		// Reject paths that ServeMux would redirect so errors are always JSON.
		requestPath := r.URL.EscapedPath()
		canonicalPath := strings.HasPrefix(requestPath, "/") && path.Clean(requestPath) == requestPath
		if !canonicalPath || r.Method == http.MethodHead {
			notFound(w, r)
			return
		}
		mux.ServeHTTP(w, r)
	})
}

func (cfg Config) listSessions(w http.ResponseWriter, _ *http.Request) {
	if cfg.Sessions == nil {
		writeError(w, http.StatusNotFound, "sessions need the v2 server")
		return
	}
	sessions := cfg.Sessions()
	response := make([]sessionResponse, 0, len(sessions))
	for _, session := range sessions {
		response = append(response, sessionFor(session))
	}
	writeJSON(w, http.StatusOK, struct {
		Sessions []sessionResponse `json:"sessions"`
	}{Sessions: response})
}

func sessionFor(s udpfsd2.SessionInfo) sessionResponse {
	response := sessionResponse{
		ID:          s.ID,
		Addr:        s.Addr,
		MAC:         s.Device,
		Cards:       []string{},
		Files:       append([]string{}, s.Files...),
		Started:     s.Started.UTC(),
		AgeSeconds:  int(time.Since(s.Started) / time.Second),
		LastSeen:    s.LastSeen.UTC(),
		RTTMillis:   float64(s.RTT) / float64(time.Millisecond),
		Retransmits: s.Retransmits,
		Sent:        s.Sent,
		Loss:        s.Loss,
	}
	for _, file := range s.Files {
		file = strings.ReplaceAll(file, `\`, "/")
		if strings.EqualFold(path.Base(path.Dir(file)), "VMC") {
			response.Cards = append(response.Cards, path.Base(file))
		} else if response.Game == "" {
			response.Game = path.Base(file)
		}
	}
	return response
}

func (cfg Config) listCards(w http.ResponseWriter, _ *http.Request) {
	cards, err := cfg.Cards.Cards()
	if err != nil {
		writeInternalError(w, "cannot list memory cards", err)
		return
	}
	response := make([]cardResponse, 0, len(cards))
	for _, card := range cards {
		response = append(response, cardFor(card))
	}
	writeJSON(w, http.StatusOK, struct {
		Cards []cardResponse `json:"cards"`
	}{Cards: response})
}

func cardFor(card fs.Card) cardResponse {
	versions := make([]versionResponse, 0, len(card.Versions))
	for _, version := range card.Versions {
		versions = append(versions, versionResponse{
			Name:     version.Name,
			Size:     version.Size,
			Modified: version.ModTime.UTC(),
		})
	}
	return cardResponse{
		Name:     card.Name,
		Size:     card.Size,
		Modified: card.ModTime.UTC(),
		Open:     card.Open,
		Versions: versions,
	}
}

func (cfg Config) restore(w http.ResponseWriter, r *http.Request) {
	var body struct {
		Version string `json:"version"`
	}
	decoder := json.NewDecoder(http.MaxBytesReader(w, r.Body, 8<<10))
	decoder.DisallowUnknownFields()
	if err := decoder.Decode(&body); err != nil || body.Version == "" {
		writeError(w, http.StatusBadRequest, "expected a JSON object with a version")
		return
	}
	if err := decoder.Decode(&struct{}{}); err != io.EOF {
		writeError(w, http.StatusBadRequest, "expected a single JSON object")
		return
	}

	name := r.PathValue("card")
	err := cfg.Cards.RestoreCard(name, body.Version)
	switch {
	case errors.Is(err, fs.ErrCardOpen), errors.Is(err, fs.ErrReadOnly):
		writeError(w, http.StatusConflict, err.Error())
		return
	case errors.Is(err, fs.ErrNoSuchCard), errors.Is(err, fs.ErrNoSuchVersion):
		writeError(w, http.StatusNotFound, err.Error())
		return
	case err != nil:
		writeInternalError(w, "cannot restore memory card", err)
		return
	}

	cards, err := cfg.Cards.Cards()
	if err != nil {
		writeInternalError(w, "cannot read restored memory card", err)
		return
	}
	for _, card := range cards {
		if card.Name == name {
			writeJSON(w, http.StatusOK, struct {
				Card cardResponse `json:"card"`
			}{Card: cardFor(card)})
			return
		}
	}
	writeError(w, http.StatusInternalServerError, "cannot find restored memory card")
}

func notFound(w http.ResponseWriter, _ *http.Request) {
	writeError(w, http.StatusNotFound, "not found")
}

func writeInternalError(w http.ResponseWriter, message string, err error) {
	logging.Component("adminapi").Error(message, "err", err)
	writeError(w, http.StatusInternalServerError, message)
}

func writeError(w http.ResponseWriter, code int, message string) {
	writeJSON(w, code, struct {
		Error string `json:"error"`
	}{Error: message})
}

func writeJSON(w http.ResponseWriter, code int, body any) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	data, err := json.Marshal(body)
	if err != nil {
		logging.Component("adminapi").Error("cannot encode admin API response", "err", err)
		code = http.StatusInternalServerError
		data = []byte(`{"error":"cannot encode response"}`)
	}
	w.WriteHeader(code)
	if _, err := w.Write(data); err != nil {
		logging.Component("adminapi").Warn("cannot write admin API response", "err", err)
	}
}
