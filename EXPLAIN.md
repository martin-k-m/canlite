# EXPLAIN.md: canlite in plain words

How canlite works, in plain words.

The code was written with Claude Code (an AI assistant) under Martin Muskov's direction. Everything here is simulated. None of it has run on real hardware.

## The ten-minute tour

Run these in order. Each one shows one idea.

1. `make test` and look at the last line: `107 tests, 42726 checks, 0 failures`. The tests run with AddressSanitizer (finds memory bugs) and UBSan (finds undefined behaviour).
2. `make examples && build/waveforms can`. You see one CAN frame cut into fields, with the stuff bits in brackets. Open `src/can.c` and find `enc_bit`. That function is the stuffing rule: after five equal bits it adds the opposite bit.
3. `build/can_bus_demo`. Read the log from the top. Find the first frame `1014...` (ISO-TP first frame), the flow control `3003..`, the error frames `20000088`, and the line "node 0 is now bus-off".
4. `build/waveforms i2c` and `build/waveforms spi`. Look at the labels under the I2C picture. Look at how MOSI changes in mode 0 versus mode 1.
5. `build/sensor_demo trace.txt` then `cat trace.txt`. That is what a logic analyser would decode. Match each line to a part of `drivers/temp_sensor.c`.
6. `tools/vcan_demo.sh`. Real Linux kernel code receives and sends messages with canlite's ISO-TP. All lines say PASS.
7. `tools/mutation-check.sh isotp-sequence-number-wrong`. It breaks the code on purpose in a scratch copy and shows the tests notice.
8. `make rta RTA_SETS=300`. Python computes how late each CAN message can be, and the simulated bus tries to break that number. Read "How late can a CAN message be?" below.
9. `make boot-check`. The power is cut at every flash step of a firmware update. Read "A firmware update that survives power loss" below.

## The firmware

`firmware/` runs this library under FreeRTOS on an emulated Cortex-M3 (QEMU). Read [firmware/README.md](firmware/README.md), then do [firmware/DEBUGGING.md](firmware/DEBUGGING.md).

## Words you need

- **CAN**: a two-wire bus that cars and machines use. Every node can hear every message. A message has an **id** (who it is about, not who sent it) and up to 8 bytes (64 in CAN-FD).
- **Dominant and recessive**: the two wire states. Dominant is a 0 and always wins. Recessive is a 1. If one node sends 0 and another sends 1, the wire shows 0. Think of it as a wired AND.
- **Arbitration**: two nodes start at the same moment. Both send the id, one bit at a time, and each listens to the wire. A node that sends a 1 but reads a 0 knows someone with a smaller id is talking, so it stops and tries again later. Smallest id wins, and nothing is lost.
- **Bit stuffing**: after five equal bits in a row the sender adds one opposite bit. The receiver removes it. This keeps enough edges on the wire for receivers to stay in sync. Six equal bits in a row is an error.
- **CRC**: a checksum. The sender computes it over the frame and appends it. The receiver recomputes it. If they differ, the frame is damaged.
- **ACK slot**: after the CRC, the sender sends a recessive bit. Any receiver that got the frame correctly sends a dominant bit there. If the sender reads recessive, nobody heard it: an ACK error.
- **TEC and REC**: the transmit and receive error counters. Errors add to them (a transmit error adds 8, a receive error adds 1). Successes subtract 1. Above 127 a node is **error-passive**. Above 255 (transmit) it is **bus-off**: it stops talking, so a broken node cannot jam the bus.
- **CAN-FD**: a newer CAN. Up to 64 data bytes, a bigger DLC table, longer CRCs. Real FD also speeds up the bit rate during the data part. This repo does not model the speed-up.
- **DLC**: a 4-bit code for the data length. 0 to 8 mean 0 to 8 bytes. In FD, 9 to 15 mean 12, 16, 20, 24, 32, 48, 64.
- **ISO-TP** (ISO 15765-2): a way to send messages longer than one CAN frame. The first frame says how long the message is. The receiver answers with a flow-control frame. Then the sender sends numbered consecutive frames.
- **I2C**: a two-wire bus (SDA data, SCL clock) with one master and many slaves, each with a 7-bit address. Both wires are **open-drain**: devices only pull low, and a resistor pulls high. Low wins, same as CAN.
- **START and STOP**: START is SDA falling while SCL is high. STOP is SDA rising while SCL is high. Data bits may only change while SCL is low, so these two stand out.
- **Clock stretching**: a slave that needs time holds SCL low. The master must wait.
- **SPI**: a four-wire bus (clock SCK, MOSI out of master, MISO into master, chip select CS). Every clock tick moves one bit each way at the same time.
- **CPOL and CPHA**: SPI mode. CPOL is whether the clock idles low or high. CPHA is whether data is read on the first or second edge of each clock pulse. Four combinations make modes 0 to 3.
- **HAL**: hardware abstraction layer. A small set of function pointers (`include/canlite/hal.h`) so drivers do not know what hardware is under them.

