"""Exercise the actual file decoders, independently of any attached hardware."""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import wave

cli, app, work, samples, m17, *generators = sys.argv[1:]
work = Path(work)
work.mkdir(parents=True, exist_ok=True)
for exe in generators:
    name = Path(exe).name.split('wide-')[-1]
    suffix = 'wav' if name in ('aprs','acars') else 'cu8' if name in ('adsb','ism') else 'dis'
    outputs = [work/f'{name}.{suffix}']
    if name=='analog':
        outputs = [work/f'{kind}.cu8' for kind in ['wfm','am','nfm']]
    if name=='ism':
        outputs.append(work/'wh1080.cu8')
    subprocess.run([exe,*outputs],check=True,timeout=15)
for kind in ('voice','mixed','encrypted','data','bad-crc'):
    subprocess.run([m17,kind,work/f'm17-{kind}.wav'],check=True)
for mode,filename in [('dmr','dmr_it_8.dis'),('dstar','dstar_f1zil_1.dis'),('ysf','ysf_f5zoo.dis')]:
    path = work/f'{mode}.dis'
    path.unlink(missing_ok=True)
    path.symlink_to(Path(samples)/filename)

# Synthetic native dumpvdl2 v2.7.0 export; no aircraft location in plain ACARS.
msg = dict(err=False,crc_ok=True,more=False,reassembly='skipped',reg='.N000ZZ',mode='2',label='H1',
           blk_id='1',ack='!',flight='ZD0001',msg_num='Z00',msg_num_seq='A',msg_text=' OFFLINE VDL2 TEST')
frame = dict(src=dict(addr='F00001',type='Aircraft',status='Airborne'),dst=dict(addr='10B000',type='Ground station'),
             cr='Command',frame_type='I',rseq=0,sseq=0,poll=False,acars=msg)
record = dict(vdl2=dict(app=dict(name='dumpvdl2',ver='2.7.0'),t=dict(sec=1700000000,usec=600),freq=136975000,
                        burst_len_octets=70,hdr_bits_fixed=0,octets_corrected_by_fec=0,idx=0,avlc=frame))
