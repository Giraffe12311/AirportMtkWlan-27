#!/bin/bash
set -eu
# macOS ping may return success with partial replies. Check the final
# counts, not timeout lines (a delayed reply can still arrive).
check_ping(){
  LC_ALL=C awk '
    /^[0-9]+ packets transmitted, [0-9]+ packets received,/ {
      summaries++; sent=$1; received=$4
    }
    /^round-trip min\/avg\/max\/stddev = [0-9.]+\/[0-9.]+\/[0-9.]+\/[0-9.]+ ms$/ {
      split($4,t,"/")
      for(i=1;i<=4;i++) if(t[i]!~/^[0-9]+([.][0-9]+)?$/) invalid=1
      rtt++; times=$4
    }
    END {
      if(summaries!=1 || sent!=30 || received>sent || (received && (rtt!=1 || invalid))){
        print "MTK_PING invalid_or_incomplete=1"; exit 9
      }
      printf "MTK_PING sent=%d received=%d missing=%d min_avg_max_stddev_ms=%s\n",sent,received,sent-received,received?times:"NA"
      if(received!=sent) exit 8
    }
  ' < "$1"
}
# Offline regression/review, before authorization or network setup.
if [ "${1:-}" = --replay-ping ]; then
  check_ping "${2:?需要 ping.log}"
  exit 0
fi
cd "$(dirname "$0")/.."
umask 077
network=${1:?指定开放网络}
base="$PWD/out/MTK Wi-Fi.app/Contents/Resources"
codesign --verify --deep --strict "$PWD/out/MTK Wi-Fi.app"
if pgrep -x rtwbdlload-r2 >/dev/null; then exit 5; fi
snapshot(){
  route -n get default | awk '/interface:/{print $2} /gateway:/{gateway=$2} END{print gateway}'
  scutil --dns | awk '/nameserver\[0\]/{print $3;exit}'
}
directory=$(mktemp -d "$PWD/out/bridge/online.XXXXXXXX")
echo "$directory"
snapshot > "$directory/before"
test "$(wc -w < "$directory/before")" -eq 3
options=(standard)
if [ -n "${2:-}" ]; then
  if [[ "$2" =~ ^([[:xdigit:]]{2}:){5}[[:xdigit:]]{2}$ ]]; then
    options+=("$2")
  elif [[ "$2" =~ ^channel:([1-9]|1[0-3]|36|40|44|48|149|153|157|161|165)$ ]]; then
    options+=("$2")
  else
    exit 2
  fi
fi
result=$(osascript "$base/authorize.applescript" "$base" online "$network" "$(id -u)" "${options[@]}")
log=${result##* }
[[ "$log" =~ ^/var/tmp/mtk-menu\.[a-zA-Z0-9]{8}$ ]] || exit 1
cleanup(){
  trap '' INT TERM HUP
  if ! grep -q '^MTK_EXIT ' "$log"; then mkdir "$log.stop" 2>/dev/null || true; fi
  for tick in {1..30}; do
    grep -q '^MTK_EXIT ' "$log" && break
    sleep 1
  done
  cp "$log" "$directory/session.log"
  grep -E '^(MTK_(EXIT|ADAPT|RATE_CHANGE|RETRY)|DMA_CLEANUP|接口已关闭)' "$log" | tail -10 || true
  grep -q '^MTK_EXIT ' "$log" || exit 6
  if [ -d "$log.stop" ]; then rmdir "$log.stop" || true; fi
  for tick in {1..15}; do
    snapshot > "$directory/after"
    if cmp -s "$directory/before" "$directory/after" &&
       { [ -z "${iface:-}" ] || ! ifconfig "$iface" >/dev/null 2>&1; }; then
      echo "默认接口、网关、首选 DNS 已恢复，测试接口未驻留"
      return
    fi
    sleep 1
  done
  diff "$directory/before" "$directory/after" || true
  exit 7
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
echo "$log"
(
  trap - EXIT
  trap '' HUP
  for tick in {1..180}; do
    grep -q '^MTK_EXIT ' "$log" && exit
    grep -q '^接口 utun' "$log" && break
    sleep 1
  done
  for tick in {1..60}; do
    grep -q '^MTK_EXIT ' "$log" && exit
    sleep 1
  done
  mkdir "$log.stop" 2>/dev/null || true
) </dev/null >"$directory/watchdog.log" 2>&1 &
for tick in {1..180}; do
  grep -q '^MTK_EXIT ' "$log" && exit 1
  grep -q '^接口 utun' "$log" && break
  sleep 1
done
read -r iface address gateway dns < <(awk '/^接口 utun/{print $2,$4,$6,$8;exit}' "$log")
[[ "$iface" =~ ^utun[0-9]+$ ]] || exit 1
if [ -n "${2:-}" ]; then
  if [[ "$2" == channel:* ]]; then
    grep -iq "^目标=.* 信道=${2#channel:}$" "$log" || exit 1
  else
    grep -iq "^目标=$2 " "$log" || exit 1
  fi
fi
printf '%s\n' "$iface" "$gateway" "$dns" > "$directory/expected"
for tick in {1..8}; do
  snapshot > "$directory/during"
  cmp -s "$directory/expected" "$directory/during" && break
  sleep 1
done
cat "$directory/during"
cmp "$directory/expected" "$directory/during"
{
  printf 'captive: '
  curl -4 --noproxy '*' --max-time 5 -sS -o "$directory/captive.body" \
    -w 'HTTP=%{http_code} src=%{local_ip} bytes=%{size_download}\n' \
    http://captive.apple.com/hotspot-detect.html || echo 'FAIL'
  if [ -n "${MTK_PORTAL_URL:-}" ]; then
    printf 'campus: '
    curl -4 --noproxy '*' --max-time 5 -sS -o /dev/null \
      -w 'HTTP=%{http_code} src=%{local_ip} redirect=%{redirect_url}\n' \
      "$MTK_PORTAL_URL" || echo 'FAIL'
  fi
} > "$directory/portal.log"
cat "$directory/portal.log"
LC_ALL=C ping -b "$iface" -S "$address" -c 30 -t 33 "$gateway" > "$directory/ping.log" &
probe=$!
success=0
failures=0
for attempt in {1..12}; do
  grep -q '^MTK_EXIT ' "$log" && break
  snapshot > "$directory/during"
  cmp "$directory/expected" "$directory/during"
  domain=www.apple.com
  if ((attempt % 3 == 0)); then domain=www.apple.com.cn; fi
  output="$directory/download-$attempt.log"
  if curl -4 --noproxy '*' --max-time 8 -fsS -o /dev/null \
      -w '%{http_code} %{local_ip} %{size_download} dns=%{time_namelookup} tcp=%{time_connect} total=%{time_total}\n' \
      "https://$domain/" > "$output" &&
      awk -v ip="$address" '$1==200 && $2==ip && $3>0 {ok=1} END{exit !ok}' "$output"; then
    success=$((success+1))
    failures=0
  else
    failures=$((failures+1))
  fi
  echo "$domain $(cat "$output")"
  if ((failures>=2)); then exit 1; fi
  sleep 2
done
ping_rc=0
wait "$probe" || ping_rc=$?
tail -2 "$directory/ping.log"
echo "系统默认网络完整下载 $success/12"
check_ping "$directory/ping.log"
test "$ping_rc" -eq 0
test "$success" -eq 12
