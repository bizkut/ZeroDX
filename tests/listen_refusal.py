"""Listen with a KiwiSDR whose owner refuses apps: about 10 s into a stream the
firmware sends too_busy=<app limit> and closes (KiwiSDR support/stats.cpp).
Automatic moves on to the next receiver and skips the refusing one for the rest
of the session; a receiver chosen with 6 Source reports the refusal and stays."""
import base64
import hashlib
import json
import math
import os
import socket
import struct
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

app = sys.argv[1]


def frame(data):
    return b'\x82\x7e' + struct.pack('!H', len(data)) + data if len(data) >= 126 else bytes((130, len(data))) + data


def iq_block():
    # A steady AM carrier with a 900 Hz tone, 100 ms at 12 kS/s, big-endian IQ.
    out = b''
    for n in range(1200):
        v = 0.42 + 0.2 * math.cos(math.tau * 900 * n / 12000)
        out += struct.pack('>hh', round(v * 32767), 0)
    return out


BLOCK = iq_block()


def kiwi(conn, refuse):
    conn.settimeout(5)
    with conn.makefile('rb') as stream:
        def read():
            op, length = stream.read(2)
            mask = stream.read(4)
            return bytes(x ^ mask[i % 4] for i, x in enumerate(stream.read(length & 127)))
        assert stream.readline().startswith(b'GET /ws/kiwi/')
        headers = {}
        while line := stream.readline().strip():
            name, value = line.split(b':', 1)
            headers[name.lower()] = value.strip()
        key = headers[b'sec-websocket-key'] + b'258EAFA5-E914-47DA-95CA-C5AB0DC85B11'
        accept = base64.b64encode(hashlib.sha1(key).digest())
        conn.sendall(b'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                     b'Sec-WebSocket-Accept: ' + accept + b'\r\n\r\n')
        assert read() == b'SET auth t=kiwi p='
        conn.sendall(frame(b'MSG badp=0 audio_rate=12000 sample_rate=12000.000'))
        for _ in range(12):
            if read() == b'SET keepalive':
                break
        try:
            for seq in range(100000):
                conn.sendall(frame(b'SND' + struct.pack('<BI', 0x88, seq) + bytes(12) + BLOCK))
                if refuse and seq == 20:
                    conn.sendall(frame(b'MSG too_busy=0'))
                    return
                if seq % 10 == 9:
                    conn.settimeout(0.5)
                    try:
                        if not conn.recv(4096):
                            return
                    except socket.timeout:
                        pass
                    conn.settimeout(5)
        except (BrokenPipeError, ConnectionResetError, OSError):
            return


def serve(listener, refuse, counter):
    while True:
        try:
            conn, _ = listener.accept()
        except OSError:
            return
        counter[0] += 1
        threading.Thread(target=lambda c=conn: (kiwi(c, refuse), c.close()), daemon=True).start()


with tempfile.TemporaryDirectory() as tmp, socket.socket() as refusing, socket.socket() as good:
    root = Path(tmp)
    counts = {}
    for name, listener, refuse in (('refuse', refusing, True), ('good', good, False)):
        listener.bind(('127.0.0.1', 0))
        listener.listen(4)
        counts[name] = [0]
        threading.Thread(target=serve, args=(listener, refuse, counts[name]), daemon=True).start()
    receivers = [dict(source='kiwi-iq', id='kiwi-refuse', host='127.0.0.1', port=refusing.getsockname()[1],
                      name='Refusing', low=100000, high=30000000),
                 dict(source='kiwi-iq', id='kiwi-good', host='127.0.0.1', port=good.getsockname()[1],
                      name='Good', low=100000, high=30000000)]
    (root / 'receivers.json').write_text(json.dumps(receivers))
    result = subprocess.run([app, str(root)], env={**os.environ, 'ZERODX_KIWI_PASSWORD': ''}, timeout=80)
    assert result.returncode == 0, result.returncode
    # Automatic: refusing once, then good twice (the second start skips the
    # refusing receiver). Chosen: refusing once more, good untouched.
    assert counts['refuse'][0] == 2 and counts['good'][0] == 2, counts

    # Digital search in a new session, both reachable: the refusing receiver is
    # tried once and the search goes on with the good one.
    # Own root: the Listen run's history would cool the refusing receiver down.
    move = root / 'move'
    move.mkdir()
    (move / 'receivers.json').write_text(json.dumps(receivers))
    counts['refuse'][0] = 0
    result = subprocess.run([app, str(move), 'digital-move'], env={**os.environ, 'ZERODX_KIWI_PASSWORD': ''},
                            timeout=120)
    assert result.returncode == 0, result.returncode
    assert counts['refuse'][0] == 1, counts

    # Digital search in a new session whose other receiver is unreachable: the
    # refusing receiver is connected once only, across two starts.
    digital = root / 'digital'
    digital.mkdir()
    with socket.socket() as closed:
        closed.bind(('127.0.0.1', 0))
        receivers[1]['port'] = closed.getsockname()[1]
    (digital / 'receivers.json').write_text(json.dumps(receivers))
    counts['refuse'][0] = 0
    result = subprocess.run([app, str(digital), 'digital'], env={**os.environ, 'ZERODX_KIWI_PASSWORD': ''}, timeout=120)
    assert result.returncode == 0, result.returncode
    assert counts['refuse'][0] == 1, counts
