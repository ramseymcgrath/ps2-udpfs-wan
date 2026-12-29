package metrics

import (
	"context"
	"strings"
	"sync"

	"go.opentelemetry.io/otel/attribute"
	"go.opentelemetry.io/otel/metric"
	sdkmetric "go.opentelemetry.io/otel/sdk/metric"
	"go.opentelemetry.io/otel/sdk/metric/metricdata"
)

// OTel is a Sink recording into OpenTelemetry instruments, made on first
// use of each name. DogStatsD-style "key:value" tags become attributes.
type OTel struct {
	meter metric.Meter

	mu         sync.Mutex
	gauges     map[string]metric.Float64Gauge
	counters   map[string]metric.Int64Counter
	histograms map[string]metric.Float64Histogram
}

// NewOTel returns a Sink recording through meter.
func NewOTel(meter metric.Meter) *OTel {
	return &OTel{
		meter:      meter,
		gauges:     map[string]metric.Float64Gauge{},
		counters:   map[string]metric.Int64Counter{},
		histograms: map[string]metric.Float64Histogram{},
	}
}

func (o *OTel) Gauge(name string, v float64, tags ...string) {
	o.mu.Lock()
	g, ok := o.gauges[name]
	if !ok {
		g, _ = o.meter.Float64Gauge(name)
		o.gauges[name] = g
	}
	o.mu.Unlock()
	if g != nil {
		g.Record(context.Background(), v, metric.WithAttributes(attrs(tags)...))
	}
}

func (o *OTel) Count(name string, v int64, tags ...string) {
	o.mu.Lock()
	c, ok := o.counters[name]
	if !ok {
		c, _ = o.meter.Int64Counter(name)
		o.counters[name] = c
	}
	o.mu.Unlock()
	if c != nil {
		c.Add(context.Background(), v, metric.WithAttributes(attrs(tags)...))
	}
}

func (o *OTel) Histogram(name string, v float64, tags ...string) {
	o.mu.Lock()
	h, ok := o.histograms[name]
	if !ok {
		h, _ = o.meter.Float64Histogram(name)
		o.histograms[name] = h
	}
	o.mu.Unlock()
	if h != nil {
		h.Record(context.Background(), v, metric.WithAttributes(attrs(tags)...))
	}
}

// Temporality returns the temporality selector for the OTLP exporter. pref
// is the value of OTEL_EXPORTER_OTLP_METRICS_TEMPORALITY_PREFERENCE.
//
// Gauges are always delta. An OTLP gauge carries no temporality, but the
// SDK keeps the last value of a cumulative gauge for every attribute set it
// has seen and exports it on every collection, forever. A delta gauge
// exports only values recorded since the last collection, so its series
// stops once nothing records it.
//
// Counters and histograms are delta too unless pref says otherwise, for the
// same reason ("lowmemory"). Observable counters stay cumulative.
func Temporality(pref string) sdkmetric.TemporalitySelector {
	base := sdkmetric.LowMemoryTemporalitySelector
	switch strings.ToLower(pref) {
	case "cumulative":
		base = sdkmetric.CumulativeTemporalitySelector
	case "delta":
		base = sdkmetric.DeltaTemporalitySelector
	}
	return func(k sdkmetric.InstrumentKind) metricdata.Temporality {
		if k == sdkmetric.InstrumentKindGauge {
			return metricdata.DeltaTemporality
		}
		return base(k)
	}
}

// attrs turns "key:value" tags into attributes. A tag without a colon is
// key=true.
func attrs(tags []string) []attribute.KeyValue {
	out := make([]attribute.KeyValue, 0, len(tags))
	for _, t := range tags {
		if k, v, ok := strings.Cut(t, ":"); ok {
			out = append(out, attribute.String(k, v))
		} else if t != "" {
			out = append(out, attribute.Bool(t, true))
		}
	}
	return out
}

type multi []Sink

// Multi returns a Sink sending to every sink in sinks.
func Multi(sinks ...Sink) Sink {
	switch len(sinks) {
	case 0:
		return Nop()
	case 1:
		return sinks[0]
	}
	return multi(sinks)
}

func (m multi) Gauge(name string, v float64, tags ...string) {
	for _, s := range m {
		s.Gauge(name, v, tags...)
	}
}

func (m multi) Count(name string, v int64, tags ...string) {
	for _, s := range m {
		s.Count(name, v, tags...)
	}
}

func (m multi) Histogram(name string, v float64, tags ...string) {
	for _, s := range m {
		s.Histogram(name, v, tags...)
	}
}
