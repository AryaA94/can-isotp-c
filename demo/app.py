"""Streamlit demo for the CAN signal decoder.

Everything shown here is computed by the real C programs (cansignal, candecode)
or by scripts/golden_candecode.py (cantools + python-can reference). Nothing is
re-implemented in Python. All bundled data is synthetic.

Run:  streamlit run demo/app.py
"""
import io
import json
import os
import re
import subprocess
import tempfile
from pathlib import Path

import pandas as pd
import streamlit as st

ROOT = Path(__file__).resolve().parent.parent
BUILD = Path(os.environ.get("CAN_BUILD_DIR", ROOT / "build"))
CANSIGNAL = BUILD / "tools" / "cansignal" / "cansignal"
CANDECODE = BUILD / "tools" / "candecode" / "candecode"
ISOTP_TRACE = BUILD / "tools" / "isotp_trace" / "isotp_trace"
ISOTP_PEER = BUILD / "tools" / "isotp_peer" / "isotp_peer"
SAMPLE_DBC = ROOT / "examples" / "sample.dbc"
SAMPLE_LOG = ROOT / "examples" / "sample.log"
MAX_UPLOAD = 5 * 1024 * 1024

st.set_page_config(page_title="CAN signal decoder", layout="wide")


def ensure_built():
    if CANSIGNAL.exists() and CANDECODE.exists() and ISOTP_TRACE.exists() and ISOTP_PEER.exists():
        return
    st.warning(f"C tools not found under {BUILD}.")
    if st.button("Build them now (cmake)"):
        with st.spinner("Building..."):
            for cmd in (["cmake", "-S", str(ROOT), "-B", str(BUILD)], ["cmake", "--build", str(BUILD)]):
                r = subprocess.run(cmd, capture_output=True, text=True)
                if r.returncode != 0:
                    st.error(r.stdout + r.stderr)
                    st.stop()
        st.rerun()
    st.stop()


def run(cmd, stdin=None):
    return subprocess.run([str(c) for c in cmd], capture_output=True, text=True, timeout=120, input=stdin)


def cansignal(sub, sig, extra=()):
    """Call the C cansignal tool; returns (json dict)."""
    args = [CANSIGNAL, sub, "--start", sig["start"], "--len", sig["length"], "--order", sig["order"],
            "--factor", repr(sig["factor"]), "--offset", repr(sig["offset"])]
    if sig["signed"]:
        args.append("--signed")
    r = run([*args, *extra])
    try:
        return json.loads(r.stdout)
    except json.JSONDecodeError:
        return {"status": "error", "error": (r.stderr or r.stdout).strip() or "tool failed"}


def bit_grid(positions_lsb_first, data, length):
    """HTML 8x8 grid in DBC bit numbering. Signal bits are blue, the MSB is outlined."""
    weight = {p: k for k, p in enumerate(positions_lsb_first)}
    rows = ["<table style='border-collapse:collapse;font-family:monospace;font-size:14px'>",
            "<tr><th></th>" + "".join(f"<th style='padding:2px 8px'>bit {b}</th>" for b in range(7, -1, -1)) + "</tr>"]
    for byte in range(8):
        cells = [f"<th style='text-align:right;padding-right:8px'>byte {byte}</th>"]
        for bit in range(7, -1, -1):
            n = byte * 8 + bit
            val = (data[byte] >> bit) & 1 if byte < len(data) else None
            txt = "–" if val is None else str(val)
            if n in weight:
                k = weight[n]
                msb = k == length - 1
                style = "background:#1f6feb;color:#fff;" + ("outline:3px solid #f5a623;outline-offset:-3px;" if msb else "")
                label = f"<div style='font-size:10px;opacity:.85'>w{k}{' MSB' if msb else ''}</div>"
            else:
                style, label = "background:#eef0f3;color:#555;", "<div style='font-size:10px'>&nbsp;</div>"
            cells.append(f"<td style='{style}border:1px solid #fff;text-align:center;width:58px;height:44px'>"
                         f"<b>{txt}</b>{label}</td>")
        rows.append("<tr>" + "".join(cells) + "</tr>")
    rows.append("</table>")
    return "".join(rows)