## How the code is organised

### `include/canlite/status.h`: one error type for everything

Every function that can fail returns `cl_status_t`. Zero is OK. Negative is an error. `CL_AGAIN` (positive) means "not an error, nothing yet, call again". Results come back through pointer arguments. This is the firmware habit: no exceptions, and the caller must look at the code. `cl_status_str()` turns a code into text.

### `src/can.c`: frames, CRC, bit encoder and decoder

- `can_frame_t` holds an id, flags (extended id, remote frame, FD, bit-rate-switch, error-state), a length and up to 64 data bytes.
- `can_crc_init` runs the CAN CRC one bit at a time, the way the spec describes it with a shift register. The tests check it against three published check values (for the text "123456789"), which come from a CRC catalogue and not from this repo. They also check CRC-15 against a second method, polynomial long division.
- `can_encode_bits` builds the wire image: SOF, id, control bits, DLC, data, CRC, then a fixed tail (CRC delimiter, ACK slot, ACK delimiter, 7 EOF bits). It writes every bit twice: once plain (for the CRC) and once with stuff bits (for the wire).
- `can_decode_bits` does the reverse and is strict. It removes stuff bits, checks every fixed bit, checks the CRC and demands the exact tail length. It reports `CL_ERR_STUFF`, `CL_ERR_FORM`, `CL_ERR_CRC` or `CL_ERR_TRUNC`.
- The big property, checked by tests and by the fuzzer: if the decoder accepts some bits, then encoding the frame it found gives back exactly those bits. So the decoder accepts nothing the encoder could not have made.

Where to look: `enc_bit` (stuffing), `dec_bit` and `dec_skip_stuff` (destuffing, and why the stuff bit after the last CRC bit is handled lazily), `can_decode_bits` (field by field).

### `src/can_bus.c`: the CAN bus

`can_bus_step` plays one frame. First every node with something to send encodes its frame. Then, bit by bit, the wire value is the AND of all senders' bits. A sender that put out a 1 while the wire is 0, inside the arbitration field (`arb_end`), has lost and becomes a receiver. A sender that sees that mismatch after the arbitration field has a bit error.

Then every receiver runs the real `can_decode_bits` on what it heard. If any receiver sees an error, all senders pay 8 on TEC and receivers pay 1 on REC, and the frame stays in the queue to be sent again. If nobody acknowledged, that is an ACK error: it also costs 8, except for a node that is already error-passive (the real rule, which is why a lone node never reaches bus-off from ACK errors alone). If it worked, the frame is delivered to every receiver, TEC and REC go down by 1.

`can_bus_inject_bit_flip` is the fault injector: it flips one wire bit in the next N frames. That is how the demo reaches bus-off. `can_bus_recover` costs 128 times 11 bit times, as the spec's recovery sequence does.

### `src/isotp.c`: long messages over CAN

One `isotp_t` is one endpoint. It has a receive state machine and a send state machine. Nothing is sent by itself. You call:

- `isotp_on_frame()` for every frame you receive,
- `isotp_poll()` to ask "is there a frame to send now?". It also runs the timeouts.

The sender: `SEND_FIRST` (the single frame, or the first frame) then `WAIT_FC` (waiting for flow control) then `SEND_CF` (consecutive frames, one per STmin) and back to `WAIT_FC` after each block. The receiver: `WAIT_CF` collects numbered frames; the sequence number wraps from 15 to 0. Overflow, wrong sequence number and timeouts are all reported as status codes.

Test worth knowing: `test_sender_stops_after_a_block_and_waits`. It was added because the mutation check showed that a sender which ignored the block size was not caught by any test.

### `src/i2c.c`: the I2C bus

The bus advances in **ticks**. In each tick:

1. The two wires are computed: a wire is high unless somebody pulls it low.
2. Every device looks at the wires and decides what it will pull in the next tick.

That is the whole model. START, ACK, stretching and arbitration all come out of it, because they are all consequences of "low wins".

