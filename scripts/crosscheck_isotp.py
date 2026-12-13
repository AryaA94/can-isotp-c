#!/usr/bin/env python3
"""Cross-check libcan's ISO-TP against an independent implementation (python-can-isotp).

For every combination of message length, block size, STmin and padding this runs, on a shared
virtual millisecond clock (the Python library's timers are pointed at it):

  c_to_py : libcan sends, can-isotp receives.   Checks: the message arrives intact, no errors on
            either side, can-isotp's flow control (block size, STmin) is obeyed by libcan.
  py_to_c : can-isotp sends, libcan receives.   Same checks, with libcan's flow control.

and then compares the data frames (SF/FF/CF) that the two libraries produce for the same message:
they must be byte-identical, including the padding.

Usage: crosscheck_isotp.py [--peer build/tools/isotp_peer/isotp_peer] [--seed 1] [--quick]
Exit status 0 if there is no mismatch.
"""
import argparse
import itertools
import logging
import random
import subprocess
import sys
from pathlib import Path

import isotp
import isotp.protocol
import isotp.tools

ROOT = Path(__file__).resolve().parent.parent
C_ID, PY_ID = 0x7E0, 0x7E8  # libcan transmits on C_ID; the Python side transmits on PY_ID


class VirtualClock:
    """Stands in for the `time` module inside python-can-isotp, in whole milliseconds."""
    now_ms = 0

    def perf_counter_ns(self):
        return self.now_ms * 1_000_000

    def perf_counter(self):
        return self.now_ms / 1000.0

    def sleep(self, _s):
        pass

    def time(self):
        return self.now_ms / 1000.0


logging.disable(logging.CRITICAL)  # python-can-isotp logs every protocol error; they are also reported below
CLOCK = VirtualClock()
isotp.tools.time = CLOCK
isotp.protocol.time = CLOCK


