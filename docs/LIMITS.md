# Limits: what this is not

**Everything in this repo is simulated or host-tested. None of it has run on a microcontroller, on real CAN, I2C or SPI hardware, or been looked at with a logic analyser or oscilloscope.** Do not describe it as hardware-tested.

## What the one real-software test proves

`tools/vcan_demo.sh` runs canlite's ISO-TP against the Linux kernel's ISO-TP over a virtual CAN interface. That shows the two implementations agree on the frame formats, flow control, block size and STmin for messages from 5 to 4095 bytes, with classic 8-byte and 64-byte frames. It does not show anything about timing, voltages, bit sampling or real controllers: a virtual interface passes whole frames.

## CAN

- **Not bit-exact CAN-FD.** FD-style frames have the 64-byte payload, the FD DLC table, the BRS and ESI flags and the 17 and 21 bit CRCs. They do not have the stuff-count field, they do not use fixed stuff bits in the CRC field, and the CRC is computed over the bits without stuff bits. The CRC polynomials and the check values for the string "123456789" match the RevEng CRC catalogue (the two FD ones were re-read online on 21 Dec 2026; the CRC-15 value, 0x059E, was recalled from memory and the code reproduces it). The start value (a 1 in the top bit for the FD CRCs) is from memory of the standard and was not checked against a reference implementation or a real device. Frames from this encoder would not be accepted by a real FD controller.
- A node's send queue is first in, first out unless `can_bus_set_tx_priority` is called. Then the frame that would win arbitration goes first. A real controller has a few transmit buffers and its own rules, and the driver decides what goes in them.
- No bit rate switch in time: a frame is simulated at one bit rate. A frame with BRS set takes the same time as one without.
- No bit timing, sample point, synchronisation, propagation delay or transceiver model.
- Error frames are not put on the wire as bits. A damaged frame just costs roughly the time of the bits played plus a few bit times, and the error counters follow the usual rules (+8 / +1 / -1). Some finer rules are not modelled: the error-passive suspend time, and the extra penalties for bit errors inside an error flag or for a long dominant run after one. After a success, a REC above 127 is set to 127 (the specification allows 119 to 127).
- Bus-off recovery counts one group of 11 recessive bits for every frame slot, good or damaged, and one per 11 idle bits. For damaged frames this assumes a well formed error delimiter and intermission, which the simulator does not put on the wire. The Python check (`make busoff-check`) plays good frames only. Nothing was compared with a real controller, and controllers differ in when software may ask for recovery.
- The decoder is strict: DLC 9 to 15 in a classic frame is refused here although real controllers accept it and treat it as 8. This was looked at again on 22 Dec and kept on purpose: the fuzz test requires that every accepted bit string is the one canonical encoding of its frame, and accepting DLC 9 to 15 would break that property.
- Remote frames exist for classic CAN only. There is no error-frame or overload-frame generator.
- Up to 8 nodes, and every node accepts every frame (no acceptance filters). Filter on the id in your own code.

## CAN response times

- The bound and the simulation agree about a model, not about a real network. Nothing was compared with a real bus.
- Errors are a count you choose ("at most k per busy period"), not a rate. Nothing here says how many a real bus will see. `make rta` itself runs without errors; the error bound is checked by `tests/test_can_rta_errors.py`.
- The simulator does not model error frames. For a damaged attempt the test harness adds the 31 bit times itself, and it damages only whole attempts, so the whole frame is always lost (the worst place for an error). Bus-off and error-passive delays are not in the bound, so `errors_tolerated` never says more than 15 (from error counters at 0), and `response_bound` with more errors than that on one sender is not covered.
- Classic data frames only. No remote frames, no CAN-FD.
- Every node must offer its most urgent queued frame first, and a new urgent frame must be able to replace a waiting one. The bound does not hold for first in, first out queues.
- Frames start only when the bus is idle, and all nodes see the same time. The bound keeps one bit time for nodes that disagree about the start. The simulator does not play that case, so that part of the margin is not tested.
- A response ends after the 3 bits of intermission. A receiver has the message about 3 bits earlier.
- The equations and the example were read from slides by one of the authors ("CAN Schedulability Analysis: Refuted, Revisited and Revised", R. Davis, University of York), not from the journal paper.
- A simulation can show that a bound is wrong. It cannot prove that it is right. That argument is in the paper.

