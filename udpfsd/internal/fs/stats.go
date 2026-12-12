package fs

import (
	"log/slog"
	"sync/atomic"

	"github.com/pcm720/udpfsd/internal/logging"
)

// Stats counts file system events for metrics.
type Stats struct {
	CardsCreated  uint64 // per-game memory cards made from the template
	CardsRestored uint64 // cards restored from history
	HistorySaved  uint64 // copies saved to the memory card history
	OpenRefused   uint64 // opens refused by the access rules
}

type stats struct {
	cardsCreated, cardsRestored, historySaved, openRefused atomic.Uint64
}

// Stats returns the counters since the backend started.
func (s *Backend) Stats() Stats {
	return Stats{
		CardsCreated:  s.stats.cardsCreated.Load(),
		CardsRestored: s.stats.cardsRestored.Load(),
		HistorySaved:  s.stats.historySaved.Load(),
		OpenRefused:   s.stats.openRefused.Load(),
	}
}

func logger() *slog.Logger { return logging.Component("fs") }
