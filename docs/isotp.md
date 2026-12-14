# ISO-TP and the simulated UDS server

`libcan/src/isotp.c` implements ISO-TP (ISO 15765-2 style) on top of classic CAN and CAN FD, and `libcan/src/uds.c` is a
small simulated UDS server answering one service. Everything here is simulated: no real bus, no real ECU.
It was written from public descriptions of the protocols, not from the paid standard documents.

## What ISO-TP adds to CAN

A classic CAN frame carries at most 8 data bytes. ISO-TP lets two nodes exchange a message of 1 to 4095
bytes (or up to 2^32 - 1 with the length escape below) by cutting it into frames and reassembling it, with flow control so a slow receiver can slow the sender
down. The first data byte of every frame is the PCI byte; its high nibble is the frame type.

| type | first byte | meaning | data bytes in the frame |
|---|---|---|---|
| SF single frame | `0L` (L = 1..7) | whole message in one frame | L |
| FF first frame | `1H LL` (12-bit length) | starts a longer message | 6 |
| CF consecutive frame | `2N` (N = 0..15, wraps) | next slice | up to 7 |

The table is for classic CAN (8-byte frames). With CAN FD a frame can hold up to 64 bytes, and the same header
layouts are used with bigger numbers. Set `cfg.tx_dl` to the frame size you want to send (8, 12, 16, 20, 24, 32,
48 or 64; the default is 8). For a frame size `D`:

| type | header | data bytes in the frame |
|---|---|---|
| SF, up to 7 bytes | `0L` | L |
| SF, 8 to D-2 bytes (D above 8 only) | `00 LL` (escape: length in the second byte) | LL |
| FF, up to 4095 bytes | `1H LL` | D-2 |
| FF, more than 4095 bytes | `10 00` + 4-byte length (big-endian) | D-6 |
| CF | `2N` | up to D-1 |

The 12-bit length field of a first frame holds at most 4095. For a longer message the sender writes 0 there
(`10 00`) and puts the real length in the next four bytes, most significant byte first; data starts at byte 6.
This works at every frame size, classic CAN included (an 8-byte escape first frame carries 2 data bytes). The
receive buffer passed to `isotp_init()` is the practical limit: a longer message is answered with flow control
"overflow". A receiver rejects an escape first frame whose length would have fitted the 12-bit field, in the same
way that it rejects a first frame whose message would have fitted a single frame. That is this project's choice;
`python-can-isotp` accepts such a frame. Lengths are `uint32_t` in the API (`isotp_send`, `isotp_receive`,
`isotp_init`).

CAN FD frames can only have the lengths 8, 12, 16, 20, 24, 32, 48 and 64 above 8 bytes, so a frame that is
shorter than that is rounded up with the padding byte (`cfg.pad_byte`, 0xCC by default). With `pad_enabled`
set, no frame is shorter than 8 bytes; without it a short frame of up to 8 bytes keeps its natural length.
A receiver does not need to be configured with the sender's frame size: it reads it from the length of the first
frame, and checks that every consecutive frame except the last has that same length. A link with
`tx_dl = 8` accepts CAN FD frames from its peer, and the other way round. All frames a link transmits (flow
control included) carry the CAN FD flag when `tx_dl` is above 8. With `cfg.brs` they also carry the bit-rate-switch flag
(the data phase would run at the faster bit rate on a real bus).
| FC flow control | `3S BS ST` | from the receiver | none |

`S` is the flow status: 0 clear to send, 1 wait, 2 overflow. `BS` is the block size: how many consecutive
frames the sender may send before the next FC (0 = no limit). `ST` is STmin, the minimum gap between
consecutive frames: `0x00..0x7F` is milliseconds, `0xF1..0xF9` is 100 to 900 microseconds, everything else is
reserved (this code treats a reserved value as 127 ms).

Example, a 20-byte message (`isotp_trace` prints this, and a unit test checks it byte for byte):

```
tester  7E0  03 22 F1 90                  SF  request: 22 F1 90
ecu     7E8  10 14 62 F1 90 54 45 53      FF  message length 0x014 = 20, first 6 bytes
tester  7E0  30 00 00                     FC  clear to send, block size 0, STmin 0
ecu     7E8  21 54 56 49 4E 30 30 30      CF  sequence number 1, next 7 bytes
ecu     7E8  22 30 30 30 30 30 30 31      CF  sequence number 2, last 7 bytes
```

