#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
source ./env.sh

work=$(mktemp -d "$PWD/out/large-load-test.XXXXXXXX")
summary="$work/summary.log"
exec 3>"$summary"

fail(){
  printf 'FAIL %s\n' "$*" | tee -a "$summary" >&2
  exit 1
}

bash -n tests/scoped-load.sh tests/large-load.sh || fail 'bash 语法'
grep -Fq 'bash tests/large-load.sh run' tests/scoped-load.sh || fail 'scoped large 下载未接入'
grep -Fq 'tests/traffic-metrics.awk' tests/scoped-load.sh || fail 'TXS/速率指标未接入'
grep -Fq 'tests/ping-summary.awk' tests/scoped-load.sh || fail '12 次探测摘要未接入'
grep -Fq 'tests/txs-rates.awk' tests/scoped-load.sh || fail '真实 TXS 速率覆盖未接入'
if grep -Fq 'online-load.sh --replay-ping' tests/scoped-load.sh; then
  fail 'paired 仍调用固定 30 次探测的旧校验'
fi
if bash tests/large-load.sh preflight 'http://example.com/' 16777216 20 > "$work/http.out" 2>&1; then
  fail '非 HTTPS 资源未被拒绝'
fi
if bash tests/large-load.sh preflight 'https://example.com/' 1048576 20 > "$work/small.out" 2>&1; then
  fail '小于 16 MiB 的资源未被拒绝'
fi

cat > "$work/ping12.log" <<'EOF'
12 packets transmitted, 12 packets received, 0.0% packet loss
round-trip min/avg/max/stddev = 1.010/1.250/1.700/0.190 ms
EOF
cat > "$work/ping11.log" <<'EOF'
12 packets transmitted, 11 packets received, 8.3% packet loss
round-trip min/avg/max/stddev = 1.010/1.250/1.700/0.190 ms
EOF
cat > "$work/ping30.log" <<'EOF'
30 packets transmitted, 30 packets received, 0.0% packet loss
round-trip min/avg/max/stddev = 1.010/1.250/1.700/0.190 ms
EOF

ping12=$(awk -v expected=12 -f tests/ping-summary.awk "$work/ping12.log")
printf '%s\n' "$ping12" | tee -a "$summary"
case "$ping12" in *'expected=12 sent=12 received=12'*'result=ok'*) ;; *) fail '12 次完整探测未通过' ;; esac
if awk -v expected=12 -f tests/ping-summary.awk "$work/ping11.log" > "$work/ping11.out"; then
  fail '11/12 探测丢包被吞掉'
fi
if awk -v expected=12 -f tests/ping-summary.awk "$work/ping30.log" > "$work/ping30.out"; then
  fail '30 次探测被错误当成 12 次'
fi

cat > "$work/trace" <<'EOF'
MTK_PROBE sent id=11 seq=0 pid=144 errors=0
MTK_PROBE status id=11 seq=0 pid=144 errors=0
MTK_PROBE rx id=11 seq=0 pid=144 errors=0
MTK_PROBE write id=11 seq=0 pid=144 errors=0
MTK_RTT seq=0 local_us=100 after_us=300 pid=144 txs_us=50 reply_us=150 write_us=20 errors=0 rate=0x0049
MTK_PROBE sent id=11 seq=1 pid=145 errors=0
MTK_PROBE status id=11 seq=1 pid=145 errors=0
MTK_PROBE rx id=11 seq=1 pid=145 errors=0
MTK_PROBE write id=11 seq=1 pid=145 errors=0
MTK_RTT seq=1 local_us=110 after_us=330 pid=145 txs_us=60 reply_us=160 write_us=21 errors=0 rate=0x004d
MTK_PROBE sent id=11 seq=2 pid=146 errors=0
MTK_PROBE status id=11 seq=2 pid=146 errors=0
MTK_PROBE rx id=11 seq=2 pid=146 errors=0
MTK_PROBE write id=11 seq=2 pid=146 errors=0
MTK_RTT seq=2 local_us=120 after_us=350 pid=146 txs_us=70 reply_us=170 write_us=22 errors=0 rate=0x0048
MTK_PROBE sent id=11 seq=3 pid=147 errors=0
MTK_PROBE status id=11 seq=3 pid=147 errors=0
MTK_PROBE rx id=11 seq=3 pid=147 errors=0
MTK_PROBE write id=11 seq=3 pid=147 errors=0
MTK_RTT seq=3 local_us=130 after_us=370 pid=147 txs_us=80 reply_us=180 write_us=23 errors=0 rate=0x004c
MTK_RATE_CHANGE from=24 to=36 code=0x004d reason=stable accepted=24 errors=0
MTK_RATE_CHANGE from=36 to=48 code=0x0048 reason=stable accepted=28 errors=0
MTK_RATE_CHANGE from=48 to=54 code=0x004c reason=stable accepted=32 errors=0
MTK_RATE_SAMPLE pid=200 mbps=54 code=0x004c status=ok matched=64 accepted=64
MTK_ADAPT mbps=54 code=0x004c max_mbps=54 samples=200 matched=64 accepted=64 errors=0 expired=0 mismatch=0 changes=3 up=3 down=0 pending=0
转发统计 排队=0 峰值=1 写入受阻=0 丢弃=0 TX等待=12 TX轮询=12 TX最长轮询=1
EOF

