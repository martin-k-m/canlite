# The bxCAN driver for STM32F4

A driver that talks to the registers of a real CAN controller: ST's bxCAN, as in the STM32F405, F407 and F446.

**Built with Claude Code (an AI coding assistant) under Martin Muskov's direction. It has never run on a board or on a real CAN bus.** It ran in two places: on a computer against a fake controller written for these tests, and in the Renode emulator, whose STM32 CAN model someone else wrote.

## What it does

| Part | What it does |
|---|---|
| Start | Asks for init mode, waits for the answer, sets bit timing and filters, joins the bus. Every wait has a time limit and a count limit |
| Bit timing | Works out prescaler, TS1, TS2 and SJW from the clock and the bit rate. Refuses a rate it cannot hit within the tolerance you give |
| Filters | Up to 14 filters: accept all, id with mask, or a pair of exact ids. 11-bit and 29-bit |
| Send | A sorted queue in front of the three hardware mailboxes. An urgent frame pushes out a less urgent one |
| Receive | Interrupt, then a ring buffer, then the main loop. FIFO overruns and a full ring are counted separately |
| Errors | Error counters, warning, passive and bus-off. Recovery from bus-off without blocking |
| ISO-TP | `drivers/bxcan_isotp.c` connects the driver to `src/isotp.c` |

Files, in reading order: `drivers/bxcan_regs.h`, `bxcan.h`, `bxcan.c`, `bxcan_ring.h`, `bxcan_port.h`, `bxcan_isotp.c`. The fake controller is `models/bxcan_model.c`. The firmware is `firmware/stm32f4/`.

There is no malloc. The queues are arrays that the caller passes in.

The bootloader in this repository does not use this driver. It is for an emulated Cortex-M3 and gets its CAN frames as text over a UART.

## How long may the main loop stay away?

The interrupt copies each frame into the ring. The main loop empties the ring. If it is away too long, frames are dropped and counted in `rx_ring_full`.

The worst case is a bus that is always busy with the shortest frames. The shortest classic frame is 44 bits: a remote frame with an 11-bit id that needs no stuff bit. (The shortest data frame is 45 bits, because a frame without data has seven zeros in a row.) 3 bits of intermission follow. So one frame can arrive every **47 bit times**. If your bus has no remote frames, this is 1 bit in 48 on the safe side.

A ring of N frames, empty when the main loop leaves, loses nothing if the loop is back within N x 47 bit times. The hardware FIFO adds nothing to this, because the interrupt keeps emptying it, also into a full ring.

The interrupt has its own limit. The FIFO holds 3 frames, and the 4th overwrites one. So the handler must take the first frame within 3 x 47 bit times of the moment it arrived.

| Bit rate | Main loop, ring of 32 (the firmware) | Interrupt latency, FIFO of 3 |
|---|---|---|
| 125 kbit/s | 12,032 us | 1,128 us |
| 250 kbit/s | 6,016 us | 564 us |
| 500 kbit/s | 3,008 us | 282 us |
| 1 Mbit/s | 1,504 us | 141 us |

**These times are arithmetic (frames x 47 bits / bit rate). They were not measured or simulated.**

Other ring sizes scale with N for the driver's ring, read with `bxcan_recv` until it is empty. Through ISO-TP it is different: one `bxcan_isotp_poll` call takes at most 32 frames (`MAX_RX_PER_POLL`), so a ring above 32 is not emptied in one poll.

Assumed: every frame passes the filters, the full 3-bit intermission is kept, emptying the ring takes no time, and in the first row the interrupt is served at once. **Interrupt latency, the time the handler takes and the time the main loop takes were not measured.** Nothing was run on a chip.

What the tests in `tests/test_bxcan.c` show is less than the table. `test_shortest_frame_is_44_bits` checks the frame length with the frame encoder. The fake controller has no time, so `test_rx_budget_of_the_main_loop` only shows that a ring of N slots holds N frames and drops the next one. Its check of the table is the same formula on copied constants. `test_rx_budget_of_the_interrupt` shows that the FIFO takes 3 frames and overruns on the 4th.

## When is an ISO-TP send done?

`isotp_send` returning `CL_OK` means "started". While the send runs, `isotp_tx_result` says `CL_AGAIN`. When `isotp_tx_state` is `IDLE`, the result is final:

| Result | Meaning |
|---|---|
| `CL_OK` | Every frame was acknowledged by at least one other node |
| `CL_ERR_BUS_OFF` | Bus-off threw queued frames away, or the node was off the bus |
| `CL_ERR_NO_ACK` | `bxcan_tx_flush` threw at least one frame away (of any id), or `bxcan_init` was called |
| `CL_ERR_TIMEOUT` | No flow control came, or our frame waited and this node sent nothing for `timeout_ms`. Call `bxcan_tx_flush` before you go on |

A send can end with other errors too, for example when the receiver has no room: see `include/canlite/isotp.h`.

**How it works.** `tx_drops` gets a new number at each bus-off, at each `bxcan_init`, and when `bxcan_tx_flush` throws at least one frame away. The ISO-TP layer notes the number when a send starts. If the number changes, the send ends with an error. If the number is the same and no frame with our id is left in the driver, all frames were acknowledged.

**Interrupt against main loop.**

- The transmit interrupt can take a frame out at any moment. It either saw TXOK, or puts the frame back in the queue, or drops a frame that a flush had marked. "Is a frame of mine left?" is asked with interrupts off, so it never sees a frame half moved.
- `tx_drops` is written and read by the main loop only, and it changes before a dropped frame is reported gone.
- A short bus-off cannot be missed. ABOM is 0, so the controller stays bus-off until `bxcan_poll` (or `bxcan_init`) starts the recovery, and both count first. The error interrupt is not needed for this.

**Assumed:** `bxcan_poll`, `bxcan_isotp_poll`, `bxcan_send`, `bxcan_tx_flush` and `bxcan_init` are all called from the main loop. Nothing else sends with the endpoint's id. The controller reports TXOK only for an acknowledged frame, and keeps bus-off while ABOM is 0, as the manual says. This was not seen on a chip.

**An error can be too careful.** If all frames got through and bus-off comes before the next `bxcan_isotp_poll`, the result can be an error. A flush that throws away only other frames of this node also ends the send. So an error means "not known to have arrived". If you send again, the receiver may get the message twice.

One test, `test_isotp_ok_only_if_all_frames_got_through`, puts failed frames, bus-off, recovery and flushes at random register accesses and counts the acknowledged frames by itself. In CI: 4,304 sends ended with `CL_OK`, all of them complete, and 1,165 ended with an error. 38 bus-offs came and went without the ISO-TP layer seeing them.

## What the receiver promises

A message handed out by `isotp_rx_take` is whole and is one that was sent, as far as the driver can know. ISO-TP alone does not give that. It has no checksum and no message number, only a 4-bit sequence number. If the end of one message and the start of the next get lost, the frame that comes then can have the right number, and the receiver builds one message out of two. `test_limit_of_the_sequence_number` shows it with three lost frames.

So the driver marks the frame behind a gap: after a full FIFO, a full ring, a bus-off or `bxcan_init`. A marked frame ends the message being received with `CL_ERR_SEQ`. This is careful: it also ends the message if the lost frame belonged to something else, and a full FIFO can mark one or two frames too early.

**What is still open.** A frame that this node never saw and another node acknowledged leaves no mark, for example with a loose wire on this node only. Data that must be right needs a checksum of its own, as the firmware update in this repository has.

**Why `CL_OK` cannot mean "the other program has it".** The acknowledge comes from a CAN controller, not from a program, and ISO-TP sends nothing back after the last frame. The strongest true statement is: every frame was acknowledged once and in order, and the other program gets the message unless one of these happens: it is too long for the buffer, a frame is lost in a full FIFO or ring, the receiver restarts, it is off the bus while a third node acknowledges, a CAN frame is repeated on the wire, the last message was not taken yet, or the receiver times out first. `make isotp-adversary` checks this statement and counts each reason.

## What it costs on the STM32F446

From `make bxcan-size` in CI: arm-none-eabi-gcc 13.2.1, `-O2`, Cortex-M4 without FPU. The compiler and linker say this. Nothing was run on a chip.

| Part | Flash (bytes) | Its struct in RAM (bytes) |
|---|---|---|
| Driver, `bxcan.o` | 3,972 | 248 |
| ISO-TP on the driver, `bxcan_isotp.o` | 1,040 | 112 |
| ISO-TP, `isotp.o` | 1,856 | 96 |
| Sum | 6,868 | 456 |