### Extended and mixed addressing

With normal addressing the CAN id alone says which link a frame belongs to. Two other schemes put one address
byte in front of the protocol control byte, so every frame type moves up one byte and carries one data byte less:

| `cfg.addressing` | byte 0 | receiver keeps a frame when |
|---|---|---|
| `ISOTP_ADDR_NORMAL` (default) | protocol control byte | the id is `rx_id` |
| `ISOTP_ADDR_EXTENDED` | target address: `tx_addr` = the peer's address | the id is `rx_id` and byte 0 is `rx_addr` (our own address) |
| `ISOTP_ADDR_MIXED` | address extension, the same in both directions (`tx_addr == rx_addr`) | the id is `rx_id` and byte 0 is `rx_addr` |

Frames whose address byte belongs to another node are ignored, even halfway through a message: they are another
node's traffic, not a protocol error. Because the byte tells the directions apart, extended addressing may use
one CAN id for both directions (`tx_id == rx_id`) as long as `tx_addr != rx_addr`; `isotp_init` refuses the
other combinations. Capacities with the address byte: a classic single frame holds 6 bytes (CAN FD: up to
`tx_dl - 3`, with the 2-byte escape header above 6), a first frame `tx_dl - 3` (`tx_dl - 7` with the 32-bit
length escape), a consecutive frame `tx_dl - 2`, and flow control is 4 bytes before padding. Example, extended
addressing, no padding, node 0x10 sends 7 bytes to node 0x20 (a unit test checks these bytes):

```
A  20 10 07 m0 m1 m2 m3 m4    FF  to node 0x20, length 7, first 5 bytes
B  10 30 00 00                FC  to node 0x10, clear to send
A  20 21 m5 m6                CF  to node 0x20, sequence number 1, last 2 bytes
```

The library does not build ids: the 29-bit id layouts usually paired with these schemes (for example
`0x18CE<target><source>` for mixed addressing) are set by the caller in `tx_id` and `rx_id`.

### Physical and functional addressing

Physical messages go to one node (`tx_id` / `rx_id`). A functional message goes to every node listening on a
shared id, for example a tester sending "tester present" to all ECUs on `0x7DF`, or `0x18DB<target><source>` with
29-bit ids. With `cfg.func_tx` a link can send one with `isotp_send_functional()` on `cfg.func_tx_id`; with
`cfg.func_rx` it accepts them on `cfg.func_rx_id`. Functional messages are single frames only (7 bytes on
classic CAN, up to 62 on CAN FD), so longer ones are refused when sending and first or consecutive frames on the
functional id are ignored. Received functional messages go into a separate 62-byte buffer inside the link and are
read with `isotp_receive_functional()`, so a functional request in the middle of a physical download does not
disturb the download. Flow control always answers on the physical id.

Functional messages also work with extended and mixed addressing, which take one byte of the frame (a classic
frame then holds 6 data bytes, a CAN FD frame `tx_dl - 3`):

| mode | byte 0 of a functional message | its CAN id |
|---|---|---|
| normal | none | `func_tx_id` / `func_rx_id`, different from the physical ids |
| mixed | the same address extension as physical messages (`tx_addr` / `rx_addr`) | `func_tx_id` / `func_rx_id`, different from the physical ids (for example `0x18CD....` instead of `0x18CE....`) |
| extended | the functional target address, `func_tx_addr` (sending) and `func_rx_addr` (accepting) | may be the physical id, if `func_rx_addr` differs from `rx_addr`; the address byte then tells functional from physical frames |

A frame on the functional id whose address byte does not match is ignored (it belongs to another node), also in
the middle of a physical download.

Classic CAN and CAN FD frames are kept apart in the same spirit: while a message is being received, a frame of the
other format neither ends it nor becomes part of it.

### Transmit confirmation (N_As, N_Ar)

By default a frame counts as sent the moment `isotp_poll()` hands it out. On a real controller it may wait in a
mailbox, lose arbitration again and again, or never leave (bus-off). With `cfg.tx_confirm` the caller reports each
frame that really went out with `isotp_tx_confirm()`, typically from the driver's transmit-complete interrupt:

