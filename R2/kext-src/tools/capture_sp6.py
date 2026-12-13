"""Bounded live native WiFi, power and persistent driver-ring capture. Read only."""
from pathlib import Path
import datetime, json, os, plistlib, re, subprocess, sys, time, zipfile
ROOT=Path(__file__).resolve().parent.parent
def desktop():
    user=os.environ.get('SUDO_USER','')
    if user and user!='root':
        line=subprocess.check_output(['/usr/bin/dscl','.','-read','/Users/'+user,'NFSHomeDirectory'],text=True)
        return Path(line.split(':',1)[1].strip())/'Desktop'
    return Path.home()/'Desktop'
def run(args,timeout=10):
    try:
        p=subprocess.run(args,capture_output=True,timeout=timeout)
        return p.stdout+b'\n'+p.stderr,p.returncode
    except subprocess.TimeoutExpired as e: return (e.stdout or b'')+b'\nTIMEOUT\n',124
    except OSError as e: return str(e).encode(),127
def save(out,name,args,timeout=10):
    data,rc=run(args,timeout);(out/(name+'.txt')).write_bytes(data[:16*1024*1024]);(out/(name+'.exit')).write_text(str(rc));return data,rc
def walk(x):
    if isinstance(x,dict):
        yield x
        for v in x.get('IORegistryEntryChildren',[]):yield from walk(v)
    elif isinstance(x,list):
        for v in x:yield from walk(v)
def ring():
    # WL00 is the actual RZ616 PCI node in the previous hardware logs.
    raw,rc=run(['/usr/sbin/ioreg','-a','-l','-r','-n','WL00'],8)
    if rc:return {'error':'ioreg exit '+str(rc),'detail':raw[:1000].decode(errors='replace')}
    try:
        nodes=list(walk(plistlib.loads(raw)))
        found=[n for n in nodes if 'SimpleMtkWlanLog' in n]
        if not found:return {'error':'WL00 未发现驱动环形日志','raw_size':len(raw)}
        return {'nodes':[{k:v for k,v in n.items() if k=='SimpleMtkWlanLog' or k.startswith(('SP5','SP6','SP7'))} for n in found]}
    except Exception as e:return {'error':str(e),'raw_size':len(raw)}
def stamp():return datetime.datetime.now().astimezone().isoformat()
def snapshot(out):
    out.mkdir(parents=True,exist_ok=True)
    loaded,rc=save(out,'loaded-kexts',['/usr/bin/kmutil','showloaded','--list-only'],15)
    save(out,'system',['/usr/bin/sw_vers'])
    save(out,'interfaces',['/sbin/ifconfig','-a'])
    save(out,'dmesg',['/sbin/dmesg'])
    save(out,'trace',['/usr/sbin/ioreg','-a','-l','-r','-c','RZ616WakeTrace'])
    ring_data=ring()
    (out/'driver-ring.json').write_text(json.dumps({'observed':stamp(),**ring_data},ensure_ascii=False,default=str),encoding='utf-8')
    rows=[l for l in loaded.decode(errors='replace').splitlines() if re.search(r'com\.nullmoth\.AirportMtkWlan(?:\s|$)',l)]
    ok='nodes' in ring_data and rc==0 and len(rows)==1 and bool(re.search(r'\(0\.1\.7\)|\s0\.1\.7(?:\s|$)',rows[0]))
    (out/'check.txt').write_text('已确认加载 SP7 / 0.1.7。\n' if ok else '未确认 SP7 / 0.1.7 或驱动环形日志，保留诊断但不启动 watch。\n',encoding='utf-8')
    print((out/'check.txt').read_text(encoding='utf-8').strip(),flush=True)
    return ok
def bundle(base):
    result=base/('RZ616-SP7-Logs-'+time.strftime('%Y%m%d-%H%M%S')+'.zip')
    with zipfile.ZipFile(result,'w',zipfile.ZIP_DEFLATED) as z:
        for p in sorted(base.glob('session-*/*')):
            if p.is_file():z.write(p,p.relative_to(base).as_posix())
            elif p.is_dir():
                for f in sorted(p.rglob('*')):
                    if f.is_file():z.write(f,f.relative_to(base).as_posix())
    print('请发回：'+str(result),flush=True)
    return result