- **Master** (`master_step`): a state machine with 13 states. For one bit it goes `BIT_SETUP` (put the bit on SDA while SCL is low), `BIT_RISE` (let SCL go), `BIT_HIGH` (wait until SCL really is high, which is where clock stretching shows up, then read SDA), `BIT_FALL` (pull SCL low). If it sent a 1 but reads a 0 it has lost arbitration and lets go of both wires.
- **Slave** (`slave_step`): watches the wires, detects START, STOP, rising and falling SCL edges, and collects bits. After the 8th bit it asks your callbacks (`on_addr`, `on_write`, `on_read`) whether to ACK.
- **Bus-busy detection**: a master decides the bus is busy from a START it has seen, not from the wire levels. Both wires are high in the middle of a byte too. A test (`test_two_masters_one_waits`) caught this bug while I was writing it.
- **Monitor**: a passive decoder in the bus that turns the two wires back into events (START, address, data, STOP). It is what produces the text trace.

### `src/spi.c`: the SPI bus

The master drives SCK, MOSI and chip select. After each wire change, every slave looks at the wires. A slave knows an edge is a "leading" edge if SCK differs from its idle level. Sample edge is leading for CPHA 0 and trailing for CPHA 1. The other edge is where it changes MISO.

One rule matters: when an edge happens, whoever samples sees the value from just before the edge, and whoever shifts changes its output just after. That is the zero-delay version of setup and hold time, and it is why a master and slave in different modes read garbage here, like on a bench.

### `models/` and `drivers/`

- `models/temp_model.c`: a pretend temperature sensor with a pointer register and four 16-bit registers. Checked against the TI TMP102 datasheet on 22 Dec 2026 (read-only bits, 13-bit mode, comparator and interrupt alert); see `docs/LIMITS.md` for what was and was not checked.
- `drivers/temp_sensor.c`: the firmware. A state machine `PROBE` then `WRITE_CONFIG` then `VERIFY` then `READY` then `READ_TEMP`. Each call to `ts_poll` does a little and returns. Bus errors that may go away (lost arbitration, timeout) are retried 3 times. A NACK is not retried. `ts_decode` turns the 12-bit register value into milli-degrees.
- `models/flash_model.c`: a pretend NOR flash. Programming can only turn 1 bits into 0 (so it ANDs), erase sets a whole 4 KiB sector to 0xFF, programs and erases need write-enable first and run when chip select goes high, and the chip is busy for a few status reads. Checked against the Winbond W25Q64JV-DTR datasheet (the same instruction set as the W25Q16JV) on 22 Dec 2026; the write-protect bits are not modelled.
- `drivers/spi_flash.c`: write enable, check the latch, send the command, poll status until not busy, then the next page. One SPI transaction per `flash_drv_poll` call.

### What "firmware style" means here

- **No dynamic allocation.** Every buffer is a fixed array that the caller owns. `make nomalloc` checks the library objects for heap calls.
- **Explicit state machines.** One enum value per thing the code can be waiting for. No hidden state in the call stack.
- **Error codes, not exceptions.** And every error path is tested.
- **Bounded everything.** Retries, waits and queue sizes all have a limit, so nothing can hang or grow without end.
- **A HAL.** The drivers talk to the bus through function pointers, so the same driver could run on a real chip.

## How late can a CAN message be?

Files: `tools/can_rta.py` (the maths, about 100 lines), `tools/can_rta_check.py` (the comparison), `tools/can_sched_sim.c` (plays timed frames on the bus). Built with Claude Code, like the rest.

**The problem.** A brake message must arrive in time, every time. Watching the bus for an hour does not tell you the worst case. So you compute a bound.

**Words.** Period T: the shortest time between two events of one message. Jitter J: how late the frame may be queued after its event. C: the longest time the frame takes on the wire. Response time: from the event to the end of the frame.

**The computation for one message, step by step** (`response_bound`):

1. *Blocking.* CAN never interrupts a frame. If a less urgent frame has just started, you wait for it. Take the longest one.
2. *Interference.* Every more urgent message goes before you. In a time `w`, a message with period T can be queued at most `ceil((w + J) / T)` times.
3. *Fixed point.* The wait depends on how many urgent frames arrive during the wait. So guess, compute, use the result as the next guess, and stop when it does not change (`fixed_point`).
4. *Busy period.* The longest stretch in which the bus never gets free for a less urgent message. Several instances of your own message can fall in it.
5. *Every instance.* Do steps 2 and 3 for each instance in the busy period and keep the largest response.

**Why step 5 matters.** The older analysis did only the first instance. In the picture in the README, the first C goes out at 2 and blocks A, which was queued at 2.5. That A is pushed back, into the time of the second C. So the second C is later than the first: 3.5 frame times, not 3.

**Worst frame length.** One stuff bit after 5 equal bits, then one every 4, because the stuff bit itself starts the next run. For an 11-bit id and `s` bytes that gives `55 + 10 s` bits, with the 3 bits of intermission.

