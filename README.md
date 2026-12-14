# CAN signal decoder in C

[![ci](https://github.com/AryaA94/can-isotp-c/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/AryaA94/can-isotp-c/actions/workflows/ci.yml)

An embedded-style C11 library that decodes and encodes signals in classic CAN frames
(Intel and Motorola byte order, signed values, factor and offset), plus a host tool that
reads a SocketCAN log and a DBC subset and prints the decoded signals.
It is checked against [`cantools`](https://github.com/cantools/cantools) and
[`python-can`](https://github.com/hardbyte/python-can) on generated data, fuzzed, and run
under AddressSanitizer and UndefinedBehaviorSanitizer.

The same library also contains an ISO-TP (ISO 15765-2 style) transport with flow control, for classic CAN and
CAN FD frame sizes (up to 64 bytes), checked frame by frame against [`python-can-isotp`](https://github.com/pylessard/python-can-isotp), and a simulated UDS
ECU that answers service 0x22 (ReadDataByIdentifier) in-process. Details: [docs/isotp.md](docs/isotp.md).

All test data in this repository is **synthetic** (generated or hand-written). Nothing was
recorded from a real vehicle or bus, and the code has not been run on any hardware.

## Quickstart

```bash
git clone https://github.com/AryaA94/can-isotp-c && cd can-isotp-c
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
./build/tools/candecode/candecode examples/sample.dbc examples/sample.log | head -12
```

You need a C11 compiler, CMake 3.16+ and Python 3. Without `cantools` installed, CMake skips the
cross-check tests and prints a warning, and the rest still runs. To enable the cross-checks
(Python is used only for cross-checking and the optional demo; the C code has no Python dependency):

```bash
python3 -m venv .venv && . .venv/bin/activate && pip install -r requirements.txt
cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure
```

First result (decoded from the synthetic sample log):

```
(1700000000.010000) can0 0x100 EngineData
    EngineSpeed = 800 rpm
    CoolantTemp = 20 degC
    ThrottlePos = 0 %
    SteeringAngle = 0 deg
(1700000000.010000) can0 0x200 BrakeStatus
    BrakePressure = 0 bar
    AbsActive = 0
    WheelSpeedFL = -20 km/h
```

A simulated UDS request (`22 F1 90`, read the VIN) sent through ISO-TP between a tester and an ECU, all
in one process. Real output of `./build/tools/isotp_trace/isotp_trace` (the VIN is made up):

```
simulated tester (0x7E0) -> ECU (0x7E8); request: 22 F1 90

 t(ms)  from   id   dlc data                    meaning
     0  tester 7E0  4   03 22 F1 90             SF: single frame, 3 data bytes; UDS request 0x22 ReadDataByIdentifier
     2  ecu    7E8  8   10 14 62 F1 90 54 45 53 FF: first frame, message length 20; UDS positive response to 0x22
     3  tester 7E0  3   30 00 00                FC: flow control: clear to send, block size 0, STmin 0 ms
     4  ecu    7E8  8   21 54 56 49 4E 30 30 30 CF: consecutive frame, sequence number 1
     5  ecu    7E8  8   22 30 30 30 30 30 30 31 CF: consecutive frame, sequence number 2

reply (20 bytes): 62 F1 90 54 45 53 54 56 49 4E 30 30 30 30 30 30 30 30 30 31
result: positive response
frames on the bus: 5; simulated time: 7 ms
```

The same request with CAN FD frames of 12 bytes (`isotp_trace --dl 12`): the first frame now carries 10 data bytes
instead of 6, one consecutive frame is enough, and its 10 bytes are rounded up to the next legal CAN FD length (12)
with the padding byte `CC`. The tester's short frames keep their natural length because padding is off.

```
 t(ms)  from   id   dlc data                    meaning
     0  tester 7E0  4   03 22 F1 90             SF: single frame, 3 data bytes; UDS request 0x22 ReadDataByIdentifier
     2  ecu    7E8  12  10 14 62 F1 90 54 45 53 54 56 49 4E FF: first frame, message length 20; UDS positive response to 0x22
     3  tester 7E0  3   30 00 00                FC: flow control: clear to send, block size 0, STmin 0 ms
     4  ecu    7E8  12  21 30 30 30 30 30 30 30 30 30 31 CC CF: consecutive frame, sequence number 1
frames on the bus: 4; simulated time: 6 ms
```

## How a signal sits in a frame

DBC numbers bits by byte: byte 0 is bits 0–7, byte 1 is bits 8–15, and bit 0 of a byte is its
least significant bit. For an Intel signal the start bit is the **LSB**; for a Motorola signal it
is the **MSB**, and after bit 0 of a byte the signal continues at bit 7 of the *next* byte.
Both diagrams below are real output of `cansignal layout --ascii` for a 12-bit signal
(the number in a cell is the bit's weight inside the signal; 11 is the MSB, 0 the LSB).

Intel, start bit 4:

```
start=4 length=12 order=intel  (number = bit weight, 11 is the MSB)
         bit7 bit6 bit5 bit4 bit3 bit2 bit1 bit0
byte 0:    3    2    1    0    .    .    .    .
byte 1:   11   10    9    8    7    6    5    4
byte 2:    .    .    .    .    .    .    .    .
byte 3:    .    .    .    .    .    .    .    .
byte 4:    .    .    .    .    .    .    .    .
byte 5:    .    .    .    .    .    .    .    .
byte 6:    .    .    .    .    .    .    .    .
byte 7:    .    .    .    .    .    .    .    .
```

Motorola, start bit 11:

```
start=11 length=12 order=motorola  (number = bit weight, 11 is the MSB)
         bit7 bit6 bit5 bit4 bit3 bit2 bit1 bit0
byte 0:    .    .    .    .    .    .    .    .
byte 1:    .    .    .    .   11   10    9    8
byte 2:    7    6    5    4    3    2    1    0
byte 3:    .    .    .    .    .    .    .    .
byte 4:    .    .    .    .    .    .    .    .
byte 5:    .    .    .    .    .    .    .    .
byte 6:    .    .    .    .    .    .    .    .
byte 7:    .    .    .    .    .    .    .    .
```

The worked examples and the common mistakes are in
[docs/motorola.md](docs/motorola.md). For the same bytes `00 FA BC`, the Intel signal above
decodes to 4000 (`0xFA0`) and the Motorola one to 2748 (`0xABC`).

## Signal definition format

`can_signal_t` follows the DBC `SG_` line:

```
SG_ EngineSpeed : 0|16@1+ (0.25,0) [0|16383.75] "rpm" GATEWAY
                  |  |  || |    |   |      |       |
                  |  |  || |    |   |      |       unit (kept by candecode)
                  |  |  || |    |   [min|max]  -> .min / .max
                  |  |  || factor, offset       -> .factor / .offset
                  |  |  |+ or -                 -> .is_signed
                  |  |  @1 Intel, @0 Motorola   -> .byte_order
                  |  length (1..64)             -> .length
                  start bit                     -> .start_bit
```

`physical = raw * factor + offset`. If `min == max` (DBC `[0|0]`) the signal has no range limit.

```c
#include "libcan/can.h"

can_signal_t speed = { .start_bit = 0, .length = 16, .byte_order = CAN_BYTE_ORDER_INTEL,
                       .is_signed = false, .factor = 0.25, .offset = 0.0, .min = 0, .max = 0 };
can_frame_t  frame = { .id = 0x100, .extended = false, .dlc = 8, .data = {0x20, 0x4E} };
double       rpm;

if (can_signal_decode(&frame, &speed, &rpm) == CAN_OK) { /* rpm == 5000.0 */ }
```

Every function returns a `can_status_t`: `CAN_OK`, `CAN_ERR_NULL_ARG`, `CAN_ERR_INVALID_FRAME`
(dlc > 8 or id too large), `CAN_ERR_INVALID_SIGNAL` (bad length, start bit, factor, range, byte
order, or the bits do not fit in 8 bytes), `CAN_ERR_DLC_TOO_SHORT` (the frame's dlc does not
cover the signal's bits) or `CAN_ERR_OUT_OF_RANGE` (value does not fit the bit width or
`[min,max]`). Errors are checked in that order, and a failed call leaves its outputs untouched.
Encode rounds half to even (like `cantools`) and enforces `[min,max]`; decode does not.

## Command-line tools

| tool | what it does |
|---|---|
| `candecode [--csv] file.dbc file.log` | decode a `candump -L` log with a DBC subset; `--csv` prints `%.17g` values; counters go to stderr |
| `cansignal layout\|decode\|encode ...` | inspect one signal: bit grid, decode bytes, encode a value (JSON output) |
| `isotp_trace [--request HEX] [--bs N] [--stmin N] [--pad] [--dl N] [--json]` | run one simulated UDS request between a tester and an ECU on a loopback bus and print every CAN frame with its ISO-TP meaning; `--dl` sets the frame size (8 = classic CAN, 12 to 64 = CAN FD) |
| `isotp_peer` | drives one libcan ISO-TP link from text commands; used by `scripts/crosscheck_isotp.py` |

Supported log lines: `(1436509052.249713) can0 123#DEADBEEF` (3-digit standard ids, 8-digit
extended ids, optional dots between bytes). Remote (`#R`) and CAN FD (`##`) frames are counted and skipped.

## Results

Everything below is printed by `scripts/results.sh` (run it to reproduce) on the setup listed
under *Environment*, except the Cortex-M figures, which come from `scripts/cortexm_report.sh`.
Test data is synthetic.

**Unit tests (Unity):** 184 test functions in 9 suites, all passing; 26 CTest entries in total,
all passing.

| suite | functions | covers |
|---|---|---|
| `test_intel` | 14 | Intel decode/encode, signed, factor/offset, byte-crossing, 1-bit and 64-bit signals, all 2,080 valid layouts round-trip |
| `test_motorola` | 11 | Motorola decode/encode, wrap rule, layout validity (2,080 valid / 2,016 invalid of 4,096), all layouts round-trip |
| `test_errors` | 19 | every error code, NaN/inf/huge values, "frame unchanged on error", exhaustive definition sweep, classic and CAN FD frame validation (bit-rate switch only on CAN FD frames), signal functions refuse CAN FD frames |
| `test_layout` | 4 | `can_signal_bit_positions()` |
| `test_dbc` | 10 | DBC subset parser, syntax and semantic errors with line numbers, Vector's independent-signals pseudo-message, float/double signals rejected |
| `test_log` | 6 | log line parser, malformed lines, field length limits |
| `test_status` | 8 | status strings (every code of all three modules is distinct and non-empty), frame size, CAN FD length helpers checked over all 256 byte values |
| `test_isotp` | 91 | ISO-TP on a loopback bus and on a bare link: every length 1..300 and sampled lengths up to 4095, the 32-bit length escape (exact first-frame bytes at 4095/4096, transfers up to 20,000 bytes at every frame size, mixed frame sizes, overflow), block sizes, STmin, sequence-number wrap, timeouts, lost frames, wait/overflow flow control, malformed frames, 400 random transfers; for CAN FD: capacities and header layout of every frame size, rounding and padding, every length for every frame size, peers with different frame sizes, malformed CAN FD frames, 400 random transfers with random settings; extended and mixed addressing: configuration rules, exact frame bytes, single-frame edges on CAN FD, every length 1..300 plus escape lengths in both modes, two links sharing one CAN id, frames with another address byte ignored even mid-message; CAN FD bit-rate switch: configuration rule, set on every frame both ways (flow control included), a BRS sender talking to a classic peer; transmit confirmation: configuration rules, transfers with confirmations on the next tick and 3 ms late, one frame in flight, N_As and N_Ar timeouts to the exact tick, N_Bs/N_Cr/STmin starting at the confirmation, a frame never confirmed on the simulated bus; full duplex (both nodes sending 3,000 bytes at once, also starting mid-reception); flow control and consecutive frames sent on the first poll allowed (N_Br/N_Cs); functional addressing: configuration rules, single frames only, a functional request in the middle of a physical download, tester and ECU on the bus, also with extended and mixed addressing (including a shared CAN id and CAN FD frames); classic and CAN FD frames never mixed in one message; a new single frame or first frame replacing a reception in progress is reported as `ISOTP_ERR_UNEXP_PDU` and still accepted; microsecond clock: every STmin from 100 to 900 us exact, ms functions still round up to 1 ms |
| `test_uds` | 21 | UDS 0x22 reply bytes written out by hand, each negative response code, 5,000 random requests, end-to-end over ISO-TP including a 4,095-byte reply |

**libcan vs cantools on generated vectors** (`scripts/gen_vectors.py --seed 1`, 63,192 vectors):

```
crosscheck: decode=30000 encode=25000 layout-validity=8192 mismatches=0 malformed=0
(decode matched only within 2^-52 relative: 0)
```

Decodes are compared as exact doubles. The 8,192 layout-validity vectors cover every
(start bit, length, byte order) combination: 64 start bits x 64 lengths x 2 byte orders. Of the 25,000
encode vectors, 11,816 expect `CAN_ERR_OUT_OF_RANGE` and 13,184 encode successfully.
Short-frame decodes use `cantools`' `allow_truncated=True` semantics.

**candecode vs cantools + python-can** (log read by python-can, signals decoded by cantools):

```
sample: 401 signal values compared with cantools 45.3.1 + python-can 4.6.1; identical to golden file, mismatches=0
random: 200 synthetic DBC+log pairs, 31924 signal values compared with cantools 45.3.1 + python-can 4.6.1, mismatches=0
```

`examples/sample.golden.csv` is the `cantools` output for the sample files; the `candecode_golden`
CTest compares `candecode --csv` to it byte for byte without needing Python.

**candecode vs cantools on real-world DBC files (public data, synthetic frames):** the 58 `.dbc` files of
the [commaai/opendbc](https://github.com/commaai/opendbc) project (MIT licensed) at one pinned commit (`3846073c`). They are
downloaded, not stored in this repository (3.5 MB, SHA-256 manifest in `scripts/opendbc.sha256`). The DBC files
are real and public; **the CAN frames are generated**: 20 random payloads per message, about a quarter of them with a
random DLC between 0 and the message length. No vehicle log is involved.

```
scripts/fetch_opendbc.sh
python3 scripts/opendbc_check.py --candecode build/tools/candecode/candecode
```

For each file the script prints one line (accepted, or why not). `candecode` rejects a whole file on its first
unsupported construct; for the files it accepts, its output is compared row by row with `cantools` + `python-can`:

```
files: 58   accepted by candecode: 37   rejected by both cantools and candecode: 6   rejected by cantools only: 2   rejected by candecode only: 13
  candecode-only rejection,  8 files: multiplexed signals
  candecode-only rejection,  3 files: message dlc > 8 (CAN FD style)
  candecode-only rejection,  2 files: signal definition libcan rejects (layout, factor or range)
values compared on accepted files: 249192   mismatches: 0   unclassified: 0
```

Every rejection is accounted for: 6 files are malformed according to cantools too (invalid message ids or
syntax), 2 are rejected by cantools but accepted by `candecode`, and the 13 rejected by `candecode` alone are
listed under Limitations. Running the check against a copy of the code with a deliberate sign-extension bug gave
12,425 mismatches and exit status 1, so a clean result is not vacuous. The check found one parser gap, fixed
(see *Bugs found and fixed*).

**ISO-TP vs python-can-isotp 2.0.7** (`python3 scripts/crosscheck_isotp.py`): libcan and the other
library exchange messages in both directions on a shared virtual clock. Classic CAN: 28 message lengths (1 to
4,095 bytes) x 4 block sizes x 3 STmin values x padding on/off plus 3 lengths above 4,095 bytes that use the 32-bit length escape (744 combinations). CAN FD: for each of the 7 frame
sizes (12 to 64 bytes), the same lengths plus the lengths around the point where the frame layout changes, x 2 block
sizes x 2 STmin values x padding on/off, plus the escape lengths (2,160 combinations). Extended and mixed
addressing, in `python-can-isotp`'s four modes `Extended_11bits`, `Extended_29bits`, `Mixed_11bits` and
`Mixed_29bits`: for 8-, 12- and 64-byte frames, the lengths where the frame layout changes with one address byte,
a random length and lengths 4,095 to 4,097, x 2 block sizes x 2 STmin values x padding on/off (1,184 combinations).
CAN FD bit-rate switch (`bitrate_switch` in `python-can-isotp`): 12- and 64-byte frames, normal and extended
addressing, 7 lengths x 2 block sizes x padding on/off, with BRS on both sides (112 combinations); every
frame, flow control included, must carry the CAN FD and BRS flags. Transmit confirmation on libcan's side
(each frame confirmed one tick after it is handed out): normal and mixed addressing, 8- and 64-byte frames,
9 lengths x 3 block sizes x 2 STmin values (216 combinations); this only shows the frames and flow-control
behaviour do not change, since `python-can-isotp` has no N_As/N_Ar timers to compare. Every frame must start with its sender's
address byte (extended / mixed); the rest is compared as above. Functional (one-to-many) addressing, with
`python-can-isotp`'s `NormalFixed_29bits` ids (physical `0x18DA....`, functional `0x18DB....`), `Mixed_29bits`
(functional `0x18CD....`) and `Extended_11bits`: every functional length that fits one frame on classic CAN and
64-byte CAN FD, padding on/off. libcan's frame must be sent on the functional id and match the other library's
frame byte for byte (after the address byte, which is checked on its own); for normal and mixed addressing the
other library's frame must also arrive in libcan's functional buffer; one byte more must be refused. For
extended addressing only libcan's sent frame can be compared, because `python-can-isotp` has no separate
functional address there:

```
python-can-isotp 2.0.7; combinations: 4416; transfers run: 8832
data frames compared byte-for-byte: 415450
functional single frames compared byte-for-byte: 406
mismatches: 0
```

Per transfer the messages must arrive intact, neither side may report an error, the sender must obey the
receiver's block size and STmin, and the single/first/consecutive frames the two libraries produce for the
same message must be identical, padding bytes, frame length and CAN FD flag included. For CAN FD, libcan's
"pad" setting is mapped to `python-can-isotp`'s `tx_data_min_length = 8`; without padding both libraries round
frames up to the next legal CAN FD length. This is one independent implementation, not the
standard text and not real hardware. A `--quick` subset runs as a CTest entry.

**Cortex-M4 build and run (emulated):** the three library sources are cross-compiled for an ARM Cortex-M4
(`-mcpu=cortex-m4 -mthumb -mfloat-abi=soft -Os`) with the same warning flags and `-Werror`, linked with a small
self-test (`embedded/selftest.c`: a signal round trip, a 100-byte ISO-TP transfer with block size 4 in five variants (classic frames, 64-byte CAN FD frames, a 24-byte CAN FD sender to a classic receiver, extended addressing with both directions on one CAN id, and transmit confirmation after every frame), and a UDS
request that gets a positive and a negative reply), and run under QEMU's `mps2-an386` machine. Reproduce with
(Ubuntu: `sudo apt-get install gcc-arm-none-eabi libnewlib-arm-none-eabi qemu-system-arm`):

```
cmake -S embedded -B build-arm -G Ninja -DCMAKE_TOOLCHAIN_FILE=$PWD/embedded/arm-none-eabi.cmake
cmake --build build-arm && ctest --test-dir build-arm --output-on-failure
scripts/cortexm_report.sh build-arm
```

The build has no warnings; the CTest entry passes only if QEMU exits 0 (the program's return value, passed
through ARM semihosting) and no line says `FAIL` or `FAULT`. The self-test fails (exit 1 and exit 2
respectively) when an expectation is wrong or the CPU faults, and both cases were checked by injecting that fault.
`scripts/cortexm_report.sh` prints (object paths shortened here):

```
== toolchain
arm-none-eabi-gcc (15:13.2.rel1-2) 13.2.1 20231009
QEMU emulator version 8.2.2 (Debian 1:8.2.2+ds-0ubuntu1.20)

== libcan objects (-Os, Cortex-M4 Thumb-2): text = code + read-only data; data/bss = static RAM
   text	   data	    bss	    dec	    hex	filename
   1651	      0	      0	   1651	    673	libcan/src/can.c.obj
   3618	      0	      0	   3618	    e22	libcan/src/isotp.c.obj
    809	      0	      0	    809	    329	libcan/src/uds.c.obj
   6078	      0	      0	   6078	   17be	(TOTALS)

== largest single stack frames in libcan (-fstack-usage; per function, NOT a worst-case call chain)
  can_signal_validate          168 bytes
  can_signal_encode            168 bytes
  can_signal_set_raw           168 bytes

== linked self-test image (libcan + program + soft-float/libm/libc pulled in by the linker)
   text	   data	    bss	    dec	    hex	filename
  11144	     80	   9616	  20840	   5168	build-arm/selftest.elf
   (bss includes the stack the linker script reserves, about 8 KiB, plus the test's static buffers)

== where the linked image's code and read-only data comes from
  libcan_arm.a                                 4720 bytes
  program (self-test, startup, semihosting)    2812 bytes
  libgcc.a                                     2388 bytes
  libm.a                                        632 bytes
  libc_nano.a                                   576 bytes
  padding and merged-string remainder            16 bytes
  total (.text)                               11144 bytes
```

What this shows: the library keeps **no static RAM** (data and bss are 0;
all state is in structs the caller provides: `isotp_link_t` is 224 bytes (62 of them the functional receive buffer), `uds_ecu_t` 36 bytes and a `can_frame_t` 72 bytes
(room for a 64-byte CAN FD payload) on this target, printed by the self-test; `ctest -V` shows them). Only 4,720 of the 6,078 bytes of library code end up in the self-test image
because the linker drops functions the test never calls. About 2.4 KB of the image is software double-precision
arithmetic from `libgcc` (every `libgcc` member linked is a `*df*` double routine): the Cortex-M4 FPU is single precision, so `double` signal maths is done in software.

**Coverage of the core library** (`scripts/coverage.sh`; gcc 13.3.0 `--coverage` at `-O0`, gcovr 8.9). The whole CTest suite
runs (unit tests, the Python cross-checks that drive the C tools, the ISO-TP and golden comparisons) and only
`libcan/src/` is measured, not the tests, tools or vendored Unity:

```
== line coverage, libcan/src (tests + tools + cross-checks all run; only libcan is measured)
File                                         Lines     Exec  Cover   Missing
libcan/src/can.c                               170      166    97%   151,178,201,247
libcan/src/isotp.c                             472      472   100%
libcan/src/uds.c                               105       98    93%   117-118,144-145,151,155-156
TOTAL                                          747      736    98%
== branch coverage
File                                      Branches    Taken  Cover   Missing
libcan/src/can.c                               150      145    96%   150,177,200,246
libcan/src/isotp.c                             401      400    99%   535
libcan/src/uds.c                                82       78    95%   116,143,150,154
TOTAL                                          633      623    98%
```

Line coverage is 736 of 747 lines (98%) and branch coverage 623 of 633 (98%, as gcovr prints it); `isotp.c` has every line covered.
The 11 uncovered lines are defensive guards that, reading the code, cannot be reached through the public API:
re-checks after validation already passed (`can.c` 151, 178, 201, 247), and failure paths in `uds.c`
(117-118, 144-145, 151, 155-156) for calls that cannot fail at that point because the request buffer size and
link state were checked just before. The 10 uncovered branches are on those same lines, plus the
`rx_off + take > rx_cap` guard at `isotp.c` 535 (the first frame already guaranteed the message fits). I did not add tests that break those invariants just to
touch the lines. Coverage shows which code the tests run, not that the assertions are good; the cross-checks, injected-fault
checks and fuzzing above address that. CI fails if line or branch coverage drops below 95%.

**Sanitizers:** the full CTest suite (26 entries) passes with `-DCAN_SANITIZE=ON`
(ASan + UBSan, `-fno-sanitize-recover=undefined`) under both gcc 13.3.0 and clang 18.1.3.

**Static analysis:** `scripts/run_static_analysis.sh` runs cppcheck 2.13.0 and clang-tidy 18.1.3
(`.clang-tidy`, warnings as errors) on first-party code and reports no findings.
The code builds warning-free with `-Wall -Wextra -Wpedantic -Wconversion -Wshadow ... -Werror`.

**Fuzzing:** 5 libFuzzer targets (signal, DBC, log, ISO-TP link plus UDS ECU, ISO-TP on a faulty bus),
5,000,000 executions each under ASan + UBSan, no crashes or invariant failures in the library (the ISO-TP targets
include CAN FD frame sizes). One run did abort, because of a gap in a test harness, described in the bugs list below.
Commands, coverage numbers and the fault-injection check are in [docs/fuzzing.md](docs/fuzzing.md).

**Core library constraints** (`scripts/check_core_constraints.py`): the compiled objects of `can.c`,
`isotp.c` and `uds.c` reference no allocation function (their only external symbols are `ldexp`, `rint`,
`memcpy`, `memset` and the compiler's `__stack_chk_fail`) and GCC's call graph of the 62 functions, merged
across the three files, has no cycles. Line counts: `can.c` 303, `isotp.c` 758, `uds.c` 164
(`scripts/results.sh` prints them).

### Bugs found and fixed

- While adding CAN FD, the `fuzz_dbc` target aborted under UBSan ("load of value 165, which is not a valid value
  for type bool"). The cause was in the harness, not the library: it deliberately fills its frame with `0xA5` and
  then sets fields one by one, and it did not set the new `fd` field. Fixed in the harness; the library was not
  at fault. It does show that any caller that builds a `can_frame_t` without zeroing it must now set `fd`.
- Reading the coverage report for the CAN FD change showed that one of my new tests never fed its zero-length
  single frame (the frame was built before the length byte was changed). Fixed; the test now fails when the
  zero-length check is removed from `isotp.c`.

- The DBC parser's integer reader (`parse_uint`) accepted values above its maximum when a
  single digit already exceeded it, so `@2+` was read as a byte order. Found by a unit test,
  fixed, regression test added. Fuzzing found no further defects in the parsers or the signal code.
- The ISO-TP fuzzer found stale internal state: after a multi-frame message, a single frame left `rx_off`
  larger than `rx_len`. Harmless in practice (it is only read while receiving), but fixed, with a regression
  test that fails without the fix. The fuzzer's other first-run failures were wrong assumptions in my own
  harnesses, not library bugs (details in [docs/fuzzing.md](docs/fuzzing.md)).
- Running `candecode` on the opendbc files showed that the DBC parser rejected Vector's pseudo-message
  `VECTOR__INDEPENDENT_SIG_MSG` (4 of the 58 files), whose id is not a CAN id and which has no bytes. The parser now
  skips it together with its signals; two regression tests fail without the change.
- The same review found that `SIG_VALTYPE_` (float and double signals) was ignored, so such a signal would have been
  decoded as an integer without any warning. No opendbc file uses it, so the data did not expose it; I found it by
  reading the parser. It is now an error, with a regression test. The float case itself is not cross-checked
  against `cantools`.

## Design notes

- `libcan/` follows common embedded C practices: fixed-width integers, no dynamic allocation, no
  recursion, bounds-checked array access, every function returns an error code. **MISRA C
  compliance is not claimed.** It does use `double` and two libm functions (`rint`, `ldexp`).
- Byte order is handled in one function (`build_layout`), which maps each signal bit to its
  position in the payload. Decode and encode only use that table.
- The compiler flag `-ffp-contract=off` stops fused multiply-add, so `raw * factor + offset` is
  computed with the same two IEEE-754 double operations as the Python reference.
- All `malloc` lives in `tools/candecode`; the core library never allocates.
- ISO-TP is a caller-driven state machine: the caller feeds received frames (`isotp_on_frame`), asks for the
  next frame to send (`isotp_poll`) and supplies a millisecond clock. Nothing blocks and there are no
  threads, which is what makes it testable on a simulated bus with an injected clock.

## Streamlit demo (optional)

```bash
python3 -m pip install -r demo/requirements.txt
streamlit run demo/app.py
```

Tabs: a bit-layout explorer (calls `cansignal`), a log decoder with a signal plot (calls
`candecode`), a button that runs the cantools cross-check, and an ISO-TP / UDS tab (calls `isotp_trace`)
that shows the frames of a simulated request and can run the ISO-TP cross-check. The page shows output from the
C programs; nothing is re-implemented in Python. It builds the C tools on demand if they are missing.

Screenshots of the running app (all data is synthetic):

![Bit layout explorer: a 12-bit Motorola signal starting at bit 11, decoded from 00 FA BC to 2748](docs/img/demo-bit-layout.png)

![Decode a log: the synthetic sample log decoded with the sample DBC, with a plot of one signal](docs/img/demo-decode-log.png)

![ISO-TP / UDS: a simulated read of the VIN, shown frame by frame](docs/img/demo-isotp-uds.png)

## Limitations

- **Signals, DBC and logs are classic CAN only.** Signal decode/encode refuse CAN FD frames (`CAN_ERR_INVALID_FRAME`),
  a DBC message with `dlc > 8` is rejected, and CAN FD frames in logs are skipped. CAN FD is supported in the ISO-TP
  layer only (see *ISO-TP scope*).
- **DBC subset.** Only `BO_` and `SG_` lines are read (plus `SIG_VALTYPE_`, to refuse float signals).
  Value tables (`VAL_`), attributes, comments and signal groups are ignored. Multiplexed signals, float/double signals,
  messages with `dlc > 8` and duplicate message ids are reported as errors. The parser does not check that signals in a
  message overlap, which `cantools` does.
- **One unsupported construct rejects the whole file.** On the 58 real opendbc files (see Results) that happened to 13
  files: 8 use multiplexed signals (`tesla_can.dbc`, `vw_mqb.dbc`, `vw_pq.dbc`, ...), 3 contain messages longer
  than 8 bytes (CAN FD style: `FORD_CADS_64.dbc`, `ford_lincoln_base_pt.dbc`, `gwm_haval_h6_phev_2024.dbc`), and 2 contain a
  signal that libcan's validator refuses (`mazda_3_2019.dbc` line 310: a big-endian 30-bit signal at start bit 55 does not
  fit in 8 bytes; `rivian_primary_actuator.dbc` line 185: range `[0|-10.23]`, minimum above maximum). `cantools` accepts all
  13. The parser is also more lenient than `cantools` on 2 files (`psa_aee2010_r3.dbc` has a signal named `0_COUNTER`,
  `toyota_radar_dsu_tssp.dbc` has a stray comment line), which it accepts and `cantools` rejects, so those could not be compared.
  Float signals are refused but were not exercised by real data (no opendbc file uses `SIG_VALTYPE_`).
- **Real DBCs, synthetic frames.** The opendbc comparison uses real public DBC files but generated payloads. It shows
  agreement with `cantools` on those definitions, not that the definitions describe a real vehicle correctly.
- **Log format.** Only `candump -L` lines. Timestamps are kept as text. Other `candump` output formats
  are not parsed.
- **Validation is against reference software on synthetic data.** It was not validated against a real
  vehicle log or a commercial DBC tool. Both sides share the same reading of the DBC convention, so a
  shared misunderstanding would not be caught; the hand-worked unit tests are the independent check on that.
  `cantools` treats a standard and an extended id with equal low bits as the same message; this
  project distinguishes them, and the random generator avoids that case.
- Large integer scale factors with raw values above 2^53 could differ in the last bits from
  Python's exact integer arithmetic; none occurred in the generated data (the counter above is 0).
- **No performance claims.** Signals are read bit by bit; nothing was benchmarked.
- **Coverage is of the library only and is not a quality claim.** It is measured with gcc at `-O0` (not the flags used
  elsewhere), it counts compiler-generated branches, and the 97-98% figures exclude `tools/`, `tests/` and `third_party/`.
  The unreachability of the remaining lines is my reading of the code, not something a tool proved.
- **Not fuzzed as programs:** the `candecode`, `cansignal`, `isotp_trace` and `isotp_peer` front ends (only
  the parsers and the core library are fuzzed).
- **CI.** `.github/workflows/ci.yml` defines build/test (gcc, clang), sanitizer, static-analysis,
  fuzz-smoke, Cortex-M4 (build + QEMU self-test), opendbc (downloads the pinned files) and coverage jobs using the same commands as above; check the repository's Actions tab for current status.
- **ISO-TP scope.** Classic CAN and CAN FD frame sizes (8, 12, 16, 20, 24, 32, 48, 64 bytes), normal, extended
  and mixed addressing, messages of 1 byte up to the size of the receive buffer (above 4,095 bytes the first
  frame uses the 32-bit length escape; tested up to 20,000 bytes). The CAN FD bit-rate-switch flag is set on sent
  frames when configured, but it is only a flag here: the simulation has no bit timing, so the faster data
  phase itself is not modelled or measured. The N_As/N_Ar timers (opt-in, `cfg.tx_confirm`) were checked only on
  the simulated bus with delayed or missing confirmations; `python-can-isotp` has no such timers, and no real
  CAN controller or driver was used. Extended and mixed addressing were checked against
  `python-can-isotp` only; the library takes any CAN ids, so the 29-bit id layouts that mixed addressing
  normally uses (`0x18CE....`) are the caller's job. Functional (one-to-many) addressing works with all
  three addressing modes (see `docs/isotp.md` for what was and was not checked against `python-can-isotp`). While a message is being received, frames of the other format (classic vs CAN FD) are
  ignored rather than buffered: the link has one physical receive buffer, so such a frame is lost, not delayed. The simulated UDS server
  still caps a reply at 4,095 bytes. A receiver learns the sender's frame size from the first frame, so it needs no matching setting; a
  single frame with an escape length below 8 is accepted, as `python-can-isotp` does. The CAN FD padding rules
  follow `python-can-isotp`, which I could compare against, not the paid standard. STmin of 100 to 900 microseconds is rounded up to 1 ms with the millisecond functions and honoured exactly with the `_us` functions (not measured on hardware). It was written from public descriptions of
  the protocol, not from the paid standard.
- **ISO-TP validation.** Checked against one independent implementation (`python-can-isotp`) on a simulated
  bus. Not tested on real hardware, not run on a Linux `vcan` interface (the development machine's kernel has
  no `AF_CAN` support, so the optional vcan demo was not built), and not tested against a commercial tool.
- **UDS is a simulation.** One service (0x22), a small made-up DID table, no sessions, security access or
  "response pending". The order in which error codes are checked is this project's own choice.
- **Cortex-M is emulated, not hardware.** The self-test runs under QEMU, not on a microcontroller. QEMU does
  not model cycle timing, so there are no speed, interrupt-latency or power numbers. The linker script
  describes QEMU's `mps2-an386` memory map (1 MiB code, 256 KiB RAM), not a real part, and there is no CAN
  controller driver. Sizes depend on `-Os` and this toolchain version. The stack figures are per-function
  frames from `-fstack-usage`, not a measured worst-case stack depth for a call chain. The `embedded/` files
  are not covered by cppcheck or clang-tidy.
- **CI.** The ISO-TP cross-check needs `can-isotp` (in `requirements.txt`); without it CMake skips that test
  and prints a warning.

## Environment

Results above were produced on Ubuntu 24.04.5 LTS (kernel 6.18.44), x86-64, with:
gcc 13.3.0, clang 18.1.3, CMake 3.28.3, Ninja 1.11.1, cppcheck 2.13.0, clang-tidy 18.1.3,
Python 3.13, gcovr 8.9 (`requirements-coverage.txt`), arm-none-eabi-gcc 13.2.1 (Ubuntu package 15:13.2.rel1-2) with newlib 4.4.0.20231231, QEMU 8.2.2,
cantools 45.3.1, python-can 4.6.1, can-isotp 2.0.7, streamlit 1.68.0 (pinned in `requirements.txt`
and `demo/requirements.txt`), Unity v2.6.0 (vendored in `third_party/unity`, MIT).

## Repository layout

```
libcan/            core library: can.[ch] (signals), isotp.[ch] (ISO-TP), uds.[ch] (simulated UDS 0x22 ECU)
sim/               header-only loopback bus used by the ISO-TP tests, tools and fuzzers
tools/candecode/   DBC parser, log parser, CLI
tools/cansignal/   single-signal inspector CLI
tools/isotp_trace/ frame-by-frame trace of a simulated UDS request over ISO-TP
tools/isotp_peer/  text-protocol driver for one ISO-TP link (used by the cross-check)
tests/             Unity unit tests, cantools cross-check harness
data/              downloaded opendbc files (git-ignored, created by scripts/fetch_opendbc.sh)
embedded/          Cortex-M4 cross-build: toolchain file, startup, linker script, QEMU self-test
scripts/           vector generators, golden comparison, ISO-TP cross-check, results, static analysis,
                   Cortex-M size report, opendbc download and check
fuzz/              libFuzzer targets and seed corpus
examples/          synthetic sample DBC, log and golden CSV
demo/              Streamlit app
docs/              Motorola convention notes, ISO-TP / UDS notes, fuzzing notes, app screenshots (img/)
third_party/unity  Unity test framework (vendored)
```

## License

MIT, see [LICENSE](LICENSE).

Built with assistance from Claude (Anthropic).
