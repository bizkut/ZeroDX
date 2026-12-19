"""Offline receiver fixtures: waveform -> PCM16 WAV -> both command entry points."""
import array
import math
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import wave

cli, app, output = sys.argv[1:]
root = Path(output)
root.mkdir(exist_ok=True, parents=True)


def write(name, pcm, rate=12000):
    samples = array.array('h', pcm)
    if sys.byteorder == 'big':
        samples.byteswap()
    with wave.open(str(root / name), 'wb') as f:
        f.setparams((1, 2, rate, 0, 'NONE', 'not compressed'))
        f.writeframes(samples.tobytes())


def run(*args, code=0, native=False):
    command = [app, '--hf'] if native else [cli, 'hf']
    result = subprocess.run(command + list(args), capture_output=True, timeout=8)
    assert result.returncode == code, (command, result.returncode, result.stderr, result.stdout)
    return result


def tone_stream(frequencies, rate=12000):
    phase = 0
    for hz, length in frequencies:
        for _ in range(length):
            yield round(10000 * math.sin(phase))
            phase = (phase + 2 * math.pi * hz / rate) % (2 * math.pi)


def teletype():
    # 24 kHz exercises the same rate conversion used by live audio sources.
    yield 2125, 2000
    for code in [31, 14, 23, 4, 10, 16, 16, 21, 4, 27, 16, 24, 24, 31, 8, 2]:
        yield 1955, 528
        for bit in range(5):
            yield 2125 if code & (1 << bit) else 1955, 528
        yield 2125, 792
    yield 2125, 1200


def bpsk(period):
    # ASCII Varicode CQ, separated by a pair of phase reversals.
    sign = 1
    index = 0
    for bit in '0'*32 + '101011010011101110100' + '1'*16:
        for k in range(period):
            shape = math.cos(math.pi*k/period) if bit == '0' else 1
            yield round(5000*sign*shape*math.cos(2*math.pi*index/12))
            index += 1
        if bit == '0':
            sign = -sign


def chart(rows, stop):
    for _ in range(600):
        yield 1500, 20
        yield 2300, 20
    for _ in range(20):
        yield 2300, 300
        yield 1500, 5700
    for y in range(rows):
        yield 2300, 300
        for x in range(15):
            yield 1500 + ((x + y//8) % 6) * 160, 380
    if stop:
        for i in range(1800):
            yield 2300 if i % 2 else 1500, round((i+1)*40/3)-round(i*40/3)


def dashes():
    for i in range(120000):
        t = i/12000
        dash = (t - 3.4) / 1.162
        level = 0
        if 0 <= dash < 4 and dash % 1 < 1/1.162:
            level = 10000 * 10 ** (-int(dash)/2)
        yield round(level * math.cos(2*math.pi*(699*t+0.25*t*t)))


def tags(path):
    data = path.read_bytes()
    assert data[:8] == b'\x89PNG\r\n\x1a\n'
    pos = 8
    fields = {}
    while pos < len(data):
        size, kind = struct.unpack_from('>I4s', data, pos)
        payload = data[pos+8:pos+8+size]
        if kind == b'iTXt':
            key, value = payload.split(b'\0', 1)
            fields[key.decode()] = value[4:].decode()
        if kind == b'IHDR':
            fields['size'] = struct.unpack_from('>II', payload)
        pos += 12 + size
    return fields


write('rtty.wav', tone_stream(teletype(), 24000), 24000)
for mode, period in [('psk31',384),('psk63',192),('psk125',96)]:
    write(mode+'.wav', bpsk(period))
    assert run(mode, root/(mode+'.wav')).stdout == b'CQ'
write('beacon.wav', dashes())
write('chart.wav', tone_stream(chart(96, True)))
write('cut.wav', tone_stream(chart(16, False)))
write('quiet.wav', [0]*24000)
for native in [False, True]:
    assert run('rtty', root/'rtty.wav', native=native).stdout == b'CQ RTTY 599\r\n'
    no_utc = run('beacon', root/'beacon.wav', '--frequency-hz', '14099300', native=native, code=2)
    assert not no_utc.stdout and b'UTC reference' in no_utc.stderr
    beacon = run('beacon', root/'beacon.wav', '--frequency-hz', '14099300', '--start-ms', '0', native=native)
    assert b'expected 4U1UN (schedule only)' in beacon.stdout and b'drift' in beacon.stdout
    for mode in ['psk31','psk63','psk125','rtty','sstv','fax']:
        assert not run(mode, root/'quiet.wav', native=native, code=2).stdout
    run('psk31', root/'quiet.wav', '--stop-bits', '1', code=1, native=native)
    run('sstv', root/'quiet.wav', '--reverse', code=1, native=native)
    run('rtty', root/'quiet.wav', '--tone', '170', code=1, native=native)
    for name, complete, rows in [('chart.wav', True, 96), ('cut.wav', False, 16)]:
        with tempfile.TemporaryDirectory() as folder:
            args = ('fax', root/name, '--frequency-hz', '8039500', '--images', folder, '--start-ms','1700000000000')
            run(*args, native=native, code=0 if complete else 2)
            path, = Path(folder).glob('*.png')
            meta = tags(path)
            assert meta['Status'] == ('complete' if complete else 'partial'), meta
            assert meta['Source'] == name and meta['size'] == (1810, rows) and meta['USB_Hz'] == '8039500', meta
            assert meta['Clock'] == 'UTC' and int(meta['StartTick12000']) > 1700000000000*12, meta
            original = path.read_bytes()
            run(*args, native=native, code=1)
            assert path.read_bytes() == original, 'image overwritten'
