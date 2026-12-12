package main

import (
	"context"
	"crypto/rand"
	"encoding/hex"
	"flag"
	"fmt"
	"github.com/pcm720/udpfsd/internal/logging"
	"go.opentelemetry.io/otel/metric"
	"log/slog"
	"os"
	"os/signal"
	"slices"
	"strconv"
	"strings"
	"syscall"
	"time"

	"log"

	"github.com/pcm720/udpfsd/internal/adminapi"
	"github.com/pcm720/udpfsd/internal/fs"
	"github.com/pcm720/udpfsd/internal/fs/compression"
	"github.com/pcm720/udpfsd/internal/metrics"
	"github.com/pcm720/udpfsd/internal/udpfsd"
	"github.com/pcm720/udpfsd/internal/udpfsd2"
	"github.com/pcm720/udpfsd/udprdma"
	"github.com/pcm720/udpfsd/udprdma2"
)

// Version is set at build time via -ldflags "-X main.Version=..."
var Version string = "unknown"

const defaultFsRoot = "./fsroot"

var (
	root                 = flag.String("fsroot", "", "Root directory to serve files from\nEnvironment variable: FSROOT")
	path                 = flag.String("bdpath", "", "Path to block device/image to serve\nEnvironment variable: BDPATH")
	port                 = flag.Int("port", udprdma.UDPFSPort, "UDP port to listen on for discovery packets\nEnvironment variable: PORT")
	bindIP               = flag.String("bind", "", "Address and port for data connection (e.g. 0.0.0.0:62966 or 192.168.1.1:0)\nEnvironment variable: BIND (default :0 = any port)")
	sectorSize           = flag.Int("sector-size", 512, "Sector size for block device\nEnvironment variable: SECTOR_SIZE")
	readOnly             = flag.Bool("ro", false, "Serve in read-only mode\nEnvironment variable: RO")
	verbose              = flag.Bool("verbose", false, "Verbose output (with -log-level unset, also logs at debug level)\nEnvironment variable: VERBOSE")
	logFormat            = flag.String("log-format", "text", "Log format: text (key=value) or json\nEnvironment variable: LOG_FORMAT")
	logLevel             = flag.String("log-level", "", "Lowest level logged: debug, info, warn or error (default info, or debug with -verbose)\nEnvironment variable: LOG_LEVEL")
	followSymlinks       = flag.Bool("follow-symlinks", false, "Let symlinks under -fsroot point anywhere on the host. By default a path that leaves -fsroot through a symlink is refused\nEnvironment variable: FOLLOW_SYMLINKS")
	v1AllowPublic        = flag.Bool("v1-allow-public", false, "v1 only: also serve clients with public IP addresses. v1 has no handshake, so a spoofed request can make the server send data to a third party; use -v2 for internet access instead\nEnvironment variable: V1_ALLOW_PUBLIC")
	logMetrics           = flag.Bool("metrics", false, "Log metrics\nEnvironment variable: METRICS")
	logMetricsPeriod     = flag.String("metrics-period", "", "Metric logging period in Go time.Duration format\nEnvironment variable: METRICS_PERIOD (default 1m = 1 minute)")
	disableCompression   = flag.Bool("no-compression", false, fmt.Sprintf("Disable transparent decompression for %s\nEnvironment variable: NO_COMPRESSION", strings.Join(compression.GetSupportedFormats(), ", ")))
	compressionCacheSize = flag.Int("compression-cache-size", 32, "Number of decompressed blocks to cache per file\nEnvironment variable: COMPRESSION_CACHE_SIZE")
	peerTimeout          = flag.String("peer-timeout", "", "Time before inactive peer gets removed in Go time.Duration format\nEnvironment variable: PEER_TIMEOUT (default 1h = 1 hour; v2: at least 10m)")
	protoV2              = flag.Bool("v2", false, "Serve the UDPRDMA v2 protocol (WAN) instead of v1 (discovery port 62976, data :62977)\nEnvironment variable: PROTO=2")
	deadPeer             = flag.String("dead-peer", "", "v2: time without ACK progress before a client counts as unreachable (its session is kept for resume)\nEnvironment variable: DEAD_PEER (default 60s)")
	queuedReplies        = flag.Int("queued-replies", 0, "v2: replies handed to the transport per session (0 = server default, 8); each slot is held until its reply is fully ACKed, so at WAN RTTs this bounds pipelined READ throughput\nEnvironment variable: QUEUED_REPLIES")
	maxBurst             = flag.Int("max-burst", 0, "v2: DATA packets sent back to back to one client (0 = server default, 8; negative = no cap). The PS2 adapter's receive FIFO holds about 12 packets\nEnvironment variable: MAX_BURST")
	keysFile             = flag.String("keys", "", "v2: file listing the devices allowed to connect, one per line: the PS2 network adapter's MAC address, then its key (32 hex digits; make one with -genkey). A line with * in place of the MAC is a key any device may use. When set, clients without a listed key are ignored. Use it whenever the port is reachable from the internet\nEnvironment variable: KEYS")
	writablePaths        = flag.String("writable", "", "Folders (comma-separated, relative to -fsroot) that clients may write to, e.g. VMC,nhddl. Everything else is then read-only. Unset: the whole root is writable (unless -ro)\nEnvironment variable: WRITABLE")
	vmcHistory           = flag.Int("vmc-history", 0, "Versions of each memory card in the VMC folder to keep in .vmc-history under -fsroot: the server copies a card there before a client opens it for writing, unless it is unchanged since the last copy (0 = off)\nEnvironment variable: VMC_HISTORY")
	adminAPIAddr         = flag.String("admin-api", "", "Address for the JSON admin API, e.g. 192.168.90.88:8090 (empty = off). Needs -admin-token-file on every address\nEnvironment variable: ADMIN_API")
	adminTokenFile       = flag.String("admin-token-file", "", "File holding the admin API bearer token (the whole file, surrounding whitespace trimmed)\nEnvironment variable: ADMIN_TOKEN_FILE")
	vmcTemplate          = flag.String("vmc-template", "", "Card in the VMC folder to copy when a client opens a missing per-game card (VMC/<title ID>_<slot>.bin), e.g. shared.bin (empty = off)\nEnvironment variable: VMC_TEMPLATE")
	maxDevices           = flag.Int("max-devices", 0, "v2 with a shared (*) key in -keys: the shared key works for the first N consoles that connect with it; a console not among them is then refused (0 = no limit). Consoles with a key line of their own do not count\nEnvironment variable: MAX_DEVICES")
	devicesFile          = flag.String("devices-file", "", "v2 with -max-devices: file the server keeps those consoles in (one MAC address per line; delete a line to forget one). Unset: they are forgotten at restart\nEnvironment variable: DEVICES_FILE")
	authFailLimit        = flag.Int("auth-fail-limit", 0, "v2 with -keys: refused connection attempts from one IP address within a minute before it is ignored for -auth-lockout (0 = server default, 10; negative = never). An address with a live session is never ignored\nEnvironment variable: AUTH_FAIL_LIMIT")
	authLockout          = flag.String("auth-lockout", "", "v2 with -keys: how long such an address is ignored, in Go time.Duration format\nEnvironment variable: AUTH_LOCKOUT (default 10m)")
	genKey               = flag.Bool("genkey", false, "Print a new random key for a -keys file and exit")
	nstatPort            = flag.Int("nstat-port", 18194, "v2: UDP port receiving the PS2's NSTAT lines (udptty broadcast), forwarded as ps2.client.<key> metrics, other IOP lines logged as \"ps2: <ip> ...\"; 0 disables\nEnvironment variable: NSTAT_PORT")
)

