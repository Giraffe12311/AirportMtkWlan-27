#!/bin/bash
set -u
export PATH="/usr/bin:/bin:/usr/sbin:/sbin"
umask 077

BASE="/usr/local/libexec/simplemtk-r2"
cd "$BASE" || exit 1

if [ "$#" -lt 3 ] || [ "$#" -gt 6 ]; then
  echo "invalid argument count" >&2
  exit 2
fi

raw_op="$1"
network_name="$2"
owner_id="$3"
diag_mode="${4:-standard}"
ap_choice="${5:-}"
psk_arg="${6:-}"

reconnect=0
operation="$raw_op"
if [ "$operation" = "online-reconnect" ]; then
  reconnect=1
  operation="online"
elif [ "$operation" = "browse-reconnect" ]; then
  reconnect=1
  operation="browse"
fi

case "$operation" in
  browse|browse-scoped|list|scoped|online) ;;
  *) echo "unknown operation" >&2; exit 2 ;;
esac

if ! [[ "$owner_id" =~ ^[0-9]+$ ]] || [ "$owner_id" -eq 0 ]; then
  echo "invalid owner uid" >&2
  exit 2
fi
if [ -n "${SUDO_UID:-}" ] && [ "$owner_id" != "$SUDO_UID" ]; then
  echo "owner uid mismatch" >&2
  exit 2
fi

case "$diag_mode" in
  standard|queues|rates|windows) ;;
  *) echo "unknown diagnostic mode" >&2; exit 2 ;;
esac
if [ "$operation" != "scoped" ] && [ "$diag_mode" != "standard" ]; then
  echo "diagnostic mode only allowed for scoped" >&2
  exit 2
fi

unset MTK_QUEUE_TEST MTK_SCOPED_RATE_TEST MTK_CHANNEL MTK_BAND MTK_TEST_BSSID MTK_PREFERRED_AP MTK_RECONNECT MTK_PSK_FILE

if [ "$reconnect" -eq 1 ]; then
  export MTK_RECONNECT=1
fi

if [ -n "$ap_choice" ]; then
  if [ "$operation" != "online" ] && [ "$operation" != "scoped" ]; then
    echo "ap/channel choice not allowed for scan" >&2
    exit 2
  fi
  case "$ap_choice" in
    channel:*)
      ch="${ap_choice#channel:}"
      case "$ch" in
        1|2|3|4|5|6|7|8|9|10|11|12|13) export MTK_BAND=2 ;;
        36|40|44|48|52|56|60|64|149|153|157|161|165) export MTK_BAND=5 ;;
        *) echo "unsupported channel" >&2; exit 2 ;;
      esac
      export MTK_CHANNEL="$ch"
      ;;
    prefer:*)
      if [ "$operation" != "online" ]; then
        echo "prefer only allowed for online" >&2
        exit 2
      fi
      mac="${ap_choice#prefer:}"
      [[ "$mac" =~ ^([[:xdigit:]]{2}:){5}[[:xdigit:]]{2}$ ]] || { echo "invalid prefer mac" >&2; exit 2; }
      export MTK_PREFERRED_AP="$mac"
      ;;
    *)
      [[ "$ap_choice" =~ ^([[:xdigit:]]{2}:){5}[[:xdigit:]]{2}$ ]] || { echo "invalid bssid" >&2; exit 2; }
      export MTK_TEST_BSSID="$ap_choice"
      ;;
  esac
fi

if [ -n "$psk_arg" ]; then
  if [[ "$psk_arg" =~ ^psk:(/var/tmp/mtk-psk\.[a-zA-Z0-9]{8})$ ]]; then
    export MTK_PSK_FILE="${BASH_REMATCH[1]}"
  else
    echo "invalid psk parameter" >&2
    exit 2
  fi
fi

log=$(mktemp /var/tmp/mtk-menu.XXXXXXXX) || exit 1
exec 3>"$log" || exit 1
chown "$owner_id" "$log" || exit 1
export MTK_CANCEL_PATH="$log.stop"

if [ "$operation" = "scoped" ]; then
  case "$diag_mode" in
    windows) export MTK_DATA_RATE=12 ;;
    queues) export MTK_QUEUE_TEST="$log.be" ;;
    rates) export MTK_SCOPED_RATE_TEST="rates" ;;
  esac
fi

case "$operation" in
  browse|browse-scoped)
    nohup /bin/bash "$BASE/session.sh" "$operation" "$network_name" "$owner_id" </dev/null >&3 2>&1 &
    ;;
  list)
    nohup /bin/bash "$BASE/session.sh" list '*' </dev/null >&3 2>&1 &
    ;;
  scoped|online)
    nohup /bin/bash "$BASE/session.sh" "$operation" "$network_name" </dev/null >&3 2>&1 &
    ;;
esac

pid=$!
printf '%d %s\n' "$pid" "$log"
