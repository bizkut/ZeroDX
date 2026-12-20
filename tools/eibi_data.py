#!/usr/bin/env python3
"""Build assets/eibi.tsv from the EiBi shortwave schedule (free to copy and distribute).

  python3 tools/eibi_data.py SEASON        e.g. b26 (winter 2026/27) or a27 (summer 2027)

Downloads http://www.eibispace.de/dx/sked-SEASON.csv (the CSV database),
README.TXT (language names) and eibi.txt (validity dates and last update).
EiBi's terms: "any person is absolutely free to download, use, copy, or
distribute these files or to use them within third-party software."

Output, one tab-separated row per broadcast, times UTC:

  # EiBi <SEASON> <first day> <day after last> <last update> <source URL>
  <Hz> <weekday mask, bit 0 Monday> <start minute> <end minute> <first day> <day after last day> <station>

The station text is "<name> [<ITU country>], <language>", e.g.
"Radio Nikkei 1 [J], Japanese": the country helps judge whether a match is
plausible at the receiver (EiBi covers medium wave only in part, so a distant
listing can share a local station's channel). It is at most 34 characters,
so "Likely: " and the whole text fit the Listen line on the Cardputer (which
clips, measured at about 43 characters): the language is left out when it does
not fit whole, and only a name that cannot fit with its country is shortened.
Names are never shortened into each other (Channel Marker G and W stay apart).

Days are YYYY-MM-DD. Rows marked inactive (persistence 8) or only for the other
season are dropped, as are entries whose days are not a weekday pattern (for
example "1.Sa", "Last7", "Ram", "alt", "harm", "imod"). "irr", "tent", "test"
and sideband notes count as every day. The station names its language when
EiBi gives one. Reference data only: a schedule match is a hint, not a station
identification.
"""
import csv, datetime, io, pathlib, re, sys, unicodedata, urllib.request

BASE = 'http://www.eibispace.de/dx/'
OUT = pathlib.Path(__file__).resolve().parent.parent / 'assets' / 'eibi.tsv'
DAYS = ['Mo', 'Tu', 'We', 'Th', 'Fr', 'Sa', 'Su']
EVERY_DAY = {'', 'irr', 'tent', 'test', 'LSB', 'USB'}
LIMIT = 34
MONTHS = {m: i + 1 for i, m in enumerate(
    ['January', 'February', 'March', 'April', 'May', 'June', 'July',
     'August', 'September', 'October', 'November', 'December'])}
SHORT = {m[:3]: n for m, n in MONTHS.items()}


def fetch(name):
    with urllib.request.urlopen(BASE + name, timeout=60) as r:
        return r.read().decode('latin-1')


def ascii(text, limit):
    text = unicodedata.normalize('NFKD', text).encode('ascii', 'ignore').decode()
    return ' '.join(text.replace('\t', ' ').split())[:limit]


def languages(readme):
    """Language code -> name from README section I (e.g. 'A  Arabic (300m) [arb]')."""
    start = readme.index('I) Language codes.', readme.index('D) Codes used.') + 20)
    end = readme.index('II) Country codes.', start)
    out = {}
    for line in readme[start:end].splitlines():
        m = re.match(r'\s+(-?[A-Z0-9]+)\s{2,}(.+)$', line)
        if m:
            name = re.split(r'[:(\[/]', m.group(2))[0].strip()
            if name:
                out[m.group(1)] = ascii(name, 20)
    return out


def validity(bc):
    """'Valid October 25, 2026 - March 28, 2027' and 'Last update: Dec 05, 2026'."""
    m = re.search(r'Valid (\w+) (\d+), (\d{4}) - (\w+) (\d+), (\d{4})', bc)
    u = re.search(r'Last update: (\w{3}) (\d+), (\d{4})', bc)
    if not m or not u:
        sys.exit('eibi.txt header has no validity or update date')
    first = datetime.date(int(m[3]), MONTHS[m[1]], int(m[2]))
    last = datetime.date(int(m[6]), MONTHS[m[4]], int(m[5]))
    return first, last, datetime.date(int(u[3]), SHORT[u[1]], int(u[2]))


