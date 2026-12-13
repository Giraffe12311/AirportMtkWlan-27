#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
umask 077
base="$PWD/out/MTK Wi-Fi.app/Contents/Resources"
network=${1:?需要指定开放网络名}
mode=${2:-standard}
case "$mode" in
  standard|windows|queues|rates|sustained|paired) ;;
  *) echo "未知测试模式: $mode"; exit 2 ;;
esac
diagnostic=$mode
options=()
if [ "$mode" = paired ]; then
  pin=${3:?需要指定 BSSID 或 auto}
  if [ "$pin" != auto ]; then
    [[ "$pin" =~ ^([[:xdigit:]]{2}:){5}[[:xdigit:]]{2}$ ]] || exit 2
    options+=("$pin")
  fi
  base="$PWD/out/MTK Wi-Fi Diagnostics.app/Contents/Resources"
  codesign --verify --deep --strict "$PWD/out/MTK Wi-Fi Diagnostics.app"
  diagnostic=standard
fi
downloads=3
if [ "$mode" = sustained ]; then
  diagnostic=standard
  downloads=12
fi
if [ "$mode" = windows ] || [ "$mode" = queues ] || [ "$mode" = rates ]; then
  source ./env.sh
  "$CC" -arch x86_64 -isysroot "$SDKROOT" -Wall -Wextra -Werror tests/window-download.c -lcurl -o out/window-download
  sign_bin out/window-download
