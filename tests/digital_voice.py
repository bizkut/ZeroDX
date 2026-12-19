"""Replay DSDcc's 48 kHz discriminator recordings and controlled burst variants."""
import array
import pathlib
import random
import subprocess
import sys
import tempfile
import wave

cli, samples = sys.argv[1], pathlib.Path(sys.argv[2])


def run(mode, source, *options, reject=False):
    out = work / 'speech.wav'
    out.unlink(missing_ok=True)
    result = subprocess.run([cli, mode, source, out, *options], capture_output=True, text=True, check=False)
    if reject:
        assert result.returncode == 1 and not out.exists(), (result.stdout, result.stderr)
        assert 'no clear' in result.stderr, result.stderr
        return
    assert result.returncode == 0, result.stderr
    with wave.open(str(out), 'rb') as audio:
        assert audio.getframerate() == 8000 and audio.getsampwidth() == 2
        n = audio.getnchannels()
        pcm = array.array('h', audio.readframes(audio.getnframes()))
        if sys.byteorder != 'little':
            pcm.byteswap()
    assert max(map(abs, pcm)) > 100, 'no speech energy'
    return result.stdout, [pcm[i::n] for i in range(n)]


def capture(name, bursts):
    path = work / (name + '.wav')
    raw = array.array('h', [0] * 107)
    for burst in bursts:
        for dibit in burst:
            raw.extend([(3000, 10000, -4000, -11000)[dibit]] * 10)
    raw.extend([0] * 100)
    if sys.byteorder != 'little':
        raw.byteswap()
    with wave.open(str(path), 'wb') as output:
        output.setparams((1, 2, 48000, 0, 'NONE', 'not compressed'))
        output.writeframes(raw.tobytes())
    return path


def dibits(data):
    return [(b >> shift) & 3 for b in data for shift in (6, 4, 2, 0)]


def repeater_bursts():
    # The first complete TS2 voice sync in dmr_it_8.dis is centered at sample
    # 9908. Reuse two different superframes so swapped channels are observable.
    raw = array.array('h', (samples / 'dmr_it_8.dis').read_bytes())
    if sys.byteorder != 'little':
        raw.byteswap()
    result = []
    for i in range(6):
        for slot in (1, 2):
            start = 9908 - 660 + ((slot - 1) * 6 + i) * 2880
            data = [raw[j] + 600 for j in range(start, start + 1440, 10)]
            burst = [int(abs(y) > 7700) + 2 * int(y < 0) for y in data]
            # TACT Hamming(7,4) codeword for TS1 / TS2, other fields zero.
            burst[:12] = dibits(bytes.fromhex('000000' if slot == 1 else '080222'))
            result.append(burst)
    return result


with tempfile.TemporaryDirectory() as tmp:
    work = pathlib.Path(tmp)
    for index in ('1', '2'):
        report, (pcm,) = run('dstar', samples / f'dstar_f1zil_{index}.dis')
        assert len(pcm) >= 8000 and len(pcm) % 160 == 0, report
        if index == '1':
            assert 'F1ZIL' in report and 'F1NSR' in report and 'CQCQCQ' in report, report
            assert 'YANNICK ST RAPHAEL' in report, report
        else:
            assert 'ALBERTO' in report and 'CQCQCQ' in report, report
        print(report.splitlines()[0], len(pcm), 'samples')

    recording = samples / 'dmr_it_8.dis'
    report, (left, right) = run('dmr', recording)
    assert 'BS TS2 CC=4 SRC=2222223 TG=19535' in report, report
    assert not any(left) and len(right) > 8000, report
    print(report, len(right), 'samples')
    run('dmr', recording, '--slot', '1', reject=True)

    bursts = repeater_bursts()
    source = capture('both', bursts)
    report, (left, right) = run('dmr', source)
    assert 'BS TS1' in report and 'BS TS2' in report, report
    _, (one,) = run('dmr', source, '--slot', '1')
    _, (two,) = run('dmr', source, '--slot', '2')
    assert len(one) == len(two) == 2880 and one != two
    assert left[:2880] == one and not any(left[2880:])
    assert right[240:] == two and not any(right[:240]), 'TS2 should start 30 ms later'

    mobile = [b.copy() for b in bursts]
    mobile[0][66:90] = dibits(bytes.fromhex('7f7d5dd57dfd'))
    mobile[1::2] = [[0] * 144 for _ in range(6)]
    report, (left, right) = run('dmr', capture('mobile', mobile))
    assert 'DMR MS' in report and left == one and not any(right), report

    # Toggle EMB privacy with a valid QR(16,7,6) parity adjustment.
    private = [b.copy() for b in bursts]
    for b in private[2:]:
        for j, mask in zip([66, 67, 68, 69, 86, 87, 88, 89], dibits(bytes.fromhex('09c9'))):
            b[j] ^= mask
    run('dmr', capture('privacy', private), reject=True)

    # Same source/group, but LC service option 0x40 set, including valid
    # modulo-31 checksum and row/column parity. No EMB bit to rely on.
    protected_lc = dibits(bytes.fromhex('00110a0c1d1d47030f120f0650184d42'))
    for i in range(8):
        start = i // 2 * 16
        bursts[i + 2][70:86] = protected_lc[start:start + 16]
    run('dmr', capture('protected', bursts), reject=True)
    silence = work / 'silence.dis'
    silence.write_bytes(bytes(96000))
    noise = work / 'noise.dis'
    noise.write_bytes(random.Random(173).getrandbits(20 * 96000 * 8).to_bytes(20 * 96000, 'little'))
    for mode in ['dstar', 'dmr']:
        run(mode, silence, reject=True)
        run(mode, noise, reject=True)