class Peer:
    """One libcan ISO-TP link behind the isotp_peer text protocol."""

    def __init__(self, exe):
        self.p = subprocess.Popen([str(exe)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, bufsize=1)

    def cmd(self, line):
        self.p.stdin.write(line + "\n")
        self.p.stdin.flush()
        return self.p.stdout.readline().strip()

    def close(self):
        self.p.stdin.close()
        self.p.wait(timeout=10)


class PyNode:
    def __init__(self, params):
        self.inbox, self.out, self.errors = [], [], []
        addr = isotp.Address(isotp.AddressingMode.Normal_11bits, txid=PY_ID, rxid=C_ID)
        self.layer = isotp.TransportLayerLogic(rxfn=self._rx, txfn=self.out.append, address=addr,
                                               error_handler=self.errors.append, params=params)

    def _rx(self, _timeout):
        return self.inbox.pop(0) if self.inbox else None


def py_params(bs, stmin, pad):
    return {"blocksize": bs, "stmin": stmin, "tx_padding": 0xCC if pad else None,
            "rx_flowcontrol_timeout": 1000, "rx_consecutive_frame_timeout": 1000,
            "wftmax": 10, "tx_data_length": 8, "can_fd": False, "blocking_send": False}


def spacing_ms(stmin):
    """STmin byte -> ms the sender must leave, on a 1 ms tick (100..900 us round up to 1)."""
    return stmin if stmin <= 0x7F else 1


def run(peer, direction, data, bs, stmin, pad, max_ticks=40000):
    """Returns (frames_from_sender, error_text or None). frames_from_sender = list of (t, kind, bytes)."""
    CLOCK.now_ms = 0
    hexdata = data.hex().upper()
    if direction == "c_to_py":
        # libcan sends; the Python side receives and advertises (bs, stmin)
        assert peer.cmd(f"INIT {C_ID:X} {PY_ID:X} 0 0 {int(pad)} 4095") == "OK"
        py = PyNode(py_params(bs, stmin, pad))
        assert peer.cmd(f"SEND {hexdata}") == "OK"
    else:
        # Python sends; libcan receives and advertises (bs, stmin)
        assert peer.cmd(f"INIT {C_ID:X} {PY_ID:X} {bs} {stmin} {int(pad)} 4095") == "OK"
        py = PyNode(py_params(0, 0, pad))
        py.layer.send(bytearray(data))
    to_c, to_py, timeline, received = [], [], [], None
    quiet = 0
    for t in range(max_ticks):
        CLOCK.now_ms = t
        for fid, h in to_c:
            r = peer.cmd(f"FRAME {t} {fid:X} {h or '-'}")
            if r != "OK":
                return timeline, f"libcan rejected a frame at t={t}: {r}"
        to_c = []
        for m in to_py:
            py.inbox.append(m)
        to_py = []
        r = peer.cmd(f"POLL {t}")
        if r.startswith("ERR"):
            return timeline, f"libcan poll error at t={t}: {r}"
        if r.startswith("FRAME"):
            _, fid, h = r.split()
            h = "" if h == "-" else h
            raw = bytes.fromhex(h)
            to_py.append(isotp.CanMessage(arbitration_id=int(fid, 16), data=bytearray(raw), dlc=len(raw)))
            timeline.append((t, "C", raw))
        py.layer.process()
        for m in py.out:
            raw = bytes(m.data)
            to_c.append((m.arbitration_id, raw.hex().upper()))
            timeline.append((t, "P", raw))
        py.out.clear()
        if py.errors:
            return timeline, f"python-can-isotp reported: {py.errors[0]!r}"
        if direction == "c_to_py":
            msg = py.layer.recv()
            if msg is not None:
                received = bytes(msg)
        else:
            r = peer.cmd("RECV")
            if r.startswith("MSG"):
                received = bytes.fromhex(r.split()[1])
        if received is not None:
            quiet += 1
            if quiet > 3:  # a few more ticks: nothing stray may follow the message
                break
    if received is None:
        return timeline, "message never arrived"
    if received != data:
        return timeline, f"message differs (got {len(received)} bytes, expected {len(data)})"
    return timeline, None


def sender_frames(timeline, who):
    return [raw for (_, w, raw) in timeline if w == who]


def kind(raw):
    return raw[0] >> 4


def check_flow_rules(timeline, sender, bs, stmin, where):
    """The sender must obey the receiver's block size and STmin. Returns an error string or None."""
    receiver = "P" if sender == "C" else "C"
    last_cf_t, in_block = None, 0
    for t, who, raw in timeline:
        if who == receiver and kind(raw) == 3:
            in_block = 0
        elif who == sender and kind(raw) == 2:
            if last_cf_t is not None and in_block != 0 and t - last_cf_t < spacing_ms(stmin):
                return f"{where}: CFs {t - last_cf_t} ms apart, STmin needs {spacing_ms(stmin)}"
            last_cf_t = t
            in_block += 1
            if bs and in_block > bs:
                return f"{where}: {in_block} CFs sent in one block, block size is {bs}"
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--peer", default=str(ROOT / "build" / "tools" / "isotp_peer" / "isotp_peer"))
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--quick", action="store_true", help="fewer lengths (for a fast smoke run)")
    args = ap.parse_args()

    rng = random.Random(args.seed)
    lengths = [1, 2, 6, 7, 8, 9, 13, 14, 15, 20, 62, 63, 100, 255, 1000, 4095]
    lengths += [rng.randint(8, 4095) for _ in range(4 if args.quick else 12)]
    if args.quick:
        lengths = [1, 7, 8, 20, 100, 4095] + lengths[-4:]
    combos = list(itertools.product(lengths, [0, 1, 3, 8], [0, 3, 0xF1], [False, True]))

    peer = Peer(args.peer)
    bad, frames_compared, runs = [], 0, 0
    try:
        for n, bs, stmin, pad in combos:
            data = bytes(rng.getrandbits(8) for _ in range(n))
            tag = f"len={n} bs={bs} stmin={stmin:#x} pad={int(pad)}"
            res = {}
            for direction in ("c_to_py", "py_to_c"):
                runs += 1
                timeline, err = run(peer, direction, data, bs, stmin, pad)
                if err is None:
                    sender = "C" if direction == "c_to_py" else "P"
                    err = check_flow_rules(timeline, sender, bs, stmin, direction)
                if err:
                    bad.append(f"{tag} {direction}: {err}")
                res[direction] = sender_frames(timeline, "C" if direction == "c_to_py" else "P")
            # data frames only (SF/FF/CF); flow-control frames are checked by behaviour above
            a = [f for f in res["c_to_py"] if kind(f) != 3]
            b = [f for f in res["py_to_c"] if kind(f) != 3]
            frames_compared += len(a)
            if a != b:
                i = next((k for k in range(min(len(a), len(b))) if a[k] != b[k]), min(len(a), len(b)))
                bad.append(f"{tag}: sender frames differ at index {i}: libcan "
                           f"{a[i].hex() if i < len(a) else None} vs python-can-isotp "
                           f"{b[i].hex() if i < len(b) else None}")
    finally:
        peer.close()

    print(f"python-can-isotp {isotp.__version__}; combinations: {len(combos)}; transfers run: {runs}")
    print(f"data frames compared byte-for-byte: {frames_compared}")
    print(f"mismatches: {len(bad)}")
    for line in bad[:15]:
        print("  ", line)
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
