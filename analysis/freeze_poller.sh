#!/bin/bash
# 卡死取证轮询器：持续把驱动诊断属性落盘（单次 ioreg，采样更快）。
#
# 为什么需要它：SimpleMtkWlanSlots 的计数器是 kext 里的静态量，**重启就归零**。
# 所以"冻死那一刻最后进入的槽"在硬重启后读不到了 —— 必须有个进程在冻结前
# 持续把它写进磁盘。
#
# 用法：
#   bash analysis/freeze_poller.sh [输出文件] [间隔秒]
#   bash analysis/freeze_poller.sh analysis/freeze-trace.log 1
#
# 冻死后硬重启，直接看输出文件最后几行：
#   last=<槽号>  就是 27 最后进入的槽（对照 analysis/vtslots_gen.h 与
#   analysis/RTW89-COMPARISON.md 的槽位表）。
#
# 性能：每轮只跑一次 `ioreg -l -w0`（全量 dump 约 1 秒），三个属性从同一份
# 输出里切出来，避免三次 dump 把采样间隔拉到 4 秒。
#
# 本脚本只读 ioreg，不修改任何东西。

OUT="${1:-analysis/freeze-trace.log}"
GAP="${2:-1}"
TMP="$(mktemp -t ioregdump)"

# 0.6.55：不再 truncate！
# 之前每次启动都 `: > "$OUT"`，导致"冻死→硬重启"后上一轮的最后现场被抹掉。
# 现在改为：启动时把旧文件轮转成带时间戳的历史文件，然后**追加**写。
if [ -s "$OUT" ]; then
    mv "$OUT" "${OUT%.log}-$(date '+%Y%m%d-%H%M%S').log" 2>/dev/null
fi
{
    echo "# ---- 新会话 $(date '+%F %T') 间隔 ${GAP}s ----"
    echo "# 格式: gc=代码点 last=最后槽 seq Slots | cmdMask | Glue"
} >> "$OUT"

while true; do
    # 0.6.59：只 dump WL00 子树（~0.05s，全量要 ~1.1s）→ 采样间隔可接近 1 秒，
    # 才能抓住"点击后瞬间冻结"那一刻的 gc=。
    ioreg -l -w0 -r -n WL00 > "$TMP" 2>/dev/null
    [ -s "$TMP" ] || ioreg -l -w0 > "$TMP" 2>/dev/null   # 兜底：万一 -n 取不到

    TS=$(date '+%H:%M:%S')
    UPT=$(uptime | sed -n 's/.*up \([0-9][0-9]*\):\([0-9][0-9]*\).*/\1m\2s/p')
    [ -n "$UPT" ] || UPT=$(uptime | sed -n 's/.*up \([0-9][0-9]*\) min.*/\1m/p')
    [ -n "$UPT" ] || UPT="?"

    SLOTS=$(grep -m1 '"SimpleMtkWlanSlots"' "$TMP" |
            sed 's/^.*= "//; s/"$//')
    # 0.6.54：单独提取细粒度代码点 gc=（打点），便于快速判读
    GC=$(printf '%s' "$SLOTS" | grep -o 'gc=[0-9]*')
    WCL=$(grep -m1 '"SimpleMtkWlanWcl"' "$TMP" |
          grep -o 'cmdMask=[^ ]*\|c0=[0-9]*\|join=[0-9]*\|assoc=[0-9]*\|bcnIn=[0-9]*' |
          tr '\n' ' ')
    GLUE=$(grep -m1 '"SimpleMtkWlanGlue"' "$TMP" |
           grep -o 'stage=[0-9]*\|g=[0-9]\|bad=[0-9]*' | tr '\n' ' ')

    printf '%s | up=%-5s | %s | %s| %s\n' \
        "$TS" "$UPT" "${GC:-gc=?} ${SLOTS:-<无>}" "${WCL:-<无>}" "${GLUE:-<无>}" >> "$OUT"

    sleep "$GAP"
done
