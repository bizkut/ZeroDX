#!/usr/bin/env python3
"""Build assets/airband.tsv from OurAirports (public domain).

  python3 tools/airband_data.py [airports.csv airport-frequencies.csv]

Without arguments the two CSV files are downloaded from
https://davidmegginson.github.io/ourairports-data/. Keeps airports with at
least one published frequency in the 118-137 MHz AM voice band. Output lines:

  # source and date
  A <ident> <iata> <lat> <lon> <name>     one airport, followed by its
  F <type> <published Hz> <description>   frequencies, ascending
"""
import csv, datetime, io, pathlib, sys, urllib.request

BASE = 'https://davidmegginson.github.io/ourairports-data/'
OUT = pathlib.Path(__file__).resolve().parent.parent / 'assets' / 'airband.tsv'


def rows(arg, name):
    if arg:
        return list(csv.DictReader(open(arg, newline='', encoding='utf-8')))
    with urllib.request.urlopen(BASE + name, timeout=60) as r:
        return list(csv.DictReader(io.TextIOWrapper(r, encoding='utf-8', newline='')))


def clean(text, limit):
    return ' '.join(text.replace('\t', ' ').split())[:limit]


def main():
    args = sys.argv[1:] + [None, None]
    airports = {a['ident']: a for a in rows(args[0], 'airports.csv') if a['type'] != 'closed'}
    freqs = {}
    for f in rows(args[1], 'airport-frequencies.csv'):
        try:
            hz = round(float(f['frequency_mhz']) * 1e6)
        except ValueError:
            continue
        if 118_000_000 <= hz <= 137_000_000 and f['airport_ident'] in airports:
            freqs.setdefault(f['airport_ident'], set()).add((hz, clean(f['type'], 8), clean(f['description'], 28)))
    lines = [f'# OurAirports (public domain), built {datetime.date.today().isoformat()}']
    for ident in sorted(freqs):
        a = airports[ident]
        try:
            lat, lon = float(a['latitude_deg']), float(a['longitude_deg'])
        except ValueError:
            continue
        lines.append('\t'.join(['A', ident, clean(a['iata_code'], 3), f'{lat:.4f}', f'{lon:.4f}', clean(a['name'], 48)]))
        for hz, kind, desc in sorted(freqs[ident]):
            lines.append('\t'.join(['F', kind or '-', str(hz), desc]))
    OUT.write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print(f'{OUT}: {sum(1 for l in lines if l[0] == "A")} airports, {sum(1 for l in lines if l[0] == "F")} frequencies, {OUT.stat().st_size} bytes')


main()
