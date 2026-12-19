"""Offline MSVC build/test. Never opens a device, installs, elevates or starts RF."""
# Modified 2026-12-19: check station arguments, router selection and the v2 acknowledgement.
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess
import tempfile
import shutil

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--mutations', action='store_true')
    parser.add_argument('--vc-root', type=Path, required=True, help='MSVC version directory containing include and lib/x64')
    parser.add_argument('--sdk-root', type=Path, required=True, help='Windows Kits/10 directory')
    parser.add_argument('--sdk-version', default='10.0.19041.0')
    args = parser.parse_args()
    source = Path(__file__).resolve().parent
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    vc = args.vc_root.resolve()
    sdk = args.sdk_root.resolve()
    version = args.sdk_version
    compiler = vc / 'bin/Hostx64/x64/cl.exe'
    env = os.environ.copy()
    env['VSLANG'] = '1033'
    env['PATH'] = str(compiler.parent) + os.pathsep + env['PATH']
    env['INCLUDE'] = os.pathsep.join(map(str, [vc/'include'] + [sdk/'Include'/version/d for d in ('ucrt','shared','um')]))
    env['LIB'] = os.pathsep.join(map(str, [vc/'lib/x64'] + [sdk/'Lib'/version/d/'x64' for d in ('ucrt','um')]))
    files = ['CMakeLists.txt','build_mt7925.py','winawdl_mt7925.cpp','mt7925_codec.h','mt7925_device.h','mt7925_bridge.h','mt7925_rx_diagnostics.h','mt7925_shutdown.h','mt7925_txpower.h','tests/mt7925_txpower_test.cpp','pipe_server.h','radio_link.h','frame_capture.h','tests/frame_capture_test.cpp','tests/mt7925_bridge_test.cpp','tests/pipe_server_test.cpp']
    files += ['mt7925_txs.h','tests/mt7925_txs_test.cpp']
    files += ['mt7925_station.h','tests/mt7925_station_test.cpp']
    files += ['mt7925_wlan.h','../driver/mt7925/managed/authorization.h']
    hashes = {f:hashlib.sha256((source/f).read_bytes()).hexdigest() for f in files}
    report = {'source_sha256':hashes,'compiler':str(compiler),'sdk':version,'commands':[], 'hardware_access':False}
    def run(cmd, cwd):
        result = subprocess.run(list(map(str,cmd)), cwd=cwd, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=90)
        report['commands'].append({'argv':list(map(str,cmd)),'exit_code':result.returncode,'output':result.stdout.decode('utf-8','replace')})
        print(report['commands'][-1]['output'],flush=True)
        if result.returncode:raise RuntimeError('build/test command failed')
    try:
        with tempfile.TemporaryDirectory(prefix='mt7925-usermode-') as temp:
            for filename in ('winawdl_mt7925.cpp','tests/mt7925_bridge_test.cpp','tests/pipe_server_test.cpp','tests/frame_capture_test.cpp','tests/mt7925_txpower_test.cpp','tests/mt7925_txs_test.cpp','tests/mt7925_station_test.cpp'):
                target=out/(Path(filename).stem+'.exe')
                run([compiler,'/nologo','/std:c++20','/EHsc','/W4','/WX','/MT','/utf-8','/I'+str(source),'/Fe:'+str(target),'/Fo:'+str(Path(temp)/(target.stem+'.obj')),source/filename,
                    '/link','setupapi.lib','bcrypt.lib','iphlpapi.lib','wlanapi.lib'],temp)
                run([target,'--help'] if filename=='winawdl_mt7925.cpp' else [target],temp)
            # Omit --run and all hardware inputs even when testing argument rejection.
            for flags, missing in [([], '--fixed-channel'), (['--fixed-channel'], '--seconds')]:
                cmd = [str(out/'winawdl_mt7925.exe'), '--station-context', *flags]
                trial = subprocess.run(cmd, cwd=temp, env=env, capture_output=True, text=True, timeout=5)
                if trial.returncode != 1 or '--station-context requires '+missing not in trial.stderr:
                    raise RuntimeError('missing required station argument accepted: '+missing)
            report['station_argument_checks'] = 2
            station = ['--station-context', '--fixed-channel', '--seconds', '60']
            for flags, name, expected in [([], 'Test', 'requires --station-context'), (station, '', 'requires AWDL_ROUTER_SSID'),
                    (station, 'é'*17, 'requires AWDL_ROUTER_SSID'), (station, 'é'*16, 'explicit --run'),
                    (station+['--match-5ghz'], 'Test', 'requires --check-router and --channel 6'),
                    (station+['--match-5ghz','--channel','44'], 'Test', 'requires --check-router and --channel 6'),
                    (station+['--check-router'], 'Test', 'duplicate --check-router')]:
                cmd = [str(out/'winawdl_mt7925.exe'), '--check-router', *flags]
                trial = subprocess.run(cmd, cwd=temp, env={**env, 'AWDL_ROUTER_SSID': name}, capture_output=True, timeout=5)
                if trial.returncode != 1 or expected.encode() not in trial.stderr:
                    raise RuntimeError('router argument check failed: '+expected)
                report['station_argument_checks'] += 1
            report['managed_station_argument_checks'] = 0
            for flags in (['--channel', '149'], ['--run', '--channel', '6'],
                          ['--run', '--channel', '149', '--country', 'BR']):
                cmd = [str(out/'winawdl_mt7925.exe'), '--managed-station', *flags]
                trial = subprocess.run(cmd, cwd=temp, env=env, capture_output=True, text=True, timeout=5)
                if trial.returncode != 1 or '--managed-station requires --run and channel 44 or 149' not in trial.stderr:
                    raise RuntimeError('unsafe managed station arguments accepted')
                report['managed_station_argument_checks'] += 1
            for flags in ([], ['--seconds','0'], ['--seconds','601'], ['--seconds','60','--run']):
                trial = subprocess.run([str(out/'winawdl_mt7925.exe'), '--watch-windows-station', *flags],
                    cwd=temp, env=env, capture_output=True, text=True, timeout=5)
                if trial.returncode != 1 or '--watch-windows-station requires only --seconds' not in trial.stderr:
                    raise RuntimeError('invalid WLAN watcher arguments accepted')
                report['managed_station_argument_checks'] += 1
            if args.mutations:
                mutations = [
                    ('source-identity','mt7925_bridge.h','if(!identity_ || !std::equal(source_.begin(),source_.end(),input.begin()+26))','if(false)'),
                    ('channel-confirmation','mt7925_bridge.h','if(r.primary!=ch || r.center!=ch || r.width!=20)throw std::runtime_error("channel was not applied");','if(!r.ready)throw std::runtime_error("channel was not applied");'),
                    ('bssid-filter','mt7925_bridge.h','!std::equal(bssid_.begin(),bssid_.end(),frame.begin()+16)','std::equal(bssid_.begin(),bssid_.end(),frame.begin()+16)'),
                    ('reply-ready','mt7925_codec.h','if(r.ready && (!r.attempted','if(!r.ready && (!r.attempted'),
                    ('firmware-hash','mt7925_device.h','if(actual!=expected)','if(actual!=expected && false)'),
                    ('link-reserved','mt7925_bridge.h','if(h.reserved || h.length>RADIO_LINK_MAX_PAYLOAD ||','if(h.length>RADIO_LINK_MAX_PAYLOAD ||'),
                    ('firmware-address','mt7925_bridge.h','retry(Address,address_request(p,station_context_),-3);','retry(Status,{},-3);'),
                    ('station-channel','mt7925_bridge.h','if(reply.primary!=primary_ || reply.center!=primary_ || reply.width!=20)','if(reply.width!=20)'),
                    ('fixed-trial-channel','mt7925_bridge.h','if(fixed_channel_ && ch!=primary_)','if(fixed_channel_ && false)'),
                    ('router-ack','mt7925_bridge.h','check_station=identity_;','check_station=true;'),
                    ('router-fallback','mt7925_bridge.h','if(found==44 || found==149)primary_=found;','if(found)primary_=found;'),
                    ('router-ssid','mt7925_station.h','if(matched || !std::equal(value.begin(),value.end(),ssid.begin(),ssid.end()))','if(matched)'),
                ]
                outcomes=[]
                for name,file,old,new in mutations:
                    copy=Path(temp)/name;copy.mkdir()
                    for f in files:
                        target=copy/f;target.parent.mkdir(parents=True,exist_ok=True);shutil.copyfile(source/f,target)
                    target=copy/file;code=target.read_text(encoding='utf-8')
                    if code.count(old)!=1:raise RuntimeError('mutation anchor mismatch '+name)
                    target.write_text(code.replace(old,new),encoding='utf-8')
                    binary=copy/'test.exe'
                    cmd=[compiler,'/nologo','/std:c++20','/EHsc','/W4','/WX','/MT','/utf-8','/I'+str(copy),'/Fe:'+str(binary),'/Fo:'+str(copy/'test.obj'),copy/'tests/mt7925_bridge_test.cpp','/link','setupapi.lib','bcrypt.lib']
                    compiled=subprocess.run(list(map(str,cmd)),cwd=copy,env=env,capture_output=True,timeout=60)
                    result={'name':name,'compile_exit':compiled.returncode,'compile_output':compiled.stdout.decode('utf-8','replace')+compiled.stderr.decode('utf-8','replace')}
                    if compiled.returncode:result['outcome']='unviable'
                    else:
                        try:
                            tested=subprocess.run([str(binary)],cwd=copy,capture_output=True,timeout=20)
                            result.update(exit_code=tested.returncode,output=tested.stdout.decode('utf-8','replace'))
                            result['outcome']='caught' if tested.returncode==1 and 'FAIL ' in result['output'] else ('missed' if tested.returncode==0 else 'unviable')
                        except subprocess.TimeoutExpired:result['outcome']='timeout'
                    outcomes.append(result);print(name,result['outcome'],flush=True)
                report['mutations']=outcomes
                report['mutation_counts']={k:sum(r['outcome']==k for r in outcomes) for k in ('caught','missed','unviable','timeout')}
                if any(r['outcome']!='caught' for r in outcomes):raise RuntimeError('mutation requires triage')
        if hashes != {f:hashlib.sha256((source/f).read_bytes()).hexdigest() for f in files}:raise RuntimeError('source changed during verification')
        report['artifacts']={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in out.glob('*.exe')}
        report['success']=True
    finally:
        (out/'verification.json').write_text(json.dumps(report,indent=2),encoding='utf-8')

if __name__=='__main__':main()
