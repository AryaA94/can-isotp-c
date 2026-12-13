#!/usr/bin/env python3
"""Compare `candecode --csv` with a cantools reference decode of the same inputs.

Modes
  --dbc F --log F [--golden F]   check one DBC+log pair (optionally also byte-compare
                                 candecode's output with a committed golden CSV)
  --dbc F --log F --write-golden F   write the cantools reference output as the golden CSV
  --random N [--seed S]          generate N SYNTHETIC random DBC+log pairs and compare

The reference never uses libcan: the log is read with python-can's candump reader
(frames: id, extended flag, data, remote/FD flags) and signals are decoded by cantools
(decode_choices=False, allow_truncated=True), formatted with '%.17g' like candecode --csv.
Timestamps are printed with %.6f, so logs must use 6 decimals (all generated ones do).
Exit status 0 only if there are no mismatches.
"""
import argparse
import io
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import can
import cantools

HEADER = 'timestamp,interface,can_id,message,signal,value,unit'


def csv_field(s):
    if any(ch in s for ch in ',"\n\r'):
        return '"' + s.replace('"', '""') + '"'
    return s


def signal_order(dbc_text):
    """Signal names per message id, in file order (only used to order the output)."""
    order, cur = {}, None
    for line in dbc_text.splitlines():
        m = re.match(r'\s*BO_\s+(\d+)\s', line)
        if m:
            cur = int(m.group(1)) & 0x7FFFFFFF
            order[cur] = []
            continue
        m = re.match(r'\s*SG_\s+(\w+)\s', line)
        if m and cur is not None:
            order[cur].append(m.group(1))
    return order


def read_log(path):
    """Frames from python-can's candump reader (it does not accept '#' comment lines)."""
    lines = [ln for ln in Path(path).read_text().splitlines()
             if ln.strip() and not ln.lstrip().startswith('#')]
    return list(can.CanutilsLogReader(io.StringIO('\n'.join(lines) + '\n')))


def reference_rows(dbc_path, log_path):
    text = Path(dbc_path).read_text()
    db = cantools.database.load_string(text, database_format='dbc', strict=True)
    order = signal_order(text)
    rows = []
    for m in read_log(log_path):
        if m.is_remote_frame or m.is_fd:
            continue
        fid = m.arbitration_id
        try:
            msg = db.get_message_by_frame_id(fid)
        except KeyError:
            continue
        if msg.is_extended_frame != m.is_extended_id:
            continue
        vals = msg.decode(bytes(m.data), decode_choices=False, scaling=True, allow_truncated=True)
        for name in order[fid]:
            if name not in vals:
                continue
            sig = msg.get_signal_by_name(name)
            rows.append(','.join(['%.6f' % m.timestamp, str(m.channel), f'0x{fid:X}',
                                  csv_field(msg.name), csv_field(name),
                                  '%.17g' % float(vals[name]), csv_field(sig.unit or '')]))
    return rows


def run_candecode(binary, dbc, log):
    p = subprocess.run([binary, '--csv', str(dbc), str(log)], capture_output=True, text=True)
    if p.returncode != 0:
        raise SystemExit(f'candecode failed ({p.returncode}): {p.stderr.strip()}')
    lines = p.stdout.splitlines()
    assert lines[0] == HEADER, lines[0]
    return lines[1:]


def compare(label, got, want):
    bad = 0
    if len(got) != len(want):
        print(f'{label}: row count differs: candecode {len(got)} vs cantools {len(want)}')
        bad += 1
    for i, (g, w) in enumerate(zip(got, want)):
        if g != w:
            bad += 1
            if bad <= 10:
                print(f'{label}: row {i}:\n  candecode: {g}\n  cantools : {w}')
    return bad


# ---------- random (synthetic) DBC + log generation ----------

