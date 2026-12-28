#!/usr/bin/env bash
# WAN emulation for ONE client IP on the server NIC. Run on the server, as root.
#
#   netem.sh on <ip> delay <ms> <jitter_ms> loss <pct> rate <rate>
#   netem.sh off
#   netem.sh status
#
# Env: IFACE=<nic> override auto-detect, DRYRUN=1 print tc/ip commands only.
#
# Egress:  root htb (handle 7e00:), default class 7e00:10 (fq_codel, unshaped),
#          class 7e00:20 (netem leaf) selected by a u32 filter on dst <ip> only.
# Ingress: ingress qdisc + u32 filter on src <ip> -> mirred redirect to ifbnetem0,
#          which carries the same netem as its root qdisc.
# NOTE: delay/jitter/loss/rate apply PER DIRECTION, so RTT = 2x delay and the
#       round-trip loss is about 2x loss. Pick values accordingly.
# Only objects named below (handle 7e00:, ifbnetem0, ingress qdisc paired with
# ifbnetem0) are ever created or removed. A foreign root qdisc makes `on` refuse.
# -E passes the ERR trap that cmd_on sets into the helper functions it calls.
set -Eeuo pipefail

HANDLE="7e00"
IFB="ifbnetem0"
DRYRUN="${DRYRUN:-0}"

die() { echo "netem.sh: $*" >&2; exit 1; }

# Commands that change something go through run(). Read-only ones run directly.
run() {
  if [ "$DRYRUN" = 1 ]; then echo "+ $*"; else "$@"; fi
}

usage() {
  sed -n '2,8p' "$0" | sed 's/^# \{0,1\}//' >&2
  exit 2
}

detect_nic() {
  if [ -n "${IFACE:-}" ]; then NIC="$IFACE"; return; fi
  NIC="$(ip -o route show default 2>/dev/null | awk '{for(i=1;i<NF;i++) if($i=="dev"){print $(i+1); exit}}')"
  [ -n "$NIC" ] || die "cannot detect NIC from default route; set IFACE="
}

check_nic() {
  ip link show dev "$NIC" >/dev/null 2>&1 || die "no such interface: $NIC"
  echo "netem.sh: NIC = $NIC"
  [ "$DRYRUN" != 1 ] || echo "netem.sh: DRYRUN, nothing will be changed"
}

# The address of the SSH client this shell was started from. sudo drops
# SSH_CLIENT unless it is kept, so without it ask who for the remote host of
# this terminal, which prints it in parentheses. Prints nothing when there is none.
ssh_client_ip() {
  if [ -n "${SSH_CLIENT:-}" ]; then echo "${SSH_CLIENT%% *}"; return; fi
  who -m 2>/dev/null | sed -n 's/.*(\([^)]*\)).*/\1/p' | head -n 1
}

# cmd_on makes several changes in a row. If one of them fails, take down what
# was added so the egress shaping is not left half set up.
on_failed() {
  trap - ERR
  echo "netem.sh: setup failed, removing the netem.sh setup" >&2
  teardown || true
  exit 1
}

need_root() {
  [ "$DRYRUN" = 1 ] && return 0
  [ "$(id -u)" -eq 0 ] || die "must run as root (sudo)"
}

# Is our htb root present on the NIC?
ours_egress() { tc qdisc show dev "$NIC" root 2>/dev/null | grep -q "qdisc htb ${HANDLE}: root"; }
ours_ifb() { ip link show dev "$IFB" >/dev/null 2>&1; }

# Refuse when a root qdisc exists that is neither the kernel default (handle 0:)
# nor ours. Also refuse if an ingress qdisc exists that we did not pair with our ifb.
check_foreign() {
  local root
  root="$(tc qdisc show dev "$NIC" root 2>/dev/null || true)"
  if [ -n "$root" ] && ! ours_egress; then
    # kernel default roots print as "qdisc <kind> 0: root ...". Someone
    # installed anything with a non-zero handle.
    if echo "$root" | grep -vqE '^qdisc [a-z_]+ 0: root'; then
      die "NIC $NIC already has a root qdisc not created by netem.sh:
$root
Refusing to touch it. Remove it yourself or use another IFACE."
    fi
  fi
  if tc qdisc show dev "$NIC" ingress 2>/dev/null | grep -q 'qdisc ingress' && ! ours_ifb; then
    die "NIC $NIC already has an ingress qdisc not created by netem.sh. Refusing."
  fi
}

teardown() {
  if ours_egress; then
    run tc qdisc del dev "$NIC" root handle "${HANDLE}:"
  fi
  if ours_ifb; then
    # only remove the ingress qdisc when it is the one paired with our ifb
    if tc qdisc show dev "$NIC" ingress 2>/dev/null | grep -q 'qdisc ingress'; then
      run tc qdisc del dev "$NIC" ingress
    fi
    run ip link del dev "$IFB"
  fi
}