// minIdleTTL is the shortest v2 session idle TTL: handles must outlive a
// client outage by at least this long.
const minIdleTTL = 10 * time.Minute

func main() {
	flag.Usage = func() {
		fmt.Fprintf(os.Stderr, "udpfsd - UDPFS and UDPRDMA server\nVersion: %s\n\n", Version)
		fmt.Fprintf(os.Stderr, "Usage:\n")
		flag.PrintDefaults()
		fmt.Fprintf(os.Stderr, "\nAt least one of -fsroot or -bdpath is required.\n")
	}
	flag.Parse()
	loadEnvironment()
	level := *logLevel
	if level == "" {
		level = "info"
		if *verbose {
			level = "debug"
		}
	}
	if err := logging.Setup(os.Stderr, *logFormat, level); err != nil {
		fmt.Fprintf(os.Stderr, "udpfsd: %v\n", err)
		os.Exit(2)
	}

	if *genKey {
		k := make([]byte, udprdma2.AuthKeyLen)
		if _, err := rand.Read(k); err != nil {
			fatal(err)
		}
		fmt.Println(hex.EncodeToString(k))
		return
	}

	if *path == "" && *root == "" {
		*root = defaultFsRoot
	}

	// Build FS backend options
	fsopts := []fs.BackendOptFunc{
		fs.WithFSRoot(*root),
		fs.WithBlockDevice(*path),
		fs.WithSectorSize(*sectorSize),
		fs.WithCompressionCacheSize(*compressionCacheSize),
	}
	if *vmcTemplate != "" {
		fsopts = append(fsopts, fs.WithVMCTemplate(*vmcTemplate))
		log.Printf("fs: missing per-game cards are made from VMC/%s", *vmcTemplate)
	}
	if *vmcHistory > 0 {
		fsopts = append(fsopts, fs.WithVMCHistory(*vmcHistory))
		log.Printf("fs: keeping the last %d versions of each card in %s", *vmcHistory, fs.HistoryDir)
	}
	if *writablePaths != "" {
		fsopts = append(fsopts, fs.WithWritablePaths(strings.Split(*writablePaths, ",")))
	}
	if *readOnly {
		fsopts = append(fsopts, fs.WithReadOnly())
	}
	if *followSymlinks {
		fsopts = append(fsopts, fs.WithFollowSymlinks())
	}
	if !*disableCompression {
		fsopts = append(fsopts, fs.WithCompression())
	}
	// Initialize filesystem backend
	fsbackend, err := fs.NewBackend(fsopts...)
	if err != nil {
		log.Printf("failed to initialize filesystem: %v\n\n", err)
		flag.Usage()
		os.Exit(1)
	}

	var metricsPeriod time.Duration
	if *logMetricsPeriod != "" {
		if metricsPeriod, err = time.ParseDuration(*logMetricsPeriod); err != nil {
			metricsPeriod = 0
		}
	}
	var peerTimeoutDuration time.Duration
	if *peerTimeout != "" {
		if peerTimeoutDuration, err = time.ParseDuration(*peerTimeout); err != nil {
			peerTimeoutDuration = 0
		}
	}

	if *keysFile != "" && !*protoV2 {
		// v1 has no key check: starting it here would serve everyone
		// while looking protected.
		fatalf("-keys needs the v2 protocol: add -v2 (or PROTO=2)")
	}
	if *protoV2 {
		runV2(fsbackend, peerTimeoutDuration)
		return
	}

	// Build server options
	opts := []udpfsd.ServerOptFunc{
		udpfsd.WithDiscoveryPort(*port),
		udpfsd.WithDataIP(*bindIP),
		udpfsd.WithFS(fsbackend),
		udpfsd.WithPeerTimeout(peerTimeoutDuration),
	}
	if *verbose {
		opts = append(opts, udpfsd.WithVerbose())
	}
	if *logMetrics {
		opts = append(opts, udpfsd.WithMetrics(metricsPeriod))
	}
	if *v1AllowPublic {
		opts = append(opts, udpfsd.WithPublicClients())
	} else {
		log.Printf("v1 serves local network clients only (private, loopback, link-local and 100.64.0.0/10 addresses); use -v2 for internet access")
	}
	// Initialize server
	server, err := udpfsd.New(opts...)
	if err != nil {
		fatalf("failed to initialize server: %v", err)
	}

	if err := server.Start(); err != nil {
		fatalf("failed to start server: %v", err)
	}
	defer server.Close()
	defer startAdminAPI(fsbackend, nil)()

	sig := make(chan os.Signal, 1)
	signal.Notify(sig, syscall.SIGINT, syscall.SIGTERM)
	log.Printf("%s signal received, shutting down gracefully", <-sig)
}