metrics=$(awk -v phase=test -v expected=12 -v expect_rates=36,48,54 \
  -f tests/traffic-metrics.awk "$work/trace")
printf '%s\n' "$metrics" | tee -a "$summary"
case "$metrics" in
  *'probes_complete=4'*'txs_valid=4'*'txs_success=4'*'rates=24,36,48,54'*'missing_rates=none'*'result=ok'*) ;;
  *) fail 'TXS、网关或 36/48/54 Mbps 指标错误' ;;
esac

coverage=$(awk -v expect_rates=36,48,54 -f tests/txs-rates.awk "$work/trace")
printf '%s\n' "$coverage" | tee -a "$summary"
case "$coverage" in
  *'rates='*'36'*'48'*'54'*'missing=none result=ok'*) ;;
  *) fail '汇总成功 TXS 未覆盖 36/48/54 Mbps' ;;
esac

cat > "$work/target-only.trace" <<'EOF'
MTK_RATE_STATE mbps=54 code=0x004c max_mbps=54 mode=legacy-ofdm source=adaptive
MTK_RATE_CHANGE from=48 to=54 code=0x004c reason=stable matched=1 accepted=1 errors=0
EOF
if awk -v expect_rates=36,48,54 -f tests/txs-rates.awk "$work/target-only.trace" > "$work/target-only.out"; then
  fail '目标速率被误当成真实 TXS 成功'
fi

if awk -v expect_rates=55 -f tests/txs-rates.awk "$work/trace" > "$work/invalid-rate.out"; then
  fail '无效期望速率未被拒绝'
fi

sed -e 's/status=ok/status=tx_error/' -e '/^MTK_RTT /s/errors=0/errors=2/' \
  "$work/trace" > "$work/txs-error.trace"
if awk -v expect_rates= \
  -f tests/txs-rates.awk "$work/txs-error.trace" > "$work/txs-error.out"; then
  fail '失败 TXS 被误当成速率覆盖'
fi

sed 's/MTK_PROBE status id=11 seq=1 pid=145 errors=0/MTK_PROBE status id=11 seq=1 pid=145 errors=2/' \
  "$work/trace" > "$work/trace-error"
if awk -v phase=test -v expected=12 -v expect_rates= \
  -f tests/traffic-metrics.awk "$work/trace-error" > "$work/trace-error.out"; then
  fail '网关 TXS 发送错误被吞掉'
fi

cat > "$work/pending-one.trace" <<'EOF'
MTK_PROBE sent id=11 seq=0 pid=144 errors=0
MTK_PROBE status id=11 seq=0 pid=144 errors=0
MTK_PROBE rx id=11 seq=0 pid=144 errors=0
MTK_PROBE write id=11 seq=0 pid=144 errors=0
MTK_RTT seq=0 local_us=100 after_us=300 pid=144 txs_us=50 reply_us=150 write_us=20 errors=0 rate=0x004c
MTK_ADAPT mbps=54 code=0x004c max_mbps=54 samples=100 matched=99 accepted=99 errors=0 expired=0 mismatch=0 changes=5 up=5 down=0 pending=1
EOF
awk -v phase=pending-one -v expected=12 -v expect_rates= \
  -f tests/traffic-metrics.awk "$work/pending-one.trace" > "$work/pending-one.out" || \
  fail '单个有界在途速率样本被误判失败'

sed 's/pending=1/pending=2/' "$work/pending-one.trace" > "$work/pending-two.trace"
if awk -v phase=pending-two -v expected=12 -v expect_rates= \
  -f tests/traffic-metrics.awk "$work/pending-two.trace" > "$work/pending-two.out"; then
  fail '超过一个在途速率样本未被拒绝'
fi

