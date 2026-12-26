# mkm-can

## In two minutes

CAN, ISO-TP, I2C and SPI in C, as firmware is written: a bus simulator, a register-level STM32F4 CAN driver, CAN worst-case timing analysis, and a bootloader with rollback for an emulated Cortex-M3 that gets its CAN frames over a UART (it is not joined to the STM32F4 driver). [tracelite](tracelite/) (C++20) checks CAN and I2C logs. **None of it has run on a board.** The numbers below are from CI and a laptop, 23 to 25 December 2026.

| Result | Command |
|---|---|
| Bootloader core: 49,852 simulated power cuts (single and in pairs) on a flash model, 0 bricked | `make boot-check` |
| CAN response time bounds: 5,000 random sets, 42,213 messages, no simulated response above its bound | `make rta RTA_SETS=5000` |
| STM32F4 CAN driver: 64 host tests against a fake controller, 73 of 73 hand-planted bugs caught | `make bxcan-test bxcan-mutants` |
| ISO-TP between two nodes on the fake controller under random faults: 100,000 seeded runs, 3 receive bugs found and fixed | `make isotp-adversary` |
| Two emulated STM32F4 boards talk ISO-TP in Renode (1,706 frames), 5 of 5 planted bugs caught | `tools/fetch-renode.sh && make bxcan-renode` |