- the link has at most one frame in flight: `isotp_poll()` hands out nothing more until the last one is confirmed;
- N_As (`cfg.n_as_ms`, data frames) and N_Ar (`cfg.n_ar_ms`, flow control frames) limit the wait; when one runs out,
  `isotp_poll()` aborts the send (`TIMEOUT_AS`) or the reception (`TIMEOUT_AR`), and a late confirmation gets
  `NOT_PENDING`;
- the timers that follow a frame start at its confirmation: N_Bs after a first frame or the last frame of a block,
  STmin before the next consecutive frame, N_Cr after our flow control;
- a single frame keeps `isotp_tx_busy()` true until it is confirmed.

N_Br and N_Cs are different: they are not timeouts but limits on how long a node may take before sending
its next flow control frame (N_Br, receiver) or consecutive frame (N_Cs, sender), and nothing is aborted when
they run out. This library adds no delay of its own: the flow control frame goes out on the first
`isotp_poll()` after the first frame (or the last frame of a block) arrives, and each consecutive frame on the
first poll its STmin allows (unit test `test_flow_control_and_consecutive_frames_are_not_delayed`). The real
N_Br / N_Cs times are therefore set by how often the application calls `isotp_poll()`, and, with transmit
confirmation, by how fast the driver confirms.

`python-can-isotp` has no N_As/N_Ar timers, so they are checked by the unit tests (exact timeout ticks, timers that
start at the confirmation, a frame that is never confirmed on the simulated bus) and by fuzzing. The cross-check
only shows that switching confirmation on changes neither the frames nor the flow-control behaviour.

## The state machines

The sending side and the receiving side of a link are independent, so one link can send and receive at the
same time (full duplex): unit test `test_full_duplex_both_nodes_send_at_once` sends 3,000 bytes each way at
once, and once with one node starting its send while it is already receiving.

Sender: `IDLE` -> `SEND_SF` (message <= 7 bytes; one frame, back to `IDLE`) or `SEND_FF` -> `WAIT_FC` ->
`SEND_CF` (one frame per STmin) -> back to `WAIT_FC` at the end of each block -> `IDLE` after the last frame.
Flow status "wait" restarts the N_Bs timer and is counted against `wft_max`; "overflow" aborts the send.

Receiver: `IDLE` -> `RECEIVING` (after a valid first frame; a flow-control frame is queued) -> `COMPLETE`
(after the last consecutive frame) -> `IDLE` when the application calls `isotp_receive()`.

Timers (`N_Bs`: sender waiting for FC; `N_Cr`: receiver waiting for the next CF) are checked in
`isotp_poll()`. Time is a 32-bit millisecond counter supplied by the caller; deadlines are compared with
`(uint32_t)(now - deadline) < 0x80000000`, so the clock may wrap.

## Using it

```c
isotp_config_t cfg;  isotp_config_default(&cfg, /*tx*/0x7E0, /*rx*/0x7E8);
isotp_link_t   link; isotp_init(&link, &cfg, rx_buffer, sizeof rx_buffer);
isotp_send(&link, data, len, now_ms);          // data is NOT copied: keep it valid until not busy
for (;;) {                                      // the caller's loop
    isotp_on_frame(&link, &received_frame, now_ms);       // feed every frame from the bus
    isotp_poll(&link, now_ms, &frame_to_send, &have);     // fetch the next frame to transmit
    if (isotp_rx_ready(&link)) isotp_receive(&link, out, sizeof out, &n);
}
```

All functions return `isotp_status_t`. Protocol problems abort the affected transfer and return a specific
code (wrong sequence number, timeouts, overflow, malformed frame, too many wait frames, reserved flow
status); the link stays usable afterwards.

### A new message replaces a reception in progress

If a single frame or first frame arrives while a multi-frame message is being received, the old message is dropped and the new one is accepted. `isotp_on_frame()` then returns `ISOTP_ERR_UNEXP_PDU` instead of `ISOTP_OK`, so the caller can tell that a message was lost. The new message is stored either way. If the new frame is itself refused (for example an overflow), that error is returned instead. This behaviour follows the table posted in a GitHub issue on this repository, not the paid ISO text, which was not used.

