package udprdma2

import (
	"bytes"
	"testing"
)

func partialBytes(s *Session) (n, size int) {
	s.mu.Lock()
	defer s.mu.Unlock()
	for _, m := range s.partial {
		size += cap(m.buf)
	}
	return len(s.partial), size
}

// Small packets that name a far offset must not make the session allocate
// the whole message or use up the partial slots.
func TestPartialFarOffsetNotReserved(t *testing.T) {
	for _, tc := range []struct {
		name    string
		offset  uint32
		flags   uint8
		payload []byte
	}{
		{"empty", MaxMessage, 0, nil},
		{"empty with FIN", MaxMessage, FlagFIN, nil},
		{"data", MaxMessage - 1, 0, []byte{1}},
		{"data with FIRST", MaxMessage - 1, FlagFIRST, []byte{1}},
	} {
		t.Run(tc.name, func(t *testing.T) {
			var c collector
			s := NewSession(Config{DeliverUnposted: true}, c.send)
			defer s.Close()
			for i := 0; i < maxPartial; i++ {
				s.OnPacket(MarshalData(Data{Seq: uint16(1 + i), RequestID: uint32(1000 + i), Offset: tc.offset, Flags: tc.flags, Payload: tc.payload}))
			}
			if n, size := partialBytes(s); n != 0 || size != 0 {
				t.Fatalf("%d partials holding %d bytes", n, size)
			}
			// A real request still gets through.
			s.OnPacket(MarshalData(Data{Seq: maxPartial + 1, RequestID: 1, Flags: FlagFIRST | FlagFIN, Payload: []byte{7}}))
			select {
			case m := <-s.Incoming():
				if m.RequestID != 1 {
					t.Fatalf("incoming %+v", m)
				}
			default:
				t.Fatalf("request not delivered: %+v", s.Stats())
			}
		})
	}
}

// A partial message that exists cannot be stretched far past what arrived,
// and all partials together stay under maxPartialBytes.
func TestPartialGrowthBounded(t *testing.T) {
	var c collector
	s := NewSession(Config{DeliverUnposted: true}, c.send)
	defer s.Close()
	seq := uint16(0)
	send := func(id, off uint32, flags uint8) {
		seq++
		s.OnPacket(MarshalData(Data{Seq: seq, RequestID: id, Offset: off, Flags: flags, Payload: []byte{1}}))
	}
	send(1, 0, FlagFIRST)
	send(1, MaxMessage-1, 0)
	if _, size := partialBytes(s); size > maxAhead {
		t.Fatalf("existing partial grew to %d bytes", size)
	}
	for i := uint32(2); i <= maxPartial; i++ {
		send(i, maxAhead, 0)
	}
	if _, size := partialBytes(s); size > maxPartialBytes {
		t.Fatalf("partials hold %d bytes", size)
	}
	if st := s.Stats(); st.DroppedPartialCap == 0 {
		t.Fatalf("nothing dropped: %+v", st)
	}
}

// A request of the PS2's largest size arrives back to front within its
// window of 16 packets, so later packets come before FIRST.
func TestPartialReorderedRequest(t *testing.T) {
	var c collector
	s := NewSession(Config{DeliverUnposted: true}, c.send)
	defer s.Close()
	hdr := []byte{1, 2, 3, 4}
	data := randBytes(7, 64<<10)
	var pkts []Data
	for off, first := 0, true; off < len(data); first = false {
		n := defaultMaxPayload
		if first {
			n -= len(hdr)
		}
		n = min(n, len(data)-off)
		d := Data{Seq: uint16(1 + len(pkts)), RequestID: 9, Offset: uint32(off), Payload: data[off : off+n]}
		if first {
			d.Flags, d.AppHdr = FlagFIRST, hdr
		}
		if off += n; off == len(data) {
			d.Flags |= FlagFIN
		}
		pkts = append(pkts, d)
	}
	for base := 0; base < len(pkts); base += 16 {
		for i := min(base+16, len(pkts)) - 1; i >= base; i-- {
			s.OnPacket(MarshalData(pkts[i]))
		}
	}
	select {
	case m := <-s.Incoming():
		if !bytes.Equal(m.AppHdr, hdr) || !bytes.Equal(m.Data, data) {
			t.Fatal("request corrupted")
		}
	default:
		t.Fatalf("request not delivered: %+v", s.Stats())
	}
}

// Fillers of a canceled request are ACKed, so the seq stream moves on.
func TestPartialCanceledFillerAcked(t *testing.T) {
	var c collector
	s := NewSession(Config{DeliverUnposted: true}, c.send)
	defer s.Close()
	s.OnPacket(MarshalData(Data{Seq: 1, RequestID: 1, Offset: 60 << 10}))
	s.mu.Lock()
	cum := s.rx.cum
	s.mu.Unlock()
	if n, _ := partialBytes(s); cum != 1 || n != 0 {
		t.Fatalf("cum %d, partials %d", cum, n)
	}
}
