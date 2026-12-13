"""Replace the one enabled WiFi bundle, preserving all config bytes and ACPI."""
from pathlib import Path
import hashlib, json, os, plistlib, shutil, struct, subprocess, sys, time
ROOT=Path(__file__).resolve().parent.parent
ID='com.nullmoth.AirportMtkWlan'
def tree_hash(path):
    result={}
    for p in sorted(path.rglob('*')):
        if p.is_symlink(): raise ValueError('驱动中存在符号链接，停止：'+str(p))
        if p.is_file(): result[p.relative_to(path).as_posix()]=hashlib.sha256(p.read_bytes()).hexdigest()
    return result
def info(path): return plistlib.loads((path/'Contents/Info.plist').read_bytes())
def target_path(value):
    p=Path(value).resolve(strict=True)
    if p.parts[:2]!=('/','Volumes') or p.name!='EFI': raise ValueError('请明确指定 /Volumes/实际测试卷名/EFI。')
    for f in ['OC/OpenCore.efi','OC/config.plist','OC/Kexts']:
        (p/f).resolve(strict=True).relative_to(p)
    return p
def configs(target):
    values={p.name:p.read_bytes() for p in (target/'OC').glob('config*.plist') if p.name in ('config.plist','config-SP5.plist')}
    if len(set(values.values()))!=1: raise ValueError('两份 config 内容不同，停止自动替换。')
    return values
def enabled_bundle(target,data):
    cfg=plistlib.loads(data)
    if cfg.get('Misc',{}).get('Security',{}).get('Vault','Optional')!='Optional': raise ValueError('Vault 不是 Optional。')
    matches=[]
    for row in cfg['Kernel']['Add']:
        if not row.get('Enabled'): continue
        rel=row['BundlePath'];p=(target/'OC/Kexts'/rel).resolve(strict=True);p.relative_to((target/'OC/Kexts').resolve())
        ident=info(p).get('CFBundleIdentifier')
        if ident==ID: matches.append((rel,p,row))
        elif ident in ('com.laobamac.SimpleMtkWlan','com.zxystd.AirportItlwm'): raise ValueError('还有另一项 WiFi 驱动启用。')
    if len(matches)!=1: raise ValueError('没有唯一启用的 AirportMtkWlan 驱动。')
    rel,p,row=matches[0]
    if Path(rel).name!=rel or row.get('ExecutablePath')!='Contents/MacOS/AirportMtkWlan' or row.get('PlistPath')!='Contents/Info.plist':
        raise ValueError('驱动条目路径不符合已核对格式。')
    return rel,p
def replace(dest,new,expected):
    if tree_hash(dest)!=expected: raise ValueError('替换前驱动发生变化，停止。')
    suffix=str(time.time_ns());stage=dest.with_name('.sp7-new-'+suffix);old=dest.with_name('.sp7-previous-'+suffix)
    shutil.copytree(new,stage)
    if tree_hash(stage)!=tree_hash(new): raise ValueError('暂存驱动校验失败。')
    os.rename(dest,old)
    try: os.rename(stage,dest)
    except BaseException:
        os.rename(old,dest)
        raise
    # Keep the original on the EFI too; never delete it during install/restore.
    return old
def install(target):
    cfgs=configs(target);rel,dest=enabled_bundle(target,cfgs['config.plist'])
    if info(dest).get('CFBundleVersion')!='0.1.6': raise ValueError('当前启用驱动不是 SP6 / 0.1.6，停止。')
    new=ROOT/'build/Release/AirportMtkWlan.kext';meta=info(new)
    if meta.get('CFBundleIdentifier')!=ID or meta.get('CFBundleVersion')!='0.1.7': raise ValueError('请先构建 SP7 / 0.1.7。')
    binary=new/'Contents/MacOS/AirportMtkWlan'
    if struct.unpack_from('<4I',binary.read_bytes())[:4:3]!=(0xfeedfacf,11): raise ValueError('输出不是 Mach-O KEXT_BUNDLE。')
    subprocess.run(['/usr/bin/codesign','--verify','--verbose=2',str(new)],check=True)
    old_hash,new_hash=tree_hash(dest),tree_hash(new)
    backup=ROOT/'diagnostics'/('EFI-backup-'+time.strftime('%Y%m%d-%H%M%S')+'-'+str(time.time_ns()))
    backup.mkdir(parents=True)
    shutil.copytree(dest,backup/'original.kext')
    if tree_hash(backup/'original.kext')!=old_hash: raise ValueError('原驱动备份校验失败。')
    for name,data in cfgs.items(): (backup/name).write_bytes(data)
    record={'target':str(target),'bundle':rel,'configs':{k:hashlib.sha256(v).hexdigest() for k,v in cfgs.items()},'before':old_hash,'after':new_hash}
    (backup/'receipt.json').write_text(json.dumps(record,indent=2))
    if configs(target)!=cfgs: raise ValueError('配置在备份后发生变化，停止。')
    old=replace(dest,new,old_hash)
    if configs(target)!=cfgs: raise ValueError('安装期间配置被其他程序修改；驱动已替换，请核对。备份：'+str(backup))
    print('已替换启用驱动：',dest,'\n原驱动保留：',old,'\n完整备份：',backup)
    print('回退：sudo bash 安装到测试EFI.sh restore "'+str(target)+'" "'+str(backup)+'"')
    print('config 和 ACPI 均未修改。请自行重启，从这份测试 EFI 启动。')
def restore(target,backup):
    backup=backup.resolve(strict=True);record=json.loads((backup/'receipt.json').read_text())
    if record['target']!=str(target): raise ValueError('备份与目标不一致。')
    cfgs=configs(target)
    if {k:hashlib.sha256(v).hexdigest() for k,v in cfgs.items()}!=record['configs']: raise ValueError('配置已有后续修改，停止自动回退。')
    rel,dest=enabled_bundle(target,cfgs['config.plist'])
    if rel!=record['bundle'] or tree_hash(backup/'original.kext')!=record['before']: raise ValueError('备份内容不匹配。')
    replace(dest,backup/'original.kext',record['after'])
    print('已恢复安装前的 SP6 驱动；config 和 ACPI 未改动。请自行重启。')
def main():
    if sys.platform!='darwin' or os.geteuid()!=0: raise ValueError('请在 macOS 用 sudo bash 安装到测试EFI.sh。')
    if len(sys.argv)==2: install(target_path(sys.argv[1]))
    elif len(sys.argv)==4 and sys.argv[1]=='restore': restore(target_path(sys.argv[2]),Path(sys.argv[3]))
    else: raise ValueError('用法：sudo bash 安装到测试EFI.sh /Volumes/卷名/EFI；或 restore /Volumes/卷名/EFI 备份目录')
if __name__=='__main__':
    try: main()
    except Exception as e: print('停止：'+str(e),file=sys.stderr);sys.exit(1)