The driver also has 4 bytes of static RAM, a counter. The other two objects have none. You pass in the buffers. The test firmware uses 512 bytes for 32 received frames, 384 for 16 frames to send and 4,095 for one ISO-TP message. The whole tester program is 10,852 bytes of flash and 9,656 bytes of static RAM.

Stack frames of single functions (`-fstack-usage`), in bytes: `bxcan_init` 168, `bxcan_isotp_poll` 160, `tx_pump` 96, `bxcan_irq_rx0` 64, `bxcan_irq_tx` 40, `isotp_poll` 32, `bxcan_send` 32, `bxcan_poll` 24, `bxcan_irq_sce` 12. A frame does not include the functions it calls. The deepest call chain was not worked out, and the most stack used at run time was not measured.

## Where the register facts come from

- **Offsets and bit positions:** ST's CMSIS header `stm32f407xx.h`, release v2.6.12. `make bxcan-regs-check` fetches it by checksum and compares 186 values with ours. All match.
- **Behaviour:** first written from RM0351 Rev 3, the manual of the STM32L4x6, partly from summaries. On 23 December 2026 it was checked against ST's documents for the STM32F446. The next section has the result.

## Check against the STM32F446 documents

**This is a reading of documents. Nothing ran on a board.** Claude Code did the check. It compared the driver and the board code with the text and the figures of the PDFs from st.com:

| Document | Revision | What was read |
|---|---|---|
| RM0390, reference manual STM32F446xx | Rev 9, February 2026 | All of chapter 30 (bxCAN, pages 1018 to 1061), and the parts on clocks, GPIO, interrupts, flash and USART that the board code uses |
| ES0298, errata sheet STM32F446xC/xE | Rev 8, February 2025 | The full list of errata. The full text only of the ones named below |
| DS10693, datasheet STM32F446xC/E | Rev 11, May 2026 | Pin functions (table 11) and the internal oscillator (table 41) |
| PM0214, Cortex-M4 programming manual | Rev 10, March 2020 | SysTick, NVIC registers, order of interrupts |

### Wrong, now corrected

| What | What the document says | Change |
|---|---|---|
| `bxcan_init` called during bus-off reported "running" at once. The next `bxcan_poll` saw a new bus-off. With `auto_recover` off, the driver then waited for `bxcan_recover`, although the hardware was already recovering | Leaving init mode starts the recovery. Bus-off ends after 128 x 11 recessive bits. RM0390 30.7.6, and ABOM in 30.9.2 (p. 1033, 1039) | Driver fixed, test first. `bxcan_poll` now says `CL_AGAIN` until the recovery is done |
| This page said that the internal oscillator is good to about 1% | 1% is for 25 °C only. From -40 to 105 °C it is -8% to +4.5%. DS10693 table 41 (p. 106) | Text corrected. The firmware already refused to start CAN on this oscillator |

### Registers and sequences

Sections and pages are from RM0390 Rev 9 unless another document is named.

