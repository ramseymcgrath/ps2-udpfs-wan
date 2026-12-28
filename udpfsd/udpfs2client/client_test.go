package udpfs2client

import (
	"testing"
	"time"

	"github.com/pcm720/udpfsd/udprdma2"
)

func TestClientPacketToken(t *testing.T) {
	c := &Client{sessionID: 123, opts: Options{Key: make([]byte, udprdma2.AuthKeyLen), Device: udprdma2.DeviceID{1}}}
	b := c.hello(1280, 9)
	_, _, v, err := udprdma2.Parse(b)
	if err != nil || v.(udprdma2.Hello).Flags&udprdma2.HelloFlagToken == 0 || !udprdma2.VerifyHello(b, c.opts.Key) {
		t.Fatal("missing signed token offer")
	}
	ack := udprdma2.Hello{MaxPayload: 1280, Epoch: 9, Flags: udprdma2.HelloAckFlagToken}
	for _, epoch := range []uint8{9, 10} {
		ack.Epoch = epoch
		want := udprdma2.DerivePacketToken(c.opts.Key, c.sessionID, epoch, c.opts.Device)
		if n, err := c.adoptToken(ack); err != nil || n != 1272 || c.token.Load() == nil || *c.token.Load() != want {
			t.Fatalf("wrong token or budget for epoch %d", epoch)
		}
	}
	ack.MaxPayload = 64
	if _, err := c.adoptToken(ack); err == nil {
		t.Fatal("accepted a token with no room in the payload")
	}
	ack.Flags = 0
	if n, err := c.adoptToken(ack); err != nil || n != 64 || c.token.Load() != nil {
		t.Fatal("token sent without server acceptance")
	}
}

// The unanswered-resume epoch starts at adopted + 1 and never exceeds
// adopted + resumeMaxAdvance (wire spec: at most + 8).
func TestResumeEpochCap(t *testing.T) {
	for _, adopted := range []uint8{0, 100, 250, 255} {
		if got := resumeEpoch(adopted, 0); got != adopted+1 {
			t.Fatalf("adopted %d, t=0: epoch %d, want %d", adopted, got, adopted+1)
		}
		if got := resumeEpoch(adopted, resumeStep+time.Millisecond); got != adopted+2 {
			t.Fatalf("adopted %d, one step: epoch %d", adopted, got)
		}
		for d := time.Duration(0); d < 10*time.Minute; d += 250 * time.Millisecond {
			if adv := resumeEpoch(adopted, d) - adopted; adv < 1 || adv > resumeMaxAdvance {
				t.Fatalf("adopted %d after %v: advance %d (want 1..%d)", adopted, d, adv, resumeMaxAdvance)
			}
		}
		if adv := resumeEpoch(adopted, time.Hour) - adopted; adv != resumeMaxAdvance {
			t.Fatalf("cap: advance %d, want %d", adv, resumeMaxAdvance)
		}
	}
}