ensure_built()
st.title("CAN signal decoder and DBC log tool")
st.caption("Embedded-style C11 core library (no malloc, no recursion). This page drives the real C "
           "binaries; all bundled data is synthetic.")

tab_layout, tab_log, tab_check, tab_isotp, tab_about = st.tabs(
    ["Bit layout explorer", "Decode a log", "Cross-check vs cantools", "ISO-TP / UDS", "About and limitations"])

# ------------------------------------------------------------------ layout explorer
with tab_layout:
    st.subheader("One signal, one frame")
    c1, c2 = st.columns([1, 2])
    with c1:
        order = st.radio("Byte order", ["intel", "motorola"], index=1, horizontal=True,
                         help="Intel (@1): start bit is the LSB. Motorola (@0): start bit is the MSB.")
        start = st.number_input("Start bit (DBC numbering)", 0, 63, 11 if order == "motorola" else 4)
        length = st.number_input("Length (bits)", 1, 64, 12)
        signed = st.checkbox("Signed (two's complement)")
        factor = st.number_input("Factor", value=1.0, format="%.6g")
        offset = st.number_input("Offset", value=0.0, format="%.6g")
        data_hex = st.text_input("Frame data (hex, 0–8 bytes)", "00FABC0000000000", max_chars=16)
    sig = {"start": int(start), "length": int(length), "order": order, "signed": signed,
           "factor": float(factor), "offset": float(offset)}
    with c2:
        if not re.fullmatch(r"([0-9A-Fa-f]{2}){0,8}", data_hex):
            st.error("Data must be an even number of hex digits, at most 16.")
        else:
            data = bytes.fromhex(data_hex)
            lay = cansignal("layout", sig)
            if lay["status"] != "ok":
                st.error(f"libcan: {lay['error']}")
            else:
                st.markdown(bit_grid(lay["bits_lsb_first"], data, sig["length"]), unsafe_allow_html=True)
                st.caption("w = bit weight inside the signal (w0 is the LSB). Order of bits in the signal: "
                           + (" → ".join(str(p) for p in reversed(lay["bits_lsb_first"][:64]))) + " (MSB first)")
                dec = cansignal("decode", sig, ["--data", data_hex]) if data_hex else {"status": "error", "error": "empty frame"}
                if dec["status"] == "ok":
                    m1, m2, m3 = st.columns(3)
                    m1.metric("Raw", dec["raw"])
                    m2.metric("Physical", f"{dec['physical']:.10g}")
                    m3.metric("Raw bits (unsigned)", hex(dec["raw_bits"]))
                else:
                    st.error(f"decode returned an error from libcan: {dec['error']}")
    st.divider()
    st.subheader("Encode")
    value = st.number_input("Physical value to encode", value=2748.0, format="%.10g")
    enc = cansignal("encode", sig, ["--value", repr(float(value)), "--data", data_hex or "0000000000000000"]) \
        if re.fullmatch(r"([0-9A-Fa-f]{2}){0,8}", data_hex) else {"status": "error", "error": "bad data"}
    if enc["status"] == "ok":
        st.code(enc["data"], language="text")
        st.caption("Only the signal's own bits change; the other bytes and bits are kept from the data above.")
    else:
        st.error(f"encode returned an error from libcan: {enc['error']}")

