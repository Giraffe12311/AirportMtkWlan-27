#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
if [ "$#" -eq 1 ] && [ "$1" = stop ]; then
  if [ "$EUID" -ne 0 ]; then echo "停止桥接服务需要管理员权限"; exit 4; fi
  if [ ! -f /var/run/mt7922-online.pid ]; then echo "当前没有支持停止请求的进程"; exit 5; fi
  pid=$(cat /var/run/mt7922-online.pid)
  [[ "$pid" =~ ^[0-9]+$ ]] || exit 5
  if ! /bin/ps -p "$pid" -o comm= | grep -q 'rtwbdlload-r2$'; then echo "进程已退出"; exit 5; fi
  touch "/var/run/mt7922-stop-$pid"
  for tick in {1..30}; do
    if ! kill -0 "$pid" 2>/dev/null; then echo "服务已停止"; exit 0; fi
    sleep 1
  done
  echo "进程尚未退出，请勿重复启动"
  exit 6
fi
if [ "$#" -eq 1 ] && [ "$1" = list ]; then set -- list '*'; fi
if [ "$#" -ne 2 ] || [ -z "$2" ]; then
  echo "用法 bash run.sh list | stop | scan|verify|join|scoped|online '开放网络名'"
  exit 2
fi
case "$1" in
  scan) set -- "$2" ;;
  list|verify|join|scoped|online) set -- "$2" "$1" ;;
  *) exit 2 ;;
esac
if /usr/bin/pgrep -x rtwbdlload-r2 >/dev/null; then
  echo "桥接工具已在运行，请先停止现有连接"
  exit 5
fi
bridge=$(/usr/sbin/ioreg -r -c RTW89Bridge -w0)
if [ "$(printf '%s\n' "$bridge" | grep -ic '"IOPCIMatch" = "0x061614c3"')" != 1 ] ||
   printf '%s\n' "$bridge" | grep '"IOPCIMatch"' | grep -ivq '0x061614c3'; then
  echo "未找到唯一的 MT7922 专用桥，未访问网卡"
  exit 3
fi
tool=out/rtwbdlload-r2
for file in src/rtwbdlload.c src/*.h; do
  [ -f "$file" ] || continue
  [ "$tool" -nt "$file" ] || { echo "请先执行 bash build-user.sh"; exit 2; }
done
/usr/bin/codesign --verify --strict "$tool"
if [ "$EUID" -ne 0 ]; then echo "桥接服务需要管理员权限"; exit 4; fi
umask 077
unset MTK_STA
exec "$tool" firmware/mwx_mt7922_patch_mcu_1_1_hdr.bin firmware/mwx_mt7922_ram_code_1.bin "" "" "$@"
