"""Concurrent 20 m CU8 replay: compare every channel with independent replays."""
import math
from pathlib import Path
import re
import subprocess
import sys

cli, app, fixture, output, ft8_wav, ft4_wav, js8_tones, wspr_wav = sys.argv[1:]
root = Path(output)
root.mkdir(parents=True, exist_ok=True)
fixture = Path(fixture)

capture = root / 'multi.cu8'
subprocess.run([str(fixture), str(root), ft8_wav, ft4_wav, js8_tones, wspr_wav],
               check=True, timeout=60)

RATE, SECONDS = 48000, 120
data = capture.read_bytes()
assert len(data) == SECONDS * RATE * 2, len(data)
low, high = min(data), max(data)
assert low >= 1 and high <= 254, (low, high)
assert max(high - 127.5, 127.5 - low) > 120, (low, high)

DIALS = {'FT8': 14074000, 'JS8': 14078000, 'FT4': 14080000, 'WSPR': 14095600}
KNOWN = {
    'FT8': 'GJ0KYZ RK9AX MO05',
    'JS8': 'WO7I: ND7M HEARTBEAT SNR +11',
    'FT4': 'CQ K1ABC FN42',
    'WSPR': 'WD4LHT EL89 30',
}
BANDS = {'FT8': (1200, 1300), 'JS8': (600, 700), 'FT4': (1200, 1300), 'WSPR': (1470, 1510)}
ROW = re.compile(r'(\d+) (\d+(?:\.\d+)?) (.+)')


def run(*args, code=0, native=False, timeout=90):
    command = [app, '--hf'] if native else [cli, 'hf']
    result = subprocess.run(command + [str(arg) for arg in args],
                            capture_output=True, timeout=timeout)
    assert result.returncode == code, (
        command, args, result.returncode, result.stderr, result.stdout)
    return result


def parse(result):
    rows = []
    for line in result.stdout.decode().splitlines():
        if not line.strip():
            continue
        fields = line.split('\t')
        assert len(fields) == 3, (line, fields)
        slot, mode, tail = fields
        assert slot.isdigit(), line
        assert mode in DIALS, line
        match = ROW.fullmatch(tail)
        assert match, line
        dial, hz, text = int(match[1]), float(match[2]), match[3]
        assert dial == DIALS[mode], line
        assert 0 < hz < 4000 and math.isfinite(hz), line
        assert text and text.strip() == text, line
        rows.append((int(slot), mode, dial, match[2], text))
    return rows


def grouped(rows):
    result = {mode: [] for mode in DIALS}
    for row in rows:
        slot, mode, *_ = row
        assert slot == 0, row  # every fixture transmission starts in slot 0
        result[mode].append(row)
    return {mode: sorted(rows) for mode, rows in result.items()}


def known(rows, modes=('FT8', 'JS8', 'FT4', 'WSPR')):
    by_mode = grouped(rows)
    for mode in modes:
        assert by_mode[mode], f'missing {mode} row'
        assert any(KNOWN[mode] in row[4] and BANDS[mode][0] <= float(row[3]) <= BANDS[mode][1]
                   for row in by_mode[mode]), (mode, by_mode[mode])


common = [capture, '--iq-rate', '48000', '--frequency-hz', '14086000', '--start-ms', '0']

single = {}
for mode in ('ft8', 'js8', 'ft4', 'wspr'):
    result = run('multi', *common, '--channels', mode)
    single[mode] = grouped(parse(result))
    assert [name for name in DIALS if single[mode][name]] == [mode.upper()]

full_rows = parse(run('multi', *common, '--channels', 'ft8,js8,ft4,wspr'))
known(full_rows)
full = grouped(full_rows)
# The first WSPR slot must run alongside subsequent short slots, and
# the final one must drain at EOF. Both must retain their own UTC.
double = root / 'consecutive.cu8'
with double.open('wb') as stream:
    stream.write(data)
    stream.write(data)
twice = parse(run('multi', double, *common[1:], '--channels', 'ft8,js8,ft4,wspr'))
assert sorted(twice) == sorted(full_rows + [(t+120000,*fields) for t,*fields in full_rows])
for mode in ('ft8', 'js8', 'ft4', 'wspr'):
    name = mode.upper()
    assert full[name] == single[mode][name], (name, full[name], single[mode][name])

subset_rows = parse(run('multi', *common, '--channels', 'ft8,ft4'))
known(subset_rows, ('FT8', 'FT4'))
subset = grouped(subset_rows)
assert subset['FT8'] and subset['FT4']
assert not subset['JS8'] and not subset['WSPR']
assert subset['FT8'] == single['ft8']['FT8'] and subset['FT4'] == single['ft4']['FT4']

default = run('multi', *common)
assert grouped(parse(default)) == single['ft8']

# The app entry point uses a small subset to keep its replay quick.
app_rows = parse(run('multi', *common, '--channels', 'ft8,ft4', native=True, timeout=60))
app_grouped = grouped(app_rows)
assert app_grouped['FT8'] == single['ft8']['FT8']
assert app_grouped['FT4'] == single['ft4']['FT4']
assert not app_grouped['JS8'] and not app_grouped['WSPR']
known(app_rows, ('FT8', 'FT4'))

# Every rejected invocation must fail with CLI status 1.
run('multi', capture, '--iq-rate', '48000', '--frequency-hz', '14000000',
    '--start-ms', '0', '--channels', 'ft8,js8,ft4,wspr', code=1)
run('multi', capture, '--iq-rate', '24000', '--frequency-hz', '14086000',
    '--start-ms', '0', '--channels', 'ft8,js8,ft4,wspr', code=1)
run('multi', capture, '--iq-rate', '48000', '--frequency-hz', '14086000',
    '--channels', 'ft8', code=1)
for invalid in ('bogus', 'ft8,ft8', 'ft4,', ',js8', 'ft8,,ft4'):
    run('multi', *common, '--channels', invalid, code=1)
run('multi', *common, '--channels', 'js8', '--channels', 'ft4', code=1)

truncated = root / 'truncated.cu8'
truncated.write_bytes(memoryview(data)[:2 * RATE * 30 + 1])
run('multi', truncated, '--iq-rate', '48000', '--frequency-hz', '14086000',
    '--start-ms', '0', '--channels', 'ft8', code=1)

short = root / 'short.cu8'
short.write_bytes(memoryview(data)[:2 * RATE * 60])
run('multi', short, '--iq-rate', '48000', '--frequency-hz', '14086000',
    '--start-ms', '0', '--channels', 'wspr', code=1)
