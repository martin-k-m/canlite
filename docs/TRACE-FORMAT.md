# Trace formats

canlite writes two text formats so other tools can read its traces.

## CAN: candump -L

One line per frame, the same shape as `candump -L` from the Linux `can-utils`:

```
(seconds.microseconds) interface ID#DATA
```

- `ID` is 3 hex digits for an 11-bit id and 8 hex digits for a 29-bit id.
- `DATA` is hex bytes without spaces. An empty payload is `123#`.
- A remote frame is `123#R`.
- An FD frame uses two hash signs and one flag digit before the data: `123##1AABB`. The flag digit is a bit set: 1 = BRS, 2 = ESI.
- An error frame has the error flag `0x20000000` OR-ed into the id, the class in the low bits, and eight zero bytes: `20000088#0000000000000000`.

Error classes used (the same numbers as `linux/can/error.h`):

| Bit | Name | Meaning in this repo |
|---|---|---|
| 0x008 | CAN_ERR_PROT | a protocol violation, here a damaged frame |
| 0x020 | CAN_ERR_ACK | nobody acknowledged the frame |
| 0x040 | CAN_ERR_BUSOFF | the node went bus-off |
| 0x080 | CAN_ERR_BUSERROR | a bus error was detected |

So `20000088` is "protocol violation plus bus error", `20000020` is an ACK error and `20000040` is bus-off. (`CAN_ERR_LOSTARB` is defined but not logged, because losing arbitration is normal.)

Lines starting with `#` are comments. canlite writes them for node state changes, for example `# (0.133454) can0 node 0 is now error-passive`. A `candump` log has no such lines, so a reader should skip lines that start with `#`.

Time stamps from the simulated bus start at 0. Time stamps from `tools/vcan_demo` are seconds since it started (it is not wall-clock time).

## I2C: one line per event

```
seconds.microseconds bus EVENT [fields]
```

| Event | Fields | Meaning |
|---|---|---|
| `START` | | SDA fell while SCL was high |
| `RSTART` | | the same, in the middle of a transaction (repeated START) |
| `ADDR` | `48 W ACK` | 7-bit address in hex, `W` or `R`, then `ACK` or `NACK` |
| `DATA` | `5A ACK` | one byte in hex, then `ACK` or `NACK` of the ninth bit |
| `STOP` | | SDA rose while SCL was high |

Example (a write of one register pointer, then a read of two bytes):

```
0.000005 i2c0 START
0.000092 i2c0 ADDR 48 W ACK
0.000182 i2c0 DATA 01 ACK
0.000195 i2c0 RSTART
0.000282 i2c0 ADDR 48 R ACK
0.000372 i2c0 DATA 60 ACK
0.000462 i2c0 DATA A0 NACK
0.000475 i2c0 STOP
```

On a read, the `ACK` or `NACK` on a `DATA` line is the master's answer. The master NACKs the last byte to say "no more". A `NACK` on a write `DATA` line means the slave refused the byte. Lines starting with `#` are comments.

Samples are in `docs/samples/`.
