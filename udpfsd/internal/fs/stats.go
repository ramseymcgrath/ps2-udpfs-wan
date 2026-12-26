package fs

import (
	"log/slog"
	"sync/atomic"

	"github.com/pcm720/udpfsd/internal/logging"
)

// Stats counts file system events for metrics.
type Stats struct {
	CardsCreated uint64 // per-game memory cards made from the template
	HistorySaved uint64 // copies saved to the memory card history
	OpenRefused  uint64 // opens refused by the access rules
	HashesDone   uint64 // successful SHA-256 computations
}

type stats struct {
	cardsCreated, historySaved, openRefused, hashesDone atomic.Uint64
}

// Stats returns the counters since the backend started.
func (s *Backend) Stats() Stats {
	return Stats{
		CardsCreated: s.stats.cardsCreated.Load(),
		HistorySaved: s.stats.historySaved.Load(),
		OpenRefused:  s.stats.openRefused.Load(),
		HashesDone:   s.stats.hashesDone.Load(),
	}
}

func logger() *slog.Logger { return logging.Component("fs") }
