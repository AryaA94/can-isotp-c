#!/usr/bin/env python3
"""Run candecode and cantools over the public commaai/opendbc DBC files.

PUBLIC DATA: the DBC files are real-world files published in the commaai/opendbc repository (MIT licensed) and are
downloaded by scripts/fetch_opendbc.sh. The CAN frames are SYNTHETIC: for every message in a DBC
the script generates random payloads (some with a shortened DLC). Nothing here is a vehicle log.

For each DBC file:
  1. cantools loads it (strict=False). If cantools itself rejects the file, that is recorded.
  2. candecode parses it. If it rejects the file, the reason is recorded and classified.
  3. If candecode accepted it, a synthetic log is generated and `candecode --csv` is compared with a
     cantools + python-can reference decode, row by row (same method as golden_candecode.py).

Exit status is 0 only if every accepted file decodes with 0 mismatches and no rejection is
unclassified (a crash, a signal or an unknown diagnostic would be a failure). Files that cantools
rejects but candecode accepts are reported as 'rejected by cantools only' and are not failures:
there is nothing to compare them with.

usage: opendbc_check.py --candecode build/tools/candecode/candecode [--dir data/opendbc/opendbc/dbc]
"""
import argparse
import collections
import random
import re
import subprocess
import sys
import tempfile
from pathlib import Path

import cantools

sys.path.insert(0, str(Path(__file__).resolve().parent))
import golden_candecode as gold  # noqa: E402  (reference helpers: csv_field, signal_order, ...)

# candecode's diagnostics -> short category used in the summary
REASONS = [
    ('multiplexed signals are not supported', 'multiplexed signals'),
    ('message id too large', 'message id too large for its frame format'),
    ('dlc', 'message dlc > 8 (CAN FD style)'),
    ('duplicate', 'duplicate message id'),
    ('does not fit', 'signal does not fit its message'),
    ('invalid signal definition', 'signal definition libcan rejects (layout, factor or range)'),
]
PSEUDO_MESSAGE = 'VECTOR__INDEPENDENT_SIG_MSG'  # Vector's holder for signals that are on no frame


def classify(msg):
    low = msg.lower()
    for needle, label in REASONS:
        if needle in low:
            return label
    return None


def load_reference(path):
    try:
        return cantools.database.load_file(str(path), strict=False, encoding='cp1252'), None
    except Exception as exc:  # cantools raises several types; the text is what we record
        return None, str(exc).replace('\n', ' ')[:110]


def make_log(db, rng, frames_per_message, path):
    lines, t = [], 1000.0
    for msg in db.messages:
        if msg.name == PSEUDO_MESSAGE:
            continue
        n = msg.length
        for _ in range(frames_per_message):
            dlc = n if rng.random() < 0.75 else rng.randint(0, n)
            data = bytes(rng.randrange(256) for _ in range(dlc))
            t += 0.001
            fid = f'{msg.frame_id:08X}' if msg.is_extended_frame else f'{msg.frame_id:03X}'
            lines.append(f'({t:.6f}) can0 {fid}#{data.hex().upper()}')
    Path(path).write_text('\n'.join(lines) + '\n')
    return len(lines)


def reference_rows(db, text, log_path):
    order = gold.signal_order(text)
    rows = []
    for m in gold.read_log(log_path):
        try:
            msg = db.get_message_by_frame_id(m.arbitration_id)
        except KeyError:
            continue
        if msg.is_extended_frame != m.is_extended_id:
            continue
        vals = msg.decode(bytes(m.data), decode_choices=False, scaling=True, allow_truncated=True)
        for name in order.get(m.arbitration_id, []):
            if name not in vals:
                continue
            sig = msg.get_signal_by_name(name)
            rows.append(','.join(['%.6f' % m.timestamp, str(m.channel), f'0x{m.arbitration_id:X}',
                                  gold.csv_field(msg.name), gold.csv_field(name),
                                  '%.17g' % float(vals[name]), gold.csv_field(sig.unit or '')]))
    return rows


