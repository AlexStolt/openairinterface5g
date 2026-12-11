#!/bin/bash
# SPDX-License-Identifier: LicenseRef-CSSL-1.0
#
# MBS video demo over rfsimulator: the core streams the Star Wars ASCIIMATION to the gNB as
# an MBS session, and UEs tune in one at a time. See README.md next to this script.

set -euo pipefail

DEMO=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
COMPOSE_DIR=$(dirname "$DEMO")
CACHE=$DEMO/.cache
STATE=$CACHE/state
MOVIE_URL=https://raw.githubusercontent.com/nitram509/ascii-telnet-server/master/sample_movies/sw1.txt
PY_IMG=${PY_IMG:-python:3.13-alpine}
PORT=5004
SOURCE=192.168.77.20
declare -A GROUP=([broadcast]=239.0.0.25 [multicast]=239.0.0.26 [multicast-noharq]=239.0.0.26)

compose() { docker compose --progress quiet --project-directory "$COMPOSE_DIR" -f "$COMPOSE_DIR/docker-compose.yaml" -f "$DEMO/docker-compose.demo.yaml" "$@"; }
log() { printf '\e[1m[%s] %s\e[0m\n' "$(date +%T)" "$*"; }
die() { printf '\e[31m%s\e[0m\n' "$*" >&2; exit 1; }
mode() { [ -f "$STATE" ] && sed -n 's/^mode=//p' "$STATE"; }
tmgi() { sed -n 's/^tmgi=//p' "$STATE"; }
ue_ip() { echo "192.168.78.20$1"; }
check_ue() { [[ "${1:-}" =~ ^[123]$ ]] || die "UE number must be 1, 2 or 3"; }
running_ue() { # n: it is running, else tells how to start it
  check_ue "${1:-}"
  docker ps --format '{{.Names}}' | grep -qx "mbs-ue$1" || die "ue$1 is not running: $0 ue $1"
}

# waits until a container's log matches a pattern
wait_log() { # container pattern timeout what
  local t=0
  until docker logs "$1" 2>&1 | grep -qE "$2"; do
    ((t++ >= $3)) && die "$1: no '$4' after $3 s (docker logs $1)"
    sleep 1
  done
}

# a command on the telnet server of UE n, reading its answer so the connection closes cleanly
ue_telnet() { # n command
  python3 - "$(ue_ip "$1")" "$2" <<'EOF'
import socket, sys, time
with socket.create_connection((sys.argv[1], 9090), timeout=5) as s:
    s.sendall((sys.argv[2] + "\n").encode())
    time.sleep(1)
    s.settimeout(0.5)
    out = b""
    try:
        while (chunk := s.recv(4096)):
            out += chunk
    except socket.timeout:
        pass
    s.shutdown(socket.SHUT_RDWR)
print("\n".join(l for l in out.decode(errors="replace").splitlines() if l.strip() and "softmodem" not in l))
EOF
}

fetch_movie() {
  [ -s "$CACHE/sw1.txt" ] && return
  mkdir -p "$CACHE"
  log "downloading the Star Wars ASCIIMATION (Simon Jansen, asciimation.co.nz)"
  curl -sfL -o "$CACHE/sw1.txt" "$MOVIE_URL" || die "cannot download $MOVIE_URL"
}

create_session() { # broadcast|multicast
  local kind=$1 any=""
  [ "$kind" = multicast ] && any='"anyUeInd":true,'
  docker exec mbs-cn curl -s --http2-prior-knowledge -X POST -H 'Content-Type: application/json' \
    -d "{\"mbsSession\":{\"ssm\":{\"sourceIpAddr\":{\"ipv4Addr\":\"$SOURCE\"},\"destIpAddr\":{\"ipv4Addr\":\"${GROUP[$kind]}\"}},
         \"tmgiAllocReq\":true,\"serviceType\":\"${kind^^}\",$any\"snssai\":{\"sst\":1},
         \"mbsServiceArea\":{\"tais\":[{\"plmnId\":{\"mcc\":\"999\",\"mnc\":\"70\"},\"tac\":\"000001\"}]}}}" \
    127.0.0.4:7777/nmbsmf-mbssession/v1/mbs-sessions |
    python3 -c 'import json, sys; t = json.load(sys.stdin)["mbsSession"]["tmgi"]; print(t["mbsServiceId"].lower() + "99f907")'
}