cmd_on() {
  [ $# -eq 8 ] || usage
  [ "$2" = delay ] && [ "$5" = loss ] && [ "$7" = rate ] || usage
  local ip="$1" delay="$3" jitter="$4" loss="${6%\%}" rate="$8"
  [[ "$ip" =~ ^([0-9]{1,3}\.){3}[0-9]{1,3}$ ]] || die "bad IPv4 address: $ip"
  [[ "$delay" =~ ^[0-9]+(\.[0-9]+)?$ && "$jitter" =~ ^[0-9]+(\.[0-9]+)?$ ]] || die "delay/jitter must be numeric ms"
  [[ "$loss" =~ ^[0-9]+(\.[0-9]+)?$ ]] || die "loss must be numeric percent"
  [[ "$rate" =~ ^[0-9]+(\.[0-9]+)?[kKmMgG]?(bit|bps)$ ]] || die "bad rate: $rate (e.g. 20mbit)"
  local sship
  sship="$(ssh_client_ip || true)"
  if [ -n "$sship" ] && [ "$sship" = "$ip" ] && [ "${FORCE:-0}" != 1 ]; then
    die "$ip is your own SSH client; shaping it would stall this session (FORCE=1 to override)"
  fi
  need_root
  detect_nic
  check_nic
  check_foreign
  if ours_egress || ours_ifb; then echo "netem.sh: existing netem.sh setup found, replacing it"; fi
  trap on_failed ERR
  teardown

  local netem=(netem delay "${delay}ms" "${jitter}ms" loss "${loss}%" rate "$rate")

  # Egress
  run tc qdisc add dev "$NIC" root handle "${HANDLE}:" htb default 10
  run tc class add dev "$NIC" parent "${HANDLE}:" classid "${HANDLE}:1" htb rate 100gbit quantum 60000
  run tc class add dev "$NIC" parent "${HANDLE}:1" classid "${HANDLE}:10" htb rate 100gbit quantum 60000
  run tc qdisc add dev "$NIC" parent "${HANDLE}:10" fq_codel
  run tc class add dev "$NIC" parent "${HANDLE}:1" classid "${HANDLE}:20" htb rate 100gbit quantum 60000
  run tc qdisc add dev "$NIC" parent "${HANDLE}:20" handle 7e20: "${netem[@]}"
  run tc filter add dev "$NIC" parent "${HANDLE}:" protocol ip prio 1 u32 \
    match ip dst "${ip}/32" flowid "${HANDLE}:20"

  # Ingress
  run modprobe ifb numifbs=0
  run ip link add "$IFB" type ifb
  run ip link set dev "$IFB" up
  run tc qdisc add dev "$IFB" root handle 7e30: "${netem[@]}"
  run tc qdisc add dev "$NIC" handle ffff: ingress
  run tc filter add dev "$NIC" parent ffff: protocol ip prio 1 u32 \
    match ip src "${ip}/32" action mirred egress redirect dev "$IFB"

  trap - ERR
  echo "netem.sh: ON for $ip (per direction: delay ${delay}ms jitter ${jitter}ms loss ${loss}% rate ${rate})"
}

cmd_off() {
  need_root
  detect_nic
  check_nic
  if ! ours_egress && ! ours_ifb; then
    echo "netem.sh: nothing of ours on $NIC, nothing to remove"
    return 0
  fi
  teardown
  echo "netem.sh: OFF"
}

cmd_status() {
  detect_nic
  check_nic
  if ours_egress; then echo "egress: netem.sh htb ${HANDLE}: present"; else echo "egress: netem.sh not active"; fi
  if ours_ifb; then echo "ingress: $IFB present"; else echo "ingress: netem.sh not active"; fi
  echo "--- tc qdisc show dev $NIC"; tc qdisc show dev "$NIC" || true
  if ours_egress; then
    echo "--- tc filter show dev $NIC (egress)"; tc filter show dev "$NIC" parent "${HANDLE}:" || true
    echo "--- tc filter show dev $NIC (ingress)"; tc filter show dev "$NIC" parent ffff: || true
  fi
  if ours_ifb; then echo "--- tc qdisc show dev $IFB"; tc qdisc show dev "$IFB" || true; fi
}

sub="${1:-}"; [ $# -gt 0 ] && shift
case "$sub" in
  on) cmd_on "$@" ;;
  off) [ $# -eq 0 ] || usage; cmd_off ;;
  status) cmd_status ;;
  *) usage ;;
esac