**How it is tested.** For each random set the bus plays the critical instant: a long less urgent frame starts, 1 ns later everything else is queued at once. It also plays random start times. No response may be above its bound. Then the same data is compared with five copies of the analysis that have a bug in them.

**What had to be added to the simulator.** Three things were already there: arbitration bit by bit, exact stuff bits, 3 bits between frames. Two were missing: idle time (`can_bus_idle_until`), and a send queue ordered by priority (`can_bus_set_tx_priority`).

## A firmware update that survives power loss

Files: `boot/boot_state.c` (which slot to start), `boot/boot_update.c` (receive an image), `firmware/boot/bootloader.c` (the same code on the emulated Cortex-M3), `models/nor_model.c` (the flash, with a power switch), `tools/boot_sim.c` and `tools/boot_qemu.py` (the tests). Built with Claude Code, like the rest.

**The problem.** The device must replace its own program, and the power can go at any moment. Half a program does not run. If the only copy is half written, the device is dead: a "brick".

**What flash can do.** Erase sets a whole 4 KiB sector to 1 bits. Program turns 1 bits into 0 bits, at most 256 bytes at a time. There is no "replace". A step that loses power stops somewhere in the middle.

**The layout.**

```
0x00000  record A      which slot to start (16 bytes, one sector each)
0x01000  record B
0x02000  slot 0        header (20 bytes) + image
0x22000  slot 1        header (20 bytes) + image
```

**Rule 1: never touch what is in use.** The new image goes to the slot that is not running. Until the switch, the old image is not changed at all.

**Rule 2: the switch is one small record.** It has a number and a CRC. A new record goes to the *other* record sector, with a higher number. The bootloader takes the valid record with the highest number. If the power goes while the new record is written, its CRC is wrong and the old record still counts. So the switch has happened or it has not. There is no state in between.

**The update, step by step** (`boot_update.c`):

1. `34` + header. Refused if the header CRC is wrong, the image does not fit, or the version is not newer. Then the free slot is erased.
2. `36` + number + 256 bytes, once per page. A wrong number is refused. The same number again means our answer was lost: say yes, write nothing.
3. `37`. Refused if bytes are missing. Read the whole image back from flash and check it. Then write the record: new slot, *on trial*, three tries.
4. `11`: reset.

The numbers look like UDS, the diagnostic protocol of cars. It is not a UDS implementation.

**The start, step by step** (`boot_select`):

1. Record says *confirmed*: check the image and start it. Nothing is written.
2. Record says *on trial* with tries left, and the image is good: write a record with one try less, **then** start the image. A watchdog resets the chip if the image hangs.
3. No tries left: write a record that points back to the old slot, and start that.

**Confirm.** The firmware calls `boot_confirm` once it has seen a temperature come through the sensor, I2C, two queues and CAN. That turns *on trial* into *confirmed*.

**Why count the try before the start?** An image that hangs never comes back to count it.

**Why refuse an update during a trial?** The other slot then holds the only image that is proven to work. The update would erase it.

**How the power is cut.** The flash model counts erase and write steps. The test says "stop in step n, after k bytes" or "in step n, each bit has changed or not, at random". On the computer, everything except the flash array is then thrown away and the device starts again. In QEMU the flash is a file on disk. The test kills QEMU, which loses RAM, registers and peripherals, and starts a new one with the same file.

**What the test asks after each cut.** Does a complete, working image run? Is it the old or the new one, byte for byte? Did the record ever point at an incomplete image? Does the next update work?

**Try it.** `make boot-check` prints one line per sweep and one per planted bug. To see one rule matter, open `boot/boot_state.c`, change `BOOT_RECORD_ADDR(1U - sector)` to `BOOT_RECORD_ADDR(sector)` and run `make boot-check` again.

**CRC is not a signature.** A CRC catches damage. Anyone can compute one, so anyone can make an image that passes. A real product checks a signature with a public key in the bootloader.

## Reading order for the code

1. `include/canlite/status.h`, `include/canlite/can.h`
2. `src/can.c` (about 400 lines)
3. `tests/test_can.c`, to see how it is checked
4. `src/can_bus.c`
5. `src/isotp.c` and the header comment in `include/canlite/isotp.h`
6. `src/i2c.c`, with `docs/DESIGN.md` open for the state diagram
7. `src/spi.c`
8. `drivers/temp_sensor.c`, then `drivers/spi_flash.c`
9. `boot/boot.h`, `boot/boot_state.c`, `boot/boot_update.c`
10. `fuzz/fuzz_decode.c`, `tools/vcan_demo.c`, `tools/mutation-check.sh`
