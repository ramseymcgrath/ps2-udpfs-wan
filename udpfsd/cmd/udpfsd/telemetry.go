package main

import (
	"context"
	"os"
	"strings"

	"go.opentelemetry.io/otel"
	"go.opentelemetry.io/otel/attribute"
	"go.opentelemetry.io/otel/exporters/otlp/otlpmetric/otlpmetrichttp"
	"go.opentelemetry.io/otel/metric"
	sdkmetric "go.opentelemetry.io/otel/sdk/metric"
	"go.opentelemetry.io/otel/sdk/resource"

	"github.com/pcm720/udpfsd/internal/fs"
	"github.com/pcm720/udpfsd/internal/logging"
	"github.com/pcm720/udpfsd/internal/metrics"
	"github.com/pcm720/udpfsd/internal/udpfsd2"
)

// otelEnabled reports whether the standard OpenTelemetry environment asks
// for metrics: an OTLP endpoint is set, and neither OTEL_SDK_DISABLED nor
// OTEL_METRICS_EXPORTER=none turns them off.
func otelEnabled() bool {
	if strings.EqualFold(os.Getenv("OTEL_SDK_DISABLED"), "true") ||
		strings.EqualFold(os.Getenv("OTEL_METRICS_EXPORTER"), "none") {
		return false
	}
	return os.Getenv("OTEL_EXPORTER_OTLP_ENDPOINT") != "" || os.Getenv("OTEL_EXPORTER_OTLP_METRICS_ENDPOINT") != ""
}

// setupOTel starts exporting metrics over OTLP/HTTP, configured by the
// standard OTEL_* environment variables (endpoint, headers, export
// interval, service name, resource attributes). It returns the meter to
// record with and the provider, whose Shutdown flushes what is left.
func setupOTel(ctx context.Context) (metric.Meter, *sdkmetric.MeterProvider, error) {
	// The selector replaces the SDK's default, which re-exports the last
	// value of every gauge series ever recorded. See metrics.Temporality.
	exp, err := otlpmetrichttp.New(ctx, otlpmetrichttp.WithTemporalitySelector(
		metrics.Temporality(os.Getenv("OTEL_EXPORTER_OTLP_METRICS_TEMPORALITY_PREFERENCE"))))
	if err != nil {
		return nil, nil, err
	}
	// Defaults first: OTEL_SERVICE_NAME and OTEL_RESOURCE_ATTRIBUTES override them
	res, err := resource.New(ctx,
		resource.WithAttributes(
			attribute.String("service.name", "udpfsd"),
			attribute.String("service.version", Version),
		),
		resource.WithHost(),
		resource.WithFromEnv(),
	)
	if err != nil {
		return nil, nil, err
	}
	mp := sdkmetric.NewMeterProvider(
		sdkmetric.WithReader(sdkmetric.NewPeriodicReader(exp)),
		sdkmetric.WithResource(res),
	)
	otel.SetMeterProvider(mp)
	return mp.Meter("github.com/pcm720/udpfsd"), mp, nil
}

// registerServerMetrics reports the server's and the file system's counters
// on each export.
func registerServerMetrics(meter metric.Meter, server *udpfsd2.Server, fsbackend *fs.Backend) error {
	gauge := func(name, desc string) metric.Int64ObservableGauge {
		g, _ := meter.Int64ObservableGauge(name, metric.WithDescription(desc))
		return g
	}
	counter := func(name, desc string) metric.Int64ObservableCounter {
		c, _ := meter.Int64ObservableCounter(name, metric.WithDescription(desc))
		return c
	}
	sessions := gauge("udpfsd.sessions", "Live sessions")
	resets := counter("udpfsd.session.resets", "HELLOs that reset a session to a new epoch")
	rebinds := counter("udpfsd.session.rebinds", "HELLOs that moved a session to a new address")
	resumes := counter("udpfsd.session.resumes", "HELLOs for an existing session")
	deadPeers := counter("udpfsd.session.dead_peers", "Replies abandoned to the dead-peer deadline")
	evicted := counter("udpfsd.session.evicted", "Sessions evicted by the session limit")
	writesApplied := counter("udpfsd.writes.applied", "Writes applied to the file system")
	writeDups := counter("udpfsd.writes.duplicates", "Re-issued writes answered without running them again")
	authRejected := counter("udpfsd.auth.rejected", "HELLOs ignored: unsigned, unknown device or bad tag")
	authLockouts := counter("udpfsd.auth.lockouts", "Addresses locked out after refused HELLOs")
	cardsCreated := counter("udpfsd.vmc.cards_created", "Per-game memory cards made from the template")
	historySaved := counter("udpfsd.vmc.history_saved", "Memory card copies saved to the history")
	openRefused := counter("udpfsd.fs.open_refused", "Opens refused by the access rules")
	hashesDone := counter("udpfsd.fs.hashes_done", "SHA-256 checksums computed")

	_, err := meter.RegisterCallback(func(_ context.Context, o metric.Observer) error {
		st := server.Stats()
		o.ObserveInt64(sessions, int64(st.Sessions))
		o.ObserveInt64(resets, int64(st.Resets))
		o.ObserveInt64(rebinds, int64(st.Rebinds))
		o.ObserveInt64(resumes, int64(st.Resumes))
		o.ObserveInt64(deadPeers, int64(st.DeadPeers))
		o.ObserveInt64(evicted, int64(st.Evicted))
		o.ObserveInt64(writesApplied, int64(st.WritesApplied))
		o.ObserveInt64(writeDups, int64(st.WriteDups))
		o.ObserveInt64(authRejected, int64(st.AuthRejected))
		o.ObserveInt64(authLockouts, int64(st.AuthLockouts))
		fst := fsbackend.Stats()
		o.ObserveInt64(cardsCreated, int64(fst.CardsCreated))
		o.ObserveInt64(historySaved, int64(fst.HistorySaved))
		o.ObserveInt64(openRefused, int64(fst.OpenRefused))
		o.ObserveInt64(hashesDone, int64(fst.HashesDone))
		return nil
	}, sessions, resets, rebinds, resumes, deadPeers, evicted, writesApplied, writeDups,
		authRejected, authLockouts, cardsCreated, historySaved, openRefused, hashesDone)
	if err != nil {
		logging.Component("telemetry").Warn("can't register the server metrics", "err", err)
	}
	return err
}
