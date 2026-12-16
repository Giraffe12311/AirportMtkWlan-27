#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
umask 077
source ./env.sh
app=${MTK_SCOPED_APP:-"$PWD/out/SimpleMTK.app"}
base="$app/Contents/Resources"
network=${1:?需要指定开放网络名}
mode=${2:-standard}
case "$mode" in
  standard|windows|queues|rates|sustained|paired|large) ;;
  *) echo "未知测试模式: $mode"; exit 2 ;;
esac
codesign --verify --deep --strict "$app"
app_version=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' "$app/Contents/Info.plist")
app_build=$(/usr/libexec/PlistBuddy -c 'Print :CFBundleVersion' "$app/Contents/Info.plist")
app_cdhash=$(codesign -dvvv "$app" 2>&1 | awk -F= '/^CDHash=/{print $2;exit}')
app_info=$(printf 'PAIR_APP path=%s version=%s build=%s cdhash=%s codesign=ok' \
  "$app" "$app_version" "$app_build" "$app_cdhash")
printf '%s\n' "$app_info"
diagnostic=$mode
options=()
if [ "$mode" = paired ] || [ "$mode" = large ]; then
  if [ "$mode" = paired ]; then
    pin=${3:?需要指定 BSSID 或 auto}
  else
    pin=${3:-auto}
  fi
  if [ "$pin" != auto ]; then
    [[ "$pin" =~ ^([[:xdigit:]]{2}:){5}[[:xdigit:]]{2}$ ]] || exit 2
    options+=("$pin")
  fi
  diagnostic=standard
fi
downloads=3
if [ "$mode" = sustained ]; then
  diagnostic=standard
  downloads=12
fi
if [ "$mode" = windows ] || [ "$mode" = queues ] || [ "$mode" = rates ]; then
  "$CC" -arch x86_64 -isysroot "$SDKROOT" -Wall -Wextra -Werror tests/window-download.c -lcurl -o out/window-download
  sign_bin out/window-download
fi
if pgrep -x rtwbdlload-r2 >/dev/null; then exit 5; fi
directory=$(mktemp -d "$PWD/out/scoped-load.XXXXXXXX")
echo "$directory"
printf '%s\n' "$app_info" > "$directory/app.log"
large_url=${MTK_LARGE_URL:-"https://speed.cloudflare.com/__down?bytes=33554432"}
large_bytes=${MTK_LARGE_BYTES:-33554432}
large_timeout=${MTK_LARGE_TIMEOUT:-90}
large_probes=12
large_interval=${MTK_LARGE_PROBE_INTERVAL:-2}
large_runs=${MTK_LARGE_RUNS:-3}
large_expect_rates=${MTK_LARGE_EXPECT_RATES:-36,48,54}
large_probe_deadline=$((16+large_probes*large_interval))
case "$large_bytes" in ''|*[!0-9]*) exit 2 ;; esac
case "$large_timeout" in ''|*[!0-9]*) exit 2 ;; esac
printf 'RUN_TEST network=%s mode=%s pin=%s large_url=%s large_bytes=%s large_timeout=%s large_runs=%s large_interval=%s expect_rates=%s\n' \
  "$network" "$mode" "${pin:-none}" "$large_url" "$large_bytes" "$large_timeout" \
  "$large_runs" "$large_interval" "$large_expect_rates" > "$directory/run.log"
if [ "$mode" = paired ] || [ "$mode" = large ]; then
  preflight_output=$(bash tests/large-load.sh preflight "$large_url" "$large_bytes" "$large_timeout" 2>&1) || {
    printf '%s\n' "$preflight_output" | tee "$directory/preflight.log" >&2
    exit 1
  }
  printf '%s\n' "$preflight_output" | tee "$directory/preflight.log"
fi
auth_output="$directory/authorize.log"
auth_timeout=${MTK_AUTH_TIMEOUT:-45}
osascript "$base/authorize.applescript" "$base" scoped "$network" "$(id -u)" "$diagnostic" ${options[@]+"${options[@]}"} >"$auth_output" 2>&1 &
auth_pid=$!
for ((auth_tick=0;auth_tick<auth_timeout*10;auth_tick++)); do
  kill -0 "$auth_pid" 2>/dev/null || break
  sleep 0.1
done
if kill -0 "$auth_pid" 2>/dev/null; then
  kill "$auth_pid" 2>/dev/null || true
  wait "$auth_pid" 2>/dev/null || true
  echo "AUTH_BLOCKED timeout=${auth_timeout}s"
  cat "$auth_output"
  exit 7
fi
if ! wait "$auth_pid"; then
  echo 'AUTH_BLOCKED cancelled-or-refused'
  cat "$auth_output"
  exit 7
