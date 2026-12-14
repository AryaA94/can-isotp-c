#!/usr/bin/env python3
"""Cross-check libcan's ISO-TP against an independent implementation (python-can-isotp).

For every combination of message length, block size, STmin, padding and frame size (classic 8
bytes, or CAN FD 12..64) this runs, on a shared
virtual millisecond clock (the Python library's timers are pointed at it):

  c_to_py : libcan sends, can-isotp receives.   Checks: the message arrives intact, no errors on
            either side, can-isotp's flow control (block size, STmin) is obeyed by libcan.
  py_to_c : can-isotp sends, libcan receives.   Same checks, with libcan's flow control.

and then compares the data frames (SF/FF/CF) that the two libraries produce for the same message:
they must be byte-identical, including the padding, the frame length and the FD flag.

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
C_ADDR, PY_ADDR, AE = 0x55, 0xF1, 0x99  # extended addressing: each node's address; mixed: the extension
RX_CAP = 20000  # receive buffer on both sides; above 4095 bytes the first frame uses the 32-bit length escape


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


class Mode:
    """One addressing set-up: python-can-isotp's Address and the matching libcan INIT arguments."""

    def __init__(self, name, py_addr, c_mode, c_tx_addr, c_rx_addr, py_tx_addr):
        self.name, self.py_addr = name, py_addr
        self.ext = py_addr.is_tx_29bits()
        self.py_tx_id, self.c_tx_id = py_addr.get_tx_arbitration_id(), py_addr.get_rx_arbitration_id()
        self.a = 0 if c_mode == 0 else 1  # address bytes in front of the ISO-TP header
        self.c_byte, self.py_byte = c_tx_addr, py_tx_addr  # byte 0 each side must send
        self.c_args = f"{c_mode} {c_tx_addr:X} {c_rx_addr:X} {int(self.ext)}"


AM = isotp.AddressingMode
MODES = [
    Mode("normal_11", isotp.Address(AM.Normal_11bits, txid=PY_ID, rxid=C_ID), 0, 0, 0, None),
    # extended: Python is node PY_ADDR talking to C_ADDR; libcan writes PY_ADDR, accepts C_ADDR
    Mode("extended_11", isotp.Address(AM.Extended_11bits, txid=PY_ID, rxid=C_ID, target_address=C_ADDR,
                                      source_address=PY_ADDR), 1, PY_ADDR, C_ADDR, C_ADDR),
    Mode("extended_29", isotp.Address(AM.Extended_29bits, txid=0x18DA55F1, rxid=0x18DAF155,
                                      target_address=C_ADDR, source_address=PY_ADDR), 1, PY_ADDR, C_ADDR, C_ADDR),
    Mode("mixed_11", isotp.Address(AM.Mixed_11bits, txid=PY_ID, rxid=C_ID, address_extension=AE), 2, AE, AE, AE),
    Mode("mixed_29", isotp.Address(AM.Mixed_29bits, source_address=PY_ADDR, target_address=C_ADDR,
                                   address_extension=AE), 2, AE, AE, AE),
]


class PyNode:
    def __init__(self, params, addr):
        self.inbox, self.out, self.errors = [], [], []
        self.layer = isotp.TransportLayerLogic(rxfn=self._rx, txfn=self.out.append, address=addr,
                                               error_handler=self.errors.append, params=params)

    def _rx(self, _timeout):
        return self.inbox.pop(0) if self.inbox else None


def py_params(bs, stmin, pad, dl=8, brs=False):
    """Parameters for python-can-isotp. libcan's `pad` means: classic frames are padded to 8 bytes;
    CAN FD frames are rounded up to a legal length and never shorter than 8 bytes."""
    params = {"blocksize": bs, "stmin": stmin, "tx_padding": 0xCC if pad else None,
              "rx_flowcontrol_timeout": 1000, "rx_consecutive_frame_timeout": 1000,
              "wftmax": 10, "tx_data_length": dl, "can_fd": dl > 8, "blocking_send": False,
              "max_frame_size": RX_CAP, "bitrate_switch": brs}
    if dl > 8 and pad:
        params["tx_data_min_length"] = 8
    return params


