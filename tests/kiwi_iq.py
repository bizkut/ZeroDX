"""Exercise Kiwi IQ tuning and reception with a loopback WebSocket peer."""
import base64
import hashlib
import os
import socket
import struct
import subprocess
import sys
import time
from iq_signal import ft4_iq

GPS_EPOCH, LEAP, WEEK = 315_964_800, 18, 604_800


def frame(body):
    size = len(body)
    length = bytes([size]) if size < 126 else struct.pack('!BH', 126, size)
    return b'\x82' + length + body


def read_command(stream):
    opcode, length = stream.read(2)
    assert opcode == 0x81 and length & 128 and (length & 127) < 126
    mask = stream.read(4)
    return bytes(b ^ mask[i % 4] for i, b in enumerate(stream.read(length & 127)))


def snd(seq, flags, payload):
    return frame(b'SND' + struct.pack('<BI', flags, seq) + b'\x01\x80' + payload)


def gps_stamp(utc):
    """Firmware SND IQ header prefix for a first sample at Unix time utc."""
    gps = utc - GPS_EPOCH + LEAP
    sec = int(gps % WEEK)
    return struct.pack('<BBII', 1, 0, sec, int(round((gps % 1) * 1e9)) % 1_000_000_000)


def exchange(conn, bad_packet, decode, start=None):
    conn.settimeout(4)
    with conn.makefile('rb') as stream:
        request = stream.readline()
        assert request.startswith(b'GET /ws/kiwi/') and b'/SND HTTP/1.1' in request
        headers = {}
        while line := stream.readline().strip():
            key, value = line.split(b':', 1)
            headers[key.lower()] = value.strip()
        key = headers[b'sec-websocket-key'] + b'258EAFA5-E914-47DA-95CA-C5AB0DC85B11'
        accept = base64.b64encode(hashlib.sha1(key).digest())
        conn.sendall(b'HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n'
                     b'Connection: Upgrade\r\nSec-WebSocket-Accept: ' + accept + b'\r\n\r\n')
        assert read_command(stream) == b'SET auth t=kiwi p='
        conn.sendall(frame(b'MSG badp=0 audio_rate=12000 sample_rate=12000.000'))
        commands = []
        for _ in range(12):
            command = read_command(stream)
            commands.append(command)
            if command == b'SET keepalive':
                break
        assert b'SET compression=0' in commands
        assert b'SET AR OK in=12000 out=44100' in commands
        dial = b'14080.000' if decode else b'14074.000'
        assert b'SET mod=iq low_cut=-5000 high_cut=5000 freq=' + dial in commands

        # Startup packets can retain compression and mono mode independently.
        conn.sendall(snd(998, 0x10, bytes(256)) + snd(999, 0, bytes(1024)))
        gps = struct.pack('<BBII', 1, 0, 123456, 123000000)
        if decode:
            data = [ft4_iq(sys.argv[3], little) for little in (False, True)]
            for seq, start in enumerate(range(0, len(data[0]), 2048), 1000):
                flags = 0x08 | (0x80 if seq % 2 else 0)
                conn.sendall(snd(seq, flags, gps + data[seq % 2][start:start + 2048]))
            return
        if bad_packet is not None:
            conn.sendall(snd(1000, 0x08, gps + bytes(2048)) + bad_packet)
            return
        try:
            for seq, first in enumerate(range(0, 31 * 12000, 512), 1000):
                size = min(512, 31 * 12000 - first)
                flags = 0x08 | (0x80 if seq % 2 else 0)
                # 'start': like the firmware, a zero first stamp, then GPS times.
                stamp = gps if start is None else (bytes(10) if seq == 1000 else gps_stamp(start + first / 12000))
                conn.sendall(snd(seq, flags, stamp + bytes(size * 4)))
        except (BrokenPipeError, ConnectionResetError):
            # The client stops as soon as it has one complete slot.
            pass


def run(bad_packet=None, decode=False, start=None):
    with socket.socket() as listener:
        listener.bind(('127.0.0.1', 0))
        listener.listen(1)
        listener.settimeout(5)
        args = [sys.argv[1], 'kiwi-iq', '127.0.0.1', '--port', str(listener.getsockname()[1])]
        if decode:
            args = [sys.argv[2], 'kiwi-iq', str(listener.getsockname()[1])]
        env = {**os.environ, 'ZERODX_KIWI_PASSWORD': ''}
        with subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              text=True, env=env) as proc:
            try:
                conn, _ = listener.accept()
                with conn:
                    exchange(conn, bad_packet, decode, start)
                    out, err = proc.communicate(timeout=5)
            finally:
                if proc.poll() is None:
                    proc.kill()
        return proc.returncode, out, err


code, out, err = run(decode=True)
assert code == 0 and out.strip() == 'CQ K1ABC FN42 14081250', (out, err)

code, out, err = run()
slots = [line for line in err.splitlines() if line.startswith('FT8 slot_ms=')]
assert code == 0 and not out and len(slots) == 1 and ' messages=0 ' in slots[0], (code, out, err)
assert 'discontinuity' not in err, err
# Its stamps (day 1, 10:17 UTC of some GPS week) are not near the arrival time.
assert 'KiwiSDR GPS' not in err, err

# Stamps 3 s behind the arrival: the slots follow the GPS time, not the arrival.
start = time.time() - 3.0
code, out, err = run(start=start)
slots = [line for line in err.splitlines() if line.startswith('FT8 slot_ms=')]
assert code == 0 and not out and len(slots) == 1 and 'discontinuity' not in err, (code, out, err)
late = [line for line in err.splitlines() if line.startswith('UTC from KiwiSDR GPS; packet arrived ')]
assert len(late) == 1 and 2800 <= int(late[0].split()[6]) <= 3200, err
first_slot = (int(start) // 15 + 1) * 15 * 1000
assert slots[0].startswith(f'FT8 slot_ms={first_slot} '), (first_slot, slots, err)

code, out, err = run(snd(1001, 0, bytes(1024)))
assert code == 1 and not out and 'mono SND audio for IQ mode' in err, (code, out, err)

code, out, err = run(snd(1001, 0x08, bytes(9)))
assert code == 1 and not out and 'missing its GPS header' in err, (code, out, err)
