#!/usr/bin/env python3
"""Generate cross-check vectors for libcan using cantools as the reference.

All data is SYNTHETIC: random signal definitions and random frames, with the
expected answers computed by cantools (loaded from generated DBC text).
Output is one vector per line; see tests/crosscheck_vectors.c for the grammar.

    D start len I|M signed factor offset dlc databytes(hex) result
    E start len I|M signed factor offset min|none max|none physical result
    V start len I|M VALID|INVALID        (layout accepted by cantools or not)

For D vectors, dlc may be < 8 and databytes is "-" when dlc is 0; result NONE
means cantools (allow_truncated=True) did not return the signal because the
frame is too short to hold it.

Numbers are written as C99 hexadecimal floats so no precision is lost.
"""
import argparse
import random
import sys

import cantools

FACTORS = [1, 1.0, 0.5, 0.25, 0.1, 0.01, 2, 10, -1, -0.5, 1.5, 0.001, 0.0625, 3.7]
OFFSETS = [0, 0.0, -40, 100, 0.5, -273.15, 1000, -3.25]
CHUNK = 500  # messages per generated DBC (standard ids must stay < 2048)


def dbc_text(sigs):
    """sigs: list of (start, length, order 'I'|'M', signed, factor, offset, min, max)."""
    out = ['VERSION ""', '', 'NS_ :', '', 'BS_:', '', 'BU_: N', '']
    for i, (start, length, order, signed, f, o, mn, mx) in enumerate(sigs, 1):
        at = '1' if order == 'I' else '0'
        sign = '-' if signed else '+'
        lo = 0 if mn is None else mn
        hi = 0 if mx is None else mx
        out.append(f'BO_ {i} M{i}: 8 N')
        out.append(f' SG_ S{i} : {start}|{length}@{at}{sign} ({f!r},{o!r}) [{lo!r}|{hi!r}] "" N')
        out.append('')
    return '\n'.join(out) + '\n'


_valid_cache = {}


def layout_valid(start, length, order):
    """Ask cantools whether it accepts this layout (cached)."""
    key = (start, length, order)
    if key not in _valid_cache:
        try:
            cantools.database.load_string(dbc_text([(start, length, order, False, 1, 0, None, None)]),
                                          database_format='dbc', strict=True)
            _valid_cache[key] = True
        except Exception:
            _valid_cache[key] = False
    return _valid_cache[key]


def hexf(x):
    return float(x).hex()


def random_layout(rng):
    while True:
        order = rng.choice('IM')
        length = rng.choice([1, 2, 3, 4, 7, 8, 9, 12, 15, 16, 17, 24, 31, 32, 33, 48, 63, 64,
                             rng.randint(1, 64)])
        start = rng.randint(0, 63)
        if layout_valid(start, length, order):
            return start, length, order


def raw_bounds(length, signed):
    return (-(1 << (length - 1)), (1 << (length - 1)) - 1) if signed else (0, (1 << length) - 1)


def chunks(items, n):
    for i in range(0, len(items), n):
        yield items[i:i + n]


def gen_decode(rng, count, short_dlc=False):
    cases = []
    for _ in range(count):
        start, length, order = random_layout(rng)
        signed = rng.random() < 0.5
        f, o = rng.choice(FACTORS), rng.choice(OFFSETS)
        kind = rng.random()
        if kind < 0.1:
            data = bytes(8)
        elif kind < 0.2:
            data = bytes([0xFF] * 8)
        else:
            data = bytes(rng.getrandbits(8) for _ in range(8))
        if short_dlc:
            data = data[:rng.randint(0, 8)]
        cases.append((start, length, order, signed, f, o, data))
    lines = []
    for group in chunks(cases, CHUNK):
        db = cantools.database.load_string(
            dbc_text([(s, l, od, sg, f, o, None, None) for (s, l, od, sg, f, o, _) in group]),
            database_format='dbc', strict=True)
        for i, (s, l, od, sg, f, o, data) in enumerate(group, 1):
            msg = db.get_message_by_frame_id(i)
            res = msg.decode(data, decode_choices=False, scaling=True, allow_truncated=True)
            out = hexf(res[f'S{i}']) if f'S{i}' in res else 'NONE'
            lines.append(f'D {s} {l} {od} {int(sg)} {hexf(f)} {hexf(o)} {len(data)} '
                         f'{data.hex() or "-"} {out}')
    return lines


def gen_encode(rng, count, out_of_range=False):
    cases = []
    for _ in range(count):
        start, length, order = random_layout(rng)
        signed = rng.random() < 0.5
        f, o = rng.choice(FACTORS), rng.choice(OFFSETS)
        lo_raw, hi_raw = raw_bounds(length, signed)
        pick = rng.random()
        if pick < 0.15:
            raw = lo_raw
        elif pick < 0.30:
            raw = hi_raw
        else:
            raw = rng.randint(lo_raw, hi_raw)
        phys = raw * f + o
        if rng.random() < 0.25:  # exercise round-half-to-even and neighbours
            phys = (raw + rng.choice([0.5, -0.5, 0.25, 0.75])) * f + o
        if out_of_range:  # just past either end of the representable raw range
            raw = rng.choice([hi_raw + rng.randint(1, 3), lo_raw - rng.randint(1, 3)])
            phys = raw * f + o
        limit = None
        if not out_of_range and rng.random() < 0.5:
            a = rng.randint(lo_raw, hi_raw)
            b = rng.randint(lo_raw, hi_raw)
            p, q = sorted((a * f + o, b * f + o))
            if p != q:
                limit = (p, q)
        cases.append((start, length, order, signed, f, o, limit, float(phys)))
    lines = []
    for group in chunks(cases, CHUNK):
        db = cantools.database.load_string(
            dbc_text([(s, l, od, sg, f, o, None if lim is None else lim[0],
                       None if lim is None else lim[1])
                      for (s, l, od, sg, f, o, lim, _) in group]),
            database_format='dbc', strict=True)
        for i, (s, l, od, sg, f, o, lim, phys) in enumerate(group, 1):
            msg = db.get_message_by_frame_id(i)
            try:
                res = msg.encode({f'S{i}': phys}, scaling=True, padding=False, strict=True).hex()
            except (cantools.database.errors.EncodeError, OverflowError):
                res = 'RANGE'
            mn = 'none' if lim is None else hexf(lim[0])
            mx = 'none' if lim is None else hexf(lim[1])
            lines.append(f'E {s} {l} {od} {int(sg)} {hexf(f)} {hexf(o)} {mn} {mx} {hexf(phys)} {res}')
    return lines


def gen_validity():
    """Every (start, length, order): does cantools accept the layout?"""
    return [f'V {st} {ln} {od} {"VALID" if layout_valid(st, ln, od) else "INVALID"}'
            for od in 'IM' for st in range(64) for ln in range(1, 65)]


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--decode', type=int, default=20000)
    ap.add_argument('--encode', type=int, default=20000)
    ap.add_argument('--short-dlc', type=int, default=10000)
    ap.add_argument('--out-of-range', type=int, default=5000)
    ap.add_argument('--out', required=True)
    a = ap.parse_args()
    rng = random.Random(a.seed)
    lines = (gen_decode(rng, a.decode) + gen_encode(rng, a.encode)
             + gen_decode(rng, a.short_dlc, short_dlc=True)
             + gen_encode(rng, a.out_of_range, out_of_range=True)
             + gen_validity())
    with open(a.out, 'w') as fh:
        fh.write('\n'.join(lines) + '\n')
    print(f'cantools {cantools.__version__}: wrote {len(lines)} vectors to {a.out}', file=sys.stderr)


if __name__ == '__main__':
    main()