cmd_up() { # broadcast|multicast|multicast-noharq [--receive-only]
  local m=${1:-} receive_only=${2:-}
  [[ -v GROUP[$m] ]] || die "usage: $0 up broadcast|multicast|multicast-noharq [--receive-only]"
  [ -n "$receive_only" ] && [ "$m" != broadcast ] && die "--receive-only is for broadcast: a multicast member has to register"
  fetch_movie
  cmd_down >/dev/null 2>&1 || true
  export GNB_EXTRA_OPTIONS="" UE_EXTRA_OPTIONS=""
  [ "$m" = multicast-noharq ] && GNB_EXTRA_OPTIONS="--MACRLCs.[0].mbs_multicast_harq_feedback 0"
  [ -n "$receive_only" ] && UE_EXTRA_OPTIONS="--mbs-receive-only"
  printf 'mode=%s\nue_extra=%s\n' "$m" "$UE_EXTRA_OPTIONS" > "$STATE"
  log "starting the core and the gNB ($m${GNB_EXTRA_OPTIONS:+, $GNB_EXTRA_OPTIONS})"
  compose up -d mbs-mongo mbs-cn mbs-as mbs-gnb >/dev/null
  wait_log mbs-gnb "Received NGSetupResponse" 90 "NG Setup"
  local kind=${m%-noharq} t
  t=$(create_session "$kind") || die "the core did not create the session"
  echo "tmgi=$t" >> "$STATE"
  log "the core created a $kind session, TMGI $t"
  docker rm -f mbs-demo-sender >/dev/null 2>&1 || true
  docker run -d --name mbs-demo-sender --network container:mbs-as -v "$DEMO:/demo:ro" "$PY_IMG" \
    python3 -u /demo/sender.py --movie /demo/.cache/sw1.txt --group "${GROUP[$m]}" --port $PORT >/dev/null
  log "the application server streams the movie to ${GROUP[$m]}:$PORT (15 datagrams/s)"
  if [ "$kind" = broadcast ]; then
    wait_log mbs-gnb "added MBS broadcast session" 30 "broadcast session"
    log "the gNB is on the air with no UE in the cell. Next: $0 ue 1"
  else
    log "nothing is on the air until a UE joins. Next: $0 ue 1"
  fi
}

start_ue() { # n
  docker ps --format '{{.Names}}' | grep -qx "mbs-ue$1" && return
  export GNB_EXTRA_OPTIONS="" UE_EXTRA_OPTIONS
  UE_EXTRA_OPTIONS=$(sed -n 's/^ue_extra=//p' "$STATE")
  log "starting ue$1${UE_EXTRA_OPTIONS:+ ($UE_EXTRA_OPTIONS)}"
  compose up -d --no-deps "mbs-ue$1" >/dev/null
}

