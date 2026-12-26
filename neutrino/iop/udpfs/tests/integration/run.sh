#!/usr/bin/env bash
# Integration tests for the PS2 v2 client core (R18). Runs inside a
# golang container: builds the Go v2 server and
# linkproxy from the udpfsd checkout, builds the C harnesses, then runs the
# tests below (all, or the part ONLY names) on container-local loopback
# ports (no collision with the deployed servers on the host).
#   run.sh <udpfsd-src> [harness-binary-name]   (v2harness or v2harness-asan)
set -u
UDPFSD=${1:?udpfsd source dir}
HB=${2:-v2harness}
HERE=$(cd "$(dirname "$0")" && pwd)
WORK=$(mktemp -d /tmp/v2it.XXXXXX)
BIN=$WORK/bin
mkdir -p "$BIN" "$WORK/root"
(cd "$UDPFSD" && go build -tags nochd -o "$BIN/udpfsd" ./cmd/udpfsd && go build -o "$BIN/linkproxy" ./cmd/linkproxy) || exit 1
make -s -C "$HERE" BUILD="$WORK/h" >/dev/null || exit 1
H="$WORK/h/$HB"
ROOT=$WORK/root
SD=63976 SDATA=63977 PD=64976 PDATA=64977 CTL=64978
WAN="-delay 80ms -jitter 20ms -loss 0.01 -rate 20000000"
MIB=1048576
head -c $((32 * MIB)) /dev/urandom > "$ROOT/big.bin"
SRC_SHA=$(sha256sum "$ROOT/big.bin" | cut -d' ' -f1)
echo "source big.bin sha256 $SRC_SHA"

cat > "$WORK/server.sh" <<S
#!/usr/bin/env bash
# (re)start the server in the background, pid in $WORK/server.pid
if [ -f "$WORK/server.pid" ]; then kill \$(cat "$WORK/server.pid") 2>/dev/null; sleep 0.3; fi
[ "\${1:-}" = stop ] && exit 0
setsid "$BIN/udpfsd" -v2 -fsroot "$ROOT" -port $SD -bind 127.0.0.1:$SDATA -nstat-port 0 -verbose \${SERVER_ARGS:-} >>"$WORK/server.log" 2>&1 &
echo \$! > "$WORK/server.pid"
sleep 0.5
S
chmod +x "$WORK/server.sh"
start_proxy() { "$BIN/linkproxy" -listen-disc 127.0.0.1:$PD -listen-data 127.0.0.1:$PDATA \
  -server-disc 127.0.0.1:$SD -server-data 127.0.0.1:$SDATA -ctl 127.0.0.1:$CTL "$@" >>"$WORK/proxy.log" 2>&1 &
  PROXY=$!; sleep 0.3; }
stop_proxy() { kill $PROXY 2>/dev/null; wait $PROXY 2>/dev/null; }
proxy_stats() { exec 3<>/dev/udp/127.0.0.1/$CTL; printf stats >&3; timeout 1 head -c 400 <&3; echo; exec 3>&-; }

udpctl() { echo "bash -c 'printf \"$1\" > /dev/udp/127.0.0.1/$CTL'"; }
FAIL=0
pass() { echo "PASS $1"; }
fail() { echo "FAIL $1"; FAIL=1; }
check_sha() { # name file
  local s; s=$(sha256sum "$2" | cut -d' ' -f1); echo "$1 sha256 $s"
  [ "$s" = "$SRC_SHA" ]
}
run() { echo "+ $*"; timeout 180 "$H" "$@"; }

"$WORK/server.sh"
(cd "$UDPFSD" && go build -o "$BIN/udpfs2-client" ./cmd/udpfs2-client) || exit 1

if [ "${ONLY:-}" != extra ] && [ "${ONLY:-}" != fhi ] && [ "${ONLY:-}" != nstat ] && [ "${ONLY:-}" != pops ]; then
if [ "${ONLY:-}" != new ]; then
echo "=== 1a. 32 MiB read, 64 KiB x depth 4, loopback"
if run --disc 127.0.0.1:$SD read big.bin "$WORK/out1a" && check_sha loopback "$WORK/out1a"; then pass 1a; else fail 1a; fi