# ------------------------------------------------------------------ log decoder
with tab_log:
    st.subheader("Decode a SocketCAN log with a DBC subset")
    use_sample = st.toggle("Use the bundled synthetic sample files", value=True)
    dbc_bytes = log_bytes = None
    if use_sample:
        dbc_bytes, log_bytes = SAMPLE_DBC.read_bytes(), SAMPLE_LOG.read_bytes()
    else:
        up_dbc = st.file_uploader("DBC file (BO_ and SG_ lines are used)", type=["dbc"])
        up_log = st.file_uploader("candump -L log", type=["log", "txt"])
        if up_dbc and up_log:
            if up_dbc.size > MAX_UPLOAD or up_log.size > MAX_UPLOAD:
                st.error("Files over 5 MB are not accepted in this demo.")
            else:
                dbc_bytes, log_bytes = up_dbc.getvalue(), up_log.getvalue()
    if dbc_bytes is not None:
        with st.expander("DBC text"):
            st.code(dbc_bytes.decode("utf-8", "replace"), language="text")
        with tempfile.TemporaryDirectory() as td:
            (Path(td) / "in.dbc").write_bytes(dbc_bytes)
            (Path(td) / "in.log").write_bytes(log_bytes)
            r = run([CANDECODE, "--csv", Path(td) / "in.dbc", Path(td) / "in.log"])
        if r.returncode != 0:
            st.error(f"candecode: {r.stderr.strip()}")
        else:
            st.code(r.stderr.strip(), language="text")  # counters printed by the C tool
            df = pd.read_csv(io.StringIO(r.stdout), dtype={"timestamp": str})
            st.write(f"{len(df)} decoded signal values")
            if len(df):
                msgs = sorted(df["message"].unique())
                cc1, cc2 = st.columns(2)
                msg = cc1.selectbox("Message", msgs)
                sigs = sorted(df[df["message"] == msg]["signal"].unique())
                signame = cc2.selectbox("Signal", sigs)
                sel = df[(df["message"] == msg) & (df["signal"] == signame)].copy()
                sel["t (s)"] = sel["timestamp"].astype(float) - sel["timestamp"].astype(float).min()
                unit = sel["unit"].iloc[0] if pd.notna(sel["unit"].iloc[0]) else ""
                st.line_chart(sel.set_index("t (s)")["value"], y_label=f"{signame} [{unit}]".strip())
                st.dataframe(df, width='stretch', height=300)
                st.download_button("Download CSV", r.stdout, "decoded.csv", "text/csv")

# ------------------------------------------------------------------ cross-check
with tab_check:
    st.subheader("Compare candecode with cantools and python-can")
    st.write("Runs `scripts/golden_candecode.py`: the log is read by python-can, signals are decoded by "
             "cantools, and every value is compared with the C tool's output.")
    n_random = st.slider("Random synthetic DBC+log pairs", 0, 100, 20)
    if st.button("Run the cross-check"):
        script = ROOT / "scripts" / "golden_candecode.py"
        with st.spinner("Running..."):
            outs = []
            r1 = run(["python3", script, "--candecode", CANDECODE, "--dbc", SAMPLE_DBC, "--log", SAMPLE_LOG,
                      "--golden", ROOT / "examples" / "sample.golden.csv"])
            outs.append(r1)
            if n_random:
                outs.append(run(["python3", script, "--candecode", CANDECODE, "--random", n_random, "--seed", 1]))
        for r in outs:
            (st.success if r.returncode == 0 else st.error)((r.stdout + r.stderr).strip())
    st.caption("The bundled test-suite runs larger cross-checks: `ctest --test-dir build` (see README).")