One bug the tests found: after bus-off, an ISO-TP send could end as success although frames were dropped. The [failing tests](tests/test_bxcan.c) went in first, then the fix. On this driver, the final result `CL_OK` now means that every frame was acknowledged by at least one other node. It does not mean that the receiving program got the message. [How it works](docs/BXCAN.md#when-is-an-iso-tp-send-done).

**Simulated:** the bus, the CAN controller, the flash chip and the boards. **Not done:** real hardware, real bus timing, interrupt latency, CAN-FD on the STM32 (the chip has none). See [docs/LIMITS.md](docs/LIMITS.md).

Built with Claude Code (an AI coding assistant) under Martin Muskov's direction. [EXPLAIN.md](EXPLAIN.md) explains every part in plain words.

## Two-minute demo

You need Linux, `git`, `make`, `gcc` and `python3`.

```sh
git clone https://github.com/martin-k-m/mkm-can.git && cd mkm-can
make demo          # two nodes on the fake controller: transfers, bus-off, bus load
make bxcan-test    # 64 driver and ISO-TP tests
make boot-check    # power cuts during a firmware update, on a flash model
```

The last lines to look for are `64 tests, 581915 checks, 0 failures` and `49852 power cuts, 0 bricked. ok`. Measured on 25 Dec 2026 from a fresh clone on a laptop (Ubuntu in WSL2, gcc 15.2): 63 seconds in total, 57 of them in `make boot-check`.

With `arm-none-eabi-gcc`, `make demo` also prints flash and RAM for the STM32F446.

The output below is copied from CI (24 Dec 2026). **The times are computed from the bit counts of the frames, in simulated bus time. They are not measured on a wire.** The software takes no time in this model, so real numbers would be worse.

```
Two bxCAN driver nodes on a fake controller. No board, no wire.
Times are simulated bus time, computed from bit counts.
The software takes no time.

1. ISO-TP transfers, node A to node B (block size 0, STmin 0)

   bit rate   bytes    latency us    payload kbit/s
       125k       7          1016             55.1
       125k      62          9464             52.4
       125k     500         68088             58.7
       125k    4095        546792             59.9
       500k       7           254            220.4
       500k      62          2366            209.6
       500k     500         17022            234.9
       500k    4095        136698            239.6
      1000k       7           127            440.9
      1000k      62          1183            419.2
      1000k     500          8511            469.9
      1000k    4095         68349            479.3

2. Bus-off in the middle of a 500 byte message, 500k

       4668 us  every frame of node A now fails
      12924 us  node A is bus-off (TEC above 255)
      12946 us  node A, the send: CL_ERR_BUS_OFF
      15850 us  node A is back, 2926 us after bus-off
     105038 us  node B, the half message: CL_ERR_TIMEOUT
     122060 us  sent again: 500 bytes arrived in 17022 us, CL_OK

3. Bus load: one 62 byte message every 100 ms, for 1 s

   bit rate   bus load
       125k       9.3 %
       500k       2.3 %
      1000k       1.1 %

4. Flash and RAM, STM32F446 build (nothing runs on a chip)

arm-none-eabi-gcc (15:13.2.rel1-2) 13.2.1 20231009
   text    data     bss     dec     hex filename
   3972       0       4    3976     f88 parts/bxcan.o
   1040       0       0    1040     410 parts/bxcan_isotp.o
   1872       0       0    1872     750 parts/isotp.o
  10868       0    9656   20524    502c tester.elf
```

In part 2, a failed frame costs its own length and 17 bits of error frame. That is a simple model. Node B reports a timeout about 100 ms later, because that is its ISO-TP time limit.

## The longer version

A small C library for CAN, CAN-FD style frames, ISO-TP, I2C and SPI, written the way firmware is written, with simulated buses to test it on.

**Everything here is simulated. Nothing was run on a microcontroller, a real CAN transceiver, a bus analyser or any real I2C or SPI part. The firmware in [firmware/](firmware/README.md) runs on an emulated Cortex-M3 in QEMU, and the STM32F4 part on an emulated Cortex-M4 in Renode.** The one place it touches real software is Linux: the demo runs the ISO-TP code against the Linux kernel's own ISO-TP implementation over a virtual CAN interface (`vcan0`). A virtual interface carries whole frames, not bits and volts. See [docs/LIMITS.md](docs/LIMITS.md) for the full list of what is and is not modelled.

## Two parts

- **Bus libraries** (this folder): CAN, ISO-TP, I2C and SPI in C, with CAN worst-case timing analysis.
- **[tracelite](tracelite/)** (C++20): finds timing and protocol faults in CAN and I2C logs, and decodes signals from DBC files.

Both run on simulated buses and logs, not on hardware.

## What is in it

| Part | What it does | Where |
|---|---|---|
| CAN frames | Classic and FD-style frames, DLC table, CRC-15/17/21, bit stuffing, a bit-level encoder and a strict decoder | `src/can.c` |
| CAN bus simulator | Several nodes on one wire: wired-AND arbitration, ACK, error counters (TEC/REC), error-passive, bus-off and recovery on a live bus, bit-flip fault injection | `src/can_bus.c` |
| ISO-TP-lite | ISO 15765-2 style transport: single, first, consecutive and flow-control frames, block size, STmin, timeouts, classic 8-byte and FD frame sizes | `src/isotp.c` |
| I2C bus model | Open-drain SDA and SCL with a clock, master and slave state machines, ACK/NACK, repeated START, clock stretching, two-master arbitration, a protocol monitor | `src/i2c.c` |
| SPI bus model | All four modes, chip select per slave, full duplex, edge-accurate sampling | `src/spi.c` |
| Temperature sensor | An I2C sensor model (TMP102 registers, checked against the TI datasheet) and a firmware-style driver | `models/temp_model.c`, `drivers/temp_sensor.c` |
| CAN response times | Python: the longest time each CAN message can take (Davis et al. 2007), checked against the simulated bus | `tools/can_rta.py`, `tools/can_rta_check.py` |
| FreeRTOS firmware (QEMU) | Tasks, a queue, a UART interrupt and console, own startup code and linker script, the CAN and I2C code on an emulated Cortex-M3, gdb walkthrough, tests in QEMU | `firmware/`, `tools/qemu_test.py` |
| Firmware update | Bootloader for an emulated Cortex-M3, with CAN frames over a UART: two image slots, trial and rollback, and an update protocol over ISO-TP. Tested by cutting the power at every flash step | `boot/`, `firmware/boot/`, `models/nor_model.c`, `tools/boot_check.py` |
| STM32F4 CAN driver | Register-level bxCAN driver: bit timing, filters, mailbox priorities, interrupt to ring buffer, bus-off recovery, ISO-TP on top. Tested against a fake controller and with two boards in the Renode emulator, never on a board. [docs/BXCAN.md](docs/BXCAN.md) | `drivers/bxcan.c`, `firmware/stm32f4/` |
| SPI flash | A NOR flash model (Winbond W25Q JV family commands, checked against a datasheet; program only clears bits, erase, busy bit) and a firmware-style driver | `models/flash_model.c`, `drivers/spi_flash.c` |

Firmware rules the code follows: no `malloc` anywhere in the library (checked by `make nomalloc`), fixed buffers owned by the caller, explicit state machines (one enum value per thing a machine can wait for), a status code from every function that can fail, bounded retries and waits, and a small HAL (`include/canlite/hal.h`) between the drivers and the bus.

## More commands

Run these from the folder cloned above. You need `make`, `gcc` and Linux. `make rta` also needs `python3`. `make lint` needs `cppcheck`, `clang-tidy` and `clang-format`. `make fuzz` needs `clang`. The QEMU tests need the packages in [firmware/README.md](firmware/README.md). The vcan step needs a kernel with the `vcan` module and skips itself otherwise. Some runs are long: `bxcan-mutants` and `mutation` take a few minutes each (about 7 and 3 on the laptop).

```sh
make test             # unit tests, built with AddressSanitizer + UBSan
make examples && build/can_bus_demo      # a CAN bus story as a candump-style log
build/sensor_demo && build/waveforms i2c # I2C temperature sensor firmware loop + timing picture
tools/vcan_demo.sh    # ISO-TP against the Linux kernel's ISO-TP on vcan0 (no root needed)
```

More: `make rta` (CAN response time bounds against the bus), `make busoff-check` (bus-off recovery times against a second model), `make boot-check` (power cuts during a firmware update), `make lint` (cppcheck, clang-tidy, clang-format), `make fuzz-replay`, `make fuzz` (libFuzzer, needs clang), `make coverage`, `make nomalloc`, `make mutation`.

## What you will see

### A CAN bus story (`build/can_bus_demo`)

A node sends frame `0x100` every 10 ms. A tester sends a 20-byte ISO-TP request to an ECU, which answers with 40 bytes. Then bit errors are injected until a node goes bus-off, and it recovers. Excerpt (the full log is in [docs/samples/can-bus-demo.log](docs/samples/can-bus-demo.log)):

```
(0.030524) can0 7E0#1014222324252627      first frame: 0x10 0x14 = 20 bytes in total
(0.030760) can0 7E8#300301CCCCCCCCCC      flow control: go, 3 frames per block, 1 ms apart
(0.030990) can0 7E0#2128292A2B2C2D2E      consecutive frame 1
(0.032320) can0 7E0#222F303132333435      consecutive frame 2
(0.090328) can0 20000088#0000000000000000 error frame (a flipped bit was caught)
(0.133454) can0 20000088#0000000000000000
# (0.133454) can0 node 0 is now error-passive
(0.137390) can0 20000040#0000000000000000 bus-off
# (0.137390) can0 node 0 is now bus-off
# (0.152906) can0 node 0 is now error-active
```

The log format is `candump -L`. Error frames use the same ids as Linux SocketCAN (`2000xxxx`). See [docs/TRACE-FORMAT.md](docs/TRACE-FORMAT.md).

### One CAN frame cut into fields (`build/waveforms can`)

Generated by the encoder, not drawn by hand. Stuff bits are in brackets: after five equal bits the sender inserts the opposite bit.

```
CAN 2.0A frame, id 0x123, data 11 22, ACKed by a receiver (62 bits on the wire):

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

### I2C timing (`build/waveforms i2c`)

One character is one simulated tick, four ticks per bit. The labels sit under the rising edge of SCL, which is where the receiver reads the bit. The slave pulls SDA low in the ninth bit (`A`) to say ACK.

```
I2C write of 0x5A to address 0x48 (one character = one tick, 4 ticks per bit):
  SCL --__--__--__--__--__--__--__--__--__--__--__--__--__--__--__--__--__--__--__--
  SDA -__----________----________________________----____--------____----__________-
  bit     6   5   4   3   2   1   0   W   A   7   6   5   4   3   2   1   0   A
```

START is SDA falling while SCL is high (left edge). STOP is SDA rising while SCL is high (right edge).

### SPI timing (`build/waveforms spi`)

The master sends `0xA5` while the slave answers `0x3C`. Modes 0 and 1 (modes 2 and 3 are the same with SCK inverted):

```
SPI mode 0 (CPOL=0 CPHA=0): master sent 0xA5, slave answered 0x3C, master read 0x3C
  CS   --__________________________________--
  SCK  ____--__--__--__--__--__--__--__--____
  MOSI ------____----________----____--------
  MISO --________----------------________----

SPI mode 1 (CPOL=0 CPHA=1): master sent 0xA5, slave answered 0x3C, master read 0x3C
  CS   --__________________________________--
  SCK  ____--__--__--__--__--__--__--__--____
  MOSI --------____----________----____------
  MISO ----________----------------________--
```

In mode 0 the data is already on MOSI before the first clock edge. In mode 1 it changes on the first edge. A master and slave that disagree on the mode read garbage; a test checks all 12 mismatched pairs.

### The sensor driver (`build/sensor_demo`)

```
reading 1: 21.500 C  (world was 21.500 C)
reading 2: 22.750 C  (world was 22.750 C)
reading 3: 19.312 C  (world was 19.312 C)
```

and, saved to a file (`build/sensor_demo trace.txt`), what a logic analyser's I2C decoder would show. This is the driver's first transaction, where it reads the config register to see if the sensor answers ([docs/samples/i2c-sensor.trace](docs/samples/i2c-sensor.trace)):

```
0.000005 i2c0 START
0.000092 i2c0 ADDR 48 W ACK
0.000182 i2c0 DATA 01 ACK          pointer register = config
0.000195 i2c0 RSTART
0.000282 i2c0 ADDR 48 R ACK
0.000372 i2c0 DATA 60 ACK          config high byte
0.000462 i2c0 DATA A0 NACK         config low byte, master NACKs the last byte
0.000475 i2c0 STOP
```

## How late can a CAN message be?

`tools/can_rta.py` computes a bound on the response time of every message in a set: from the event that asks for the message to the end of its frame. It is the analysis of Davis, Burns, Bril and Lukkien (2007), which corrected an older one. `tools/can_rta_check.py` then plays random message sets on this repo's CAN bus and looks for a response above the bound.

![Timeline of a three-message example, and how close the simulation gets to the bound](docs/can-rta.svg)

```sh
make rta-test    # 18 tests, a few seconds
make rta         # 2,000 random sets (Python 3, no packages)
make rta RTA_SETS=5000 RTA_OUT=docs/can-rta.json && make rta-figure    # the numbers and the figure here
```

| Measured with the last command (seed 1) | Result |
|---|---|
| Size of the run | 5,000 message sets, 30% to 98% bus load, 42,213 messages, 3,268,983 frames |
| Responses above the bound | 0 |
| Longest response seen, as a share of the bound, worst-case release | median 93.9%, highest 99.7% |
| The same, random start times | median 50.6%, highest 95.5% |
| Worst-case release, with the real frame lengths put in the bound | 42,065 of 42,213 messages within one bit time of the bound |

The last row says that the schedule part of the bound is close to exact. The gap in the row above it comes from the frame length: the formula assumes more stuff bits than the frames had. With an 11-bit id and one data byte, the longest of all 524,288 frames is 62 bits and the formula says 65.

**The older analysis is too low, and the bus shows it.** The published example has three messages A, B and C. The older analysis looks only at the first C and says 3.000 ms. On the simulated bus the second C takes 3.416 ms. The corrected bound is 3.584 ms. The periods are scaled by 122/125, because the longest 7-byte frames found that three ids can all reach are 122 bits, not the 125 of the formula.

**Bugs planted in the analysis.** Number of sets, out of 5,000, where the simulation showed a response above the wrong bound:

| Planted bug | Worst-case release | Same, real frame lengths | Random start times |
|---|---|---|---|
| No blocking by a lower priority frame | 5,000 | 5,000 | 4,801 |
| No stuff bits | 5,000 | 0 | 1,724 |
| First instance only (the older analysis) | 5 | 22 | 0 |
| Jitter of the other messages ignored | 1,097 | 1,695 | 0 |
| No one-bit margin at the start of a frame | 2,387 | 2,456 | 2,187 |

Read the zeros. Random start times never found the first-instance bug: random testing alone would have passed the older analysis. The middle column cannot see missing stuff bits, because there the frame lengths are measured and the formula is not used.

**The bound needs priority queues.** It assumes that every node offers its most urgent frame first. With plain first in, first out queues in the nodes, 4,345 of the 5,000 sets had a response above the bound.

**With bus errors.** A damaged frame costs an error frame and then the frame again. `response_bound(..., errors=k)` adds k times (31 bit times plus the longest frame of equal or higher priority), and `errors_tolerated(...)` says how many errors a message can take before it misses its deadline, up to 15. It stops there because the errors may all hit one sender: the 16th makes it error-passive, which adds a wait the bound does not have, and the 32nd takes it to bus-off. `response_bound` with more than 15 errors on one sender is not covered either. `RTA_ERROR_SETS=2000 make rta-test` damages 1 to 4 frames in the worst-case releases on the simulated bus:

| Measured, 23 Dec 2026 | Result |
|---|---|
| Size of the run | 2,000 message sets, 16,885 messages, 60,736 runs |
| Responses above the bound with errors | 0 |
| Messages seen above the error-free bound | all 16,885 |

The simulator has no error frames, so the harness adds the 31 bit times itself.

Not covered: error rates, CAN-FD, remote frames, real controllers. See [docs/LIMITS.md](docs/LIMITS.md).

## Firmware update that survives power loss

A bootloader for an emulated Cortex-M3 receives a new image of the FreeRTOS firmware over ISO-TP. The CAN frames travel as text over a UART, because this machine has no CAN controller. It writes the image to the slot that is not in use, reads it back, checks header, size, version and CRC-32, and only then switches. The new firmware must confirm that it works (a temperature has travelled from the sensor over I2C and CAN). If it does not confirm in three starts, the bootloader goes back to the old one.

**This is an emulator and a flash model, not a chip. The CRC finds damage; it is not a signature, so nothing here stops someone from installing their own firmware.** It is not a bootloader for the STM32F4 and does not use the STM32F4 driver.

![Which firmware runs after a power cut in each flash step, and what the planted bugs do](docs/boot-check.svg)

```sh
make boot-check    # the flash model on this computer: every step, every byte, planted bugs
make boot-test     # the real bootloader and firmware in QEMU, killed in every flash step
make boot-check BOOT_OUT=docs/boot-check.json && make boot-figure    # the numbers and the figure here
```

| Measured | Command | Cases | Bricked |
|---|---|---|---|
| One power cut: after every byte of every write, 17 places in every erase, and 8 random bit patterns per step | `make boot-check` | 21,700 | 0 |
| Two cuts: 3 places in every step, then 3 places in every step of the recovery | `make boot-check` | 28,152 | 0 |
| QEMU killed 7 bytes into every flash step of an update with the real firmware (22,712 bytes, gcc 13.2 on Ubuntu 24.04; CI runs every 8th step) | `make boot-test` | 206 | 0 |
| QEMU killed at random moments | `make boot-test BOOT_TEST_ARGS="--random-kills 200"` | 200 | 0 |
| Damaged transfers: frames lost, doubled, swapped, bits flipped, tester gone; blocks skipped, doubled, swapped, cut short | `make boot-check` | 3,734 | 0, and 0 wrong images accepted |

The sweeps on the computer use a 5,000-byte image and four stories: a good update into slot 1, a good one into slot 0, one that hangs, and the first image on a blank device. "Bricked" means that no complete, working image runs after the power comes back. A blank device that still waits for its first image is not counted as bricked. After every case the next update must also work, and it did. The sweeps stop at two cuts: three cuts during a trial can leave a good first image that does not start until it is sent again ([limits](docs/LIMITS.md#firmware-update)). A recording of an earlier update, played back frame by frame (731 frames), caused no flash step at all, and older versions were refused.

**Bugs planted in the bootloader.** `make boot-check` puts eight bugs into copies of the code and runs the sweep again, with a 1,000-byte image: 4,524 to 5,324 cuts and 780 damaged transfers for each. All eight are found. The counts are in the figure. Three things to read from it:

- Switching before the image is written bricks nothing by itself. The bootloader checks the image again at the start and goes back. The sweep sees the bug because it also looks at the record. Take away the second check and the rollback too, and 4,823 of 5,324 cuts brick the device.
- A record that is erased and rewritten in place bricks 528 of 5,024. That is why there are two record sectors.
- No power cut finds a missing check of the finished image. Only the damaged transfers do. Both sweeps are needed.

How it works, step by step: [EXPLAIN.md](EXPLAIN.md#a-firmware-update-that-survives-power-loss). What is not covered: [docs/LIMITS.md](docs/LIMITS.md#firmware-update).

## How it is checked

The unit test counts are from 25 Dec 2026. The mutation check ran on 23 Dec on a laptop (Ubuntu in WSL2). The line coverage was measured there on 24 Dec with gcc 15.2. The other rows ran there on 21 Dec with gcc 15.2, clang 21.1 and cppcheck 2.19. Details and exact numbers in [docs/QA.md](docs/QA.md).

| Check | Command | Result |
|---|---|---|
| Unit tests with ASan and UBSan | `make test` | 189 tests, 625,746 checks, 0 failures |
| Warnings | built with `-Wall -Wextra -Werror -Wpedantic -Wshadow -Wconversion -Wsign-conversion` and more | clean |
| Static analysis | `make lint` | cppcheck, clang-tidy (bugprone, cert, clang-analyzer, ...) and clang-format all clean |
| No heap | `make nomalloc` | no `malloc`, `calloc`, `realloc` or `free` symbols in the library objects |
| Line coverage | `make coverage` | 96.0% of 3,461 library lines |
| Fuzzing the CAN decoder | `make fuzz-replay`, `make fuzz` | 122 recorded corpus files and 200,000 seeded inputs replayed; libFuzzer ran 1.6 million inputs in 46 seconds; no finding |
| Mutation check | `make mutation` | 38 hand-made bugs, all caught by the unit tests |
| Real-kernel interop | `tools/vcan_demo.sh` | 22 ISO-TP runs against the Linux kernel's ISO-TP, both directions, classic and 64-byte frames: all pass |

Two honest notes on those numbers. The mutation check uses bugs I chose, so it shows the tests notice these mistakes, nothing more. And one real bug was found along the way: AddressSanitizer caught a buffer overflow in the flash driver (a 260-byte page program was reading its answer into a 68-byte buffer) while the driver tests were being written. It is fixed, and the test stays.

The firmware adds 13 tests in QEMU (`make rtos-test`), run on 22 Dec 2026 with gcc 14.2 and QEMU 10.2.1: all pass.

## Layout

```
include/canlite/   public headers (can, can_bus, isotp, i2c, spi, hal, status)
src/               the library
drivers/           firmware-style drivers (temperature sensor, SPI flash)
models/            simulated chips the drivers talk to
tests/             unit tests and a tiny test harness (minitest.h)
fuzz/              fuzz target, replay tool, recorded corpus
examples/          demos and the diagram printer
boot/              bootloader core: slots, record, update protocol
firmware/          FreeRTOS firmware for QEMU (Cortex-M3); boot/ has the bootloader (CAN frames over a UART)
tools/             CAN response time analysis, vcan demo, mutation check, coverage summary, QEMU tests
docs/              DESIGN, LIMITS, TRACE-FORMAT, QA, sample logs
```

## License

MIT. See [LICENSE](LICENSE).

