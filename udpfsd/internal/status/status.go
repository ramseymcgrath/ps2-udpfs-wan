// Package status serves the console and memory card status page.
package status

import (
	"crypto/subtle"
	"errors"
	"fmt"
	"net"
	"net/http"
	"net/url"
	"os"
	"strings"
	"time"

	"github.com/pcm720/udpfsd/internal/fs"
	"github.com/pcm720/udpfsd/internal/logging"
	"github.com/pcm720/udpfsd/internal/udpfsd2"
)

// CardStore lists memory cards and restores them. fs.Backend is one.
type CardStore interface {
	Cards() ([]fs.Card, error)
	RestoreCard(card, version string) error
}

// Config configures the status page.
type Config struct {
	Cards    CardStore
	Sessions func() []udpfsd2.SessionInfo // nil for v1, which has no session list
	Password string                       // "" turns off auth
}

// ReadPasswordFile reads the status page password: the whole file with surrounding whitespace trimmed.
func ReadPasswordFile(path string) (string, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return "", err
	}
	password := strings.TrimSpace(string(data))
	if password == "" {
		return "", errors.New("empty status page password")
	}
	return password, nil
}

// Serve starts the status page on addr. It refuses an address other than loopback when there is no password.
func Serve(addr string, cfg Config) (*http.Server, net.Listener, error) {
	a, err := net.ResolveTCPAddr("tcp", addr)
	if err != nil {
		return nil, nil, err
	}
	if cfg.Password == "" && !a.IP.IsLoopback() {
		return nil, nil, errors.New("set -http-password-file to listen outside loopback")
	}
	ln, err := net.ListenTCP("tcp", a)
	if err != nil {
		return nil, nil, err
	}
	server := &http.Server{
		Handler:           Handler(cfg),
		ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout:       10 * time.Second,
		WriteTimeout:      time.Minute,
		IdleTimeout:       time.Minute,
	}
	go func() {
		if err := server.Serve(ln); err != nil && !errors.Is(err, http.ErrServerClosed) {
			logging.Component("http").Error("status page stopped", "err", err)
		}
	}()
	return server, ln, nil
}

// loopbackHost reports whether a Host header names this machine.
func loopbackHost(host string) bool {
	if h, _, err := net.SplitHostPort(host); err == nil {
		host = h
	}
	return strings.EqualFold(host, "localhost") || host == "[::1]" || net.ParseIP(host).IsLoopback()
}

// Handler serves the status page and its restore action.
func Handler(cfg Config) http.Handler {
	mux := http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch {
		case r.Method == http.MethodGet && r.URL.Path == "/":
			cfg.render(w, http.StatusOK, r.URL.Query().Get("msg"))
		case r.Method == http.MethodPost && r.URL.Path == "/restore":
			cfg.restore(w, r)
		default:
			http.NotFound(w, r)
		}
	})
	protected := http.NewCrossOriginProtection().Handler(mux)
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Security-Policy", "default-src 'none'; style-src 'unsafe-inline'; form-action 'self'")
		w.Header().Set("X-Frame-Options", "DENY")
		w.Header().Set("Cache-Control", "no-store")
		if cfg.Password != "" {
			_, password, ok := r.BasicAuth()
			if !ok || subtle.ConstantTimeCompare([]byte(password), []byte(cfg.Password)) != 1 {
				w.Header().Set("WWW-Authenticate", `Basic realm="udpfsd"`)
				http.Error(w, "Password required", http.StatusUnauthorized)
				return
			}
		} else if !loopbackHost(r.Host) {
			http.Error(w, "Expected a loopback host", http.StatusForbidden)
			return
		}
		protected.ServeHTTP(w, r)
	})
}

func (cfg Config) restore(w http.ResponseWriter, r *http.Request) {
	r.Body = http.MaxBytesReader(w, r.Body, 8<<10)
	if err := r.ParseForm(); err != nil {
		http.Error(w, "Invalid form", http.StatusBadRequest)
		return
	}
	card, version := r.PostForm.Get("card"), r.PostForm.Get("version")
	err := cfg.Cards.RestoreCard(card, version)
	if err == nil {
		msg := fmt.Sprintf("Restored %s from %s.", card, version)
		http.Redirect(w, r, "/?msg="+url.QueryEscape(msg), http.StatusSeeOther)
		return
	}
	code := http.StatusInternalServerError
	switch {
	case errors.Is(err, fs.ErrCardOpen):
		code = http.StatusConflict
	case errors.Is(err, fs.ErrNoSuchCard), errors.Is(err, fs.ErrNoSuchVersion):
		code = http.StatusNotFound
	}
	cfg.render(w, code, err.Error())
}