def spacing_ms(stmin):
    """STmin byte -> ms the sender must leave, on a 1 ms tick (100..900 us round up to 1)."""
    return stmin if stmin <= 0x7F else 1


def flags(is_fd, brs):
    """Frame format as one number: 0 classic, 1 CAN FD, 3 CAN FD with the bit-rate switch."""
    return int(bool(is_fd)) + 2 * int(bool(brs))


def run(peer, direction, data, bs, stmin, pad, dl=8, mode=MODES[0], brs=False, confirm=False, max_ticks=40000):
    """Returns (timeline, error_text or None). timeline = list of (t, who, bytes, flags)."""
    CLOCK.now_ms = 0
    hexdata = data.hex().upper()
    if direction == "c_to_py":
        # libcan sends; the Python side receives and advertises (bs, stmin)
        assert peer.cmd(f"INIT {mode.c_tx_id:X} {mode.py_tx_id:X} 0 0 {int(pad)} {RX_CAP} {dl} {mode.c_args} {int(brs)} {int(confirm)}") == "OK"
        py = PyNode(py_params(bs, stmin, pad, dl, brs), mode.py_addr)
        assert peer.cmd(f"SEND {hexdata}") == "OK"
    else:
        # Python sends; libcan receives and advertises (bs, stmin)
        assert peer.cmd(f"INIT {mode.c_tx_id:X} {mode.py_tx_id:X} {bs} {stmin} {int(pad)} {RX_CAP} {dl} "
                        f"{mode.c_args} {int(brs)} {int(confirm)}") == "OK"
        py = PyNode(py_params(0, 0, pad, dl, brs), mode.py_addr)
        py.layer.send(bytearray(data))
    to_c, to_py, timeline, received = [], [], [], None
    unconfirmed = False
    quiet = 0
    for t in range(max_ticks):
        CLOCK.now_ms = t
        for fid, h, is_fd, f_brs in to_c:
            r = peer.cmd(f"FRAME {t} {fid:X} {h or '-'} {int(is_fd)} {int(f_brs)}")
            if r != "OK":
                return timeline, f"libcan rejected a frame at t={t}: {r}"
        to_c = []
        for m in to_py:
            py.inbox.append(m)
        to_py = []
        if unconfirmed:  # libcan's last frame went out on the bus during the previous tick
            r = peer.cmd(f"CONFIRM {t}")
            if r != "OK":
                return timeline, f"libcan rejected the confirmation at t={t}: {r}"
            unconfirmed = False
        r = peer.cmd(f"POLL {t}")
        if r.startswith("ERR"):
            return timeline, f"libcan poll error at t={t}: {r}"
        if r.startswith("FRAME"):
            _, fid, h, fd_flag, brs_flag = r.split()
            h = "" if h == "-" else h
            raw = bytes.fromhex(h)
            to_py.append(isotp.CanMessage(arbitration_id=int(fid, 16), data=bytearray(raw), dlc=len(raw),
                                          is_fd=fd_flag == "1", extended_id=mode.ext,
                                          bitrate_switch=brs_flag == "1"))
            timeline.append((t, "C", raw, flags(fd_flag == "1", brs_flag == "1")))
            unconfirmed = confirm
        py.layer.process()
        for m in py.out:
            raw = bytes(m.data)
            to_c.append((m.arbitration_id, raw.hex().upper(), bool(m.is_fd), bool(m.bitrate_switch)))
            timeline.append((t, "P", raw, flags(m.is_fd, m.bitrate_switch)))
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
    want = flags(dl > 8, brs and dl > 8)
    for ft, who, _raw, fl in timeline:  # every frame, flow control included, in the link's format
        if fl != want:
            return timeline, f"{who} frame at t={ft} has format {fl}, expected {want}"
    if received is None:
        return timeline, "message never arrived"
    if received != data:
        return timeline, f"message differs (got {len(received)} bytes, expected {len(data)})"
    return timeline, None