sed 's/errors=0 rate=0x0048/errors=2 rate=0x0048/' "$work/trace" > "$work/trace-rtt-error"
if awk -v phase=test -v expected=12 -v expect_rates= \
  -f tests/traffic-metrics.awk "$work/trace-rtt-error" > "$work/trace-rtt-error.out"; then
  fail 'RTT TXS 发送错误被吞掉'
fi

if awk -v phase=test -v expected=12 -v expect_rates= \
  -f tests/traffic-metrics.awk /dev/null > "$work/trace-empty.out"; then
  fail '空指标被当成成功'
fi

sed '/seq=3 /d' "$work/trace" > "$work/trace-no54"
if awk -v phase=test -v expected=12 -v expect_rates=54 \
  -f tests/traffic-metrics.awk "$work/trace-no54" > "$work/missing-rate.out"; then
  fail '缺失 54 Mbps TXS 被吞掉'
fi

cat > "$work/large.result" <<'EOF'
LARGE_RESULT label=large-1 status=ok reason=none interface=utun9 source_ip=192.0.2.10 local_port=50123 http=200 content_length=33554432 bytes=33554432 expected=33554432 seconds=22.500000 starttransfer=0.200000 connect=0.100000 appconnect=0.150000 bytes_per_second=1491308.089 MiB_per_second=1.422223 curl_speed=1491308 redirects=0 effective=https://speed.cloudflare.com/__down?bytes=33554432 content_type=application/octet-stream curl_rc=0 evidence=test
EOF
large_summary=$(awk -v phase=large -f tests/large-summary.awk "$work/large.result")
printf '%s\n' "$large_summary" | tee -a "$summary"
case "$large_summary" in
  *'runs=1 failed=0 bytes=33554432'*'effective=https://speed.cloudflare.com/__down?bytes=33554432'*'result=ok'*) ;;
  *) fail '大文件吞吐汇总错误' ;;
esac

mkdir "$work/bin" "$work/runtime"
cat > "$work/bin/ifconfig" <<'EOF'
#!/bin/sh
[ "$1" = utun9 ] || exit 1
printf 'utun9: flags=8051<UP,POINTOPOINT,RUNNING,MULTICAST> mtu 1500\n'
printf '\tinet 192.0.2.10 --> 192.0.2.1 netmask 0xffffffff\n'
EOF
cat > "$work/bin/curl" <<'EOF'
#!/bin/sh
header=
while [ "$#" -gt 0 ]; do
  case "$1" in
    --dump-header) shift; header=$1 ;;
  esac
  shift
done
printf 'HTTP/1.1 200 OK\r\nContent-Length: %s\r\nContent-Type: application/octet-stream\r\n\r\n' "${MOCK_CURL_BYTES:-33554432}" > "$header"
if [ -n "${MOCK_CURL_PREFLIGHT:-}" ]; then
  printf '200|0|0.100|192.0.2.10|50123|0|https://speed.cloudflare.com/__down?bytes=33554432|application/octet-stream\n'
else
  printf '200|192.0.2.10|50123|%s|22.500000|0.200000|0.100000|0.150000|1491308|0|https://speed.cloudflare.com/__down?bytes=33554432|application/octet-stream|203.0.113.80|443\n' "${MOCK_CURL_BYTES:-33554432}"
fi
EOF
chmod 755 "$work/bin/ifconfig" "$work/bin/curl"

PATH="$work/bin:$PATH" bash tests/large-load.sh run utun9 192.0.2.10 \
  'https://speed.cloudflare.com/__down?bytes=33554432' 33554432 30 "$work/runtime" mock-ok \
  > "$work/runtime-ok.out"
grep -Fq 'status=ok reason=none interface=utun9 source_ip=192.0.2.10' "$work/runtime-ok.out" || fail '大文件运行回执未通过'
grep -Fq 'bytes=33554432' "$work/runtime/mock-ok.result" || fail '完整长度回执未写入'

if MOCK_CURL_BYTES=33554431 PATH="$work/bin:$PATH" \
   bash tests/large-load.sh run utun9 192.0.2.10 \
   'https://speed.cloudflare.com/__down?bytes=33554432' 33554432 30 "$work/runtime" mock-short \
   > "$work/runtime-short.out" 2>&1; then
  fail '短下载未被判失败'
fi
grep -Fq 'status=fail reason=length' "$work/runtime-short.out" || fail '长度失败原因不明确'

if [ "${1:-}" = --public ]; then
  bash tests/large-load.sh preflight 'https://speed.cloudflare.com/__down?bytes=33554432' 33554432 20 | tee -a "$summary"
fi

printf 'large-load-test: PASS evidence=%s\n' "$work" | tee -a "$summary"