def gen_random_case(rng, workdir):
    """Return (dbc_path, log_path). Messages get random non-overlapping signals."""
    n_msgs = rng.randint(2, 6)
    ids = set()
    msgs = []
    while len(msgs) < n_msgs:
        ext = rng.random() < 0.3
        fid = rng.randint(1, 0x1FFFFFFF if ext else 0x7FF)
        if fid in ids or (fid & 0x7FF) in ids:  # cantools conflates std/ext ids with equal low bits
            continue
        ids.add(fid)
        ids.add(fid & 0x7FF)
        msgs.append((fid, ext, rng.randint(1, 8)))
    out = ['VERSION ""', '', 'NS_ :', '', 'BS_:', '', 'BU_: N', '']
    sigdefs = {}
    for fid, ext, dlc in msgs:
        dbc_id = fid | (0x80000000 if ext else 0)
        header = f'BO_ {dbc_id} M{fid}: {dlc} N'
        chosen = []
        for k in range(rng.randint(1, 6)):
            for _try in range(30):
                order = rng.choice('01')
                length = rng.randint(1, min(32, dlc * 8))
                start = rng.randint(0, dlc * 8 - 1)
                f = rng.choice([1, 0.5, 0.25, 0.1, 0.01, 2, -1, 1.5])
                o = rng.choice([0, -40, 100, 0.5, -273.15])
                sg = rng.choice('+-')
                unit = rng.choice(['', 'rpm', 'km/h', 'degC', 'a,b'])
                line = f' SG_ S{k} : {start}|{length}@{order}{sg} ({f!r},{o!r}) [0|0] "{unit}" N'
                trial = '\n'.join(['VERSION ""', 'NS_ :', 'BS_:', 'BU_: N', header, *chosen, line, ''])
                try:
                    cantools.database.load_string(trial, database_format='dbc', strict=True)
                except Exception:
                    continue  # invalid layout or overlap
                chosen.append(line)
                break
        out.append(header)
        out.extend(chosen)
        out.append('')
        sigdefs[fid] = (ext, dlc)
    dbc = Path(workdir) / 'rand.dbc'
    dbc.write_text('\n'.join(out) + '\n')

    lines, t = ['# random synthetic log'], 1000.0
    for _ in range(rng.randint(30, 120)):
        t += rng.random()
        iface = rng.choice(['can0', 'vcan0', 'can1'])
        r = rng.random()
        if r < 0.08:  # id not in the DBC
            fid = rng.randint(1, 0x7FF)
            if fid in ids:
                continue
            lines.append(f'({t:.6f}) {iface} {fid:03X}#{rng.getrandbits(32):08X}')
        elif r < 0.12:
            fid = next(iter(sigdefs))
            lines.append(f'({t:.6f}) {iface} {fid:03X}#R' if not sigdefs[fid][0] else f'({t:.6f}) {iface} {fid:08X}#R')
        elif r < 0.15:
            lines.append(f'({t:.6f}) {iface} 123##1AABBCC')
        else:
            fid = rng.choice(list(sigdefs))
            ext, dlc = sigdefs[fid]
            n = dlc if rng.random() < 0.8 else rng.randint(0, dlc)
            data = bytes(rng.getrandbits(8) for _ in range(n))
            if n and rng.random() < 0.3:
                data = bytes([0xFF] * n)
            hexid = f'{fid:08X}' if ext else f'{fid:03X}'
            lines.append(f'({t:.6f}) {iface} {hexid}#{data.hex().upper()}')
    log = Path(workdir) / 'rand.log'
    log.write_text('\n'.join(lines) + '\n')
    return dbc, log


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--candecode', required=True, help='path to the candecode binary')
    ap.add_argument('--dbc')
    ap.add_argument('--log')
    ap.add_argument('--golden', help='committed golden CSV to compare byte-for-byte')
    ap.add_argument('--write-golden', help='write cantools reference output to this file')
    ap.add_argument('--random', type=int, default=0)
    ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args()

    bad = 0
    if a.dbc and a.log:
        want = reference_rows(a.dbc, a.log)
        if a.write_golden:
            Path(a.write_golden).write_text('\n'.join([HEADER] + want) + '\n')
            print(f'wrote {len(want)} golden rows to {a.write_golden} (cantools {cantools.__version__}, python-can {can.__version__})')
            return 0
        got = run_candecode(a.candecode, a.dbc, a.log)
        bad += compare('sample', got, want)
        msg = (f'sample: {len(got)} signal values compared with cantools {cantools.__version__} '
               f'+ python-can {can.__version__}')
        if a.golden:
            golden = Path(a.golden).read_text()
            produced = '\n'.join([HEADER] + got) + '\n'
            if golden != produced:
                bad += 1
                print('golden file differs from candecode output')
            msg += '; identical to golden file' if golden == produced else ''
        print(msg + f', mismatches={bad}')
    if a.random:
        rng = random.Random(a.seed)
        total_rows = total_cases = 0
        for case in range(a.random):
            with tempfile.TemporaryDirectory() as td:
                dbc, log = gen_random_case(rng, td)
                want = reference_rows(dbc, log)
                got = run_candecode(a.candecode, dbc, log)
                bad += compare(f'random case {case}', got, want)
                total_rows += len(got)
                total_cases += 1
        print(f'random: {total_cases} synthetic DBC+log pairs, {total_rows} signal values '
              f'compared with cantools {cantools.__version__} + python-can {can.__version__}, '
              f'mismatches={bad}')
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main())
