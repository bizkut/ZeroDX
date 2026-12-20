"""Local SpyServer 2.0 peer; no public server or real-time sample pacing."""
import socket
import struct
import subprocess
import sys
from iq_signal import ft4_iq

VERSION = 0x020006a4
FREQUENCY = 14_080_000
RATE = 12_000


def words(*values):
    return struct.pack(f'<{len(values)}I', *values)


def message(kind, body, stream=0, seq=0, gain=0):
    return words(VERSION, kind | (gain << 16), stream, seq, len(body)) + body


def command(stream):
    kind, size = struct.unpack('<2I', stream.read(8))
    assert size <= 256, size
    body = stream.read(size)
    assert len(body) == size
    return kind, body


def sync(restricted=False, tuned=False, control=0, gain=0):
    center = FREQUENCY if tuned else 14_068_000
    upper = 14_070_000 if restricted else 14_080_000
    return message(1, words(control, gain, 14_068_000, center, 14_068_000,
                            14_060_000, upper, 14_060_000, upper))


def iq(seq, count):
    # Signed 16-bit IQ with nonzero gain flags in the message-type word.
    return message(101, bytes(4 * count), stream=1, seq=seq, gain=6)


def exchange(conn, case):
    conn.settimeout(5)
    with conn.makefile('rb') as stream:
        kind, hello = command(stream)
        assert kind == 0 and hello == words(VERSION) + b'ZeroDX'
        # Stage 4 gives 12 kHz; stage 5 is too narrow. The device range includes the dial.
        # 'airspyone': an Airspy One (device 1, gain index 0-21) we control, at gain 5.
        # 'edge': a server we control whose range stops below the dial; like
        # SpyServer it ignores the centre and never confirms it.
        one = case == 'airspyone'
        setup = message(0, words(1 if one else 2, 1, 192_000, 192_000, 5, 0, 21 if one else 0, 500_000,
                                 30_000_000, 12 if one else 16, 1, 0)) + \
            sync(restricted=case in ('restricted', 'edge'), control=int(one or case == 'edge'), gain=5 if one else 0)
        conn.sendall(setup[:7])
        conn.sendall(setup[7:])
        if case == 'restricted':
            assert stream.read(1) == b'', 'client sent configuration outside the tuning window'
            return

        # Airspy One: device gain 2/3 of 21, digital gain 4 stages x 3.01 dB + 7 dB headroom.
        gains = [(2, 14), (103, 19)] if one else []
        for setting, value in [(0, 1), (101, FREQUENCY), (102, 4), *gains, (100, 2), (1, 1)]:
            assert command(stream) == (2, words(setting, value)), (setting, value)
        if case in ('unconfirmed', 'edge'):
            conn.sendall(sync(restricted=case == 'edge', control=int(case == 'edge')) + iq(71, 1) * 65)
            return
        if case == 'oversized':
            conn.sendall(words(VERSION, 101, 1, 71, (1 << 20) + 1))
            return

        if case in ('decode', 'airspyone'):
            conn.sendall(sync(tuned=True, control=int(one), gain=14 if one else 0))
            if one:  # 50 ms already at about -18 dBFS: one calibration block, then the slot.
                conn.sendall(message(101, words(*[0x0ae10ae1] * 600), 1, 900))
            data = ft4_iq(sys.argv[3], True)
            for offset in range(0, len(data), 16384):
                conn.sendall(message(101, data[offset:offset + 16384], 1, offset // 16384))
            if one:  # Digital-gain calibration may follow; then the server's own gain comes back.
                while (cmd := command(stream))[1][:4] == words(103):
                    pass
                assert cmd == (2, words(2, 5)), ('server gain not restored', cmd)
            return
        # A queued pre-tune sync is not confirmation. Supply a later matching sync,
        # one short stale block and a gap, then more than two complete FT8 periods.
        conn.sendall(sync() + iq(69, 1024) + sync(tuned=True) + iq(70, 1024))
        try:
            for seq, first in enumerate(range(0, RATE * 35, 4096), 72):
                conn.sendall(iq(seq, min(4096, RATE * 35 - first)))
        except (BrokenPipeError, ConnectionResetError):
            pass  # The client may finish its slot before every block is queued.


for case in ['restricted', 'unconfirmed', 'oversized', 'valid', 'edge', 'decode', 'airspyone']:
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.listen(1)
        listener.settimeout(5)
        port = str(listener.getsockname()[1])
        args = ([sys.argv[2], 'spy', port] if case in ('decode', 'airspyone') else
                [sys.argv[1], 'spy', '127.0.0.1', '--port', port,
                 '--frequency-hz', str(FREQUENCY), '--slots', '1'])
        with subprocess.Popen(args,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as proc:
            try:
                conn, _ = listener.accept()
                with conn:
                    exchange(conn, case)
                    out, err = proc.communicate(timeout=8)
            finally:
                if proc.poll() is None:
                    proc.kill()
    if case in ('decode', 'airspyone'):
        assert proc.returncode == 0 and out.strip() == 'CQ K1ABC FN42 14081250', (case, out, err)
        continue
    assert not out, out
    if case == 'valid':
        assert proc.returncode == 0 and err.count('slot_ms=') == 1 and 'messages=0' in err, err
    else:
        diagnostic = {'restricted': 'restricted', 'unconfirmed': 'confirm', 'oversized': 'oversized',
                      'edge': 'SpyServer tunes only 14.060-14.070 MHz'}[case]
        assert proc.returncode == 1 and diagnostic in err and 'slot_ms=' not in err, err
    if case == 'restricted':  # the live window reaches the caller before the refusal
        assert 'tuning window 14060000-14070000 Hz' in err, err