| What the driver depends on | Result | Where |
|---|---|---|
| Offsets of all CAN registers, mailboxes and the 28 filter banks. Filter registers exist only in CAN1 | Confirmed | 30.9.5, table 218, p. 1058 to 1061 |
| Bits cleared by writing 1 ignore a 0. Bits that software sets (ABRQ, RFOM) ignore a 0 too. So one-bit writes to TSR, RF0R and MSR are safe | Confirmed | 1.2, p. 51 |
| **MCR:** INRQ, SLEEP, TXFP, RFLM, NART, ABOM, DBF. After reset DBF and SLEEP are set | Confirmed | 30.9.2, p. 1038 to 1040 |
| Init mode from sleep: set INRQ and clear SLEEP, then wait for INAK | Confirmed | 30.4.1, 30.4.3, p. 1021, 1022 |
| INRQ waits until the frame on the wire has ended | Confirmed | 30.9.2, p. 1040 |
| Leaving init mode: INAK clears after 11 recessive bits in a row | Confirmed | 30.4.2, p. 1021 |
| **MSR:** INAK, SLAK read only. ERRI, WKUI, SLAKI cleared by writing 1 | Confirmed | 30.9.2, p. 1040, 1041 |
| **BTR:** writable in init mode only. All fields hold the value minus one. Limits 1024, 16, 8 and 4. LBKM, SILM | Confirmed | 30.7.7, 30.9.2, p. 1034, 1035, 1048 |
| **TSR:** RQCP is set after a send and after an abort. Clearing it clears TXOK, ALST and TERR | Confirmed | 30.9.2, p. 1042, 1043 |
| Abort: a waiting mailbox empties at once. One on the wire ends with TXOK set or clear. ABRQ on an empty mailbox does nothing | Confirmed | 30.7.1, 30.9.2, p. 1025, 1042 |
| TXFP = 0: lowest identifier first. With equal identifiers, the lower mailbox number first | Confirmed | 30.7.1, p. 1025 |
| **TIR, TDTR, TDLR, TDHR:** written only while the mailbox is empty, TXRQ last. Data byte 0 in the low bits | Confirmed | 30.7.1, 30.9.3, p. 1024, 1049 to 1051 |
| **RF0R:** FMP, FULL, FOVR, RFOM. RFOM clears when the mailbox is released. With RFLM = 0 the newest stored frame is overwritten | Confirmed | 30.7.3, 30.9.2, p. 1027, 1028, 1044 |
| **RIR, RDTR, RDLR, RDHR:** layout | Confirmed | 30.9.3, p. 1052 to 1054 |
| Length of a received remote frame | **Not clear.** The manual says that DLC is 0. The driver passes on what the register holds. Do not rely on the length of a received remote frame | 30.9.3, p. 1053 |
| **IER:** the eight bits used, and which flag drives which interrupt line | Confirmed | 30.8, figure 397, 30.9.2, p. 1037, 1045, 1046 |
| **ESR:** warning at 96, passive above 127, bus-off above 255, the LEC codes, TEC is the low 8 of 9 bits | Confirmed | 30.9.2, p. 1047 |
| Does ERRI come back while an error flag stays on? | **Not said.** By reading the code, the handler ends in both cases, because it switches off the interrupt it has reported | 30.8, 30.9.2, p. 1037, 1041 |
| Bus-off with ABOM = 0: enter and leave init mode, then 128 x 11 recessive bits. No counting inside init mode | Confirmed | 30.7.6, p. 1033 |
| Abort of a mailbox during bus-off | **Not said.** The driver expects it to work as at other times | 30.7.1, p. 1025 |
| **FMR:** FINIT stops reception. The split after reset is bank 14 | Confirmed (reset value 0x2A1C0E01) | 30.4.1, 30.9.4, p. 1021, 1054 |
| **FM1R, FS1R, FFA1R** only with FINIT = 1. Bank registers with FINIT = 1 or the bank off | Confirmed | 30.9.4, p. 1054 to 1056 |
| Setting up CAN2's filters while CAN1 runs | **Not clear.** One place allows filter setup outside init mode. Another wants scale and mode set before normal mode | 30.4.1, 30.4.2, p. 1021 |
| Layout of a 32-bit filter, mask and list. A 1 in the mask means "must match" | Confirmed, also in the figure | figure 391, 30.9.4, p. 1029, 1057 |
| Loopback ignores a missing acknowledge and the RX pin | Confirmed | 30.5.2, p. 1024 |

### Board code

| What | Result | Where |
|---|---|---|
| CAN1 at 0x40006400 on APB1, USART2 at 0x40004400 | Confirmed | table 1, p. 59 |
| HSEBYP is written before HSEON. HSERDY, SW, SWS. No bus prescaler after reset, so APB1 runs at 8 MHz | Confirmed | 6.3.1, 6.3.3, p. 128 to 133 |
| Clock and reset bits of GPIOA, GPIOB, CAN1 and USART2 | Confirmed | 6.3.8, 6.3.10, 6.3.13, p. 138 to 147 |
| No flash wait states at 8 MHz | Confirmed | table 5, p. 66 |
| CAN1 keeps its clock while the core sleeps (`wfi`) | Confirmed (reset value of RCC_APB1LPENR) | 6.3.18, p. 153, 154 |
| PB8 is CAN1_RX and PB9 is CAN1_TX on AF9. PA2 is USART2_TX on AF7 | Confirmed | DS10693 table 11, p. 58, 59 |
| GPIO mode, pull-up and AF registers | Confirmed | 7.4, p. 185 to 189 |
| USART2: TXE, UE, TE, layout of BRR | Confirmed | 25.6, p. 814 to 819 |
| Interrupt numbers 19, 20 and 22 | Confirmed | table 38, p. 236 |
| SysTick and NVIC addresses and bits | Confirmed | PM0214 4.3 and 4.5, p. 208 to 220, 246 to 249 |
| DBF alone does not decide what a debugger halt does. DBG_CAN1_STOP counts too, and the firmware does not set it | Difference, no effect without a debugger | 30.6, p. 1024 |

