"""Local Kiwi protocol peer, no public receiver or real-time sleeps required."""
import array
import base64
import hashlib
import socket
import struct
import subprocess
import sys
import wave

client, fixture = sys.argv[1:]
with wave.open(fixture, 'rb') as wav:
    assert wav.getparams()[:3] == (1, 2, 12000)
    recording = wav.readframes(180000)


def frame(body, opcode=0x82):
    size = len(body)
    length = bytes([size]) if size < 126 else struct.pack('!BH', 126, size)
    return bytes([opcode]) + length + body


def read_command(stream):
    opcode, length = stream.read(2)
    assert length & 128 and (length & 127) < 126
    mask = stream.read(4)
    payload = stream.read(length & 127)
    return opcode, bytes(b ^ mask[i % 4] for i, b in enumerate(payload))


def snd(seq, pcm, little):
    if not little:
        samples = array.array('h', pcm)
        samples.byteswap()
        pcm = samples.tobytes()
    return b'SND' + struct.pack('<BI', 128 if little else 0, seq) + b'\x01\x80' + pcm


def exchange(conn, case):
    conn.settimeout(4)
    with conn.makefile('rb') as stream:
        request = stream.readline()
        assert request.startswith(b'GET /ws/kiwi/') and b'/SND HTTP/1.1' in request
        headers = {}
        while True:
            line = stream.readline().strip()
            if not line:
                break
            key, value = line.split(b':', 1)
            headers[key.lower()] = value.strip()
        key = headers[b'sec-websocket-key'] + b'258EAFA5-E914-47DA-95CA-C5AB0DC85B11'
        accept = base64.b64encode(hashlib.sha1(key).digest())
        conn.sendall(b'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n')
        conn.sendall(b'Connection: Upgrade\r\nSec-WebSocket-Accept: ' + accept + b'\r\n\r\n')
        assert read_command(stream) == (0x81, b'SET auth t=kiwi p=')
        if case == 'busy':
            conn.sendall(frame(b'MSG too_busy=1'))
            return
        conn.sendall(frame(b'MSG badp=0 audio_rate=12000 sample_rate=12000.000'))
        commands = []
        for _ in range(12):
            opcode, data = read_command(stream)
            assert opcode == 0x81
            commands.append(data)
            if data == b'SET keepalive':
                break
        assert b'SET compression=0' in commands
        assert any(c.startswith(b'SET AR OK in=12000 ') for c in commands)
        assert any(c.startswith(b'SET mod=usb ') and b'freq=14074.000' in c for c in commands)
        if case == 'malformed':
            conn.sendall(frame(snd(0, b'\x00', True)))
            return
        if case == 'apps':
            # About 10 s in, firmware that has classified the client as an app
            # sends too_busy=<owner's app limit> and closes.
            for seq in range(2):
                conn.sendall(frame(snd(seq, recording[:2048], False)))
            conn.sendall(frame(b'MSG too_busy=0'))
            return
        # A partial stale slot, ping inside a fragmented message, then a gap.
        packet = snd(0, bytes(1024), False)
        conn.sendall(frame(packet[:12], 0x02) + frame(b'z', 0x89) + frame(packet[12:], 0x80))
        assert read_command(stream) == (0x8a, b'z')
        for seq, start in enumerate(range(0, len(recording), 2 * case), 2):
            conn.sendall(frame(snd(seq, recording[start:start + 2 * case], seq % 2)))
        assert read_command(stream)[0] == 0x88


def redirect(conn, location):
    """Answer the WebSocket request with a 307; the client must then close
    without sending anything else (no auth or password on this peer)."""
    conn.settimeout(4)
    with conn.makefile('rb') as stream:
        request = stream.readline()
        assert request.startswith(b'GET /ws/kiwi/')
        if location is None:  # like KiwiSDR's proxy: the same path, lowercased
            location = request.split()[1].lower()
        while stream.readline().strip():
            pass
        conn.sendall(b'HTTP/1.1 307 Temporary Redirect\r\nLocation: ' + location + b'\r\nContent-Length: 0\r\n\r\n')
        assert stream.read() == b'', 'client sent data to a redirecting server'


for case in ['relative', 'loop', 'foreign', 'offline']:
    with socket.socket() as listener, socket.socket() as other:
        for s in (listener, other):
            s.bind(('127.0.0.1', 0))
            s.listen(1)
            s.settimeout(5)
        with subprocess.Popen([client, str(listener.getsockname()[1])], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as proc:
            try:
                if case == 'relative':
                    conn, _ = listener.accept()
                    with conn:
                        redirect(conn, None)
                    conn, _ = listener.accept()
                    with conn:
                        exchange(conn, 512)  # asserts the receiver still gets /SND
                elif case == 'loop':
                    for _ in range(4):
                        conn, _ = listener.accept()
                        with conn:
                            redirect(conn, b'/ws/kiwi/1/SND')
                elif case == 'offline':
                    conn, _ = listener.accept()
                    with conn:
                        redirect(conn, b'/ws/kiwi/1/snd/?kiwi_not_found')
                else:
                    conn, _ = listener.accept()
                    with conn:
                        redirect(conn, b'http://127.0.0.1:%d/ws/kiwi/1/SND' % other.getsockname()[1])
                out, err = proc.communicate(timeout=5)
            finally:
                if proc.poll() is None:
                    proc.kill()
            if case == 'foreign':
                other.settimeout(0.2)
                try:
                    other.accept()
                    raise AssertionError('client connected to a foreign redirect target')
                except socket.timeout:
                    pass
        if case == 'relative':
            assert proc.returncode == 0 and out.splitlines() == ['GJ0KYZ RK9AX MO05'], (out, err)
        else:
            expected = {'loop': 'more than 3 times', 'offline': 'offline',
                        'foreign': 'not followed: a different host'}[case]
            assert proc.returncode == 1 and not out and expected in err, err

for case in [512, 1021, 'busy', 'malformed', 'apps']:
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.listen(1)
        listener.settimeout(5)
        with subprocess.Popen([client, str(listener.getsockname()[1])], stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, text=True) as proc:
            try:
                conn, _ = listener.accept()
                with conn:
                    exchange(conn, case)
                out, err = proc.communicate(timeout=5)
            finally:
                if proc.poll() is None:
                    proc.kill()
        if isinstance(case, int):
            assert proc.returncode == 0 and out.splitlines() == ['GJ0KYZ RK9AX MO05'], (out, err)
        else:
            expected = {'busy': 'KiwiSDR is busy', 'malformed': 'odd PCM16',
                        'apps': 'Receiver refuses app connections (owner setting)'}[case]
            assert proc.returncode == 1 and not out and expected in err, err