def strip_address(timeline, mode):
    """Check that every frame starts with its sender's address byte (extended / mixed), then drop that
    byte, so the rest of the checks see plain ISO-TP frames. Returns (timeline, error or None)."""
    if mode.a == 0:
        return timeline, None
    out = []
    for t, who, raw, fd in timeline:
        want = mode.c_byte if who == "C" else mode.py_byte
        if not raw or raw[0] != want:
            return timeline, f"{who} frame at t={t} starts {raw[:1].hex()}, expected address byte {want:02x}"
        out.append((t, who, raw[1:], fd))
    return out, None


def sender_frames(timeline, who):
    return [(raw, fd) for (_, w, raw, fd) in timeline if w == who]


def kind(raw):
    return raw[0] >> 4


def check_flow_rules(timeline, sender, bs, stmin, where):
    """The sender must obey the receiver's block size and STmin. Returns an error string or None."""
    receiver = "P" if sender == "C" else "C"
    last_cf_t, in_block = None, 0
    for t, who, raw, _fd in timeline:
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


class FuncCase:
    """One functional addressing set-up: python-can-isotp's Address and libcan's INIT / FUNC arguments."""

    def __init__(self, name, addr, c_args, c_tx, c_rx, f_tx, f_rx, f_addrs, a, py_to_c):
        self.name, self.addr, self.c_args = name, addr, c_args
        self.c_tx, self.c_rx, self.f_tx, self.f_rx, self.f_addrs = c_tx, c_rx, f_tx, f_rx, f_addrs
        self.a = a              # address bytes in front of the ISO-TP header
        self.py_to_c = py_to_c  # can the other library's functional frame be delivered to libcan?
        self.ext = addr.is_tx_29bits()


def func_cases():
    T = isotp.TargetAddressType
    cases = []
    n = isotp.Address(AM.NormalFixed_29bits, source_address=PY_ADDR, target_address=C_ADDR)
    cases.append(FuncCase("normal_fixed_29", n, "0 0 0 1", n.get_rx_arbitration_id(T.Physical),
                          n.get_tx_arbitration_id(T.Physical), n.get_rx_arbitration_id(T.Functional),
                          n.get_tx_arbitration_id(T.Functional), "", 0, True))
    m = isotp.Address(AM.Mixed_29bits, source_address=PY_ADDR, target_address=C_ADDR, address_extension=AE)
    cases.append(FuncCase("mixed_29", m, f"2 {AE:X} {AE:X} 1", m.get_rx_arbitration_id(T.Physical),
                          m.get_tx_arbitration_id(T.Physical), m.get_rx_arbitration_id(T.Functional),
                          m.get_tx_arbitration_id(T.Functional), "", 1, True))
    # extended: python-can-isotp has no separate functional address, its functional frame looks like a
    # physical one on the same id, so only libcan's frame is compared (libcan uses the physical id and byte)
    e = isotp.Address(AM.Extended_11bits, txid=PY_ID, rxid=C_ID, target_address=C_ADDR, source_address=PY_ADDR)
    cases.append(FuncCase("extended_11", e, f"1 {PY_ADDR:X} {C_ADDR:X} 0", C_ID, PY_ID, C_ID, 0x7FF,
                          f"{PY_ADDR:X} 0", 1, False))
    cases[1].byte0, cases[2].byte0 = AE, PY_ADDR  # byte 0 libcan must write (mixed: extension, extended: target)
    return cases


