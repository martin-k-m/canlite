# Design notes

How each part works, with the diagrams. The pictures marked "generated" come from `build/waveforms` and were pasted in unedited.

## CAN frame on the wire

Classic base frame (CAN 2.0A), in order. 0 is dominant, 1 is recessive.

```
SOF  ID[10:0]  RTR  IDE  r0  DLC[3:0]  DATA (0..8 bytes)  CRC15  CRCdel  ACK  ACKdel  EOF x7
 1     11       1    1    1     4         8 x len            15      1      1     1       7
 |<------------------- bit stuffing applies from SOF to the end of CRC ------------>|
```

Extended id (CAN 2.0B): `SOF ID-A[10:0] SRR IDE ID-B[17:0] RTR r1 r0 DLC ...` with SRR and IDE both 1.

FD style (what this repo encodes): the `r0` bit becomes `FDF = 1`, then a reserved 0, then `BRS` and `ESI`, then the 4-bit DLC. Data up to 64 bytes. The CRC is 17 bits for data up to 16 bytes and 21 bits above. The CRC registers start with a 1 in the top bit. Differences from real FD are in [LIMITS.md](LIMITS.md).

Generated (`build/waveforms can`), id 0x123 with two data bytes:

```
  SOF         0
  ID (0x123)  00100100011
  RTR         0
  IDE         0
  r0          0
  DLC (2)     00[1]10
  DATA 11     00010001
  DATA 22     00100010
  CRC15       0000[1]10010110111
  CRCdel      1
  ACK         0
  ACKdel      1
  EOF         1111111
```

Stuffing rule, as the code does it (`enc_bit` in `src/can.c`): keep a run counter of equal bits. When it reaches 5, write the opposite bit and start the counter at 1 for that stuff bit. The decoder (`dec_bit`, `dec_skip_stuff`) does the same in reverse and reports `CL_ERR_STUFF` if it sees a sixth equal bit. A stuff bit may follow the very last CRC bit, so the decoder checks for one after the CRC too.

## CAN bus step

```
for every node with a frame queued:  encode it to bits
for bit t = 0 .. longest frame:
    wire(t) = AND of the bits of all senders still in the game
    a sender that put 1 where wire = 0:
        inside the arbitration field  -> it lost, it becomes a receiver
        after the arbitration field   -> bit error
every receiver decodes the winner's bits with can_decode_bits
    any receiver sees an error  -> TEC += 8 for senders, REC += 1 for receivers, frame stays queued
    nobody acknowledges         -> ACK error: TEC += 8 (not if the sender is error-passive)
    otherwise                   -> deliver, TEC -= 1, REC -= 1
state from counters: TEC > 255 bus-off; TEC > 127 or REC > 127 error-passive; else error-active
REC above 127 is set to 127 by a good reception
bus-off -> error-active after 128 groups of 11 recessive bits (one per frame slot, one per 11 idle bits)
```

## ISO-TP-lite

```
sender                                   receiver
  |--- SF  [0x0L  data...]  ----------->|   message of 1..7 bytes (62 in FD frames): done
  |--- FF  [0x1H 0xLL data...] -------->|   long message, total length in 12 bits
  |<-- FC  [0x30 BS STmin] -------------|   clear to send: BS frames, STmin ms apart
  |--- CF  [0x21 data...] ------------->|   sequence number 1, 2, ... 15, 0, 1 ...
  |--- CF  [0x22 data...] ------------->|
  |        ...after BS frames...        |
  |<-- FC  [0x30 BS STmin] -------------|   next block
  |--- CF  ...                          |
```

Flow control status values: `0x30` clear to send, `0x31` wait, `0x32` overflow (buffer too small, or busy). Sender states: `IDLE -> SEND_FIRST -> WAIT_FC -> SEND_CF -> (WAIT_FC | IDLE)`. On the bxCAN driver `WAIT_SENT` comes before the last `IDLE`: all frames are handed over, but not yet all acknowledged. Receiver states: `IDLE -> WAIT_CF -> READY`. Timeouts (default 1000 ms) leave `WAIT_FC` and `WAIT_CF` with `CL_ERR_TIMEOUT`.

In FD frames a single frame longer than 7 bytes uses the escape form: byte 0 is `0x00`, byte 1 is the length. Frame lengths are always rounded up to a valid FD length and padded with the pad byte.

## I2C: the wire is the AND of everybody

One tick, every device does this: read the wires, update its state, set its outputs for the next tick. A wire is low if any device pulls it low.

```
master bit cycle (4 ticks):
  BIT_SETUP   SCL is low, put the bit on SDA (release SDA for a 1)
  BIT_RISE    release SCL
  BIT_HIGH    wait until SCL reads high (a stretching slave holds it low), then sample SDA
  BIT_FALL    pull SCL low
```

Master states: `IDLE, WAIT_BUS, START_SDA, START_SCL, RSTART_SDA, RSTART_SCL, BIT_SETUP, BIT_RISE, BIT_HIGH, BIT_FALL, STOP_SDA, STOP_SCL, STOP_DONE`. Slave states: `IDLE, ADDR, ADDR_ACK, RX, RX_ACK, TX, TX_ACK, IGNORE`.

Generated (`build/waveforms i2c`): one tick per character.

```
  SCL --__--__--__--__--__--__--__--__--__--__--__--__--__--__--__--__--__--__--__--
  SDA -__----________----________________________----____--------____----__________-
  bit     6   5   4   3   2   1   0   W   A   7   6   5   4   3   2   1   0   A
```

Arbitration needs no extra code. Two masters start in the same tick and both pull SDA. Each one checks, at the moment SCL is high, that SDA equals what it sent. The one that sent 1 and reads 0 has lost: it releases both wires and reports `CL_ERR_ARB_LOST`. Lower address wins, and with equal addresses the lower data byte wins (both are tested).

Timing: one SCL period is 4 ticks. At 100 kHz a tick is 2.5 us, so a byte with its ACK bit takes 36 ticks = 90 us (a test checks this). A slave that stretches the clock adds ticks.

## SPI

```
mode  CPOL CPHA   idle SCK   sample edge   shift edge
 0     0    0      low        rising        falling
 1     0    1      low        falling       rising
 2     1    0      high       falling       rising
 3     1    1      high       rising        falling
```

Generated (`build/waveforms spi`) for modes 0 and 1: see the README. The slave state machine reacts to edges of SCK: on a sample edge it shifts a bit in, on a shift edge it puts the next bit on MISO. After 8 bits it calls your `transfer` callback with the received byte and gets the next byte to send. With CPHA 0 the first bit is on MISO as soon as chip select falls.

## Drivers

Temperature sensor (`drivers/temp_sensor.c`):

```
init -> PROBE (read config) -> WRITE_CONFIG -> VERIFY (read back) -> READY
READY --ts_start_read--> READ_TEMP (write pointer 0, repeated start, read 2 bytes) -> READY (value waiting)
any state: NACK or a device error -> ERROR (stays until ts_init is called again)
lost arbitration, timeout, busy bus: retried up to 3 times, then ERROR
```

SPI flash (`drivers/spi_flash.c`), one SPI transaction per `flash_drv_poll`:

```
WREN -> CHECK_WEL (read status, bit 1 must be set) -> COMMAND (page program or sector erase)
     -> WAIT_BUSY (read status until bit 0 clears, at most 100 polls)
     -> next page, or IDLE
```
