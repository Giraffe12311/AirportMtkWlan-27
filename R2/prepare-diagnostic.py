import hashlib
import os
from pathlib import Path
import plistlib
import re
import subprocess


PARTITION = os.environ.get("MTK_EFI_UUID", "YOUR-EFI-PARTITION-UUID")
BRIDGE_SHA = "09fc7d53d4d1068bbb19683c74ae6140392a40702fffbfca3d7376fc499fc703"
BOOT_PATH = "4D1FDA02-38C7-4A6A-9CC6-4BCCA8B30102:boot-path"
APPLE = "7C436110-AB2A-4BBB-A880-FE41995C9F82"
ROOT = Path(__file__).resolve().parent


def check(valid, reason):
    if not valid:
        raise SystemExit(reason)


def disk_info(target):
    return plistlib.loads(subprocess.check_output(
        ["/usr/sbin/diskutil", "info", "-plist", str(target)]))


def current_efi():
    boot = subprocess.check_output(["/usr/sbin/nvram", BOOT_PATH], text=True)
    match = re.search(r"HD\(\d+,GPT,([0-9a-f-]+),", boot, re.I)
    check(match and match[1].upper() == PARTITION, "OpenCore 启动分区 UUID 不匹配")
    info = disk_info(PARTITION)
    check(info.get("MountPoint"), "请先按 GPT UUID 只读挂载 EFI")
    mount = Path(info["MountPoint"])
    for record in (info, disk_info(mount)):
        check(record.get("DiskUUID", "").upper() == PARTITION and
              record.get("Content") == "EFI" and record.get("WritableVolume") is False,
              "挂载点未通过 UUID、EFI 类型或只读校验")
    return mount / "EFI" / "OC"


def prepare():
    oc = current_efi()
    original = (oc / "config.plist").read_bytes()
    check(hashlib.sha256(original).hexdigest() == BRIDGE_SHA, "当前配置与桥接基线不同")
    config = plistlib.loads(original)
    for bundle, enabled in (("AirportMtkWlan27.kext", True), ("RTW89BridgeMtk.kext", False)):
        entries = [item for item in config["Kernel"]["Add"] if item["BundlePath"] == bundle]
        check(len(entries) == 1 and entries[0]["Enabled"] is not enabled, "驱动条目异常")
        entries[0]["Enabled"] = enabled
    options = config["NVRAM"]["Add"][APPLE]
    args = options["boot-args"].split()
    check(not any(arg.startswith("mtk_") for arg in args), "已有 MTK 启动参数")
    options["boot-args"] += (" -v" if "-v" not in args else "") + " mtk_gate=43"
    output = ROOT / "out" / "diagnostic-0.6.44"
    os.umask(0o077)
    output.mkdir(parents=True, exist_ok=True)
    for filename, data in (("bridge.plist", original),
                           ("gate43.plist", plistlib.dumps(config, sort_keys=False))):
        target = output / filename
        if target.exists():
            check(target.read_bytes() == data, f"已有不同文件，停止 {filename}")
        else:
            with target.open("xb") as stream:
                stream.write(data)
        print(filename, hashlib.sha256(target.read_bytes()).hexdigest())


if __name__ == "__main__":
    prepare()