def run_functional(peer, case, data, dl, pad):
    """libcan sends `data` functionally and python-can-isotp receives it; python-can-isotp's own functional
    frame for the same data is built too. Returns (libcan frame, python frame, error or None)."""
    T = isotp.TargetAddressType
    CLOCK.now_ms = 0
    assert peer.cmd(f"INIT {case.c_tx:X} {case.c_rx:X} 0 0 {int(pad)} {RX_CAP} {dl} {case.c_args}") == "OK"
    rx = "-" if not case.py_to_c else f"{case.f_rx:X}"
    assert peer.cmd(f"FUNC {case.f_tx:X} {rx} {case.f_addrs}".rstrip()) == "OK"
    py = PyNode(py_params(0, 0, pad, dl), case.addr)
    r = peer.cmd(f"SENDF {data.hex().upper()}")
    if r != "OK":
        return None, None, f"libcan refused the functional send: {r}"
    r = peer.cmd("POLL 0")
    if not r.startswith("FRAME"):
        return None, None, f"libcan produced no frame: {r}"
    _, fid, h, fd_flag, _brs = r.split()
    raw = bytes.fromhex(h)
    if int(fid, 16) != case.f_tx:
        return raw, None, f"libcan sent on {int(fid, 16):#x}, expected {case.f_tx:#x}"
    # the other library's own functional frame for the same data
    py.layer.send(bytearray(data), target_address_type=T.Functional)
    py.layer.process()
    if len(py.out) != 1:
        return raw, None, f"python-can-isotp sent {len(py.out)} frames"
    pm = py.out[0]
    py_raw = bytes(pm.data)
    if case.py_to_c:  # and the reverse: libcan must take python-can-isotp's frame into the functional buffer
        r = peer.cmd(f"FRAME 0 {pm.arbitration_id:X} {py_raw.hex().upper()} {int(bool(pm.is_fd))}")
        if r != "OK":
            return raw, py_raw, f"libcan rejected the other library's functional frame: {r}"
        if peer.cmd("RECV") != "NONE":
            return raw, py_raw, "the functional message landed in the physical buffer"
        r = peer.cmd("RECVF")
        if not (r.startswith("MSG") and bytes.fromhex(r.split()[1]) == data):
            return raw, py_raw, "libcan did not deliver the functional message intact"
    return raw, py_raw, None


