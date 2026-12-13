#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
for seq in {0..29}; do
  for stage in sent status rx write; do
    echo "MTK_PROBE $stage id=11 seq=$seq pid=$((16+seq)) errors=0" >> "$work/trace"
  done
  echo "64 bytes from gateway: icmp_seq=$seq ttl=64" >> "$work/ping"
done
report(){ awk -f tests/probe-report.awk "$1" "$work/ping"; }
report "$work/trace"
sed -e '/seq=7 /d' "$work/ping" > "$work/new"
mv "$work/new" "$work/ping"
sed -E '/(rx|write) id=11 seq=7 /d' "$work/trace" > "$work/lost"
if report "$work/lost" > "$work/result"; then exit 1; fi
grep -F 'seq=7 id:pid=11:23 missing=[ rx write ping ]' "$work/result"
echo 'MTK_PROBE status id=12 seq=7 pid=42 errors=0' >> "$work/lost"
if report "$work/lost" > "$work/result"; then exit 1; fi
grep 'ambiguous=1' "$work/result"