fi
result=$(cat "$auth_output")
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
record_phase(){
  local phase=$1 before=$2 ping_rc=$3 expected_rates=$4 metrics_rc=0 ping_rc_check=0
  printf 'PING_COMMAND phase=%s interface=%s source_ip=%s gateway=%s expected=%d rc=%d\n' \
    "$phase" "$iface" "$address" "$gateway" "$large_probes" "$ping_rc" | tee -a "$directory/paired-summary.log"
  [ "$ping_rc" -eq 0 ] || ping_rc_check=1
  ping_summary=$(awk -v expected="$large_probes" -f tests/ping-summary.awk "$directory/$phase.log") || ping_rc_check=1
  printf '%s\n' "$ping_summary" | tee -a "$directory/paired-summary.log"
  awk -v start="$before" '
    NR > start && ($1 ~ /^MTK_(ADAPT|PROBE|RTT|RATE|TXS)/ || $1 == "转发统计")
  ' "$log" > "$directory/$phase.trace"
  metrics=$(awk -v phase="$phase" -v expected="$large_probes" -v expect_rates="$expected_rates" \
    -f tests/traffic-metrics.awk "$directory/$phase.trace") || metrics_rc=$?
  printf '%s\n' "$metrics" | tee -a "$directory/paired-summary.log"
  if [ "$ping_rc_check" -ne 0 ]; then
    echo "$phase 阶段网关探测失败" >&2
    return 1
  fi
  if [ "$metrics_rc" -ne 0 ]; then
    echo "$phase 阶段 TXS、速率或网关指标不完整" >&2
    return 1
  fi
  return 0
}

if [ "$mode" = paired ] || [ "$mode" = large ]; then
  actual=$(awk -F '[= ]' '/^目标=/{ap=$2} END{print ap}' "$log")
  [[ "$actual" =~ ^([[:xdigit:]]{2}:){5}[[:xdigit:]]{2}$ ]] || exit 1
  if [ "$pin" != auto ]; then [[ "$(echo "$pin" | tr A-F a-f)" = "$actual" ]] || exit 1; fi
  echo "$actual" > "$directory/bssid"
  failed=0
  if [ "$mode" = paired ]; then
    phases='idle load'
  else
    case "$large_runs" in ''|*[!0-9]*) exit 2 ;; esac
    [ "$large_runs" -ge 1 ] && [ "$large_runs" -le 20 ] || { echo 'MTK_LARGE_RUNS 必须在 1..20'; exit 2; }
    phases='large'
  fi
  for phase in $phases; do
    if [ "$phase" = large ]; then
      run=1
      while [ "$run" -le "$large_runs" ]; do
        before=$(wc -l < "$log")
        LC_ALL=C ping -b "$iface" -S "$address" -c "$large_probes" -i "$large_interval" -t "$large_probe_deadline" "$gateway" > "$directory/large-$run.log" &
        probe=$!
        download_rc=0
        bash tests/large-load.sh run "$iface" "$address" "$large_url" "$large_bytes" "$large_timeout" "$directory" "large-$run" > "$directory/large-$run.console" 2>&1 || download_rc=$?
        cat "$directory/large-$run.console"
        if wait "$probe"; then ping_rc=0; else ping_rc=$?; fi
        if [ "$download_rc" -ne 0 ]; then failed=1; fi
        if ! record_phase "large-$run" "$before" "$ping_rc" ""; then failed=1; fi
        sleep 1
        run=$((run+1))
      done
    else
      before=$(wc -l < "$log")
      LC_ALL=C ping -b "$iface" -S "$address" -c "$large_probes" -i "$large_interval" -t "$large_probe_deadline" "$gateway" > "$directory/$phase.log" &
      probe=$!
      load_rc=0
      if [ "$phase" = load ]; then
        bash tests/large-load.sh run "$iface" "$address" "$large_url" "$large_bytes" "$large_timeout" "$directory" load > "$directory/load.console" 2>&1 || load_rc=$?
        cat "$directory/load.console"
      fi
      if wait "$probe"; then ping_rc=0; else ping_rc=$?; fi
      if [ "$load_rc" -ne 0 ]; then failed=1; fi
      if ! record_phase "$phase" "$before" "$ping_rc" ""; then failed=1; fi
      sleep 1
    fi
  done
  if [ "$mode" = large ]; then
    cat "$directory"/large-*.trace > "$directory/actual-txs.trace"
    rate_coverage=$(awk -v expect_rates="$large_expect_rates" -f tests/txs-rates.awk "$directory/actual-txs.trace") || failed=1
    printf '%s\n' "$rate_coverage" | tee -a "$directory/paired-summary.log"
  fi
  summary_rc=0
  if [ "$mode" = paired ]; then
    summary_output=$(awk -v phase=load -f tests/large-summary.awk "$directory/load.result") || summary_rc=$?
  else
    summary_output=$(awk -v phase=large -f tests/large-summary.awk "$directory"/large-*.result) || summary_rc=$?
  fi
  printf '%s\n' "$summary_output" | tee -a "$directory/paired-summary.log"
  [ "$summary_rc" -eq 0 ] || failed=1
  actual=$(cat "$directory/bssid")
  printf 'PAIR_DONE mode=%s bssid=%s phases=%s artifacts=%s result=%s\n' \
    "$mode" "$actual" "$phases" "$directory" "$([ "$failed" -eq 0 ] && echo ok || echo fail)" | tee -a "$directory/paired-summary.log"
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