echo "=== 1b. 32 MiB read, 64 KiB x depth 4, WAN proxy (80 ms +-20 ms, 1% loss, 20 Mbit/s)"
start_proxy $WAN
if run --disc 127.0.0.1:$PD read big.bin "$WORK/out1b" && check_sha wan "$WORK/out1b"; then pass 1b; else fail 1b; fi
proxy_stats; stop_proxy

echo "=== 2. write 256 KiB in 64 KiB WRITEs, reopen, read back (loopback, then WAN)"
if run --disc 127.0.0.1:$SD write w.bin; then pass 2-loopback; else fail 2-loopback; fi
start_proxy $WAN
if run --disc 127.0.0.1:$PD write w2.bin; then pass 2-wan; else fail 2-wan; fi
stop_proxy

echo "=== 3. stall resume: WAN proxy blackholed 5 s at 8 MiB"
start_proxy $WAN
OUT=$(run --disc 127.0.0.1:$PD --hook-at $((8 * MIB)) \
  --hook-cmd "bash -c 'printf \"blackhole 5000\" > /dev/udp/127.0.0.1/$CTL'" read big.bin "$WORK/out3"); RC=$?
echo "$OUT"
if [ $RC = 0 ] && check_sha stall "$WORK/out3" && echo "$OUT" | grep -q 'resumes=[1-9]' && \
   echo "$OUT" | grep -q 'sessions_lost=0'; then pass 3; else fail 3; fi
stop_proxy

echo "=== 4. session loss: server restarted while reads are outstanding (WAN proxy)"
start_proxy $WAN
T0=$(date +%s)
if run --disc 127.0.0.1:$PD --expect-lost --hook-at $((4 * MIB)) --hook-cmd "$WORK/server.sh" read big.bin "$WORK/out4"; then
  echo "test 4 took $(( $(date +%s) - T0 )) s"; pass 4; else fail 4; fi
stop_proxy

echo "=== 5. probe: proxy drops datagrams > 1300 B"
start_proxy -max-size 1300
OUT=$(run --disc 127.0.0.1:$PD read big.bin "$WORK/out5"); RC=$?
echo "$OUT"
if [ $RC = 0 ] && check_sha probe "$WORK/out5" && echo "$OUT" | grep -Eq 'connected: .*payload (1280|1152)'; then pass 5; else fail 5; fi
proxy_stats; stop_proxy

fi # ONLY=new skips 1-5
srv_stats() { kill -USR1 "$(cat "$WORK/server.pid")"; sleep 0.3; grep "udpfsd2 stats" "$WORK/server.log" | tail -1; }
statval() { echo "$1" | sed -n "s/.* $2=\([0-9]*\).*/\1/p"; }

# down: 16 KiB WRITEs (12 packets, inside the 16-packet window) so the
# request after the hook reaches the server whole while its reply is lost:
# the re-issue must hit the dedupe ring. both: 64 KiB WRITEs, full outage.
for dir in down both; do
  if [ $dir = down ]; then CH=16384; TOT=$((2 * MIB)); else CH=65536; TOT=$((4 * MIB)); fi
  echo "=== 6-$dir. WRITE stream $TOT B in $CH B WRITEs (WAN), blackhole 5 s ($dir) at 1 MiB"
  "$WORK/server.sh"   # fresh counters
  start_proxy $WAN
  OUT=$(run --disc 127.0.0.1:$PD --chunk $CH --hook-at $((1 * MIB)) --hook-cmd "$(udpctl "blackhole 5000 $dir")" \
    write ws-$dir.bin $TOT); RC=$?
  echo "$OUT"
  ST=$(srv_stats); echo "server: $ST"
  W=$(echo "$OUT" | sed -n 's/^writes=//p'); DUPS=$(statval "$ST" write_dups); APPLIED=$(statval "$ST" writes_applied)
  echo "client WRITEs $W, server writes_applied $APPLIED, write_dups $DUPS"
  OK=1
  [ $RC = 0 ] || OK=0
  echo "$OUT" | grep -q 'resumes=[1-9]' || OK=0
  [ "$APPLIED" = "$W" ] || OK=0          # every WRITE applied exactly once
  if [ $dir = down ]; then [ "${DUPS:-0}" -gt 0 ] || OK=0; fi  # reply lost: re-issue hit the dedupe ring
  if [ $OK = 1 ]; then pass 6-$dir; else fail 6-$dir; fi
  proxy_stats; stop_proxy