cmd_ue() { # n
  check_ue "${1:-}"
  local n=$1 m
  m=$(mode) || true
  [ -n "$m" ] || die "nothing is up: $0 up broadcast|multicast|multicast-noharq"
  start_ue "$n"
  if [ "$m" = broadcast ]; then
    wait_log "mbs-ue$n" "broadcast session with service ID" 120 "broadcast session from the MCCH"
    log "ue$n read SIB20 and the MCCH and receives the broadcast session. Watch it: $0 watch $n"
  else
    joins() { docker logs mbs-gnb 2>&1 | grep -cE "joined MBS group G-RNTI" || true; }
    local before
    before=$(joins)
    local last
    # a UE that lost the cell registers again with a new PDU session: only what it asked since then counts
    last=$(docker logs "mbs-ue$n" 2>&1 | sed -n '/PDU Session Establishment Accept/,$p' | tac |
      sed -n '/PDU Session Establishment Accept/q;p' | grep -oE "MBS: asked to (join|leave) multicast session TMGI $(tmgi)" |
      head -1 || true)
    if [[ "$last" != *join* ]]; then
      local t=0
      until docker exec "mbs-ue$n" ip link show oaitun_ue1 >/dev/null 2>&1; do
        ((t++ >= 120)) && die "ue$n has no PDU session after 120 s (docker logs mbs-ue$n)"
        sleep 1
      done
      log "ue$n is registered with a PDU session; it joins the multicast session"
      ue_telnet "$n" "ciUE mbs_join $(tmgi)"
      t=0
      until (($(joins) > before)); do
        ((t++ >= 60)) && die "the gNB did not add ue$n to the group (docker logs mbs-gnb)"
        sleep 1
      done
    fi
    log "ue$n is a member: $(docker logs mbs-gnb 2>&1 | grep -oE 'joined MBS group G-RNTI [0-9a-f]+ \([0-9]+ members?\)' | tail -1). Watch it: $0 watch $n"
  fi
}

cmd_leave() { # n
  running_ue "${1:-}"
  [[ "$(mode)" == multicast* ]] || die "only a multicast member can leave"
  ue_telnet "$1" "ciUE mbs_leave $(tmgi)"
  log "ue$1 left the multicast session"
}

cmd_watch() { # n
  running_ue "${1:-}"
  local iface=oaitun_ue1
  [ "$(mode)" = broadcast ] && iface=oaimbs_ue1
  exec docker run --rm -it --network "container:mbs-ue$1" -v "$DEMO:/demo:ro" "$PY_IMG" \
    python3 -u /demo/viewer.py --iface $iface --port $PORT --name "ue$1 ($(mode))"
}

cmd_impair() { # n loss_dB
  running_ue "${1:-}"
  [[ "${2:-}" =~ ^[0-9]+(\.[0-9]+)?$ ]] || die "usage: $0 impair <ue> <path loss in dB, 0 for a clean channel>"
  ue_telnet "$1" "channelmod modify 0 ploss $2" >/dev/null
  log "ue$1: downlink path loss $2 dB"
}

cmd_stats() {
  docker exec mbs-gnb sh -c 'cat /opt/oai-gnb/nrMAC_stats.log' 2>/dev/null |
    grep -E '^UE RNTI|dlsch_rounds|CSI|MBS broadcast' | sed -E 's/, (pucch0_DTX|RSSI).*(BLER)/, \2/'
  docker logs mbs-gnb 2>&1 | grep -E 'added MBS|joined MBS group|left MBS group' | tail -6
}

cmd_down() {
  docker rm -f mbs-demo-sender >/dev/null 2>&1 || true
  compose down -v
  rm -f "$STATE"
}

usage() {
  cat <<EOF
usage: $0 <command>
  up broadcast [--receive-only]  core + gNB, broadcast session, the movie on the air
  up multicast                   core + gNB, multicast session with HARQ ACK/NACK feedback
  up multicast-noharq            the same, members send no HARQ feedback
  ue <n>                         ue<n> (1-3) tunes in: broadcast, it starts and reads the MCCH;
                                 multicast, it starts, registers and joins
  watch <n>                      play what ue<n> receives (in a terminal of its own)
  impair <n> <dB>                path loss on the downlink of ue<n> (0 restores it)
  leave <n>                      ue<n> leaves the multicast session
  stats                          what the gNB says about the UEs and the MBS group
  down                           stop everything
EOF
}

case "${1:-}" in
  up) shift; cmd_up "$@" ;;
  ue) cmd_ue "${2:-}" ;;
  watch) cmd_watch "${2:-}" ;;
  impair) cmd_impair "${2:-}" "${3:-}" ;;
  leave) cmd_leave "${2:-}" ;;
  stats) cmd_stats ;;
  down) cmd_down ;;
  *) usage; exit 1 ;;
esac
