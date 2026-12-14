# Fuzzing

Five libFuzzer targets in `fuzz/`, built with clang and AddressSanitizer + UBSan
(`-fno-sanitize-recover=undefined`, so any undefined behaviour aborts):

| target | what it feeds | invariants checked (abort on violation) |
|---|---|---|
| `fuzz_signal` | raw bytes copied into every field of a `can_signal_t` and `can_frame_t` (NaN, infinities, out-of-enum byte orders, `dlc > 8`, huge doubles) | failed calls never modify the frame or output; `get_raw(set_raw(x)) == x`; writing the old raw value back restores the frame; `validate` and `bit_positions` agree; positions are distinct and below 64 |
| `fuzz_dbc` | arbitrary bytes as DBC text | every accepted signal is valid and decodes on a frame of its message's dlc; failure leaves the database empty; no leaks (LeakSanitizer) |
| `fuzz_log` | arbitrary bytes as one log line | accepted frames are valid; strings are terminated and within bounds |
| `fuzz_isotp` | a link configuration (including the frame size, classic or CAN FD, and normal, extended or mixed addressing), then up to 400 random operations: receive a random frame (bad PCI, wrong id, `dlc` 0..69 with and without the CAN FD flag, mostly legal lengths, mostly our address byte when addressed), poll, send (lengths 0..8192, so first frames with the 32-bit length escape occur), receive with a random buffer size, run the UDS ECU, move the clock (including across the 32-bit wrap) | the link's counters stay consistent (`rx_off <= rx_len <= rx_cap`, offsets inside lengths); `tx_busy`/`rx_ready` agree with the state; functional sends and reads follow their documented errors and lengths, frames go to the functional id only for a functional message; with transmit confirmation, never a second frame while one is unconfirmed and `isotp_tx_confirm` succeeds exactly when a frame is waiting; every transmitted frame is well formed (id, our address byte first when addressed, the bit-rate-switch flag exactly when configured, a legal length for its kind, the CAN FD flag matches the configured frame size, PCI fields fit the frame, padding rules followed); a failed `isotp_receive` consumes nothing; send errors come in the documented order; the ECU's reply starts with `0x62` or `0x7F` |
| `fuzz_isotp_bus` | two links on the loopback bus; input picks message length (1..5000, so above 4095 the 32-bit length escape is used), block size, STmin, padding, direction, each node's frame size (classic or CAN FD), the addressing mode (normal, extended or mixed) and a per-frame fault plan (drop a frame, flip a bit of the first byte, flip a payload byte) | the bus always goes idle within a bound; with no fault injected the message arrives intact with no error on either side; with faults a delivered message is never longer than `max(sent length, 7)` |

After the microsecond clock was added, `fuzz_isotp` was re-run for the full 5,000,000 executions (half of its runs use the `_us` functions, which is why its coverage went up). `fuzz_isotp_bus` does not use the `_us` functions, so it was only re-run for 1,000,000 executions (0 crashes, cov 238, ft 1197); its 5,000,000-run row above is from before that change.

## Reproduce

```bash
cmake -S . -B build-fuzz -G Ninja -DCMAKE_C_COMPILER=clang -DCAN_BUILD_FUZZERS=ON -DCAN_BUILD_TESTS=OFF
cmake --build build-fuzz
cd fuzz && mkdir -p crashes
for t in signal dbc log isotp isotp_bus; do
  mkdir -p /tmp/fz/$t
  ../build-fuzz/fuzz/fuzz_$t /tmp/fz/$t seeds/$t -runs=5000000 -seed=1 -max_len=4096 -artifact_prefix=crashes/${t}_
done
```

`seeds/` holds the small committed seed corpus. The working corpus goes in `/tmp`.
CI runs a shorter 200,000-execution smoke run of each target.

## Documented run

Ubuntu 24.04, clang 18.1.3 (libFuzzer), started from the committed `seeds/` with an empty working corpus,
`-seed=1`, 5,000,000 executions per target. Results can vary slightly between runs and machines.
(`cov` = edges covered, `ft` = features; both as printed by libFuzzer.)

| target | executions | cov | ft | crashes / sanitizer reports |
|---|---|---|---|---|
| `fuzz_signal` | 5,000,000 | 98 | 236 | 0 |
| `fuzz_dbc` | 5,000,000 | 210 | 1065 | 0 (after the harness fix below) |
| `fuzz_log` | 5,000,000 | 67 | 181 | 0 |
| `fuzz_isotp` | 5,000,000 | 403 | 2566 | 0 |
| `fuzz_isotp_bus` | 5,000,000 | 228 | 1127 | 0 (after the harness fix below) |

