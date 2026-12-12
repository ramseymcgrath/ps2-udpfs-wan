package udpfsd2

import (
	"fmt"
	"log/slog"

	"github.com/pcm720/udpfsd/internal/logging"
)

func logger() *slog.Logger { return logging.Component("udpfsd2") }

// sessionID formats a session ID as the PS2 and earlier logs show it.
func sessionID(id uint32) string { return fmt.Sprintf("%08x", id) }