# ------------------------------------------------------------------ ISO-TP / UDS
UDS_PRESETS = {
    "Read VIN (DID F190), 20-byte reply": "22F190",
    "Read session byte (DID F186), single-frame reply": "22F186",
    "Read two DIDs: serial then session": "22F18CF186",
    "Read a 300-byte DID (1234): long multi-frame reply": "221234",
    "Unknown DID (expect NRC 0x31)": "221235",
    "Wrong service 0x19 (expect NRC 0x11)": "1902",
    "Half a DID (expect NRC 0x13)": "22F1",
}
with tab_isotp:
    st.subheader("A simulated UDS ReadDataByIdentifier exchange over ISO-TP")
    st.write("A simulated tester (CAN id 0x7E0) asks a simulated ECU (0x7E8) for data. Both ends run the real "
             "`libcan` ISO-TP code in one process on a loopback bus, one frame per millisecond tick. "
             "Nothing here is real vehicle data: the VIN and serial number are made up.")
    c1, c2 = st.columns([1, 2])
    with c1:
        preset = st.selectbox("Request", list(UDS_PRESETS))
        custom = st.text_input("...or your own request bytes (hex)", "", max_chars=64,
                               help="e.g. 22F190. Known DIDs: F190, F186, F18C, 1234")
        bs = st.number_input("Block size the tester advertises (0 = no limit)", 0, 255, 0)
        stmin_kind = st.radio("STmin the tester advertises", ["0 ms", "5 ms", "100 us (0xF1)"], horizontal=True)
        pad = st.checkbox("Pad every frame to 8 bytes (0xCC)")
        dl = st.select_slider("Frame size (bytes): 8 = classic CAN, larger = CAN FD", [8, 12, 16, 20, 24, 32, 48, 64], 8)
    request_hex = (custom.strip() or UDS_PRESETS[preset]).replace(" ", "")
    stmin = {"0 ms": 0, "5 ms": 5, "100 us (0xF1)": 0xF1}[stmin_kind]
    args = [ISOTP_TRACE, "--request", request_hex, "--bs", int(bs), "--stmin", stmin, "--json"]
    if pad:
        args.append("--pad")
    args += ["--dl", dl]
    r = run(args)
    with c2:
        if r.returncode != 0:
            st.error((r.stderr or r.stdout).strip() or "isotp_trace failed")
        else:
            res = json.loads(r.stdout)
            st.markdown(f"**Request** `{res['request']}`  \u2192  **reply** `{res['response'][:48]}"
                        f"{'...' if len(res['response']) > 48 else ''}` ({res['response_len']} bytes, "
                        f"{'positive' if res['positive'] else 'negative'}), "
                        f"{len(res['frames'])} frames, {res['ticks']} ms simulated")
            df = pd.DataFrame(res["frames"]).rename(columns={"t_ms": "t (ms)"})
            df["id"] = df["id"].map(lambda v: f"0x{v:03X}")
            st.dataframe(df[["t (ms)", "from", "id", "dlc", "data", "kind", "note"]], width='stretch', height=360)
    st.markdown("**Frame kinds.** `SF` single frame (<= 7 data bytes; with CAN FD frames, longer ones use a 2-byte header), `FF` first frame (announces the total "
                "length), `CF` consecutive frame (numbered 1..15 then wraps to 0), `FC` flow control from the "
                "receiver: block size and the minimum gap (STmin) between consecutive frames.")
    st.divider()
    st.markdown("**Cross-check against an independent implementation** (`python-can-isotp`, pinned in "
                "`requirements.txt`). libcan sends and receives against it in both directions and the data "
                "frames are compared byte for byte (quick subset here; the full run is in the README).")
    if st.button("Run the ISO-TP cross-check (quick)"):
        with st.spinner("Running..."):
            rr = run(["python3", ROOT / "scripts" / "crosscheck_isotp.py", "--peer", ISOTP_PEER, "--quick"])
        (st.success if rr.returncode == 0 else st.error)((rr.stdout + rr.stderr).strip())

# ------------------------------------------------------------------ about
with tab_about:
    st.markdown("""
**What this is.** A small portfolio project: a C11 signal decoder/encoder for classic CAN (8-byte)
frames, a DBC-subset parser, a SocketCAN log reader, and tests against `cantools`.

**Limitations (see the README for the full list).**
- Signals, DBC and log files: classic CAN only (dlc ≤ 8). CAN FD frames in logs are skipped.
- DBC subset: only `BO_` and `SG_` lines; no multiplexing, value tables, attributes or float signals.
- All data is synthetic or hand-written. Nothing was recorded from a real vehicle or bus.
- Follows common embedded C practices. MISRA C compliance is not claimed.
- ISO-TP: classic CAN and CAN FD frames (up to 64 bytes), normal, extended and mixed addressing, physical and functional (normal addressing only) requests, 11-bit or 29-bit ids, messages
  of any length the receive buffer holds (above 4095 bytes with the 32-bit length escape). Bit-rate-switch flag set on CAN FD frames when configured (no bit timing is simulated) N_As/N_Ar timers with optional transmit confirmation (checked in simulation only). STmin of 100-900 us is rounded up to 1 ms.
- The UDS server is a simulation answering service 0x22 only. It is not a diagnostic stack and was not
  tested against a real ECU or a commercial tool.
""")