def check_functional(peer, rng):
    """Every functional length that fits one frame, with and without padding, on classic CAN and 64-byte
    CAN FD, for each addressing set-up; frames compared (after the address byte); one byte more refused."""
    bad, compared = [], 0
    for case in func_cases():
        for dl in (8, 64):
            top = (7 if dl == 8 else dl - 2) - case.a
            for pad in (False, True):
                for n in range(1, top + 1):
                    data = bytes(rng.getrandbits(8) for _ in range(n))
                    c_raw, py_raw, err = run_functional(peer, case, data, dl, pad)
                    tag = f"functional {case.name} len={n} dl={dl} pad={int(pad)}"
                    if err:
                        bad.append(f"{tag}: {err}")
                    elif case.a and c_raw[0] != case.byte0:
                        bad.append(f"{tag}: libcan byte 0 is {c_raw[0]:#x}, expected {case.byte0:#x}")
                    elif c_raw[case.a:] != py_raw[case.a:]:
                        bad.append(f"{tag}: libcan {c_raw.hex()} vs python-can-isotp {py_raw.hex()}")
                    compared += 1
                assert peer.cmd(f"INIT {case.c_tx:X} {case.c_rx:X} 0 0 {int(pad)} {RX_CAP} {dl} {case.c_args}") == "OK"
                assert peer.cmd(f"FUNC {case.f_tx:X} - {case.f_addrs}".rstrip()) == "OK"
                if peer.cmd(f"SENDF {bytes(top + 1).hex()}") == "OK":
                    bad.append(f"functional {case.name} dl={dl}: libcan accepted {top + 1} bytes")
    return compared, bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--peer", default=str(ROOT / "build" / "tools" / "isotp_peer" / "isotp_peer"))
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--quick", action="store_true", help="fewer lengths (for a fast smoke run)")
    args = ap.parse_args()

    rng = random.Random(args.seed)
    lengths = [1, 2, 6, 7, 8, 9, 13, 14, 15, 20, 62, 63, 100, 255, 1000, 4095]
    lengths += [rng.randint(8, 4095) for _ in range(4 if args.quick else 12)]
    long_lengths = [4096, 4097, 6000] if not args.quick else [4096]  # 32-bit length escape
    if args.quick:
        lengths = [1, 7, 8, 20, 100, 4095] + lengths[-4:]
    normal = MODES[0]
    combos = [(n, bs, stmin, pad, 8, normal) for n, bs, stmin, pad in
              itertools.product(lengths + long_lengths, [0, 1, 3, 8], [0, 3, 0xF1], [False, True])]
    # CAN FD: every frame size, the lengths where the frame layout changes, both padding settings
    for dl in (12, 16, 20, 24, 32, 48, 64):
        edges = [dl - 3, dl - 2, dl - 1, dl, dl + 1, 2 * dl - 3, 2 * dl - 2, 2 * dl - 1, 2 * dl]
        fd_lengths = sorted(set(lengths[:: 2 if args.quick else 1] + edges + long_lengths))
        combos += [(n, bs, stmin, pad, dl, normal) for n, bs, stmin, pad in
                   itertools.product(fd_lengths, [0, 3], [0, 0xF1], [False, True])]
    # extended and mixed addressing: one byte less per frame, so the layout edges move by one
    for mode in MODES[1:]:
        for dl in (8, 12, 64):
            ff = dl - 3  # first-frame payload with an address byte (12-bit length)
            sf_max = 6 if dl == 8 else dl - 3
            edges = [1, 5, 6, 7, sf_max, sf_max + 1, ff + (dl - 2), ff + (dl - 2) + 1, 300, 4095, 4096]
            if not args.quick:
                edges += [rng.randint(8, 4095), 4097]
            combos += [(n, bs, stmin, pad, dl, mode) for n, bs, stmin, pad in
                       itertools.product(sorted(set(edges)), [0, 3], [0, 0xF1], [False, True])]
    combos = [c + (False, False) for c in combos]
    # CAN FD bit-rate switch on every frame of both sides: normal and extended addressing, short and long frames
    for mode in (MODES[0], MODES[1]):
        for dl in (12, 64):
            brs_lengths = [1, 9, dl - 2, dl - 1, dl + 5, 200, 4096]
            combos += [(n, bs, 0, pad, dl, mode, True, False) for n, bs, pad in
                       itertools.product(sorted(set(brs_lengths)), [0, 3], [False, True])]
    # transmit confirmation on libcan's side (one tick after each frame): same frames, same flow rules
    for mode in (MODES[0], MODES[3]):
        for dl in (8, 64):
            conf_lengths = [1, 7, 8, 62, 63, 64, 300, 4095, 4096]
            combos += [(n, bs, stmin, False, dl, mode, False, True) for n, bs, stmin in
                       itertools.product(conf_lengths, [0, 1, 3], [0, 5])]

    peer = Peer(args.peer)
    bad, frames_compared, runs = [], 0, 0
    try:
        for n, bs, stmin, pad, dl, mode, brs, confirm in combos:
            data = bytes(rng.getrandbits(8) for _ in range(n))
            tag = f"{mode.name} len={n} bs={bs} stmin={stmin:#x} pad={int(pad)} dl={dl} brs={int(brs)} confirm={int(confirm)}"
            res = {}
            for direction in ("c_to_py", "py_to_c"):
                runs += 1
                timeline, err = run(peer, direction, data, bs, stmin, pad, dl, mode, brs, confirm)
                if err is None:
                    timeline, err = strip_address(timeline, mode)
                if err is None:
                    sender = "C" if direction == "c_to_py" else "P"
                    err = check_flow_rules(timeline, sender, bs, stmin, direction)
                if err:
                    bad.append(f"{tag} {direction}: {err}")
                res[direction] = sender_frames(timeline, "C" if direction == "c_to_py" else "P")
            # data frames only (SF/FF/CF); flow-control frames are checked by behaviour above
            a = [f for f in res["c_to_py"] if kind(f[0]) != 3]
            b = [f for f in res["py_to_c"] if kind(f[0]) != 3]
            frames_compared += len(a)
            if a != b:
                i = next((k for k in range(min(len(a), len(b))) if a[k] != b[k]), min(len(a), len(b)))
                show = lambda x: None if i >= len(x) else f"{x[i][0].hex()} format={x[i][1]}"
                bad.append(f"{tag}: sender frames differ at index {i}: libcan {show(a)} "
                           f"vs python-can-isotp {show(b)}")
        f_compared, f_bad = check_functional(peer, rng)
        bad += f_bad
    finally:
        peer.close()

    print(f"python-can-isotp {isotp.__version__}; combinations: {len(combos)}; transfers run: {runs}")
    print(f"data frames compared byte-for-byte: {frames_compared}")
    print(f"functional single frames compared byte-for-byte: {f_compared}")
    print(f"mismatches: {len(bad)}")
    for line in bad[:15]:
        print("  ", line)
    return 0 if not bad else 1


if __name__ == "__main__":
    sys.exit(main())