All five targets were run again after CAN FD support was added to ISO-TP (the frame type grew from 16 to 72 bytes
and the ISO-TP targets now pick a frame size, send CAN FD frames of every legal length, and flag or length
combinations that are not legal). New seeds in `seeds/isotp` and `seeds/isotp_bus` cover CAN FD receive, escape
single frames, block-wise sending and mixed frame sizes. On this run `fuzz_dbc` first aborted, and was run again after
the fix described under Findings. The two ISO-TP rows were run once more after the 32-bit length escape was added
(longer messages, so the numbers changed again); `fuzz_isotp_bus` first stopped on its own time bound and was run
again after the harness fix under Findings. Both ISO-TP rows were run again after extended and mixed addressing
were added (the harnesses now pick an addressing mode), and once more after the CAN FD bit-rate-switch flag was
added (both now also pick it and check every sent frame carries it exactly when configured), and again after
transmit confirmation was added (`fuzz_isotp` can switch it on, with short N_As/N_Ar, and calls
`isotp_tx_confirm` at random; `fuzz_isotp_bus` can confirm every frame 1 to 4 ms after it is handed out), and once more after functional
addressing was added (`fuzz_isotp` can switch on functional send and receive ids, feeds frames on the
functional id, and sends and reads functional messages; the `fuzz_isotp_bus` row was rerun with the same
harness, since the library changed underneath it). The two ISO-TP rows were run once more after functional addressing was
allowed with extended and mixed addressing (`fuzz_isotp` now also sets functional addresses and checks the
address byte of every sent frame).

## Findings

**The parser and signal fuzzers found no crashes.** The one real defect in the DBC parser was found earlier
by a unit test, not by fuzzing: `parse_uint`'s bound check underflowed for single-digit overshoots, so `@2+`
was accepted as a byte order. It is fixed and has a regression test (`test_syntax_errors_report_line_numbers`).

**The ISO-TP fuzzer found one small defect in `libcan`.** After a multi-frame message had been read, a
following single frame set `rx_len` but left `rx_off` at the old message's length, so `rx_off > rx_len`.
Nothing misbehaved (`rx_off` is only used while receiving, and the next first frame resets it), but it was
stale internal state. Fixed in `rx_single_frame`; the regression test
`test_single_frame_after_multi_frame_leaves_consistent_counters` fails without the fix and passes with it.

**The DBC fuzzer aborted once after the CAN FD change, because of its own harness.** `fuzz_dbc` fills a frame with
`0xA5` before setting its fields, so that any field it forgets shows up. It did not set the new `fd` field, and UBSan
reported a load of 165 as a `bool` in `can_frame_validate`. The library was not at fault; the harness now sets
`fd = false`, and `fuzz_dbc` then ran 5,000,000 executions with no report. The lesson for callers is the same: a
`can_frame_t` must be zeroed or have `fd` set.

**The bus fuzzer stopped once after the 32-bit length escape was added, because its time bound was too tight.**
With messages of up to 5,000 bytes, a damaged flow-control frame can set STmin to 90 ms; the sender then correctly
waits 90 ms before each of about 680 consecutive frames, which is longer than the 60-second bound the harness
allowed (set when messages were at most 700 bytes). The library behaved correctly. The bound is now derived from the
worst case (715 frames at 127 ms, about 91 s) with margin: 150 s.

**Two other first-run failures were mistakes in my own harnesses, not bugs in the library**, and the
harnesses were corrected:

1. `fuzz_isotp` assumed `isotp_send` returns `BUSY` before it checks the length. It checks arguments first.
   The header now documents that order.
2. `fuzz_isotp_bus` assumed a damaged message can only get shorter. In a padded 8-byte single frame, a flipped
   bit in the length nibble can make the receiver accept up to 7 bytes. ISO-TP has no checksum, so this is
   expected; the invariant became `max(sent length, 7)`.

After these fixes both ISO-TP targets ran 5,000,000 executions with no failure (table above).

## Do the fuzzers actually detect bugs?

As a sanity check, faults were injected into scratch copies of the code (not committed):

1. removing the 8-byte limit in the log parser: `fuzz_log` aborted with a deadly signal;
2. removing the range check before the `double` to `uint64_t` cast in `can_signal_encode`:
   `fuzz_signal` reported `runtime error: 1.43195e+252 is outside the range of representable
   values of type 'unsigned long'`;
3. removing the capacity check on first frames in `isotp.c`: `fuzz_isotp` failed the invariant
   `rx_len <= rx_cap`;
4. loosening the output-buffer check in `isotp_receive` by 100 bytes: `fuzz_isotp` failed the invariant
   `len <= ocap`.

## What is not fuzzed

The command-line front ends (`candecode`, `cansignal`, `isotp_trace`, `isotp_peer`) are thin wrappers and
were not fuzzed as programs. Only the parsers and the core library were. The UDS request handler is not a
separate fuzz target: `fuzz_isotp` reaches it through `uds_ecu_service()` with random requests, and
`test_random_requests_always_give_a_well_formed_reply` runs 5000 random requests against it.