def features(db):
    sigs = [s for m in db.messages for s in m.signals]
    return {
        'messages': len(db.messages),
        'signals': len(sigs),
        'float': sum(1 for s in sigs if s.is_float),
        'mux': sum(1 for s in sigs if s.is_multiplexer or s.multiplexer_ids is not None),
    }


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--candecode', required=True)
    ap.add_argument('--dir', default='data/opendbc/opendbc/dbc')
    ap.add_argument('--frames-per-message', type=int, default=20)
    ap.add_argument('--seed', type=int, default=1)
    args = ap.parse_args()

    files = sorted(Path(args.dir).glob('*.dbc'))
    if not files:
        sys.exit(f'no .dbc files in {args.dir}; run scripts/fetch_opendbc.sh first')

    rng = random.Random(args.seed)
    rejected = collections.Counter()
    ref_rejected = []
    accepted, values, mismatches, unclassified = [], 0, 0, 0
    accepted_with_float = []
    lenient = []

    with tempfile.TemporaryDirectory() as tmp:
        empty = Path(tmp, 'empty.log')
        empty.write_text('')
        print(f'{"file":38} {"msgs":>5} {"sigs":>6}  result')
        for path in files:
            db, ref_err = load_reference(path)
            probe = subprocess.run([args.candecode, '--csv', str(path), str(empty)],
                                   capture_output=True, text=True)
            name = path.name
            if db is None:
                if probe.returncode == 0:
                    lenient.append(name)
                    print(f'{name:38} {"-":>5} {"-":>6}  cantools rejects, candecode accepts (no reference to compare): {ref_err[:70]}')
                else:
                    ref_rejected.append(name)
                    print(f'{name:38} {"-":>5} {"-":>6}  rejected by both (cantools: {ref_err[:60]}...)')
                continue
            f = features(db)
            if probe.returncode != 0:
                err = probe.stderr.strip()
                label = classify(err)
                if label is None or probe.returncode < 0:
                    unclassified += 1
                    label = f'UNCLASSIFIED: {err[:80]}'
                rejected[label] += 1
                where = re.sub(r'^.*/(\S+\.dbc:\d+):.*$', r'\1', err.splitlines()[0]) if err else ''
                print(f'{name:38} {f["messages"]:>5} {f["signals"]:>6}  candecode rejects at {where.split(":", 1)[-1]}: {label}')
                continue

            log = Path(tmp, name + '.log')
            n_frames = make_log(db, rng, args.frames_per_message, log)
            text = path.read_text(encoding='cp1252')
            want = reference_rows(db, text, log)
            run = subprocess.run([args.candecode, '--csv', str(path), str(log)],
                                 capture_output=True, text=True)
            got = run.stdout.splitlines()[1:] if run.returncode == 0 else []
            bad = gold.compare(name, got, want) if run.returncode == 0 else 1
            accepted.append(name)
            values += len(want)
            mismatches += bad
            note = ''
            if f['float']:
                accepted_with_float.append(name)
                note = f'  (file has {f["float"]} float signals)'
            print(f'{name:38} {f["messages"]:>5} {f["signals"]:>6}  accepted; {n_frames} synthetic frames, '
                  f'{len(want)} values compared, mismatches={bad}{note}')

    print()
    print(f'files: {len(files)}   accepted by candecode: {len(accepted)}   '
          f'rejected by both cantools and candecode: {len(ref_rejected)}   '
          f'rejected by cantools only: {len(lenient)}   '
          f'rejected by candecode only: {sum(rejected.values())}')
    for label, n in rejected.most_common():
        print(f'  candecode-only rejection, {n:>2} files: {label}')
    print(f'values compared on accepted files: {values}   mismatches: {mismatches}   '
          f'unclassified: {unclassified}')
    if accepted_with_float:
        print('accepted files containing float signals: ' + ', '.join(accepted_with_float))
    return 0 if mismatches == 0 and unclassified == 0 else 1


if __name__ == '__main__':
    sys.exit(main())
