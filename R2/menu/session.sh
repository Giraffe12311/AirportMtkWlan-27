#!/bin/bash
set -u
cleanup_psk(){
  if [[ "${MTK_PSK_FILE:-}" =~ ^/var/tmp/mtk-psk\.[a-zA-Z0-9]{8}$ ]]; then
    rm -f "$MTK_PSK_FILE"
  fi
}
trap cleanup_psk EXIT

run_session() {
  local mode=$1 network=$2 attempt=1 status tick
  local previous="" report line selected safe_tx=0
  local recovering=0 tx_recoveries=0 delay
  while [ "$attempt" -le 3 ]; do
    [ ! -e "$MTK_CANCEL_PATH" ] || return 34
    printf 'MTK_ATTEMPT %d\n' "$attempt"
    report=$(MTK_SESSION_REPORT=1 MTK_PREVIOUS_AP="$previous" /bin/bash run.sh "$mode" "$network" 4>&1 1>&3)
    status=$?
    selected=""
    safe_tx=0
    while IFS= read -r line; do
      if [[ "$line" =~ ^([[:xdigit:]]{2}:){5}[[:xdigit:]]{2}$ ]]; then
        selected=$line
      elif [[ "$line" == 'MTK_SESSION_TX_STALL safe=1 dma_release=ok mcu_cleanup=skipped ownership=unproven' ]]; then
        safe_tx=1
      fi
    done <<< "$report"
    unset MTK_PREFERRED_AP MTK_CHANNEL
    if [[ "$selected" =~ ^([[:xdigit:]]{2}:){5}[[:xdigit:]]{2}$ ]]; then
      previous=$selected
    fi
    case "$mode:$status" in
      online:24|scoped:24)
        [ "$safe_tx" = 1 ] && [ "${MTK_RECONNECT:-0}" = 1 ] && [ "$tx_recoveries" = 0 ] || return "$status"
        tx_recoveries=1
        recovering=1
        printf 'MTK_TX_RECOVERY safe=1 attempt=%d dma_release=ok\n' "$((attempt+1))" ;;
      online:40)
        [ "${MTK_RECONNECT:-0}" = 1 ] || return 40
        if [ "$recovering" = 0 ]; then
          recovering=1
          attempt=0
        fi ;;
      scoped:11|scoped:13|scoped:18|scoped:19|scoped:35|scoped:36|scoped:37|\
      online:11|online:13|online:18|online:19|online:35|online:36|online:37) ;;
      *) return "$status" ;;
    esac
    [ "$attempt" -lt 3 ] || return "$status"
    if [ "$tx_recoveries" = 1 ] && [ "$safe_tx" = 1 ]; then
      delay=2
      printf 'MTK_RECONNECT %d %d %d\n' "$((attempt+1))" "$delay" "$status"
    elif [ "$recovering" = 1 ]; then
      delay=$((2 << attempt))
      printf 'MTK_RECONNECT %d %d %d\n' "$((attempt+1))" "$delay" "$status"
    else
      delay=$((attempt*2))
      printf 'MTK_RETRY %d %d\n' "$status" "$delay"
    fi
    for ((tick=0; tick<delay*5; tick++)); do
      [ ! -e "$MTK_CANCEL_PATH" ] || return 34
      sleep 0.2
    done
    attempt=$((attempt+1))
  done
}

scan_and_choose(){
  local mode=$1 saved=$2 owner=$3 output line hex entry encoded network tick
  local choices=()
  [[ "$owner" =~ ^[0-9]+$ ]] || return 2
  output=$(/bin/bash run.sh list '*')
  local status=$?
  printf '%s\n' "$output"
  [ "$status" -eq 0 ] || return "$status"
  while IFS= read -r line; do
    if [[ "$line" =~ ^MTK_NETWORK[[:space:]]([1-9]|1[0-3]|36|40|44|48|52|56|60|64|149|153|157|161|165)[[:space:]]0[[:space:]](([0-9a-f]{2}){1,32})([[:space:]]-[0-9]+)?$ ]]; then
      hex=${BASH_REMATCH[2]}
      choices+=("$hex.${BASH_REMATCH[1]}")
    fi
  done <<< "$output"
  [ "${#choices[@]}" -gt 0 ] || return 0
  local box="$MTK_CANCEL_PATH.pick"
  mkdir -m 700 "$box" || return 38
  chown "$owner" "$box" || { rmdir "$box"; return 38; }
  printf 'MTK_CHOOSE 90\n'
  local deadline=$((SECONDS+90)) remaining last=90
  for ((tick=0;tick<360 && SECONDS<deadline;tick++)); do
    remaining=$((deadline-SECONDS))
    if [ "$remaining" -lt "$last" ]; then
      printf 'MTK_REMAIN %d\n' "$remaining"
      last=$remaining
    fi
    if [ -e "$MTK_CANCEL_PATH" ]; then rmdir "$box" 2>/dev/null; return 34; fi
    for entry in "${choices[@]}"; do
      [ -d "$box/$entry" ] || continue
      rmdir "$box/$entry" 2>/dev/null || continue
      rmdir "$box" 2>/dev/null || true
      export MTK_CHANNEL="${entry##*.}"
      if [ "$MTK_CHANNEL" -gt 13 ]; then export MTK_BAND=5; else export MTK_BAND=2; fi
      entry=${entry%.*}
      encoded=$entry
      network=""
      while [ -n "$encoded" ]; do
        hex=${encoded:0:2}
        [[ "$hex" != 00 && "$hex" != 0a && "$hex" != 0d ]] || return 2
        printf -v line '%b' "\\x$hex"
        network="$network$line"
        encoded=${encoded:2}
      done
      if [ "$mode" = online ] && [ "${saved%%/*}" = "$entry" ] && [[ "${saved#*/}" =~ ^([[:xdigit:]]{2}:){5}[[:xdigit:]]{2}$ ]]; then
        export MTK_PREFERRED_AP="${saved#*/}"
      fi
      printf 'MTK_CHOSEN %s\n' "$entry"
      run_session "$mode" "$network"
      return $?
    done
    sleep 0.25
  done
  rmdir "$box" 2>/dev/null || true
  return 39
}

case "$1" in
  browse) scan_and_choose online "$2" "$3" 3>&1 ;;
  browse-scoped) scan_and_choose scoped "$2" "$3" 3>&1 ;;
  *) run_session "$@" 3>&1 ;;
esac
printf '\nMTK_EXIT %d\n' "$?"