## The bxCAN driver (STM32F4)

It ran against a fake controller and in Renode, never on a chip or a real bus. Renode does not model mailbox priorities, abort, error counters, bus-off or bit timing, so those were tested only against our own fake. The register behaviour was checked by reading ST's STM32F446 manual (RM0390 Rev 9) and errata sheet (ES0298 Rev 8), not on a chip. The F405/F407 manual (RM0090) was not read. Full list: [BXCAN.md](BXCAN.md).

## ISO-TP-lite

- Normal addressing only (one CAN id each way). No extended or mixed addressing.
- Lengths up to 4095 only (no 32-bit length escape).
- STmin values in microseconds (0xF1 to 0xF9) are rounded up to 1 ms, and time is counted in whole milliseconds. One extra tick is added, so a pause is never too short and up to 1 ms too long. `src/isotp.c` counts from the moment it hands out a frame. If a queue below it holds the frame back, the pause on the wire can be shorter. The STM32 driver counts from the end of the frame.
- One message in each direction at a time, and one receive buffer: a second message is dropped (or answered with overflow) until the first is taken.
- No checksum and no message number, because ISO-TP has none. If frames get lost at the right place and the layer below does not notice, the end of one message can be glued to another. The STM32 driver reports the losses it can see: [BXCAN.md](BXCAN.md#what-the-receiver-promises).
- A receive-side WAIT flow control is never sent by this endpoint; it only reacts to WAIT from the peer.

## I2C

- 7-bit addresses only. No 10-bit addressing, general call, SMBus, high-speed mode or ultra-fast mode.
- The model has no rise times, pull-up resistors, spike filters or setup and hold times. Everything is on a tick grid, and devices see wire levels from the previous tick.
- A master that gives up in the middle of a byte (clock stretched past its timeout) leaves the slave holding SDA low. The bus stays stuck until the application calls `i2c_master_bus_clear`, which sends up to nine clock pulses and a STOP, as the I2C-bus specification describes (UM10204, "bus clear"; the section number is from memory). It does not happen by itself, and a slave that holds SDA low after nine pulses is reported as `CL_ERR_BUSY`.
- Arbitration is tested for two masters starting in the same tick. Arbitration during a repeated START is not modelled.

## SPI

- One master. At most 4 slaves, one chip select each, and only one slave may be selected at a time.
- No setup or hold time. The model uses "whoever samples sees the level just before the edge", which makes mode mismatches produce garbage but cannot reproduce marginal timing problems.
- No clock jitter, no clock stretching, no dual or quad SPI, no 3-wire mode.

## Sensor and flash models

They were checked against public manufacturer datasheets on 22 Dec 2026. They are still models: nothing here ran against a real part.

- **Temperature sensor** (`models/temp_model.c`): checked against the TI TMP102 datasheet, SBOS397I Rev. I (June 2024), sections 6.3.5, 6.4 and 6.5 and tables 6-4 to 6-16. Modelled from it: the pointer register and four registers, reset values (config 0x60A0, T_LOW 75 C, T_HIGH 80 C), the read-only bits (R1 R0 and AL), the 12-bit format and the extended 13-bit format (bit 0 of the low byte reads 1), one-shot, comparator mode and interrupt mode of the ALERT output with the fault queue (1, 2, 4 or 6 conversions), POL, byte-by-byte register updates. Not modelled: conversion time and the conversion-rate bits (a "conversion" is a call in the test), the SMBus alert response address, the general-call reset, the 30 ms bus timeout, the ALERT pin as a wire (there is a function that returns its level). Where the datasheet does not say (a write to the read-only temperature register, a read past two bytes, a pointer above 3) the model makes a choice, and the choice is in a comment and a test. Table 6-9 was read from a rendered page; if a real part differs in the last bit of the extended-mode low byte, that is a bug here.
- **Flash** (`models/flash_model.c`): checked against the Winbond W25Q64JV-DTR datasheet, Rev. J (27 Mar 2018), the family sheet of the JV parts (sections 6.2 and 7.1, instruction set tables 1 and 2). That is not the W25Q16JV sheet itself; the instruction set is the same across the JV family, the size and timings are not. Checked: the opcodes, the status register bit layout (BUSY, WEL, protect bits), WEL clearing after program, erase and write disable, all instructions ignored except read status while BUSY, page-program wrap, power-down and release. The JEDEC id bytes (EF 40 15) were **not** re-read. The model is 128 KiB, the real part is 2 MiB.
- **Flash, not modelled:** write status register and block protect (so no part of the array is ever protected, which a real part can be), individual block locks, security registers, erase suspend, the unique id, 0x90 and 0xAB id reads, dual and quad SPI, QPI, reset, power-up delay. Busy time is counted in status reads, not in microseconds; the real times are in the datasheet and were not used.
- **Temperature, nothing about accuracy:** the real part has an error of a fraction of a degree to a degree. The model returns the temperature it is given, rounded to 0.0625 C.

## The FreeRTOS firmware

Runs in QEMU only (`mps2-an385`, emulated Cortex-M3). QEMU does not model instruction timing or electrical behaviour. The CAN bus inside the firmware is this repo's own model, not a CAN controller. Full list: [firmware/README.md](../firmware/README.md).

## Firmware update

- **Not an STM32F4 bootloader.** It is for an emulated Cortex-M3 and gets its CAN frames over a UART. It was never joined to the STM32F4 CAN driver. The layout needs 4 KiB sectors.
- **An emulator and a flash model.** No real flash, no real power supply. The model knows: erase per 4 KiB sector, program 1 to 0, 256-byte pages, a step that stops after some bytes or leaves random bits behind. It does not know: bits that read differently each time after a cut, neighbours disturbed by a cut, wear, a voltage that sinks slowly, a write that seems good and fades later. Real parts do these things.
- In QEMU the flash is ordinary memory backed by a file, and the rules come from `models/nor_model.c`. QEMU does not enforce them.
- **CRC-32 is not a signature.** There is no signature, no encryption and no login. The version check refuses old images, but whoever can change the image can also change the version and the CRC.
- At most one cut during the update and one during the recovery were tried in all combinations of steps. The random kills add no more than one per run.
- A new image on trial gets three starts. The bootloader counts a try before it starts the image, so a power cut during a start uses one up, the same as a hang. Three cuts between the try count and the confirm use up all three. A good first image is then not started: no complete working image runs after power returns, which is what this repo calls bricked. With a previous image, the same three cuts roll back an update that the device had accepted. Sending the image again recovers both. The sweeps stop at two cuts, so they do not show this. Telling a power-on reset from a watchdog reset would fix it. That is not done.
- In QEMU each flash step was stopped at one place (after 7 bytes), for one good and one hanging update. The sweep over every byte is on the host only.
- There is no CAN controller in this machine. In QEMU the frames travel as text (slcan) over a UART. On the host they go over this repo's CAN bus model. The kernel's ISO-TP was not used for updates.
- The protocol borrows request numbers from UDS (ISO 14229). It is not UDS: no sessions, no security access, no "response pending" while the flash is erased.
- The image runs from RAM. The bootloader copies it there, so one file fits both slots. A small chip would run it from flash and would need an image per slot, or a swap.
- The watchdog is on only during the trial. After the firmware has confirmed itself, a hang is not caught.
- If a confirmed image is damaged later, the bootloader does not start it. It waits for an update and does not try the other slot.
- If a record sector can no longer be written during a trial, the old image runs and every new update is refused. With a first image there is no old image: nothing runs, and updates are refused too. There is no spare sector. One broken record sector was tried on the host, not in QEMU.
- The bootloader does not repeat an answer that ISO-TP could not send. The tester has to ask again.
- The bootloader cannot update itself.
- The record number is 32 bits and is not protected against overflow. That is four thousand million updates.

## Firmware claims

- "No malloc" means no heap calls from the library. It says nothing about stack use; the CAN bus step keeps eight frame images (about 6.5 KB) on the stack. A real small MCU would need a different arrangement (static buffers in the bus struct).
- The code has not been checked against MISRA C, CERT C or any coding standard beyond the warnings, clang-tidy and cppcheck settings in this repo.
- The tests show the code behaves as described on x86-64 Linux with gcc. They say nothing about a 16-bit or 8-bit target, other compilers' sizes or alignment, or interrupts. The library does not use interrupts and is not thread-safe; only `drivers/bxcan.c` is written for interrupts.
