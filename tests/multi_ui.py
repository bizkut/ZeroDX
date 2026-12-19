"""Drive the simulator against a local SpyServer protocol peer, not public RF."""
import json
from pathlib import Path
import select
import socket
import sqlite3
import struct
import subprocess
import sys
import tempfile
import time

app, output, capture = sys.argv[1:]
shots = Path(output)
shots.mkdir(parents=True, exist_ok=True)


def words(*values):
    return struct.pack(f'<{len(values)}I', *values)


def packet(kind, body, stream=0, seq=0):
    return words(0x020006a4, kind, stream, seq, len(body)) + body


def sync(center):
    return packet(1, words(1, 0, center, center, center, 0, 30000000, 0, 30000000))


def serve(conn):
    conn.settimeout(5)
    with conn.makefile('rb') as f:
        assert f.read(18) == words(0, 10, 0x020006a4) + b'ZeroDX'
        conn.sendall(packet(0, words(2, 1, 768000, 660000, 6, 0, 0, 0, 30000000, 16, 0, 1)) + sync(7100000))
        for setting, value in [(0, 1), (101, 14086000), (102, 4), (100, 1), (1, 1)]:
            assert f.read(16) == words(2, 8, setting, value)
        # Stale, unconfirmed IQ must not establish the clock or sequence.
        conn.sendall(packet(100, bytes(960), 1, 400) + sync(14086000))
        with open(capture, 'rb') as source:
            body = source.read(7500 * 96)
        # The live decoder uses arrival of the first block as its UTC anchor.
        # Start at the next FT4 boundary with time for the FIR tail to drain.
        start = time.time_ns() // 1000000 - 10
        pad = (-start) % 7500
        if pad < 100:
            pad += 7500
        data = bytes([128]) * (pad * 96) + body
        try:
            for seq, off in enumerate(range(0, len(data), 960)):
                conn.sendall(packet(100, data[off:off+960], 1, seq))
                if seq % 10 == 0:
                    time.sleep(.005)
            # Keep delivering live packets while the device decodes. A silent
            # socket would block the receive loop before it can publish results.
            for _ in range(250):
                if select.select([conn], [], [], .02)[0]:
                    assert f.read(1) == b'', 'unexpected command during stop'
                    break
                seq += 1
                conn.sendall(packet(100, bytes([128]) * 1920, 1, seq))
            else:
                raise AssertionError('stop did not release receiver')
        except (BrokenPipeError, ConnectionResetError):
            # The UI may close with some trailing silence still buffered.
            # Child exit and the persisted FT4 result below are both required.
            return


with tempfile.TemporaryDirectory() as state, socket.socket() as listener:
    listener.bind(('127.0.0.1', 0))
    listener.listen(1)
    listener.settimeout(6)
    Path(state, 'receivers.json').write_text(json.dumps([
        dict(source='kiwi', host='127.0.0.1', id='narrow'),
        dict(source='spy', host='127.0.0.1', name='Local 20 m IQ', id='bench', port=listener.getsockname()[1])]))
    with subprocess.Popen([app, state, shots]) as child:
        try:
            conn, _ = listener.accept()
            with conn:
                serve(conn)
            assert child.wait(timeout=5) == 0
        finally:
            if child.poll() is None:
                child.kill()
    with sqlite3.connect(Path(state, 'radio.db')) as db:
        assert db.execute('SELECT count(*) FROM reports WHERE receiver_id=? AND dial_hz=? AND mode=?',
                          ('bench', 14080000, 1)).fetchone()[0] >= 1