PRED='(process == "kernel" AND (eventMessage CONTAINS[c] "SP7" OR eventMessage CONTAINS[c] "SP5" OR eventMessage CONTAINS[c] "SimpleMtk" OR eventMessage CONTAINS[c] "wake" OR eventMessage CONTAINS[c] "sleep" OR eventMessage CONTAINS[c] "[RZWT]")) OR process == "powerd"'
WIFI='(process == "airportd" OR process == "wifid" OR process == "WiFiAgent") AND (eventMessage CONTAINS[c] "join" OR eventMessage CONTAINS[c] "assoc" OR eventMessage CONTAINS[c] "disconnect" OR eventMessage CONTAINS[c] "wake")'
def watch(session):
    streams=[]
    try:
        for name,args in [('kernel-live.log',['/usr/bin/log','stream','--style','compact','--level','debug','--predicate',PRED]),('wifi-live.log',['/usr/bin/log','stream','--style','compact','--level','debug','--predicate',WIFI]),('assertions-live.log',['/usr/bin/pmset','-g','assertionslog'])]:
            f=(session/name).open('wb')
            try:p=subprocess.Popen(args,stdout=f,stderr=subprocess.STDOUT,start_new_session=True)
            except BaseException:f.close();raise
            streams.append((p,f,session/name))
        print('开始记录。先保持联网 30 秒，再用苹果菜单睡眠；约 90 秒后用电源键唤醒。',flush=True)
        print('亮屏后先等 60 秒。若未自动连接，只点一次网络；失败后等 15 秒再重试。',flush=True)
        print('连上后再等 30 秒，按 Ctrl-C，自动补快照并打包。最长记录 20 分钟。',flush=True)
        end=time.monotonic()+1200
        with (session/'driver-live.jsonl').open('w',encoding='utf-8') as out:
            while time.monotonic()<end:
                data={'observed':stamp(),**ring()}
                if out.tell()<32*1024*1024:out.write(json.dumps(data,ensure_ascii=False,default=str)+'\n');out.flush()
                for p,f,path in streams:
                    if path.stat().st_size>16*1024*1024 and p.poll() is None:p.terminate()
                time.sleep(2)
    except KeyboardInterrupt:pass
    finally:
        for p,f,path in streams:
            if p.poll() is None:p.terminate()
        for p,f,path in streams:
            try:p.wait(timeout=5)
            except subprocess.TimeoutExpired:p.kill();p.wait(timeout=5)
            f.close()
def main():
    if sys.platform!='darwin' or os.geteuid()!=0:raise ValueError('请在 macOS 用 sudo bash 抓日志.sh。')
    mode=sys.argv[1] if len(sys.argv)==2 else 'collect'
    if mode not in ('check','watch','collect'):raise ValueError('用法：sudo bash 抓日志.sh [check|watch|collect]')
    base=desktop()/'RZ616-SP7-Logs';session=base/('session-'+time.strftime('%Y%m%d-%H%M%S')+'-'+str(time.time_ns()));session.mkdir(parents=True)
    ok=snapshot(session/'before')
    save(session,'pmset-settings',['/usr/bin/pmset','-g','custom'])
    save(session,'pmset-scheduled',['/usr/bin/pmset','-g','sched'])
    save(session,'boot-time',['/usr/sbin/sysctl','kern.boottime'])
    if mode=='check':return 0 if ok else 1
    if mode=='watch' and ok:watch(session)
    snapshot(session/'after')
    save(session,'pmset-history',['/usr/bin/pmset','-g','log'],30)
    save(session,'kernel-history',['/usr/bin/log','show','--last','20m','--style','compact','--info','--debug','--predicate',PRED],35)
    bundle(base)
    return 0 if mode!='watch' or ok else 1
if __name__=='__main__':
    try:sys.exit(main())
    except Exception as e:print('停止：'+str(e),file=sys.stderr);sys.exit(1)
