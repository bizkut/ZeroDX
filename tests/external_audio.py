"""Optional, local-only smoke tests for the external recordings in PLAN.md."""
import hashlib
from pathlib import Path
import subprocess
import sys
import tempfile
import wave

cli, ffmpeg, directory, js8_check = sys.argv[1:]


def run(mode, filename, digest, duration):
    source = Path(directory) / filename
    if hashlib.sha256(source.read_bytes()).hexdigest() != digest:
        raise ValueError(f'unexpected recording: {source}')
    # Complete the last slot with silence. Never apply this to a live stream.
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / 'normalized.wav'
        subprocess.run([ffmpeg, '-v', 'error', '-i', source, '-ac', '1', '-ar', '12000',
                        '-af', f'apad=whole_dur={duration}', '-c:a', 'pcm_s16le', '-bitexact', path], check=True)
        if mode == 'js8':
            raw = path.with_suffix('.raw')
            with wave.open(str(path), 'rb') as audio:
                raw.write_bytes(audio.readframes(audio.getnframes()))
            subprocess.run([js8_check, raw], check=True)
        result = subprocess.run([cli, 'replay', path, '--mode', mode], check=True,
                                stdout=subprocess.PIPE, text=True)
    return [line.split('\t', 4) for line in result.stdout.splitlines()]


ft4 = run('ft4', 'ft4.wav', 'd9e91fa04ba138a7b9f41b4103823c77ca1c3a9775101f6b14d60935bcd3813b', 7.5)
# WSJT-X 2.6.1 jt9 -5 -w 0 -d 3 -L 50 -H 3200, same padded file.
reference = {
    'N1TRK N4FKH 569 VA': 296, 'N1TRK KB7RUQ RR73': 422,
    'CQ RU AB5XS EM12': 560, 'NZ7P WA7JAY 589 CA': 727,
    'KB0VHA KA1YQC R 539 MA': 1148, 'CQ RU N9OY EN43': 1640,
    'K1JT WB4HXE 559 GA': 1910, 'VE3LON K7RL R 549 WA': 2067,
    'WD9IGY KX1X 73': 2310, 'W7BOB KJ7G RR73': 2413,
    'NI6G W7DRW 569 AZ': 2566, 'K4SQC VE3RX RR73': 2725,
    'CQ RU W1QA FN32': 2813, 'CQ RU WS4WW FM17': 2995,
    'HB9BUN KG4W R 549 VA': 3158, 'W9JA PY2APK RRR': 520,
    'AC6BW KR9A R 559 WI': 2299, 'CQ RU W0FRC DM79': 2560,
}
heard = set()
for timestamp, mode, hz, dt, message in ft4:
    assert message in reference and abs(float(hz) - reference[message]) < 11, (hz, message)
    assert message not in heard, message
    heard.add(message)
assert len(heard) >= 14 and {'CQ RU W1QA FN32', 'WD9IGY KX1X 73', 'KB0VHA KA1YQC R 539 MA',
                             'HB9BUN KG4W R 549 VA'} <= heard, heard
print('FT4:', len(heard), 'of', len(reference), 'reference messages. Missed:', sorted(reference.keys() - heard))

js8 = run('js8', 'js8.mp3', '7ed7ec6ae26f3c1312052297c210a3afffa0c861e3d1c9cefc982d3cf5bfaf2e', 135)
# Compare the original recording's comment, not generated modem output. The
# recording starts mid-message, so don't claim a verified header or trailer.
body = ('FOR GOD SO LOVED THE WORLD IN THIS WAY; HE GAVE HIS ONE AND ONLY SON, '
        'SO THAT EVERYONE WHO BELIEVES IN HIM WILL NOT PERISH BUT HAVE ETERNAL LIFE. {5}')
assert len(js8) == 1 and js8[0][0] == '120000' and body in js8[0][4], js8
assert 1380 < float(js8[0][2]) < 1410, js8
print('JS8:', js8[0][4])