### Errata (ES0298 Rev 8)

The errata sheet has one entry for bxCAN. The others here concern the core, the clocks or the debugger.

| Erratum | Is this code affected? |
|---|---|
| 2.15.1 bxCAN time-triggered mode is not supported, TTCM must stay 0 | No. TTCM is never set and time stamps are not used |
| 2.2.7 Delay after a peripheral clock is switched on | No. `board.c` reads the enable register back before the first access, which is one of ST's workarounds |
| 2.1.3 A store at the end of an interrupt handler can start the wrong handler | **Possible.** The workaround (a DSB at the end of the handler) is not there. By reading: one handler runs twice and the other runs late. Our handlers look at the flags first, so an extra run does nothing. ST says that the lost interrupt comes again, because the line stays on |
| 2.1.1 Interrupted load of the stack pointer | No, ST says compilers do not generate these instructions. The compiled code was not searched for them |
| 2.1.2 VDIV and VSQRT with very short handlers | No. The firmware does not use the FPU |
| 2.2.1 Stop mode debugging and SysTick | No. Stop mode is not used |
| 2.2.3 Debugging sleep mode with WFI | No. It needs flash wait states, and there are none at 8 MHz. Check again if the clock goes up |
| 2.13.1 to 2.13.9 USART | No, judged mostly by the titles. The firmware only sends, without flow control, break or smartcard mode |

### Still not checked

- Anything on a chip: that the hardware does what the documents say.
- The STM32F405 and F407. Their manual (RM0090) and their errata sheet were not read.
- The full text of the other errata. By their titles they are about parts that this code does not use.
- The CAN standard (ISO 11898), for example that an error-passive node does not count a missing acknowledge.
- The two clock tolerance formulas in question 2 below.

## How it is tested

| Check | Command | Result on 24 Dec 2026 |
|---|---|---|
| Host tests with ASan and UBSan | `make bxcan-test` | 63 tests, 581,892 checks, 0 failures |
| Planted bugs | `make bxcan-mutants` | 73 of 73 caught |
| Two nodes under random faults | `make isotp-adversary` | 100,000 runs, no rule broken |
| Planted bugs in that | `make isotp-adversary-mutants` | 36 of 36 caught. 3 more were not found by it, only by the host tests |
| Ring buffer with two real threads, ThreadSanitizer | `make bxcan-ring` | 300,000 messages, no race. With the ordering taken out, the race is reported |
| Registers against ST's header | `make bxcan-regs-check` | 186 compared, 0 different |
| Two boards in Renode 1.17.1 | `make bxcan-renode` (runs in CI) | 1,706 frames on the hub, every check passed |
| Planted bugs in Renode | the same command | 5 of 5 caught |

The planted bugs were chosen by hand. They show that the tests see these mistakes, not that there are no others.

One test does most of the hard work: `test_soak_interrupts_everywhere`. After every single register access of the driver, the fake hardware may finish a frame, a frame may arrive, and an interrupt may run. Then it checks that nothing was lost, sent twice or sent out of order.

**The weak point of the host tests:** the driver and the fake controller come from the same reading of the manual. If the reading is wrong, both are wrong and the tests pass. That is what Renode is for.

### What the Renode run does

A tester and an ECU, two STM32F407 boards on one CAN hub:

- ISO-TP requests of 1 to 4095 bytes, and answers of the same length.
- Ten frames that the ECU's filter must stop, half of them with 29-bit ids. The ECU counts what got through: none.
- Eight frames while the ECU keeps its interrupts off for 5 ms. The FIFO holds three, so the ECU must report an overrun.
- `tools/bxcan_renode_check.py` also reads the frames on the hub and rebuilds the messages itself. Both boards run the same code, so a mistake made the same way on both sides would cancel out. It does not cancel out there.

### What Renode's model does not do

From its source (`STMCAN.cs`, renode-infrastructure commit `137582ff`, the one in Renode 1.17.1):