func runV2(fsbackend *fs.Backend, idleTTL time.Duration) {
	discPort := udprdma2.DiscoveryPort
	if portSet {
		discPort = *port
	}
	dataAddr := *bindIP
	if dataAddr == "" {
		dataAddr = fmt.Sprintf(":%d", udprdma2.DataPort)
	}
	if idleTTL == 0 {
		idleTTL = time.Hour
	}
	if idleTTL < minIdleTTL {
		log.Printf("peer timeout %v below the v2 minimum, using %v", idleTTL, minIdleTTL)
		idleTTL = minIdleTTL
	}
	var dp time.Duration
	if *deadPeer != "" {
		var err error
		if dp, err = time.ParseDuration(*deadPeer); err != nil {
			fatalf("bad dead-peer duration %q: %v", *deadPeer, err)
		}
	}
	var sink metrics.Sink = metrics.Nop()
	if addr := os.Getenv("DOGSTATSD_ADDR"); addr != "" {
		st, err := metrics.NewStatsd(addr)
		if err != nil {
			fatalf("bad DOGSTATSD_ADDR %q: %v", addr, err)
		}
		sink = st
		log.Printf("emitting DogStatsD metrics to %s", addr)
	}
	var meter metric.Meter
	if otelEnabled() {
		m, mp, err := setupOTel(context.Background())
		if err != nil {
			fatalf("OpenTelemetry metrics: %v", err)
		}
		meter = m
		defer func() {
			ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
			defer cancel()
			if err := mp.Shutdown(ctx); err != nil {
				logging.Component("telemetry").Warn("flushing the metrics failed", "err", err)
			}
		}()
		sink = metrics.Multi(sink, metrics.NewOTel(meter))
		logging.Component("telemetry").Info("exporting OpenTelemetry metrics over OTLP/HTTP")
	}
	var keys udprdma2.KeySet
	if *keysFile != "" {
		f, err := os.Open(*keysFile)
		if err != nil {
			fatalf("keys: %v", err)
		}
		keys, err = udprdma2.ParseKeys(f)
		f.Close()
		if err != nil {
			fatalf("keys: %s: %v", *keysFile, err)
		}
		// An empty file still means "keys required": it lets nobody in.
		if _, any := keys[udprdma2.AnyDevice]; any {
			log.Printf("keys required: any device with the shared key, %d device(s) with their own", len(keys)-1)
		} else {
			log.Printf("keys required: %d device(s) allowed", len(keys))
		}
	}
	if *maxDevices > 0 {
		if _, shared := keys[udprdma2.AnyDevice]; !shared {
			log.Printf("max-devices has no effect: the keys file has no shared (*) key")
		} else if *devicesFile == "" {
			log.Printf("max-devices without devices-file: the consoles are forgotten at restart")
		}
	}
	var lockout time.Duration
	if *authLockout != "" {
		var err error
		if lockout, err = time.ParseDuration(*authLockout); err != nil {
			fatalf("bad auth-lockout duration %q: %v", *authLockout, err)
		}
	}
	nstatAddr := ""
	if *nstatPort > 0 {
		nstatAddr = fmt.Sprintf(":%d", *nstatPort)
	}
	server, err := udpfsd2.New(udpfsd2.Config{
		Metrics:       sink,
		NSTATAddr:     nstatAddr,
		DiscoveryAddr: fmt.Sprintf(":%d", discPort),
		DataAddr:      dataAddr,
		Keys:          keys,
		AuthFailLimit: *authFailLimit,
		MaxDevices:    *maxDevices,
		DevicesFile:   *devicesFile,
		AuthLockout:   lockout,
		FS:            fsbackend,
		DeadPeer:      dp,
		IdleTTL:       idleTTL,
		QueuedReplies: *queuedReplies,
		MaxBurst:      *maxBurst,
		Verbose:       *verbose,
	})
	if err != nil {
		fatalf("failed to start v2 server: %v", err)
	}
	defer server.Close()
	defer startAdminAPI(fsbackend, server.Sessions)()
	if meter != nil {
		registerServerMetrics(meter, server, fsbackend)
	}
	sig := make(chan os.Signal, 1)
	signal.Notify(sig, append([]os.Signal{syscall.SIGINT, syscall.SIGTERM}, statsSignals...)...)
	for s := range sig {
		st := server.Stats()
		// SIGUSR1 (or shutdown) logs the counters; tests and operators read them.
		slog.Info("udpfsd2 stats", "component", "udpfsd2", "sessions", st.Sessions, "resets", st.Resets,
			"rebinds", st.Rebinds, "resumes", st.Resumes, "dead_peers", st.DeadPeers, "write_dups", st.WriteDups,
			"writes_applied", st.WritesApplied, "reissues_dropped", st.ReissuesDropped,
			"mutating_overlap", st.MutatingOverlap, "evicted", st.Evicted)
		if !slices.Contains(statsSignals, s) {
			log.Printf("%s signal received, shutting down gracefully", s)
			return
		}
	}
}

