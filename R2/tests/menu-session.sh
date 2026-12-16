#!/bin/bash
set -eu
if [ "${0##*/}" = run.sh ]; then
  if [ "$1" = list ] && [ "$2" = '*' ]; then
    echo 'MTK_NETWORK 1 0 6f70656e2074657374'
    echo 'MTK_NETWORK 149 0 6f70656e2074657374'
    echo 'MTK_NETWORK 1 1 6c6f636b'
    exit 0
  fi
  [ "$2" = 'open test' ] || exit 2
  printf 'called\n' >> calls
  case "$scenario" in
    dropped|repeated|safe24|safe24-repeated|safe24-cancel|rejected|backoff|mixed)
      count=$(wc -l < calls)
      if [ "$scenario" = safe24 ] || [ "$scenario" = safe24-repeated ] || [ "$scenario" = safe24-cancel ]; then
        echo '02:00:00:00:00:12' >&4
        echo 'MTK_SESSION_TX_STALL safe=1 dma_release=ok mcu_cleanup=skipped ownership=unproven' >&4
        if [ "$scenario" != safe24 ] || [ "$count" -eq 1 ]; then exit 24; fi
        [ "$MTK_PREVIOUS_AP" = '02:00:00:00:00:12' ] || exit 2
        exit 0
      fi
      if [ "$count" -eq 1 ] || [ "$scenario" = repeated ]; then
        echo '02:00:00:00:00:12' >&4
        echo 'MTK_LINK_LOST ap_disconnect'
        exit 40
      fi
      [ "$MTK_PREVIOUS_AP" = '02:00:00:00:00:12' ] || exit 2
      [ "$scenario" != rejected ] || exit 16
      [ "$scenario" != mixed ] || exit 18
      exit 0 ;;
    browse)
      [ "$MTK_BAND:$MTK_CHANNEL" = "5:149" ] || exit 2
      [ "$1" = online ] && [ "$MTK_PREFERRED_AP" = '02:00:00:00:00:12' ] || exit 2
      exit 0 ;;
    browse-scoped) [ "$1" = scoped ] && [ "$MTK_BAND:$MTK_CHANNEL" = "2:1" ] || exit 2; exit 0 ;;
    band-retry)
      [ "$MTK_BAND" = 5 ] || exit 2
      if [ "$(wc -l < calls)" -eq 1 ]; then
        [ "$MTK_CHANNEL" = 149 ] || exit 2
        exit 11
      fi
      [ -z "${MTK_CHANNEL:-}" ] || exit 2
      exit 0 ;;
    rotate)
      echo "live event"
      if [ "$(wc -l < calls)" -eq 1 ]; then
        [ "$MTK_PREFERRED_AP" = '02:00:00:00:00:12' ] || exit 2
        [ -z "$MTK_PREVIOUS_AP" ] || exit 2
        echo '02:00:00:00:00:12' >&4
        exit 18
      fi
      [ "$MTK_PREVIOUS_AP" = '02:00:00:00:00:12' ] || exit 2
      [ -z "${MTK_PREFERRED_AP:-}" ] || exit 2
      exit 0 ;;
    recover) [ "$(wc -l < calls)" -eq 1 ] && exit 11; exit 0 ;;
    cancel) mkdir "$MTK_CANCEL_PATH"; exit 18 ;;
    *) exit "$scenario" ;;
  esac
fi

root=$PWD
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
ln -s "$root/tests/menu-session.sh" "$work/run.sh"
cd "$work"
export MTK_CANCEL_PATH="$work/cancel"
check_session() {
  export scenario=$1
  : > calls
  /bin/bash "$root/menu/session.sh" "$2" 'open test' > events
  [ "$(wc -l < calls)" -eq "$3" ]
  [ "$(tail -1 events)" = "MTK_EXIT $4" ]
}
sleep() {
  if [ "$scenario" = safe24-cancel ]; then mkdir "$MTK_CANCEL_PATH"; fi
  if [ "$scenario" = backoff ]; then mkdir "$MTK_CANCEL_PATH"; fi
  if [ -d "$MTK_CANCEL_PATH.pick" ]; then
    case "$scenario" in
      timer) SECONDS=$((SECONDS+30)) ;;
      browse) mkdir "$MTK_CANCEL_PATH.pick/6f70656e2074657374.149" ;;
      browse-scoped) mkdir "$MTK_CANCEL_PATH.pick/6f70656e2074657374.1" ;;
      abort) mkdir "$MTK_CANCEL_PATH" ;;
      expire) if [ ! -d "$MTK_CANCEL_PATH.pick/6c6f636b" ]; then mkdir "$MTK_CANCEL_PATH.pick/6c6f636b"; fi ;;
    esac
  fi
  return 0
}
export -f sleep
for scenario in browse browse-scoped expire abort timer; do
  export scenario
  : > calls
  mode=browse
  if [ "$scenario" = browse-scoped ]; then mode=browse-scoped; fi
  /bin/bash "$root/menu/session.sh" "$mode" '6f70656e2074657374/02:00:00:00:00:12' "$(id -u)" > events
  grep -q '^MTK_CHOOSE 90$' events
  case "$scenario" in
    timer) grep -q '^MTK_REMAIN ' events; grep -q '^MTK_EXIT 39$' events; test ! -s calls; test ! -d "$MTK_CANCEL_PATH.pick" ;;
    expire) grep -q '^MTK_EXIT 39$' events; test ! -s calls; rmdir "$MTK_CANCEL_PATH.pick/6c6f636b" "$MTK_CANCEL_PATH.pick" ;;
    abort) grep -q '^MTK_EXIT 34$' events; test ! -s calls; rmdir "$MTK_CANCEL_PATH" ;;
    *) grep -q '^MTK_EXIT 0$' events; test "$(wc -l < calls)" -eq 1 ;;
  esac
done
echo "PASS single authorization scan, selection, preferred AP, scoped mode, expiry, locked exclusion and cancel"
check_session recover scoped 2 0
MTK_BAND=5 MTK_CHANNEL=149 check_session band-retry online 2 0
MTK_PREFERRED_AP=02:00:00:00:00:12 check_session rotate online 2 0
[ "$(grep -c '^live event$' events)" -eq 2 ]
check_session 36 online 3 36
check_session 11 list 1 11
for status in 5 15 16 17 20 23 24 27 33 34; do
  check_session "$status" scoped 1 "$status"
done
check_session dropped online 1 40
export MTK_RECONNECT=1
check_session dropped scoped 1 40
check_session dropped online 2 0
grep -q '^MTK_RECONNECT 1 2 40$' events
check_session safe24 online 2 0
grep -q '^MTK_TX_RECOVERY safe=1 attempt=2 dma_release=ok$' events
grep -q '^MTK_RECONNECT 2 2 24$' events
check_session safe24-repeated online 2 24
check_session safe24-cancel online 1 34
rmdir "$MTK_CANCEL_PATH"
check_session rejected online 2 16
check_session mixed online 4 18
check_session repeated online 4 40
grep -q '^MTK_RECONNECT 2 4 40$' events
grep -q '^MTK_RECONNECT 3 8 40$' events
for status in 17 23 24 27 29 30 31 34; do
  check_session "$status" online 1 "$status"
done
check_session backoff online 1 34
rmdir "$MTK_CANCEL_PATH"
echo "PASS AP disconnect, bounded retries, refusal, cleanup failures, opt-out, scoped mode and stop during backoff"
check_session cancel scoped 1 34
check_session 0 online 0 34
echo "PASS menu retry limit, recovery, refusal, disconnect and cancellation"