## Microsecond clock

`isotp_poll_us()`, `isotp_on_frame_us()` and `isotp_tx_confirm_us()` take a 64-bit time in microseconds instead of milliseconds. With them an STmin of `0xF1..0xF9` is honoured exactly (100 to 900 us after the previous consecutive frame; the first frame of a block still goes out at once). The millisecond timers (N_Bs, N_Cr, N_As, N_Ar) run from the same clock, at millisecond resolution. The millisecond functions behave exactly as before. Use one time base per link. Unit tests `test_microsecond_clock_*` check every STmin value from 100 to 900 us, the 1 ms rounding of the ms functions, and the first-frame and reserved-value cases. The accuracy of the gap is only as good as the caller's clock and polling rate: the library only decides when a frame is allowed, and was not measured on hardware.

## The simulated UDS server (service 0x22)

`uds_handle_request()` turns one request into one reply, `uds_ecu_service()` connects it to an ISO-TP link.

| | bytes |
|---|---|
| request | `22 <DID hi> <DID lo> [more DIDs]` |
| positive reply | `62 <DID> <data>` for each DID, in request order |
| negative reply | `7F 22 <NRC>` |

NRCs, checked in this order (the order is this project's choice, not taken from the standard):
`0x11` the service is not 0x22; `0x13` fewer than one whole DID or a half DID; `0x31` some DID is unknown
(the whole request is refused, no partial reply); `0x14` the reply would not fit.

Simplifications: no sessions, no security access, no `0x78` "response pending", every unknown DID is
`0x31`. The DID table in the examples (VIN `TESTVIN0000000001`, a session byte, a serial number) is made up.

## What was checked, and against what

| check | command | result |
|---|---|---|
| unit tests on a loopback bus and on a bare link | `ctest --test-dir build -R 'test_isotp\|test_uds'` | see README, Results |
| independent implementation, both directions, frame by frame | `python3 scripts/crosscheck_isotp.py` | see README, Results |
| fuzzing (random frames and calls; faults injected on a bus) | `docs/fuzzing.md` | see `docs/fuzzing.md` |
| no `malloc`, no recursion | `python3 scripts/check_core_constraints.py` | see README, Results |

The independent implementation is `python-can-isotp` (version pinned in `requirements.txt`). The cross-check
drives one libcan link (through the `isotp_peer` tool) and one `python-can-isotp` instance on a shared virtual
clock. libcan sends and the other library receives, and the other way round. The messages must arrive intact,
neither side may report an error, the sender must obey the receiver's block size and STmin, and the SF/FF/CF
frames the two libraries produce for the same message must be byte-identical (padding included).

## Not implemented, not validated

- For CAN FD, the bit-rate-switch (BRS) flag is only a flag: `cfg.brs` sets it on every frame a CAN FD link
  sends (flow control included, refused on a classic link), and received frames are accepted with or without
  it. The simulation has no bit timing, so the faster data phase is not modelled. Only ISO-TP handles CAN FD frames; the signal functions, the DBC
  parser and the log reader are classic CAN only.
- Functional addressing with extended addressing is only checked against `python-can-isotp` for the frames this
  library sends: that library has no separate functional address for extended addressing, so its functional frame
  looks like a physical one. The behaviour for the received side is covered by the unit tests only.
- A classic frame that arrives while a CAN FD message is being received (or the other way round) is dropped,
  not kept for later: there is one physical receive buffer.
- The N_As / N_Ar timers were checked only on the simulated bus, where a confirmation can be delayed or never
  given; no real CAN controller or driver was used, and no independent implementation was compared.
- With the millisecond functions (`isotp_poll`, `isotp_on_frame`, `isotp_tx_confirm`) an STmin of 100 to 900 microseconds is rounded up to 1 ms, so the gap is never shorter than the receiver asked for. The `_us` functions (see "Microsecond clock") honour it exactly.
- Not tested on real hardware, a Linux `vcan` interface (the machine used for development has no `AF_CAN`
  support in its kernel), or a commercial diagnostic tool. The only independent reference used is the
  `python-can-isotp` library.
