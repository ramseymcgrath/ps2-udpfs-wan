package udpfsd2

import (
	"slices"
	"testing"

	"github.com/pcm720/udpfsd/udpfs2client"
)

func TestSessions(t *testing.T) {
	e := newEnv(t, Config{})
	e.file(t, "game.iso", []byte("game"))
	c := dial(t, e.srv.DiscoveryAddr().String(), 0x2001, udpfs2client.Options{})
	h, err := c.Open("game.iso", oRDONLY)
	if err != nil {
		t.Fatal(err)
	}
	sessions := e.srv.Sessions()
	if len(sessions) != 1 {
		t.Fatalf("sessions = %+v", sessions)
	}
	s := sessions[0]
	if s.ID != "00002001" || s.Addr == "" || s.Device != "" || s.Started.IsZero() || s.LastSeen.IsZero() || !slices.Equal(s.Files, []string{"game.iso"}) {
		t.Fatalf("session = %+v", s)
	}
	if err := c.CloseFile(h); err != nil {
		t.Fatal(err)
	}
	if files := e.srv.Sessions()[0].Files; len(files) != 0 {
		t.Fatalf("files after close = %v", files)
	}
}