done

echo "=== 7a. server restart + first HELLO_ACK dropped: must end in ESESSION, never re-issue"
"$WORK/server.sh"
start_proxy $WAN
OUT=$(run --disc 127.0.0.1:$PD --expect-lost --hook-at $((4 * MIB)) \
  --hook-cmd "$(udpctl "drophelloack 1"); $WORK/server.sh" read big.bin "$WORK/out7a"); RC=$?
echo "$OUT"; grep "HELLO_ACK" "$WORK/proxy.log" | tail -2
if [ $RC = 0 ] && echo "$OUT" | grep -q 'reissued=0' && grep -q "dropped a HELLO_ACK" "$WORK/proxy.log"; then pass 7a; else fail 7a; fi
stop_proxy

echo "=== 7b. server restart with a reordering link (-reorder 0.3): must end in ESESSION"
start_proxy $WAN -reorder 0.3
OUT=$(run --disc 127.0.0.1:$PD --expect-lost --hook-at $((4 * MIB)) --hook-cmd "$WORK/server.sh" read big.bin "$WORK/out7b"); RC=$?
echo "$OUT"
if [ $RC = 0 ] && echo "$OUT" | grep -q 'reissued=0'; then pass 7b; else fail 7b; fi
proxy_stats; stop_proxy

echo "=== 7c. server restart + every HELLO_ACK dropped for 3.5 s (epoch advance, R21): ESESSION, never re-issue"
"$WORK/server.sh"
start_proxy $WAN
OUT=$(run --disc 127.0.0.1:$PD --expect-lost --hook-at $((4 * MIB)) \
  --hook-cmd "$(udpctl "drophelloackfor 3500"); $WORK/server.sh" read big.bin "$WORK/out7c"); RC=$?
echo "$OUT"; grep "HELLO_ACK" "$WORK/proxy.log" | tail -3
if [ $RC = 0 ] && echo "$OUT" | grep -q 'reissued=0' && echo "$OUT" | grep -q 'reprobes=[1-9]'; then pass 7c; else fail 7c; fi
stop_proxy

fi # ONLY

if [ -z "${ONLY:-}" ] || [ "${ONLY:-}" = fhi ]; then
# The fhi read path (rapath + ra, the code udpfs_fhi.c runs).
FH="$WORK/h/${FHB:-fhiharness}"
FRA=${FHI_RA:-}           # empty = harness default (the module default)
RAOPT=${FRA:+--ra $FRA}
frun() { echo "+ fhiharness $*"; timeout ${FT:-300} "$FH" "$@"; }
fcheck() { # name out log: sha + fill check + numbers
  local s; s=$(sha256sum "$2" | cut -d' ' -f1); echo "$1 sha256 $s (source $SRC64_SHA)"
  [ "$s" = "$SRC64_SHA" ] && grep -q ' 0 violations, 0 arm errors' "$3"
}
head -c $((64 * MIB)) /dev/urandom > "$ROOT/big64.bin"
SRC64_SHA=$(sha256sum "$ROOT/big64.bin" | cut -d' ' -f1)
"$WORK/server.sh"

for ra in ${FHI_SWEEP:-}; do
  echo "=== info: fhi seq 64 MiB, WAN, ra=$ra"
  start_proxy $WAN
  frun --disc 127.0.0.1:$PD --ra $ra seq big64.bin "$WORK/sweep" > "$WORK/sweep.log" 2>&1; cat "$WORK/sweep.log"
  fcheck "ra$ra" "$WORK/sweep" "$WORK/sweep.log" || echo "(sweep ra=$ra: check failed)"
  stop_proxy
done