- **A frame is sent at the moment of the request.** A mailbox is never busy, so there is no priority between mailboxes, no arbitration, no abort (ABRQ is ignored) and no lost arbitration. All of that is tested on the host only.
- **No error counters.** TEC and REC never move, and the warning, passive and bus-off flags are never set. Bus-off is tested on the host only.
- **Bit timing is stored and not used.** Two boards with different bit rates would still understand each other.
- INAK follows INRQ at once, and leaving init mode does not wait for 11 recessive bits. A board in init mode still receives.
- On a FIFO overrun it drops the oldest message. The manual says the newest one is overwritten. So the test checks the number of frames, not which ones.
- Filters: the second half of a 16-bit mask bank is not looked at, and the IDE and RTR bits of 16-bit filters look swapped against the manual. This driver uses 32-bit filters only. The filter match index of a received frame is always 0.
- The clock registers do not set the speed. The test tells Renode 8 MHz.

## How to flash it on a board later

Not tried yet. You need two boards with an STM32F405, F407 or F446. **F401 and F411 boards ("Black Pill") have no CAN.** You also need two 3.3 V CAN transceivers, for example SN65HVD230 modules.

1. Check that the board has an 8 MHz crystal. A Nucleo-F446RE gets 8 MHz from its debugger chip: build with `make bxcan-fw EXTRA=-DBOARD_HSE_BYPASS`, and check this in the board's manual.
2. Wire PB9 (CAN1_TX) to the transceiver's TX input and PB8 (CAN1_RX) to its RX output, plus 3.3 V and ground.
3. Connect CANH to CANH, CANL to CANL, and ground to ground. Put 120 ohms between CANH and CANL at both ends. Many modules have the resistor already.
4. `make bxcan-fw` builds `build/stm32f4/tester.bin` and `ecu.bin`.
5. `st-flash write build/stm32f4/ecu.bin 0x08000000` on one board, `tester.bin` on the other.
6. Open a serial terminal on the tester's PA2 at 115200 baud. Reset the ECU first, then the tester.
7. Good: `echo ok` nine times, and `DONE` at the end. `FAIL bxcan_init, minus 8` is a timeout: usually the transceiver or the RX wire. If nothing answers, look for a missing ground, a missing resistor or swapped CANH and CANL.

## Questions an interviewer may ask

**1. How do you get from 8 MHz to 500 kbit/s?**
8,000,000 / 500,000 = 16 clock ticks per bit. With prescaler 1 that is 16 time quanta of 125 ns. One quantum is the fixed sync segment. TS1 = 13 and TS2 = 2 fill the rest: 1 + 13 + 2 = 16. The bit is read after 14 quanta, and 14 / 16 = 87.5%. The register holds every value minus one, so BTR is `0x011C0000`. Now 300 kbit/s: 26.67 ticks per bit, which does not exist. 27 ticks (prescaler 3, 9 quanta) give 296.3 kbit/s, 1.2% off. But to sample near 87.5% with 9 quanta, TS2 must be 1, and the calculator uses 2 or more, so that there is room to correct a late edge. With TS2 = 2 the sample point is 77.8%, outside the 5 points it allows. The best setting left is 26 ticks (2 x 13), 307.7 kbit/s, 2.6% off. The calculator returns that only if you accept such an error. The firmware asks for 0 error, so it would refuse.

**2. What is SJW for, and why a crystal?**
Two nodes never have exactly the same clock. At each edge the receiver may move its sample point by up to SJW quanta. There are two limits, and the smaller one counts. Here a bit has 16 quanta, SJW is 2 and TS2 is 2:
   - Keep up between edges: SJW / (20 x 16) = 2 / 320 = 0.63% per node.
   - Survive an error frame: the shorter phase segment / (2 x (13 x 16 - TS2)) = 2 / 412 = 0.49% per node.

So each clock may be off by 0.49%. The chip's internal oscillator is good to 1% at 25 °C and to between -8% and +4.5% from -40 to 105 °C (DS10693 Rev 11, table 41). So the firmware refuses to start CAN without the crystal. (Both formulas are from memory, not looked up.)

**3. How do the filters work?**
A filter bank holds two 32-bit numbers. In mask mode the second says which bits must match the first. In list mode they are two exact ids. A frame that matches no bank is still acknowledged on the bus, but the CPU never sees it. The driver always compares the IDE bit too. Without it, a filter for id 0x120 also accepts 29-bit frames that start with the same bits. With no active filter nothing is received, so the driver refuses an empty list.

