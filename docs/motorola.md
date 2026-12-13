# The DBC start-bit convention (Intel vs Motorola)

DBC numbers bits by **byte**: byte 0 holds bits 0–7, byte 1 holds bits 8–15, and so on.
Inside a byte, bit 0 is the least significant bit. A signal line such as

```
SG_ Speed : 11|12@0+ (1,0) [0|0] "" N
         start|length@order sign
```

uses `@1` for Intel (little-endian) and `@0` for Motorola (big-endian).

| | Intel (`@1`) | Motorola (`@0`) |
|---|---|---|
| start bit is the signal's | **LSB** | **MSB** |
| next bit of the signal | `start + 1` | `start - 1` inside a byte |
| crossing a byte boundary | continues into the next byte's bit 0 | from bit 0 of a byte, jumps to **bit 7 of the next byte** (bit number `+ 15`) |

The Motorola walk is a "sawtooth": 11, 10, 9, 8, then 23, 22, ... 16.

## Worked examples (from `cansignal layout --ascii`)

Intel, start 4, length 12 (bits 4..15, a straight line):

```
         bit7 bit6 bit5 bit4 bit3 bit2 bit1 bit0
byte 0:    3    2    1    0    .    .    .    .
byte 1:   11   10    9    8    7    6    5    4
```

Motorola, start 11, length 12 (MSB at bit 11, then the sawtooth):

```
         bit7 bit6 bit5 bit4 bit3 bit2 bit1 bit0
byte 1:    .    .    .    .   11   10    9    8
byte 2:    7    6    5    4    3    2    1    0
```

The number in each cell is the bit's weight inside the signal (11 is the MSB, 0 the LSB).
For the same three bytes `00 FA BC`, the Intel reading is `0xFA0` = 4000 and the Motorola
reading is `0xABC` = 2748.

A 16-bit Motorola signal with start bit 7 is the familiar plain big-endian pair
`data[0] << 8 | data[1]`.

## Common mistakes

- Treating the Motorola start bit as the LSB.
- Adding 8 instead of 15 when leaving bit 0 of a byte (that would land on bit 0 of the next
  byte, not bit 7).
- Assuming a 12-bit Motorola signal starting at bit 56 fits: bit 56 is the *bottom* bit of
  byte 7, so as an MSB only one bit is available.

## How libcan implements it

`build_layout()` in `libcan/src/can.c` is the only place byte order is handled. It fills a
table `pos[k]` = the DBC bit number of the k-th least significant bit of the signal.
Decode, encode and the raw get/set functions only read and write through that table.
`can_signal_bit_positions()` exposes the same table publicly.

## How it was checked

- Hand-worked unit tests (`tests/test_motorola.c`, `tests/test_layout.c`).
- Layout validity compared with `cantools` for all 4,096 (start, length) pairs per byte order
  (8,192 in total), and decode/encode compared on generated frames (`scripts/gen_vectors.py`).
  The numbers are in the README.