fi
if pgrep -x rtwbdlload-r2 >/dev/null; then exit 5; fi
directory=$(mktemp -d "$PWD/out/bridge/load.XXXXXXXX")
echo "$directory"
result=$(osascript "$base/authorize.applescript" "$base" scoped "$network" "$(id -u)" "$diagnostic" ${options[@]+"${options[@]}"})
log=${result##* }
[[ "$log" =~ ^/var/tmp/mtk-menu\.[a-zA-Z0-9]{8}$ ]] || exit 1
rate6="$log.stop.rate.6"
rate18="$log.stop.rate.18"
echo "$log"
stop_session(){
  if ! grep -q '^MTK_EXIT ' "$log"; then
    mkdir "$log.stop" || true
    for tick in {1..30}; do
      grep -q '^MTK_EXIT ' "$log" && break
      sleep 1
    done
  fi
  cp "$log" "$directory/session.log"
  grep -E '^(目标=|MTK_(QUEUE|RATE|EXIT|ATTEMPT|RETRY)|接口|转发统计|退出：)' "$log" || true
  if [ -d "$rate6" ]; then rmdir "$rate6" || true; fi
  if [ -d "$rate18" ]; then rmdir "$rate18" || true; fi
  if [ "$mode" = queues ] && [ -d "$log.be" ]; then rmdir "$log.be" || true; fi
  if ! grep -q '^MTK_EXIT ' "$log"; then
    echo "等待停止超时，保留 $log.stop"
    exit 6
  fi
  if [ -d "$log.stop" ]; then rmdir "$log.stop" || true; fi
  route -n get default | grep interface
}
trap 'stop_session' EXIT
trap 'exit 130' INT TERM
for tick in {1..210}; do
  grep -q '^MTK_EXIT ' "$log" && exit 1
  grep -q '^接口 utun' "$log" && break
  sleep 1
done
read -r iface address gateway < <(awk '/^接口 utun/{print $2,$4,$6;exit}' "$log")
[[ "$iface" =~ ^utun[0-9]+$ ]] || exit 1
grep -E '^(目标=|接口 utun)' "$log"
if [ "$mode" = paired ]; then
  actual=$(awk -F '[= ]' '/^目标=/{ap=$2} END{print ap}' "$log")
  [[ "$actual" =~ ^([[:xdigit:]]{2}:){5}[[:xdigit:]]{2}$ ]] || exit 1
  if [ "$pin" != auto ]; then [[ "$(echo "$pin" | tr A-F a-f)" = "$actual" ]] || exit 1; fi
  echo "$actual" > "$directory/bssid"
  failed=0
  for phase in idle load; do
    before=$(wc -l < "$log")
    LC_ALL=C ping -b "$iface" -S "$address" -c 30 -t 33 "$gateway" > "$directory/$phase.log" &
    probe=$!
    if [ "$phase" = load ]; then
      success=0
      for attempt in {1..48}; do
        kill -0 "$probe" 2>/dev/null || break
        grep -q '^MTK_EXIT ' "$log" && exit 1
        output="$directory/download-$attempt.log"
        if curl -4 --interface "$iface" --noproxy '*' -fsS --max-time 8 -o /dev/null \
           -w '%{http_code} %{local_ip} %{size_download} %{time_total}\n' https://www.apple.com/ > "$output" &&
           awk -v ip="$address" '$1==200 && $2==ip && $3>0 {ok=1} END{exit !ok}' "$output"; then
          success=$((success+1))
        else
          failed=1
        fi
      done
      echo "下载完成 $success"
      [ "$success" -gt 0 ] || failed=1
    fi
    wait "$probe" || failed=1
    sleep 1
    awk -v start="$before" 'NR>start && /^MTK_(PROBE|RTT) /' "$log" > "$directory/$phase.trace"
    bash tests/online-load.sh --replay-ping "$directory/$phase.log" || failed=1
    awk -f tests/probe-report.awk "$directory/$phase.trace" "$directory/$phase.log" > "$directory/$phase.report" || failed=1
    cat "$directory/$phase.report"
  done
  exit "$failed"
fi
ping -b "$iface" -S "$address" -c 6 -t 10 "$gateway" > "$directory/idle.log" || true
tail -2 "$directory/idle.log"
if [ "$mode" = windows ] || [ "$mode" = queues ] || [ "$mode" = rates ]; then
  switch_rate(){
    local target=$1 code before tick matched
    before=$(wc -l < "$log")
    if [ -d "$rate6" ]; then rmdir "$rate6"; fi
    if [ -d "$rate18" ]; then rmdir "$rate18"; fi
    case "$target" in
      6)  mkdir "$rate6"; code=0x004b ;;
      12) code=0x004a ;;
      18) mkdir "$rate18"; code=0x004e ;;
      *)  return 2 ;;
    esac
    for tick in {1..75}; do
      matched=$(awk -v start="$before" -v target="$target" '
        NR > start && /^MTK_RATE / {
          target_value=""; configured_value=""; code_value=""
          for (i=2; i<=NF; i++) {
            split($i, pair, "=")
            if (pair[1]=="target") target_value=pair[2]
            if (pair[1]=="configured") configured_value=pair[2]
            if (pair[1]=="code") code_value=pair[2]
          }
          if (target_value==target && configured_value==target) { print code_value; exit }
        }' "$log")
      if [ -n "$matched" ]; then
        rate_target=$target
        rate_configured=$target
        rate_code=$matched
        [ "$rate_code" = "$code" ] || { echo "速率配置回执不匹配: target=$target code=$rate_code"; return 1; }
        return 0
      fi
      sleep 0.2
    done
    echo "等待速率切换超时: target=$target"
    return 1
  }
  success=0
  attempt=0
  queue=3
  for attempt in 1 2 3 4; do
    if grep -q '^MTK_EXIT ' "$log"; then break; fi
    buffer=0
    if [ "$mode" = windows ] && [ "$((attempt%2))" = 0 ]; then buffer=16384; fi
    if [ "$mode" = queues ]; then
      if [ "$((attempt%2))" = 0 ]; then
        mkdir "$log.be"
        queue=1
      elif [ "$attempt" = 3 ]; then
        rmdir "$log.be"
        queue=3
      fi
      if [ "$attempt" -gt 1 ]; then
        sleep 2
        [ "$(awk '/^MTK_QUEUE /{last=$2} END{print last}' "$log")" = "$queue" ] || exit 1
      fi
    fi
    rate_target= rate_configured= rate_code=
    if [ "$mode" = rates ]; then
      case "$attempt" in
        1) switch_rate 6 ;; 2) switch_rate 12 ;; 3) switch_rate 18 ;; *) switch_rate 12 ;;
      esac
      echo "速率已切换 target=$rate_target configured=$rate_configured code=$rate_code"
    fi
    prefix="$directory/trial-$attempt-$buffer"
    if [ "$mode" = rates ]; then
      echo "trial $attempt buffer=$buffer target=$rate_target configured=$rate_configured config_code=$rate_code" >> "$directory/timing.log"
    else
      echo "trial $attempt buffer=$buffer queue=$queue" >> "$directory/timing.log"
    fi
    before=$(wc -l < "$log")
    ping -b "$iface" -S "$address" -c 12 -t 16 "$gateway" > "$prefix-ping.log" &
    probe=$!
    if out/window-download "$iface" "$address" "$buffer" > "$prefix-download.log"; then
      success=$((success+1))
    fi
    cat "$prefix-download.log"
    wait "$probe" || true
    tail -2 "$prefix-ping.log"
    awk -v start="$before" 'NR>start && /^MTK_RTT /' "$log" >> "$directory/timing.log"
    if [ "$mode" = rates ]; then
      txs_check=$(awk -v start="$before" -v expected="$rate_code" '
        function integer(value){ return value ~ /^-?[0-9]+$/ ? value+0 : -1 }
        NR > start && /^MTK_RTT / {
          txs=-1; reply=-1; rate=""
          for (i=1; i<=NF; i++) {
            split($i, pair, "=")
            if (pair[1]=="txs_us") txs=integer(pair[2])
            if (pair[1]=="reply_us") reply=integer(pair[2])
            if (pair[1]=="rate") rate=pair[2]
          }
          if (txs>=0 && reply>=0) {
            valid++
            if (rate!=expected) invalid++
            if (rate!=last) { rates=(rates?rates ",":"") rate; last=rate }
          }
        }
        END {
          status=valid? (invalid?"mismatch":"ok") : "none"
          print status, valid+0, invalid+0, (rates?rates:"none")
        }' "$log")
      read -r txs_status txs_valid txs_invalid txs_rates <<< "$txs_check"
      echo "trial $attempt target=$rate_target configured=$rate_configured txs_valid=$txs_valid txs_invalid=$txs_invalid txs_rates=$txs_rates" >> "$directory/timing.log"
      [ "$txs_status" = ok ] || { echo "TXS 有效回执不满足目标速率: target=$rate_target valid=$txs_valid invalid=$txs_invalid rates=$txs_rates"; exit 1; }
    fi
    sleep 2
  done
  echo "完整下载 $success/4"
  test "$success" -eq 4
  exit
fi
ping -b "$iface" -S "$address" -c 20 -t 25 "$gateway" > "$directory/load.log" &
probe=$!
success=0
for ((attempt=1;attempt<=downloads;attempt++)); do
  if grep -q '^MTK_EXIT ' "$log"; then break; fi
  if curl -4 --noproxy '*' --interface "$iface" --max-time 12 -fsS -o /dev/null \
      -w '%{http_code} %{local_ip} %{size_download} %{time_total}\n' \
      https://www.apple.com/ > "$directory/download-$attempt.log"; then
    if grep -q "^200 $address " "$directory/download-$attempt.log"; then
      success=$((success+1))
    fi
  fi
  cat "$directory/download-$attempt.log"
  if [ "$mode" = sustained ]; then sleep 2; fi
done
wait "$probe" || true
tail -2 "$directory/load.log"
echo "完整下载 $success/$downloads"
test "$success" -eq "$downloads"