// startAdminAPI starts the optional admin API and returns its shutdown function.
func startAdminAPI(be *fs.Backend, sessions func() []udpfsd2.SessionInfo) func() {
	if *adminAPIAddr == "" {
		return func() {}
	}
	if *adminTokenFile == "" {
		fatalf("-admin-token-file is required with -admin-api")
	}
	token, err := adminapi.ReadTokenFile(*adminTokenFile)
	if err != nil {
		fatalf("admin-token-file: %v", err)
	}
	cfg := adminapi.Config{Cards: be, Sessions: sessions, Token: token}
	server, ln, err := adminapi.Serve(*adminAPIAddr, cfg)
	if err != nil {
		fatalf("failed to start admin API: %v", err)
	}
	log := logging.Component("adminapi")
	log.Info("serving the admin API", "addr", ln.Addr().String())
	return func() {
		if err := server.Shutdown(context.Background()); err != nil {
			log.Warn("admin API shutdown failed", "err", err)
		}
	}
}

// portSet records whether the discovery port came from -port or PORT
// (otherwise v2 uses its own default).
var portSet bool

func loadEnvironment() {
	flag.Visit(func(f *flag.Flag) {
		if f.Name == "port" {
			portSet = true
		}
	})
	if value := envVarLookup("proto", ""); value == "2" {
		*protoV2 = true
	}
	if value := envVarLookup("nstat-port", ""); value != "" {
		if v, err := strconv.Atoi(value); err == nil {
			*nstatPort = v
		}
	}
	if value := envVarLookup("queued-replies", ""); value != "" {
		if v, err := strconv.Atoi(value); err == nil {
			*queuedReplies = v
		}
	}
	if value := envVarLookup("max-burst", ""); value != "" {
		if v, err := strconv.Atoi(value); err == nil {
			*maxBurst = v
		}
	}
	if value := envVarLookup("keys", *keysFile); value != "" {
		*keysFile = value
	}
	if value := envVarLookup("dead-peer", *deadPeer); value != "" {
		*deadPeer = value
	}
	if value := envVarLookup("writable", *writablePaths); value != "" {
		*writablePaths = value
	}
	if value := envVarLookup("devices-file", *devicesFile); value != "" {
		*devicesFile = value
	}
	if value := envVarLookup("max-devices", ""); value != "" {
		if v, err := strconv.Atoi(value); err == nil {
			*maxDevices = v
		}
	}
	if value := envVarLookup("auth-lockout", *authLockout); value != "" {
		*authLockout = value
	}
	if value := envVarLookup("auth-fail-limit", ""); value != "" {
		if v, err := strconv.Atoi(value); err == nil {
			*authFailLimit = v
		}
	}
	// Apply environment variable overrides for flags
	if value := envVarLookup("fsroot", *root); value != "" {
		*root = value
	}
	if value := envVarLookup("bdpath", *path); value != "" {
		*path = value
	}
	if value := envVarLookup("port", ""); value != "" {
		if portVal, err := strconv.Atoi(value); err == nil {
			*port = portVal
			portSet = true
		}
	}
	if value := envVarLookup("bind", *bindIP); value != "" {
		*bindIP = value
	}
	if value := envVarLookup("sector-size", ""); value != "" {
		if sectorVal, err := strconv.Atoi(value); err == nil {
			*sectorSize = sectorVal
		}
	}
	if value := envVarLookup("ro", ""); value != "" {
		if roVal, err := strconv.ParseBool(value); err == nil {
			*readOnly = roVal
		}
	}
	if value := envVarLookup("follow-symlinks", ""); value != "" {
		if v, err := strconv.ParseBool(value); err == nil {
			*followSymlinks = v
		}
	}
	if value := envVarLookup("v1-allow-public", ""); value != "" {
		if v, err := strconv.ParseBool(value); err == nil {
			*v1AllowPublic = v
		}
	}
	if value := envVarLookup("verbose", ""); value != "" {
		if verboseVal, err := strconv.ParseBool(value); err == nil {
			*verbose = verboseVal
		}
	}
	if value := envVarLookup("metrics", ""); value != "" {
		if metricsVal, err := strconv.ParseBool(value); err == nil {
			*logMetrics = metricsVal
		}
	}
	if value := envVarLookup("metrics-period", ""); value != "" {
		*logMetricsPeriod = value
	}
	if value := envVarLookup("no-compression", ""); value != "" {
		if compressionVal, err := strconv.ParseBool(value); err == nil {
			*disableCompression = compressionVal
		}
	}
	if value := envVarLookup("compression-cache-size", ""); value != "" {
		if cacheSizeVal, err := strconv.Atoi(value); err == nil {
			*compressionCacheSize = cacheSizeVal
		}
	}
	if value := envVarLookup("log-format", ""); value != "" {
		*logFormat = value
	}
	if value := envVarLookup("log-level", *logLevel); value != "" {
		*logLevel = value
	}
	*adminAPIAddr = envVarLookup("admin-api", *adminAPIAddr)
	*adminTokenFile = envVarLookup("admin-token-file", *adminTokenFile)
	if value := envVarLookup("vmc-template", *vmcTemplate); value != "" {
		*vmcTemplate = value
	}
	if value := envVarLookup("vmc-history", ""); value != "" {
		if n, err := strconv.Atoi(value); err == nil {
			*vmcHistory = n
		} else {
			log.Printf("ignoring VMC_HISTORY=%q: not a number", value)
		}
	}
	if value := envVarLookup("peer-timeout", ""); value != "" {
		*peerTimeout = value
	}
}

func envVarLookup(key string, defaultValue string) string {
	if value := os.Getenv(strings.ToUpper(strings.ReplaceAll(key, "-", "_"))); value != "" {
		return value
	}
	return defaultValue
}

// fatalf logs a startup error at error level, so it shows at every
// LOG_LEVEL, and exits. log.Fatal would go through the log bridge, which
// logs at most a warning.
func fatalf(format string, args ...any) {
	slog.Error(fmt.Sprintf(format, args...))
	os.Exit(1)
}

// fatal is fatalf for a plain value, like log.Fatal.
func fatal(args ...any) {
	slog.Error(fmt.Sprint(args...))
	os.Exit(1)
}
