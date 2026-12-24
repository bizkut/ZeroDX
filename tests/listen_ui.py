"""Exercise Listen with local RF transports. No radio, public servers or speaker."""
import base64
import cmath
import hashlib
import json
import math
import os
from pathlib import Path
import select
import socket
import struct
import subprocess
import sys
import tempfile

app, output = sys.argv[1:]


def iq(rate, am, cu8=False):
    # 100 Hz common period; USB at +1 kHz, LSB at -1.7 kHz.
    def sample(n):
        a = math.tau * n / rate
        if am:
            return 0.42 + 0.20 * math.cos(900 * a)
        return 0.3 * (cmath.exp(1000j * a) + cmath.exp(-1700j * a))
    # rtl_tcp is tuned a quarter of its rate above the dial.
    values = (sample(n) * ((-1j) ** (n % 4) if cu8 else 1) for n in range(rate // 100))
    parts = (x for value in values for x in (value.real, value.imag))
    if cu8:
        return bytes(round(127.5 + 128 * x) for x in parts)
    return b''.join(struct.pack('<h', round(x * 32767)) for x in parts)


def words(*values):
    return struct.pack(f'<{len(values)}I', *values)


def spy(conn, stream, index):
    def packet(kind, body, seq=0):
        return words(0x020006a4, kind, int(kind == 101), seq, len(body)) + body
    def sync(hz):
        return packet(1, words(1, 0, hz, hz, hz, 0, 30000000, 0, 30000000))
    assert stream.read(18) == words(0, 10, 0x020006a4) + b'ZeroDX'
    conn.sendall(packet(0, words(2, 1, 192000, 192000, 4, 0, 0, 0, 30000000, 16, 0, 2)) + sync(7100000))
    dial = 6070010 if index == 3 else 6070000
    for key, value in [(0, 1), (101, dial), (102, 4), (100, 2), (1, 1)]:
        assert stream.read(16) == words(2, 8, key, value), (index, key, value)
    conn.sendall(sync(dial))
    block = iq(12000, index == 0) * 5
    return lambda seq: packet(101, block, seq)


def rtl(conn, stream):
    conn.sendall(b'RTL0' + struct.pack('!II', 5, 29))
    for key, value in [(2, 240000), (5, 0), (9, 0), (3, 0), (1, 131130000)]:
        assert struct.unpack('!BI', stream.read(5)) == (key, value)
    conn.sendall(bytes(120000))
    block = iq(240000, True, True) * 5
    return lambda seq: block


def kiwi(conn, stream):
    def frame(data):
        return b'\x82\x7e' + struct.pack('!H', len(data)) + data if len(data) >= 126 else bytes((130,len(data))) + data
    def read():
        op, length = stream.read(2)
        assert op == 129 and length & 128
        mask = stream.read(4)
        return bytes(x ^ mask[i % 4] for i, x in enumerate(stream.read(length & 127)))
    assert stream.readline().startswith(b'GET /ws/kiwi/')
    headers = {}
    while line := stream.readline().strip():
        name, value = line.split(b':', 1)
        headers[name.lower()] = value.strip()
    key = headers[b'sec-websocket-key'] + b'258EAFA5-E914-47DA-95CA-C5AB0DC85B11'
    accept = base64.b64encode(hashlib.sha1(key).digest())
    conn.sendall(b'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ' + accept + b'\r\n\r\n')
    assert read() == b'SET auth t=kiwi p='
    conn.sendall(frame(b'MSG badp=0 audio_rate=12000 sample_rate=12000.000'))
    commands = []
    for _ in range(12):
        commands.append(read())
        if commands[-1] == b'SET keepalive':
            break
    assert b'SET mod=iq low_cut=-5000 high_cut=5000 freq=6070.000' in commands
    block = iq(12000, True) * 5
    return lambda seq: frame(b'SND' + struct.pack('<BI', 0x88, seq) + bytes(12) + block)


def session(conn, source, index):
    conn.settimeout(5)
    with conn.makefile('rb') as stream:
        send = spy(conn, stream, index) if source == 'spy' else rtl(conn, stream) if source == 'rtl_tcp' else kiwi(conn, stream)
        try:
            for seq in range(300):
                conn.sendall(send(seq))
                if select.select([conn], [], [], .01)[0] and not conn.recv(256):
                    return
        except (BrokenPipeError, ConnectionResetError):
            return
        raise AssertionError('listener did not release receiver')


for source in ('kiwi', 'kiwi-iq', 'rtl_tcp', 'spy'):
    with tempfile.TemporaryDirectory() as tmp, socket.socket() as listener:
        root = Path(tmp)
        shots = Path(output) / source
        shots.mkdir(parents=True, exist_ok=True)
        listener.bind(('127.0.0.1', 0))
        listener.listen(1)
        listener.settimeout(8)
        receiver = dict(source=source, id=source, host='127.0.0.1', port=listener.getsockname()[1], name='Local receiver',
                        low=100000, high=30000000, offset=125000000)
        (root/'receivers.json').write_text(json.dumps([receiver]))
        row = dict(hz=6070000, station='Bench Radio', service='Broadcast', weekdays=list(range(1,8)),
                   start='00:00', end='24:00', **{'from':'2000-01-01', 'until':'2100-01-01'})
        (root/'schedules.json').write_text(json.dumps(dict(schema=1, catalogs=[dict(source='Lab', version='1', updated='2026-01-01',rows=[row])])))
        with subprocess.Popen([app, root, shots, source], env={**os.environ, 'ZERODX_KIWI_PASSWORD':''}) as child:
            try:
                for i in range(4 if source=='spy' else 3):
                    conn, _ = listener.accept()
                    with conn:
                        session(conn, source, i)
                assert child.wait(timeout=7) == 0, source
            finally:
                if child.poll() is None:
                    child.kill()