echo "=== 11a. GATE: fhi seq 64 MiB, 16 KiB demand reads, WAN proxy (80 +-20 ms, 1% loss, 20 Mbit/s) ${FRA:+ra=$FRA}"
start_proxy $WAN
frun --disc 127.0.0.1:$PD $RAOPT seq big64.bin "$WORK/f11a" > "$WORK/f11a.log" 2>&1; RC=$?
cat "$WORK/f11a.log"
MBS=$(sed -n 's/^seq: .* = \([0-9.]*\) MB\/s goodput.*/\1/p' "$WORK/f11a.log")
echo "goodput ${MBS:-?} MB/s (gate >= 1.35)"
if [ $RC = 0 ] && fcheck gate "$WORK/f11a" "$WORK/f11a.log" && awk "BEGIN{exit !(${MBS:-0} >= 1.35)}"; then
  pass 11a; else fail 11a; fi
proxy_stats; stop_proxy

echo "=== 11b. random mixed reads + writes vs reference (loopback 20000 ops, then WAN 600 ops)"
head -c $((16 * MIB)) /dev/urandom > "$ROOT/rw.bin"; cp "$ROOT/rw.bin" "$WORK/rw.ref"
if frun --disc 127.0.0.1:$SD $RAOPT --ops 20000 --seed 1 random rw.bin "$WORK/rw.ref"; then pass 11b-loopback; else fail 11b-loopback; fi
cp "$ROOT/rw.bin" "$WORK/rw.ref"
start_proxy $WAN
if FT=900 frun --disc 127.0.0.1:$PD $RAOPT --ops 600 --seed 2 random rw.bin "$WORK/rw.ref"; then pass 11b-wan; else fail 11b-wan; fi
stop_proxy

echo "=== 11c. ra=0: seq 64 MiB (loopback) and random mixed (loopback)"
frun --disc 127.0.0.1:$SD --ra 0 seq big64.bin "$WORK/f11c" > "$WORK/f11c.log" 2>&1; RC=$?
cat "$WORK/f11c.log"
if [ $RC = 0 ] && fcheck ra0 "$WORK/f11c" "$WORK/f11c.log" && grep -q 'ring 0 KiB' "$WORK/f11c.log"; then pass 11c-seq; else fail 11c-seq; fi
cp "$ROOT/rw.bin" "$WORK/rw.ref"
if frun --disc 127.0.0.1:$SD --ra 0 --ops 5000 --seed 3 random rw.bin "$WORK/rw.ref"; then pass 11c-random; else fail 11c-random; fi

echo "=== 11d. fhi seq 64 MiB, WAN, server blackholed 5 s at 24 MiB"
start_proxy $WAN
frun --disc 127.0.0.1:$PD $RAOPT --hook-at $((24 * MIB)) --hook-cmd "$(udpctl "blackhole 5000")" \
  seq big64.bin "$WORK/f11d" > "$WORK/f11d.log" 2>&1; RC=$?
cat "$WORK/f11d.log"
if [ $RC = 0 ] && fcheck blackhole "$WORK/f11d" "$WORK/f11d.log" && grep -q 'resumes [1-9]' "$WORK/f11d.log" && \
   grep -q 'sessions_lost 0' "$WORK/f11d.log"; then pass 11d; else fail 11d; fi
proxy_stats; stop_proxy

echo "=== 11e. slot pressure: 12 of 16 transport slots held; reads + writes must wait for slots, not fail"
cp "$ROOT/rw.bin" "$WORK/rw.ref"
frun --disc 127.0.0.1:$SD $RAOPT --hold 12 --ops 5000 --seed 4 random rw.bin "$WORK/rw.ref" > "$WORK/f11e.log" 2>&1; RC=$?
cat "$WORK/f11e.log"
if [ $RC = 0 ] && grep -qE 'direct_slot_waits [1-9]' "$WORK/f11e.log" && grep -qE 'call_slot_waits [1-9]' "$WORK/f11e.log"; then
  pass 11e-loopback; else fail 11e-loopback; fi
cp "$ROOT/rw.bin" "$WORK/rw.ref"
start_proxy $WAN
FT=900 frun --disc 127.0.0.1:$PD $RAOPT --hold 12 --ops 300 --seed 5 random rw.bin "$WORK/rw.ref" > "$WORK/f11e2.log" 2>&1; RC=$?
cat "$WORK/f11e2.log"
if [ $RC = 0 ]; then pass 11e-wan; else fail 11e-wan; fi
stop_proxy
fi # fhi