def weekday_mask(text):
    """'Mo-Fr', 'We-Mo', 'Tu,Th', 'SaSu', '1245' -> bit mask, None if not a weekday pattern."""
    if text in EVERY_DAY:
        return 0x7f
    if re.fullmatch(r'[1-7]+', text):
        return sum(1 << (int(c) - 1) for c in set(text))
    mask = 0
    for part in text.split(','):
        r = re.fullmatch(r'(Mo|Tu|We|Th|Fr|Sa|Su)-(Mo|Tu|We|Th|Fr|Sa|Su)', part)
        if r:
            a, b = DAYS.index(r[1]), DAYS.index(r[2])
            for i in range(7):
                if (i - a) % 7 <= (b - a) % 7:
                    mask |= 1 << i
        elif re.fullmatch(r'((Mo|Tu|We|Th|Fr|Sa|Su))+', part):
            for i in range(0, len(part), 2):
                mask |= 1 << DAYS.index(part[i:i + 2])
        else:
            return None
    return mask or None


def ddmm(text, first, last):
    """'2810' within the season -> date."""
    day, month = int(text[:2]), int(text[2:])
    for year in (first.year, last.year):
        d = datetime.date(year, month, day)
        if first <= d <= last:
            return d
    return None


def main():
    if len(sys.argv) != 2 or not re.fullmatch(r'[ab]\d\d', sys.argv[1]):
        sys.exit(__doc__)
    season = sys.argv[1]
    first, last, updated = validity(fetch('eibi.txt'))
    end = last + datetime.timedelta(days=1)
    names = languages(fetch('README.TXT'))
    rows, skipped = set(), 0
    for r in csv.reader(io.StringIO(fetch(f'sked-{season}.csv')), delimiter=';'):
        if len(r) < 11 or not r[0] or r[0].startswith('kHz'):
            continue
        try:
            hz = round(float(r[0]) * 1000)
            begin, stop = (int(t[:2]) * 60 + int(t[2:]) for t in r[1].split('-'))
        except ValueError:
            skipped += 1
            continue
        persistence = int(r[8]) % 90 if r[8].strip().isdigit() else 1
        if persistence == 8 or (persistence == 4 and season[0] == 'a') or (persistence == 5 and season[0] == 'b'):
            continue
        if not (0 <= begin < 1440 and 0 < stop <= 1440 and begin != stop and 10000 <= hz <= 30000000):
            skipped += 1
            continue
        days = r[2].strip()
        start_day, stop_day = first, end
        single = re.fullmatch(r'(\d{1,2})([A-Z][a-z]{2})', days)
        if single and single[2] in SHORT:
            d = ddmm(f'{int(single[1]):02d}{SHORT[single[2]]:02d}', first, last)
            if not d:
                skipped += 1
                continue
            start_day, stop_day, mask = d, d + datetime.timedelta(days=1), 0x7f
        else:
            mask = weekday_mask(days)
            if mask is None:
                skipped += 1
                continue
            if persistence == 6 and re.fullmatch(r'\d{4}', r[9]) and re.fullmatch(r'\d{4}', r[10]):
                a, b = ddmm(r[9], first, last), ddmm(r[10], first, last)
                if a and b and a <= b:
                    start_day, stop_day = a, b + datetime.timedelta(days=1)
        name = ascii(r[4], 23)
        country = ascii(r[3], 3)
        language = names.get(r[5].strip(), '')
        tag = f' [{country}]' if country else ''
        station = (name[:LIMIT - len(tag)].rstrip(' ,.-') + tag) if name else ''
        if station and language and len(station) + 2 + len(language) <= LIMIT:
            station += ', ' + language
        if station:
            rows.add((hz, mask, begin, stop, start_day.isoformat(), stop_day.isoformat(), station))
    lines = [f'# EiBi {season.upper()} {first} {end} {updated} {BASE}sked-{season}.csv\n']
    lines += ['\t'.join(map(str, row)) + '\n' for row in sorted(rows)]
    OUT.write_text(''.join(lines), encoding='ascii')
    print(f'{len(rows)} rows, {skipped} skipped -> {OUT}')


if __name__ == '__main__':
    main()
