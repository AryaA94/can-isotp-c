#!/usr/bin/env python3
"""Write examples/sample.log: a SYNTHETIC candump -L style log for examples/sample.dbc.

Signal values follow simple made-up functions; frames are packed with cantools'
encoder. Also includes a few lines candecode must handle without decoding:
an unknown id, a remote frame, a CAN FD frame, a short frame and a comment.
"""
import math
import sys

import cantools

dbc_path, out_path = sys.argv[1], sys.argv[2]
db = cantools.database.load_file(dbc_path, strict=True)
eng = db.get_message_by_name('EngineData')
brk = db.get_message_by_name('BrakeStatus')
cru = db.get_message_by_name('CruiseControl')

lines = ['# synthetic sample log (not recorded from a real bus)']
t = 1700000000.0
for i in range(40):
    t += 0.01
    s = i / 40.0
    frames = [
        (eng, {'EngineSpeed': 800 + 3000 * s, 'CoolantTemp': 20 + 70 * s,
               'ThrottlePos': 100 * abs(math.sin(3 * s)), 'SteeringAngle': 150 * math.sin(6 * s)}),
        (brk, {'BrakePressure': 40 * s * s, 'AbsActive': 1 if 0.55 < s < 0.7 else 0,
               'WheelSpeedFL': 120 * s - 20}),
        (cru, {'SetSpeed': 100, 'TargetGap': 1.5 + 0.5 * s, 'Torque': -60 + 150 * s}),
    ]
    for msg, vals in frames:
        data = msg.encode(vals, scaling=True, padding=False, strict=True)
        data = data[:msg.length]
        fid = f'{msg.frame_id:08X}' if msg.is_extended_frame else f'{msg.frame_id:03X}'
        lines.append(f'({t:.6f}) can0 {fid}#{data.hex().upper()}')
    if i == 10:
        lines.append(f'({t + 0.001:.6f}) can0 7FF#0102030405060708')   # id not in the DBC
        lines.append(f'({t + 0.002:.6f}) can0 100#R')                  # remote frame
        lines.append(f'({t + 0.003:.6f}) can0 100##1000102030405060708090A0B0C0D0E0F')  # CAN FD
        lines.append(f'({t + 0.004:.6f}) can0 100#4005')               # short: only EngineSpeed fits
        lines.append(f'({t + 0.005:.6f}) can0 200#')                   # dlc 0

with open(out_path, 'w') as fh:
    fh.write('\n'.join(lines) + '\n')
print(f'wrote {len(lines)} lines to {out_path}', file=sys.stderr)
