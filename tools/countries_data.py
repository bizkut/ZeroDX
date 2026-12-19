#!/usr/bin/env python3
"""Build assets/countries.bin from Natural Earth admin-0 countries (public domain).

  python3 tools/countries_data.py [ne_50m_admin_0_countries.geojson]

Without an argument the GeoJSON is downloaded from nvkelso/natural-earth-vector
at the pinned commit below. This is the 1:50m scale: it keeps small island and
micro states (Malta, Singapore, Monaco, Andorra, Liechtenstein) while still
compressing well. Features are grouped by ISO 3166-1 alpha-2 code (ISO_A2, or
ISO_A2_EH when ISO_A2 is "-99"); features without a two-letter code are
skipped. Rings are simplified with Douglas-Peucker (0.01 degrees), quantized to
0.001 degrees, and each ring repeats its first point at the end.

Binary format (all integers little-endian), after one text header line:

  # ZeroDX countries v1 source=<file> natural_earth=<version> commit=<sha> generated=<date>
  uint32  country_count
  country_count records, each sorted by English name:
    uint8   code_len (2), code bytes (ISO 3166-1 alpha-2, uppercase ASCII)
    uint8   name_len, name bytes (UTF-8 English short name)
    uint16  polygon_count
    for each polygon:
      uint16  ring_count (first ring exterior, remaining rings holes)
      for each ring:
        uint32  point_count (>= 4, last point equals the first)
        int32   first_lat_milli, first_lon_milli (degrees * 1000)
        (point_count - 1) x (zigzag varint dlat_milli, zigzag varint dlon_milli)
"""
import datetime, json, math, pathlib, struct, sys, urllib.request

NE_FILE = 'ne_50m_admin_0_countries.geojson'
NE_COMMIT = 'ca96624a56bd078437bca8184e78163e5039ad19'
NE_VERSION = '5.2.0-pre'
URL = f'https://raw.githubusercontent.com/nvkelso/natural-earth-vector/{NE_COMMIT}/geojson/{NE_FILE}'
OUT = pathlib.Path(__file__).resolve().parent.parent / 'assets' / 'countries.bin'
TOLERANCE = 0.01   # Douglas-Peucker, degrees
QUANT = 1000       # 0.001 degrees
MAGIC = '# ZeroDX countries v1 '


def simplify(points, tolerance):
    """Douglas-Peucker on [lon, lat] points; keeps the endpoints."""
    if len(points) < 3:
        return points
    keep = [False] * len(points)
    keep[0] = keep[-1] = True
    stack = [(0, len(points) - 1)]
    tol2 = tolerance * tolerance
    while stack:
        a, b = stack.pop()
        if b <= a + 1:
            continue
        ax, ay = points[a]
        bx, by = points[b]
        dx, dy = bx - ax, by - ay
        den = dx * dx + dy * dy
        best, bi = -1.0, -1
        for i in range(a + 1, b):
            px, py = points[i]
            if den == 0:
                d2 = (px - ax) ** 2 + (py - ay) ** 2
            else:
                t = (px - ax) * dx + (py - ay) * dy
                if t < 0:
                    d2 = (px - ax) ** 2 + (py - ay) ** 2
                elif t > den:
                    d2 = (px - bx) ** 2 + (py - by) ** 2
                else:
                    cross = (px - ax) * dy - (py - ay) * dx
                    d2 = cross * cross / den
            if d2 > best:
                best, bi = d2, i
        if best > tol2:
            keep[bi] = True
            stack.append((a, bi))
            stack.append((bi, b))
    return [p for p, k in zip(points, keep) if k]


def zigzag(value):
    return (value << 1) if value >= 0 else ((-value << 1) - 1)


def varint(value, out):
    while value >= 128:
        out.append((value & 127) | 128)
        value >>= 7
    out.append(value)


def iso_code(props):
    code = props.get('ISO_A2')
    if code == '-99':
        code = props.get('ISO_A2_EH')
    if isinstance(code, str) and len(code) == 2 and code.isascii() and code.isalpha() and code.isupper():
        return code
    return None


def main():
    source = sys.argv[1] if len(sys.argv) > 1 else None
    if source:
        doc = json.load(open(source, encoding='utf-8'))
    else:
        with urllib.request.urlopen(URL, timeout=120) as r:
            doc = json.load(r)

    grouped = {}
    for feature in doc['features']:
        props = feature['properties']
        code = iso_code(props)
        if not code:
            continue
        geometry = feature['geometry']
        polygons = [geometry['coordinates']] if geometry['type'] == 'Polygon' else geometry['coordinates']
        area = 0.0
        for polygon in polygons:
            ring = polygon[0]
            xs = [p[0] for p in ring]
            ys = [p[1] for p in ring]
            area += (max(xs) - min(xs)) * (max(ys) - min(ys))
        grouped.setdefault(code, []).append((area, str(props.get('NAME', '')).strip(), polygons))

    countries = []
    for code, features in grouped.items():
        features.sort(key=lambda item: -item[0])  # stable: largest feature names the country
        name = features[0][1] or code
        name_bytes = ' '.join(name.split()).encode('utf-8')
        if not (1 <= len(name_bytes) <= 96):
            raise ValueError(f'bad country name for {code}: {name!r}')
        polys = []
        for _, _, polygons in features:
            for polygon in polygons:
                rings = []
                for ring in polygon:
                    points = ring[:-1] if len(ring) > 1 and ring[0] == ring[-1] else ring
                    points = simplify(points, TOLERANCE)
                    quantized = []
                    for lon, lat in points:
                        q = (round(lat * QUANT), round(lon * QUANT))
                        if not quantized or quantized[-1] != q:
                            quantized.append(q)
                    if len(quantized) > 1 and quantized[0] == quantized[-1]:
                        quantized.pop()
                    if len(quantized) >= 3:
                        quantized.append(quantized[0])
                        rings.append(quantized)
                if rings:
                    polys.append(rings)
        if polys:
            countries.append((code, name_bytes, polys))

    countries.sort(key=lambda item: item[1])

    header = (f'{MAGIC}source={NE_FILE} natural_earth={NE_VERSION} '
              f'commit={NE_COMMIT} generated={datetime.date.today().isoformat()}\n')
    out = bytearray(header.encode('ascii'))
    out += struct.pack('<I', len(countries))
    points_total = 0
    for code, name, polys in countries:
        out += bytes([2]) + code.encode('ascii')
        out += bytes([len(name)]) + name
        out += struct.pack('<H', len(polys))
        for rings in polys:
            out += struct.pack('<H', len(rings))
            for ring in rings:
                out += struct.pack('<I', len(ring))
                points_total += len(ring)
                plat, plon = ring[0]
                out += struct.pack('<ii', plat, plon)
                for lat, lon in ring[1:]:
                    varint(zigzag(lat - plat), out)
                    varint(zigzag(lon - plon), out)
                    plat, plon = lat, lon

    if len(out) > 300 * 1024:
        raise ValueError(f'asset too large: {len(out)} bytes')
    OUT.parent.mkdir(parents=True, exist_ok=True)
    OUT.write_bytes(out)
    print(f'{OUT}: {len(countries)} countries, {points_total} points, {len(out)} bytes')


main()