**4. What is mailbox priority inversion?**
Three slow, unimportant frames sit in the three mailboxes. Now an urgent frame comes. It has no mailbox, so it waits until one of the three wins the bus, and other nodes' traffic can hold them back for long. The driver aborts the least urgent mailbox, sends the urgent frame, and puts the aborted one back in its old place in the queue. If the aborted mailbox was only waiting, the urgent frame goes next in this node. If it was the one on the wire, the interrupt has only 3 bit times (6 microseconds) to load the urgent frame, so one more less urgent frame may slip in first. More urgent frames of other nodes still go before it.

**5. What can go wrong with the abort?**
The frame may be on the wire when you ask. Then it either finishes or fails, and only the TXOK bit tells which. If you put it back without looking at TXOK, it is sent twice.

**6. Why never two frames with the same id in the mailboxes?**
With equal ids the hardware sends the lower mailbox number first, not the older frame. ISO-TP sends a whole message with one id. A new part in mailbox 0 would overtake an older part in mailbox 1, and the receiver would report a wrong sequence number.

**7. What happens in the interrupt and what in the main loop?**
The hardware FIFO holds three frames. At 500 kbit/s, short frames can fill it in about 0.3 ms. So the interrupt only copies frames to the ring and releases the FIFO. ISO-TP and everything else run in the main loop. All three interrupts have the same priority, so they cannot interrupt each other. `bxcan_send` shares the queue with the transmit interrupt, so it switches interrupts off for a moment.

**8. Where is volatile right, and where is it not enough?**
Registers are volatile: each access must really happen, in that order. The ring buffer is different. volatile does not stop the compiler from moving the copy of the message behind the update of the index. The indexes use C11 atomics with release and acquire, which forbid that. No lock is needed, because each index has only one writer.

**9. Why write `RF0R = RFOM` and not `RF0R |= RFOM`?**
Some bits in this register are cleared by writing 1. `|=` reads an overrun flag as 1 and writes the 1 back. That clears an overrun nobody has counted. The transmit status register has the same trap. Both mistakes are in the planted bugs.

**10. What are the error states?**
Each node counts transmit and receive errors. At 96 there is a warning. Above 127 it is error-passive: it still talks, but it may no longer destroy other nodes' frames. When the transmit counter goes above 255 it is bus-off and silent. To come back, the driver enters and leaves init mode, and the hardware then waits for 128 times 11 recessive bits, at least 2.8 ms at 500 kbit/s. The driver first throws away old frames, so they do not go out late. It can also pause first, so that a broken node does not disturb the bus all the time.

**11. A single node with no partner: does it go bus-off?**
No. Nobody acknowledges, so its counter climbs by 8 per try. But an error-passive node does not count a missing acknowledge, so it stops at 128 and repeats the frame for ever. ISO-TP reports a timeout, and the application must call `bxcan_tx_flush`, or the old frame goes out when the cable is plugged in.

## Limits

- No CAN-FD (bxCAN cannot do it). No sleep mode, no time stamps, no receive FIFO 1.
- `bxcan_send` returning OK means "queued". Use `bxcan_tx_idle` to know that all frames were acknowledged.
- The host tests reload a mailbox instantly. On a chip the interrupt needs time, and other frames can start meanwhile (question 4).
- ISO-TP pauses (STmin) are kept from the end of one frame to the start of the next, and come out about one to two ticks too long. `make isotp-adversary` measures them on the simulated wire. The wait for a flow control still starts when the frame before it is queued, not when it is sent.
- If nobody acknowledges, an ISO-TP send ends with `CL_ERR_TIMEOUT`, but its frames stay in the driver. The application must call `bxcan_tx_flush`, or they go out later. The flush also throws away a flow control for the other node, so the other node's send can time out too. The limit starts again whenever this node sends any frame, so a node that is busy with more urgent frames of its own can hold an ISO-TP send back without a limit.
- An overrun is counted once per event. Each event is at least one lost frame.
- `CL_OK` from ISO-TP means acknowledged on the bus. Any node can give that acknowledge, also one that the message is not for. In loopback mode the controller does not wait for an acknowledge at all, so there `CL_OK` only means sent.
- One message at a time: the next `isotp_send` is refused with `CL_ERR_BUSY` until the last frame was acknowledged.
- The queue is searched with interrupts off. It holds 32 frames at most. How long that takes on a chip was not measured.
- Filters stop reception on CAN1 and CAN2 for a moment while they are written. Start CAN1 before CAN2. CAN2 was tested on the host only.
- Calling `bxcan_init` again drops frames that were not sent, but up to three old frames in the receive FIFO are kept. The board code resets the peripheral first.
