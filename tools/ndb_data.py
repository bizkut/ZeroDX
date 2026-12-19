#!/usr/bin/env python3
"""Build assets/ndb.tsv from OurAirports navaids (public domain).

  python3 tools/ndb_data.py [navaids.csv]

Without an argument the CSV is downloaded from
https://davidmegginson.github.io/ourairports-data/. Keeps NDB and NDB-DME
entries with an ident, a frequency in 100-1750 kHz and a position. Output:

  # source and date
  <ident> <Hz> <lat> <lon> <country> <name>

Reference data only: never for navigation.
"""
import csv, datetime, io, pathlib, sys, urllib.request

URL = 'https://davidmegginson.github.io/ourairports-data/navaids.csv'
OUT = pathlib.Path(__file__).resolve().parent.parent / 'assets' / 'ndb.tsv'


def rows(arg):
    if arg:
        return list(csv.DictReader(open(arg, newline='', encoding='utf-8')))
    with urllib.request.urlopen(URL, timeout=60) as r:
        return list(csv.DictReader(io.TextIOWrapper(r, encoding='utf-8', newline='')))


def clean(text, limit):
    return ' '.join(text.replace('\t', ' ').split())[:limit]


def main():
    out = []
    for n in rows(sys.argv[1] if len(sys.argv) > 1 else None):
        if n['type'] not in ('NDB', 'NDB-DME'):
            continue
        ident = clean(n['ident'], 4).upper()
        try:
            hz = round(float(n['frequency_khz']) * 1000)
            lat, lon = float(n['latitude_deg']), float(n['longitude_deg'])
        except ValueError:
            continue
        if not ident.isalnum() or not 100_000 <= hz <= 1_750_000:
            continue
        out.append((ident, hz, f'{lat:.4f}', f'{lon:.4f}', clean(n['iso_country'], 2), clean(n['name'], 32)))
    out.sort()
    lines = [f'# OurAirports navaids (public domain), built {datetime.date.today().isoformat()}; not for navigation']
    lines += ['\t'.join(map(str, r)) for r in out]
    OUT.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print(f'{OUT}: {len(out)} beacons, {OUT.stat().st_size} bytes')


main()