line=json.dumps(record)
(work/'vdl2.jsonl').write_text(line+'\n'+line+'\n')
msg['more']=True
(work/'incomplete.jsonl').write_text(json.dumps(record))
msg['crc_ok']=False
(work/'bad.jsonl').write_text(json.dumps(record)+'\n'+line[:-4]+'\n')
(work/'odd.cu8').write_bytes(b'123')
(work/'odd.dis').write_bytes(b'123')
(work/'noise.dis').write_bytes(bytes(48000))
with wave.open(str(work/'aprs.wav'),'rb') as stream:
    assert stream.getframerate()==12000
    pcm=stream.readframes(stream.getnframes()//2)
with wave.open(str(work/'cut.wav'),'wb') as stream:
    stream.setparams((1,2,12000,0,'NONE','uncompressed'))
    stream.writeframes(pcm)

for executable, flag in [(cli,'hf'),(app,'--hf')]:
    def run(mode,filename,*args,code=0):
        result=subprocess.run([executable,flag,mode,work/filename,*map(str,args)],capture_output=True,
                              text=True,timeout=12,env={**os.environ,'PATH':str(work/'no-helpers')})
        assert result.returncode==code,(mode,filename,result.returncode,result.stderr,result.stdout[:400])
        if code:
            assert not result.stdout,(mode,result.stdout[:500])
        return result
    def iq(mode,rate,hz,*args,filename=None,code=0):
        return run(mode,filename or mode+'.cu8','--iq-rate',rate,'--frequency-hz',hz,*args,code=code)
    def audio(result):
        m=re.search(r'Audio: (\d+) samples at 12000 Hz; peak=(\d+)',result.stderr)
        assert m and int(m[1])>0 and int(m[2])>100,result.stderr
        return int(m[1])
    audio(iq('am',48000,121500000))
    audio(iq('nfm',48000,145000000))
    for us in (50,75):
        fm=iq('wfm',240000,99100000,'--deemphasis',us)
        audio(fm)
        assert 'PS=ZERODXFM' in fm.stdout and 'POS ' not in fm.stdout
    for mode,hz,rate in [('wfm',99100000,192000),('am',121500000,12000),('nfm',145000000,24000),
                          ('wfm',14074000,240000),('adsb',1090000000,240000),('adsb',900000000,2000000),
                          ('ism',433920000,240000),('ism',14074000,250000)]:
        iq(mode,rate,hz,code=1)
    iq('am',48000,121500000,filename='odd.cu8',code=1)
    run('adsb','aprs.wav','--frequency-hz',1090000000,'--iq-rate',2000000,code=1)
    ads=iq('adsb',2000000,1090000000).stdout
    assert 'KLM1023' in ads and ads.count('POS ')==1 and '52.25720 3.91937' in ads,ads
    sensor=iq('ism',250000,433920000).stdout
    assert 'temperature=-7.6 C' in sensor and 'humidity=81%' in sensor and 'POS ' not in sensor,sensor
    for center in (868100000,868140000,868350000,868500000):
        weather=iq('ism',250000,center,filename='wh1080.cu8').stdout
        assert weather.count('WH1080')==2 and 'gust=8.50 m/s' in weather and 'humidity=74%' in weather,weather
    for center in (868099999,868500001):
        iq('ism',250000,center,filename='wh1080.cu8',code=1)
    assert not iq('ism',250000,433920000,filename='wh1080.cu8',code=2).stdout
    aprs=run('aprs','aprs.wav').stdout
    assert 'ZeroDX APRS bench' in aprs and '47.50000 -122.50000' in aprs,aprs
    run('aprs','cut.wav',code=2)
    acars=run('acars','acars.wav').stdout
    assert 'N12345' in acars and 'ZZ1234' in acars and '\tPOS ' not in acars,acars
    run('acars','acars.wav','--frequency-hz',14074000,code=1)
    ais=run('ais','ais.dis').stdout
    assert ais.count('\tPOS ')==7 and ais.count('\tAIS\t')==8,ais
    sonde=run('rs41','rs41.dis').stdout
    assert sonde.count('POS V1234567')==2 and '24567' in sonde and '2024-02-04' in sonde,sonde
    run('rs41','rs41.dis','--frequency-hz',433920000,code=1)
    for mode,needle in [('pocsag','PAGER TEST 42'),('flex','ZERODX FLEX SYNTHETIC'),('ysf','F5ZOO-R1')]:
        result=run(mode,mode+'.dis')
        assert needle in result.stdout and 'POS ' not in result.stdout and 'Audio:' not in result.stderr
    for mode in ('ais','rs41','pocsag','flex','ysf','dmr','dstar','m17'):
        run(mode,'aprs.wav',code=1)
        run(mode,'odd.dis',code=1)
        run(mode,'noise.dis',code=2)
    dmr=run('dmr','dmr.dis','--slot','2')
    assert 'TS2' in dmr.stdout and 'TG=19535' in dmr.stdout and audio(dmr)>12000
    run('dmr','dmr.dis','--slot','1',code=2)
    dstar=run('dstar','dstar.dis')
    assert 'F1ZIL' in dstar.stdout and audio(dstar)>12000
    for kind in ('voice','mixed'):
        speech=run('m17',f'm17-{kind}.wav')
        assert 'N0CALL' in speech.stdout and audio(speech)==5760,speech.stderr
    for kind in ('encrypted','bad-crc','data'):
        run('m17',f'm17-{kind}.wav',code=2)
    run('ysf','ysf.dis','--listen',code=1)
    run('vdl2','vdl2.jsonl','--iq-rate',105000,code=1)
    assert 'OFFLINE VDL2 TEST' in run('vdl2','vdl2.jsonl').stdout
    run('vdl2','bad.jsonl',code=2)
    incomplete=run('vdl2','incomplete.jsonl').stdout
    assert 'payload unavailable' in incomplete and 'OFFLINE' not in incomplete and 'POS ' not in incomplete
    assert 'dumpvdl2' in iq('vdl2',105000,136975000,filename='am.cu8',code=1).stderr
    iq('vdl2',105001,136975000,filename='am.cu8',code=1)