if [ -z "${ONLY:-}" ] || [ "${ONLY:-}" = nstat ]; then
# NSTAT lines, formatted by src/v2/stats.c and sent UNICAST to the listener
# address (the IOP sends them to the session server IP, never broadcast),
# reach the real server listener from an IP with a live v2 session. They
# come out as ps2.client.* gauges on its DogStatsD sink. The rate limit and
# an unterminated tail are counted in udpfsd.nstat_dropped.
echo "=== 12. NSTAT: harness -> server listener -> DogStatsD sink"
NP=63990; SP=63991
(cd "$HERE" && go build -o "$BIN/statsdsink" statsdsink.go) || exit 1
rm -f "$WORK/statsd.out"
"$BIN/statsdsink" 127.0.0.1:$SP "$WORK/statsd.out" & SINK=$!
sleep 0.3
DOGSTATSD_ADDR=127.0.0.1:$SP SERVER_ARGS="-nstat-port $NP" "$WORK/server.sh"
run --disc 127.0.0.1:$SD nstat $NP > "$WORK/nstat.log" 2>&1; RC=$?
cat "$WORK/nstat.log"
sleep 0.5; kill $SINK 2>/dev/null; wait $SINK 2>/dev/null
echo "--- sink lines (ps2.client.* and nstat_dropped)"
grep -E "ps2\.client\.|nstat_dropped" "$WORK/statsd.out" | sort | uniq -c
G() { grep -c -E "^ps2\.client\.$1:$2\|g\|#session:[0-9a-f]+\$" "$WORK/statsd.out"; }
ok=1
for kv in up:5 rd:10 rdkb:640 hit:6 miss:3 pf:12 retx:4 sack:2 to:1 reconn:0 srtt:38 stallmax:250 ring:512 ringsz:768 mem:812 pl:1408 whit:1 rthru:2 phit:1 stall:2 stallfill:75; do
  # sent twice (datagrams 1 and 2), up and srtt differ between them
  [ "$(G "${kv%%:*}" "${kv##*:}")" -ge 1 ] || { echo "missing gauge $kv"; ok=0; }
done
[ "$(G up 10)" = 1 ] && [ "$(G srtt 41)" = 1 ] || { echo "second line not forwarded"; ok=0; }
# datagram 3 (rate-dropped) must not have produced a third copy
[ "$(G rd 10)" = 2 ] || { echo "rate-dropped datagram leaked gauges"; ok=0; }
grep -q 'udpfsd.nstat_dropped:1|c|#reason:rate' "$WORK/statsd.out" || { echo "no rate drop"; ok=0; }
grep -q 'udpfsd.nstat_dropped:1|c|#reason:unterminated' "$WORK/statsd.out" || { echo "no unterminated drop"; ok=0; }
if [ $RC = 0 ] && [ $ok = 1 ]; then pass 12; else fail 12; fi
"$WORK/server.sh"
fi # nstat

if [ -z "${ONLY:-}" ] || [ "${ONLY:-}" = connect ]; then
# udpfs_fhi waits for the server without limit (every IOP reboot
# reconnects). The WAN proxy is blackholed before the client starts, for
# 7 s (13a) or 12 s (13b): the old 5 s cap fails, no limit connects once
# the hole ends.
head -c $((1 * MIB)) /dev/urandom > "$ROOT/small.bin"
SMALL_SHA=$(sha256sum "$ROOT/small.bin" | cut -d' ' -f1)
echo "=== 13a. connect with the old 5 s cap through a 7 s blackhole: fails"
start_proxy $WAN
bash -c "printf 'blackhole 7000' > /dev/udp/127.0.0.1/$CTL"
if run --disc 127.0.0.1:$PD --connect-timeout 5000 read small.bin "$WORK/out13a" >"$WORK/13a.log" 2>&1; then
  cat "$WORK/13a.log"; fail 13a
else
  grep -q 'connect failed' "$WORK/13a.log" && pass 13a || { cat "$WORK/13a.log"; fail 13a; }
fi
stop_proxy
echo "=== 13b. connect without limit through a 12 s blackhole, then read 1 MiB"
start_proxy $WAN
bash -c "printf 'blackhole 12000' > /dev/udp/127.0.0.1/$CTL"
T0=$(date +%s)
OUT=$(run --disc 127.0.0.1:$PD --connect-timeout 0 read small.bin "$WORK/out13b" 2>&1); RC=$?
T1=$(date +%s)
echo "$OUT" | grep -E 'waiting for server|connected:|resumes='
S=$(sha256sum "$WORK/out13b" 2>/dev/null | cut -d' ' -f1)
echo "13b took $((T1 - T0)) s, sha256 $S"
if [ $RC = 0 ] && [ "$S" = "$SMALL_SHA" ] && [ $((T1 - T0)) -ge 11 ] && \
   echo "$OUT" | grep -q 'waiting for server (10 s)'; then pass 13b; else echo "$OUT" | tail -5; fail 13b; fi
stop_proxy
fi # connect

if [ -z "${ONLY:-}" ] || [ "${ONLY:-}" = pops ]; then
# The driver for PS1 games (iop/pops): plays a game and saves, with server
# restarts in between, on a server where only the memory cards are writable.
mkdir -p "$ROOT/POPS"
head -c $((8 * MIB)) /dev/urandom > "$ROOT/POPS/Game.VCD"
cp "$ROOT/POPS/Game.VCD" "$WORK/Game.VCD"
export SERVER_ARGS="-writable=POPS/*/*.VMC"
for n in 14a 14b; do
  if [ $n = 14a ]; then LINK=loopback PORT=$SDATA; else LINK="WAN proxy" PORT=$PDATA; start_proxy $WAN; fi
  echo "=== $n. PS1 game with saves, server restarted twice ($LINK)"
  "$WORK/server.sh"
  if timeout 600 "$WORK/h/${HB/v2/pops}" 127.0.0.1:$PORT "$WORK/Game.VCD" "$WORK/server.sh" "$WORK/save" &&
     cmp "$WORK/save" "$ROOT/POPS/Game/SLOT0.VMC" && cmp "$WORK/Game.VCD" "$ROOT/POPS/Game.VCD"; then pass $n; else fail $n; fi
  rm -f "$ROOT/POPS/Game/SLOT0.VMC"; rmdir "$ROOT/POPS/Game"
done
stop_proxy
unset SERVER_ARGS
"$WORK/server.sh"
fi # pops

if [ "${EXTRA:-0}" = 1 ] || [ "${ONLY:-}" = extra ]; then
  echo "=== info: Go reference client (udpfs2client), same WAN proxy, 64 KiB x depth 4"
  start_proxy $WAN
  timeout 180 "$BIN/udpfs2-client" -server 127.0.0.1:$PD -chunk 65536 -depth 4 big.bin 2>&1 | tail -3
  stop_proxy
  for d in 8; do
    echo "=== info: WAN read depth $d (server default QueuedReplies 2)"
    start_proxy $WAN
    run --disc 127.0.0.1:$PD --depth $d read big.bin "$WORK/outd$d" && check_sha "depth$d" "$WORK/outd$d"
    stop_proxy
  done
  for cfg in "4 4 65536" "8 8 65536" "4 4 262144"; do
    set -- $cfg
    echo "=== info: WAN read $3 B x depth $2, server -queued-replies $1"
    SERVER_ARGS="-queued-replies $1" "$WORK/server.sh"
    start_proxy $WAN
    run --disc 127.0.0.1:$PD --depth $2 --chunk $3 read big.bin "$WORK/outq$1" && check_sha "qr$1-d$2-c$3" "$WORK/outq$1"
    stop_proxy
  done
  "$WORK/server.sh"
fi

"$WORK/server.sh" stop
echo "--- server log (resume/session lines)"
grep -E "new session|rebound|idle|panic" "$WORK/server.log" | tail -20
echo "--- proxy log"; grep -v "^$" "$WORK/proxy.log" | tail -12
[ $FAIL = 0 ] && echo "ALL PASS" || echo "SOME FAILED"
exit $FAIL
