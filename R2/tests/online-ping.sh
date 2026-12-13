#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
check(){
  local expected=$1 pattern=$2 rc=0 report
  report=$(bash tests/online-load.sh --replay-ping /dev/stdin) || rc=$?
  echo "$report"
  [[ $rc = "$expected" && "$report" = *"$pattern"* ]] || exit 1
}
rtt='round-trip min/avg/max/stddev = 1.000/9.000/125.500/23.000 ms'
check 0 'missing=0 min_avg_max_stddev_ms=1.000/9.000/125.500/23.000' <<DATA
Request timeout for icmp_seq 0
30 packets transmitted, 30 packets received, 0.0% packet loss
$rtt
DATA
check 8 'missing=3' <<DATA
30 packets transmitted, 27 packets received, 10.0% packet loss
$rtt
DATA
check 8 'missing=30' <<<'30 packets transmitted, 0 packets received, 100.0% packet loss'
check 9 invalid <<<"29 packets transmitted, 29 packets received, 0.0% packet loss
$rtt"
check 9 invalid <<<'30 packets transmitted, 30 packets received, 0.0% packet loss'
check 9 invalid </dev/null
