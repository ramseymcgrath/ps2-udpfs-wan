package udprdma2

import (
	"errors"
	"testing"
)

func TestParseAppHdrLimit(t *testing.T) {
	for _, words := range []int{15, 16} {
		b := MarshalData(Data{Seq: 1, Flags: FlagFIRST})
		b[12] = uint8(words)
		b = append(b, make([]byte, words*4)...)
		_, _, v, err := Parse(b)
		if words == 15 && (err != nil || len(v.(Data).AppHdr) != 60) {
			t.Fatalf("15 words: %v %+v", err, v)
		}
		if words == 16 && !errors.Is(err, ErrData) {
			t.Fatalf("16 words: %v", err)
		}
	}
}
