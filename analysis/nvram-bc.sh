#!/bin/bash
# 读取 / 清除 驱动的 NVRAM 面包屑（0.6.53+）
#
# 为什么用 NVRAM：kext 里的计数器硬重启就归零；shutdown_stall 是 Apple 私有格式，
# macOS 27 又不带 spindump(1)，解不开。所以驱动把"最后进入的代码点"写进 NVRAM，
# 掉电不丢。
#
# 用法：
#   bash analysis/nvram-bc.sh           # 读
#   bash analysis/nvram-bc.sh --clear   # 清除

KEY="mtkWclBc"

if [ "${1:-}" = "--clear" ]; then
    sudo nvram -d "$KEY" 2>/dev/null
    echo "已清除 $KEY"
    exit 0
fi

VAL=$(nvram "$KEY" 2>/dev/null | sed "s/^$KEY[[:space:]]*//")
if [ -z "$VAL" ]; then
    echo "（没有面包屑）"
    echo "可能原因：驱动未加载 / PEWriteNVRAMProperty 未导出 / 尚未进入任何打点。"
    exit 0
fi

echo "原始值: $VAL"
CODE=$(echo "$VAL" | sed -n 's/.*c=\([0-9]*\).*/\1/p')

echo
case "$CODE" in
  91*)  PHASE="启动阶段" ;;
  90*)  PHASE="603/finishWCLScan 内部步骤" ;;
  *)    PHASE="27 虚表槽" ;;
esac
echo "代码点: $CODE  （$PHASE）"

case "$CODE" in
  # ---- 启动阶段 ----
  9101) echo "  含义: probe 进入" ;;
  9102) echo "  含义: 即将 super::probe" ;;
  9103) echo "  含义: super::probe 已返回" ;;
  9104) echo "  含义: 即将 mwx_match（开始碰硬件）" ;;
  9105) echo "  含义: mwx_match 已返回" ;;
  9110) echo "  含义: start 进入" ;;
  9111) echo "  含义: super::start 已返回" ;;
  9112) echo "  含义: start 完成" ;;
  # ---- finishWCLScan 内部 ----
  9001) echo "  含义: finishWCLScan 进入" ;;
  9002) echo "  含义: 即将 mtk_publish_ssids" ;;
  9003) echo "  含义: mtk_publish_ssids 已返回" ;;
  9004) echo "  含义: 即将 postMessage(ScanDone)" ;;
  9005) echo "  含义: 即将 resumeWCLJoin" ;;
  9006) echo "  含义: finishWCLScan 结束" ;;
  9010) echo "  含义: wclCommand case4 即将 finishWCLScan" ;;
  9020) echo "  含义: mtkGateRun 判断 inGate" ;;
  9021) echo "  含义: 即将 runAction（可能阻塞在这）" ;;
  9022) echo "  含义: runAction 已返回" ;;
  # ---- 27 虚表槽 ----
  490)  echo "  含义: getCHANNELS_INFO" ;;
  515)  echo "  含义: getBEACON_INFO" ;;
  531)  echo "  含义: getWCL_BSS_INFO" ;;
  535)  echo "  含义: getWCL_CHANNELS_INFO" ;;
  538)  echo "  含义: getWCL_EXTENDED_BSS_INFO" ;;
  556)  echo "  含义: setCIPHER_KEY" ;;
  597)  echo "  含义: setWCL_LEAVE_NETWORK" ;;
  603)  echo "  含义: setWCL_SCAN_ABORT（点击网络时第一个到的槽）" ;;
  606)  echo "  含义: setWCL_JOIN_ABORT" ;;
  608)  echo "  含义: setWCL_SCAN_REQ" ;;
  609)  echo "  含义: setWCL_ASSOCIATE" ;;
  612)  echo "  含义: setWCL_SET_SCAN_HOME_AWAY_TIME" ;;
  *)    echo "  含义: 见 analysis/RTW89-COMPARISON.md 的槽位表" ;;
esac
