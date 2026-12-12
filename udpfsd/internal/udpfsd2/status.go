package udpfsd2

import (
	"fmt"
	"slices"
	"strings"
	"time"
)

// SessionInfo is a live session as the status page shows it.
type SessionInfo struct {
	ID                string
	Addr              string
	Device            string // MAC address, only with Config.Keys
	Started           time.Time
	LastSeen          time.Time
	RTT               time.Duration
	Retransmits, Sent uint64
	Loss              float64  // retransmits over all DATA sent in the session
	Files             []string // files the session holds open, sorted
}

// Sessions lists live sessions and the files each one owns.
func (s *Server) Sessions() []SessionInfo {
	s.mu.Lock()
	sessions := make([]SessionInfo, 0, len(s.peers))
	owners := make(map[*peer]*SessionInfo, len(s.peers))
	for _, p := range s.peers {
		st := p.sess.Stats()
		info := SessionInfo{
			ID: fmt.Sprintf("%08x", p.id), Addr: p.addr.Load().String(),
			Started: p.started, LastSeen: time.Unix(0, p.lastRx.Load()),
			RTT: st.SRTT, Retransmits: st.Retransmits, Sent: st.DataSent,
		}
		if s.cfg.Keys != nil {
			info.Device = p.dev.String()
		}
		if total := info.Retransmits + info.Sent; total > 0 {
			info.Loss = float64(info.Retransmits) / float64(total)
		}
		sessions = append(sessions, info)
		owners[p] = &sessions[len(sessions)-1]
	}
	s.mu.Unlock()

	s.handles.mu.Lock()
	for _, e := range s.handles.m {
		if e.isDir {
			continue
		}
		for p := range e.owners {
			if info := owners[p]; info != nil {
				info.Files = append(info.Files, e.path)
			}
		}
	}
	s.handles.mu.Unlock()

	for _, info := range sessions {
		slices.Sort(info.Files)
	}
	slices.SortFunc(sessions, func(a, b SessionInfo) int { return strings.Compare(a.ID, b.ID) })
	return sessions
}
