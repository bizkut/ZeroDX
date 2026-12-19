"""No device, receiver, or installed dumphfdl needed for native record tests."""
from pathlib import Path
import json
import math
import os
import struct
import subprocess
import sys
import wave

cli, app, out, sitor, dsc, selcal = sys.argv[1:]
root = Path(out)
root.mkdir(parents=True, exist_ok=True)
for generator, name in [(sitor,'navtex'),(dsc,'dsc'),(selcal,'selcal')]:
    subprocess.run([generator,root/(name+'.wav')],check=True)


def wav(name, samples):
    with wave.open(str(root/name),'wb') as file:
        file.setparams((1,2,12000,0,'NONE','not compressed'))
        file.writeframes(samples)


# DWD 50 baud, 450 Hz shift, ITA2 (prefix TEST plus CR and LF).
phase=0
samples=bytearray()
for code in [None,31,16,1,5,16,8,2,None]:
    bits=[True]*15 if code is None else [False]*2 + [bool(code & (1 << i)) for i in range(5) for _ in range(2)] + [True]*3
    for mark in bits:
        for _ in range(120):
            samples.extend(struct.pack('<h',round(9500*math.sin(phase))))
            phase=(phase+(1225 if mark else 775)*math.tau/12000)%math.tau
wav('marine.wav', samples)
wav('voice.wav',samples[:6000])
for name in ('dsc','selcal','navtex'):
    with wave.open(str(root/(name+'.wav')),'rb') as src:
        wav(name+'-cut.wav',src.readframes(src.getnframes()//2))


def data(lat,lon,flight):
    return {'hfdl':{'app':{'name':'dumphfdl','ver':'1.7.0'},'t':{'sec':1700000000,'usec':250000},'freq':8977000,
            'lpdu':{'err':False,'src':{'type':'Aircraft','id':45},'dst':{'type':'Ground station','id':3},
            'type':{'id':13,'name':'Unnumbered data'},'hfnpdu':{'err':False,'type':{'id':213,'name':'Frequency data'},
            'flight_id':flight,'pos':{'lat':lat,'lon':lon},'utc_time':{'hour':22,'min':13,'sec':20},'freq_data':[]}}}}


one=json.dumps(data(12.25,-34.5,'ZZ1234'))
two=json.dumps(data(23.25,89.0,'XX4321'))
invalid='\n'.join([one[:-4],one.replace('"err": false','"err": true'),json.dumps(data(121,40,'FA1234')),
                  json.dumps(data(1,None,'FA1234')),'x'*66000+one])
(root/'good.jsonl').write_text(one+'\n'+invalid+'\n'+one+'\n'+two)
(root/'broken.jsonl').write_text(invalid)
(root/'odd.cu8').write_bytes(bytes(101))
(root/'channel.cu8').write_bytes(bytes(2048))

for executable, flag in [(cli,'hf'),(app,'--hf')]:
    def run(mode,name,*opts,code=0):
        cmd=[executable,flag,mode,root/name,*opts]
        proc=subprocess.run(cmd,capture_output=True,text=True,timeout=5,env={**os.environ,'PATH':str(root/'missing')})
        assert proc.returncode==code,(cmd,proc.returncode,proc.stdout,proc.stderr)
        return proc
    for mode, needle in [('navtex','TEST NAVIGATION WARNING'),('dsc','Distress MMSI 366123456: flooding'),('selcal','AC-BD')]:
        valid=run(mode,mode+'.wav').stdout
        assert needle in valid and ('POS 366123456 47.50000 -122.50000' in valid)==(mode=='dsc'),valid
        assert not run(mode,mode+'-cut.wav',code=2).stdout
    nav=run('navtex','navtex.wav','--frequency-hz','516300','--start-ms','0')
    assert 'Nominal B1 slot A' in nav.stderr and 'ZCZC IA42' in nav.stdout and 'POS ' not in nav.stdout
    assert 'TEST NAVIGATION WARNING' in run('sitor-b','navtex.wav').stdout
    marine=run('marine-rtty','marine.wav','--frequency-hz','4582000','--start-ms','0')
    assert marine.stdout.strip()=='TEST' and 'DDK2' in marine.stderr,marine
    speech=run('volmet','voice.wav','--start-ms','1797552000000','--frequency-hz','5505000')
    assert 'Shannon' in speech.stderr and '3000 samples' in speech.stderr and not speech.stdout
    result=run('hfdl','good.jsonl').stdout
    assert result.count('POS ')==2 and 'POS ZZ1234 12.25000 -34.50000' in result and 'XX4321' in result,result
    assert not run('hfdl','broken.jsonl',code=2).stdout
    assert 'IQ pairs' in run('hfdl','odd.cu8','--iq-rate','20250','--frequency-hz','21931000',code=1).stderr
    assert 'dumphfdl' in run('hfdl','channel.cu8','--iq-rate','20250','--frequency-hz','21931000',code=1).stderr
    for args in [('hfdl','channel.cu8'),('hfdl','channel.cu8','--iq-rate','20250','--frequency-hz','21931001'),
                 ('hfdl','voice.wav'),('hfdl','good.jsonl','--iq-rate','20250'),('selcal','voice.wav','--tone','700'),
                 ('dsc','voice.wav','--iq-rate','12000'),('navtex','voice.wav','--listen')]:
        run(*args,code=1)
