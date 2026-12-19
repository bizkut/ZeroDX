"""Check headless rendering, listening and capture without claiming an audio device."""
import json
import math
import os
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

cli, ft4 = sys.argv[1:]


def run(*args, fail=False):
    proc = subprocess.run([cli, *args], capture_output=True, text=True, timeout=12,
                          env=dict(os.environ, SDL_VIDEODRIVER='dummy', SDL_AUDIODRIVER='dummy'))
    assert proc.returncode == int(fail), (proc.args, proc.stdout, proc.stderr)
    return proc


def wav(path, frames):
    with wave.open(str(path), 'wb') as w:
        w.setparams((1, 2, 12000, 0, 'NONE', 'not compressed'))
        w.writeframes(frames)


with tempfile.TemporaryDirectory() as tmp:
    root = Path(tmp)
    with wave.open(ft4, 'rb') as w:
        slot = w.readframes(w.getnframes())
    source, recent, image = root / 'input.wav', root / 'recent.wav', root / 'scope.png'
    # A non-ms-aligned tail forces preservation of the sub-ms sample count.
    pcm = slot * 10 + bytes(2 * 437)
    wav(source, pcm)
    first = run('replay', source, '--mode', 'ft4', '--export', recent, '--scope', image,
                '--volume', '0', '--filter', '100:300')
    assert first.stdout.count('CQ K1ABC FN42') == 10, first
    assert struct.unpack('>II', image.read_bytes()[16:24]) == (320, 170)
    with wave.open(str(recent), 'rb') as w:
        assert w.getnframes() == 720000 and w.readframes(720000) == pcm[-1440000:]
    saved = recent.read_bytes()
    assert b'UTC_ms=15036 tick=180437' in saved
    replay = run('replay', recent, '--mode', 'ft4')
    assert replay.stdout.splitlines() == first.stdout.splitlines()[3:], replay
    run('replay', source, '--export', recent, fail=True)
    assert recent.read_bytes() == saved

    # Known Morse text with 60 ms dits and no UTC slot constraints.
    tone = b''.join(struct.pack('<h', round(9000 * math.sin(math.tau * 800 * i / 12000))) for i in range(720))
    dit_gap = bytes(len(tone))
    morse = (dit_gap * 3).join(dit_gap.join(tone * (3 if c == '-' else 1) for c in ch)
                               for ch in ['...', '---', '...'])
    wav(source, morse)
    heard = run('replay', source, '--mode', 'cw', '--tone', '800', '--monitor', '--volume', '0')
    assert heard.stdout.strip() == 'SOS', heard

    raw = root / 'raw.cu8'
    raw.write_bytes(bytes(range(256)) * 123)
    stem = root / 'saved'
    args = ['iq', raw, '--rate', '12000', '--start-ms', '1704067200000', '--frequency-hz', '14080000',
            '--mode', 'ft4', '--iq-seconds', '1', '--sigmf', stem]
    run(*args)
    data = stem.with_suffix('.sigmf-data')
    assert data.read_bytes() == raw.read_bytes()[-24000:]
    doc = json.loads(stem.with_suffix('.sigmf-meta').read_text())
    assert doc['global']['core:sample_rate'] == 12000 and doc['global']['core:datatype'] == 'cu8'
    assert doc['captures'][0]['core:frequency'] == 14080000
    assert doc['captures'][0]['core:datetime'] == '2024-01-01T00:00:00.312000000Z', doc
    run(*args, fail=True)
    assert data.read_bytes() == raw.read_bytes()[-24000:]
    run('iq', raw, '--rate', '12000', '--sigmf', stem, fail=True)
    run('iq', raw, '--rate', '2400000', '--sigmf', stem, '--iq-seconds', '60', fail=True)
    run('replay', source, '--filter', '1200:700', fail=True)
