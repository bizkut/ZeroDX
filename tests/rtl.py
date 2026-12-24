"""An identical modulated slot through CU8 replay, the USB callback and TCP."""
import pathlib
import socket
import struct
import subprocess
import sys
import tempfile
import wave

client, cli, fixture = sys.argv[1:]
with wave.open(fixture, 'rb') as f:
    assert f.getparams()[:3] == (1, 2, 12000)
    high_bytes = f.readframes(90000)[1::2]
# Real modulation produces both sidebands. The independent quadrature tone
# test checks that the lower image is rejected. Repeat each sample 20 times.
blocks = [bytes([n ^ 128, 128]) * 20 for n in range(256)]
slot = b''.join(blocks[n] for n in high_bytes)
assert len(slot) == 3600000
expected = 'CQ K1ABC FN42 14081250'


def configure(connection):
    connection.settimeout(4)
    connection.sendall(b'RT')
    connection.sendall(b'L0' + struct.pack('!II', 5, 29))
    with connection.makefile('rb') as stream:
        for key, value in [(2, 240000), (5, -3), (9, 0), (3, 1), (4, 197), (1, 139080000)]:
            assert struct.unpack('!Bi', stream.read(5)) == (key, value)
    connection.sendall(bytes(120000))  # queued samples discarded on tune


with tempfile.TemporaryDirectory() as tmp:
    path = pathlib.Path(tmp) / 'ft4.cu8'
    path.write_bytes(slot)
    args = [cli, 'iq', path, '--mode', 'ft4', '--rate', '240000', '--start-ms', '7500']
    result = subprocess.run(args, capture_output=True, text=True)
    assert result.returncode == 0 and result.stdout.startswith('7500\tFT4\t1250.0\t'), result
    assert result.stdout.strip().endswith('CQ K1ABC FN42'), result.stdout
    with path.open('ab') as f:
        f.write(b'\xff')
    broken = subprocess.run(args, capture_output=True, text=True)
    assert broken.returncode == 1 and 'missing Q' in broken.stderr, broken
    # Enough trailing samples for filter delay and callback rounding.
    stream_data = slot + bytes([128]) * 65536
    path.write_bytes(stream_data)
    usb = subprocess.run([client, 'usb', path], capture_output=True, text=True)
    assert usb.returncode == 0 and usb.stdout.strip() == expected, usb
    stuck = subprocess.run([client, 'stuck', path], capture_output=True, text=True)
    assert stuck.returncode == 0, stuck
    retune = subprocess.run([client, 'retune', path], capture_output=True, text=True)
    assert retune.returncode == 0, retune

    for bad in [False, True]:
        with socket.socket() as server:
            server.bind(('127.0.0.1', 0))
            server.listen(1)
            server.settimeout(5)
            args = [client, 'tcp', str(server.getsockname()[1])]
            with subprocess.Popen(args, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as proc:
                try:
                    conn, _ = server.accept()
                    with conn:
                        if bad:
                            conn.sendall(b'BAD!' + bytes(8))
                        else:
                            configure(conn)
                            conn.sendall(bytes([192]) * 200001)  # stale partial slot and unmatched I
                    if not bad:
                        conn, _ = server.accept()
                        with conn:
                            configure(conn)
                            try:
                                for pos in range(0, len(stream_data), 32767):
                                    conn.sendall(stream_data[pos:pos + 32767])
                            except (BrokenPipeError, ConnectionResetError):
                                pass
                    out, err = proc.communicate(timeout=10)
                finally:
                    if proc.poll() is None:
                        proc.kill()
                if bad:
                    assert proc.returncode == 1 and 'RTL0' in err and not out, err
                else:
                    assert proc.returncode == 0 and out == usb.stdout and 'reconnecting' in err, (out, err)
