package metrics

import (
	"context"
	"testing"

	"go.opentelemetry.io/otel/attribute"
	sdkmetric "go.opentelemetry.io/otel/sdk/metric"
	"go.opentelemetry.io/otel/sdk/metric/metricdata"
)

func TestOTelSink(t *testing.T) {
	reader := sdkmetric.NewManualReader()
	mp := sdkmetric.NewMeterProvider(sdkmetric.WithReader(reader))
	s := Multi(NewOTel(mp.Meter("test")), Nop())

	s.Gauge("udpfs.rtt", 38, "session:0000abcd", "peer:192.168.3.141")
	s.Count("udpfs.retx", 2, "session:0000abcd")
	s.Count("udpfs.retx", 3, "session:0000abcd")
	s.Histogram("udpfs.req_ms", 4.5, "type:read", "flag")

	var rm metricdata.ResourceMetrics
	if err := reader.Collect(context.Background(), &rm); err != nil {
		t.Fatal(err)
	}
	got := map[string]metricdata.Aggregation{}
	for _, sm := range rm.ScopeMetrics {
		for _, m := range sm.Metrics {
			got[m.Name] = m.Data
		}
	}
	g, ok := got["udpfs.rtt"].(metricdata.Gauge[float64])
	if !ok || len(g.DataPoints) != 1 || g.DataPoints[0].Value != 38 {
		t.Fatalf("gauge: %#v", got["udpfs.rtt"])
	}
	if v, _ := g.DataPoints[0].Attributes.Value("peer"); v.AsString() != "192.168.3.141" {
		t.Errorf("gauge peer attribute: %v", v)
	}
	c, ok := got["udpfs.retx"].(metricdata.Sum[int64])
	if !ok || len(c.DataPoints) != 1 || c.DataPoints[0].Value != 5 {
		t.Fatalf("counter: %#v", got["udpfs.retx"])
	}
	h, ok := got["udpfs.req_ms"].(metricdata.Histogram[float64])
	if !ok || len(h.DataPoints) != 1 || h.DataPoints[0].Count != 1 {
		t.Fatalf("histogram: %#v", got["udpfs.req_ms"])
	}
	if v, ok := h.DataPoints[0].Attributes.Value(attribute.Key("flag")); !ok || !v.AsBool() {
		t.Errorf("bare tag: %v", v)
	}
}

// With Temporality, a series nobody records any more is not exported
// again. The SDK's default would export the gauge's last value forever.
func TestOTelStaleSeriesDropped(t *testing.T) {
	reader := sdkmetric.NewManualReader(sdkmetric.WithTemporalitySelector(Temporality("")))
	mp := sdkmetric.NewMeterProvider(sdkmetric.WithReader(reader))
	s := NewOTel(mp.Meter("test"))

	points := func() map[string]int {
		var rm metricdata.ResourceMetrics
		if err := reader.Collect(context.Background(), &rm); err != nil {
			t.Fatal(err)
		}
		n := map[string]int{}
		for _, sm := range rm.ScopeMetrics {
			for _, m := range sm.Metrics {
				switch d := m.Data.(type) {
				case metricdata.Gauge[float64]:
					n[m.Name] = len(d.DataPoints)
				case metricdata.Sum[int64]:
					n[m.Name] = len(d.DataPoints)
				case metricdata.Histogram[float64]:
					n[m.Name] = len(d.DataPoints)
				}
			}
		}
		return n
	}

	s.Gauge("udpfsd.srtt_ms", 55.8, "peer:192.168.3.141")
	s.Count("udpfsd.tx_bytes", 100, "peer:192.168.3.141")
	s.Histogram("udpfsd.request_ms", 2, "peer:192.168.3.141")
	first := points()
	for _, name := range []string{"udpfsd.srtt_ms", "udpfsd.tx_bytes", "udpfsd.request_ms"} {
		if first[name] != 1 {
			t.Fatalf("first export: %s has %d points", name, first[name])
		}
	}
	// The session ended: nothing records these any more.
	for name, n := range points() {
		if n != 0 {
			t.Fatalf("second export: %s still has %d points", name, n)
		}
	}
}

func TestTemporality(t *testing.T) {
	for _, tc := range []struct {
		pref string
		kind sdkmetric.InstrumentKind
		want metricdata.Temporality
	}{
		{"", sdkmetric.InstrumentKindGauge, metricdata.DeltaTemporality},
		{"cumulative", sdkmetric.InstrumentKindGauge, metricdata.DeltaTemporality},
		{"", sdkmetric.InstrumentKindCounter, metricdata.DeltaTemporality},
		{"", sdkmetric.InstrumentKindHistogram, metricdata.DeltaTemporality},
		{"", sdkmetric.InstrumentKindObservableCounter, metricdata.CumulativeTemporality},
		{"", sdkmetric.InstrumentKindObservableGauge, metricdata.CumulativeTemporality},
		{"cumulative", sdkmetric.InstrumentKindCounter, metricdata.CumulativeTemporality},
		{"DELTA", sdkmetric.InstrumentKindObservableCounter, metricdata.DeltaTemporality},
	} {
		if got := Temporality(tc.pref)(tc.kind); got != tc.want {
			t.Errorf("Temporality(%q)(%v) = %v, want %v", tc.pref, tc.kind, got, tc.want)
		}
	}
}
