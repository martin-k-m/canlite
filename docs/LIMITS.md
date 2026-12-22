# Limits: what this is not

**Everything in this repo is simulated or host-tested. None of it has run on a microcontroller, on real CAN, I2C or SPI hardware, or been looked at with a logic analyser or oscilloscope.** Do not describe it as hardware-tested.

## What the one real-software test proves

`tools/vcan_demo.sh` runs canlite's ISO-TP against the Linux kernel's ISO-TP over a virtual CAN interface. That shows the two implementations agree on the frame formats, flow control, block size and STmin for messages from 5 to 4095 bytes, with classic 8-byte and 64-byte frames. It does not show anything about timing, voltages, bit sampling or real controllers: a virtual interface passes whole frames.

## CAN

- **Not bit-exact CAN-FD.** FD-style frames have the 64-byte payload, the FD DLC table, the BRS and ESI flags and the 17 and 21 bit CRCs. They do not have the stuff-count field, they do not use fixed stuff bits in the CRC field, and the CRC is computed over the bits without stuff bits. The CRC polynomials and the check values for the string "123456789" match the RevEng CRC catalogue (the two FD ones were re-read online on 21 Dec 2026; the CRC-15 value, 0x059E, was recalled from memory and the code reproduces it). The start value (a 1 in the top bit for the FD CRCs) is from memory of the standard and was not checked against a reference implementation or a real device. Frames from this encoder would not be accepted by a real FD controller.
- No bit rate switch in time: a frame is simulated at one bit rate. A frame with BRS set takes the same time as one without.
- No bit timing, sample point, synchronisation, propagation delay or transceiver model.
- Error frames are not put on the wire as bits. A damaged frame just costs roughly the time of the bits played plus a few bit times, and the error counters follow the usual rules (+8 / +1 / -1). The finer rules (for example the error-passive suspend time, or REC being set to 119 to 127 after a success above 127) are not modelled.
- The decoder is strict: DLC 9 to 15 in a classic frame is refused here although real controllers accept it and treat it as 8.
- Remote frames exist for classic CAN only. There is no error-frame or overload-frame generator.
- Up to 8 nodes, and every node accepts every frame (no acceptance filters). Filter on the id in your own code.

## ISO-TP-lite

- Normal addressing only (one CAN id each way). No extended or mixed addressing.
- Lengths up to 4095 only (no 32-bit length escape).
- STmin values in microseconds (0xF1 to 0xF9) are rounded up to 1 ms, and time is counted in whole milliseconds.
- One message in each direction at a time, and one receive buffer: a second message is dropped (or answered with overflow) until the first is taken.
- A receive-side WAIT flow control is never sent by this endpoint; it only reacts to WAIT from the peer.

## I2C

- 7-bit addresses only. No 10-bit addressing, general call, SMBus, high-speed mode or ultra-fast mode.
- The model has no rise times, pull-up resistors, spike filters or setup and hold times. Everything is on a tick grid, and devices see wire levels from the previous tick.
- A master that gives up in the middle of a byte (clock stretched past its timeout) leaves the slave holding SDA low. The bus stays stuck. There is no bus-clear (nine clocks) recovery.
- Arbitration is tested for two masters starting in the same tick. Arbitration during a repeated START is not modelled.

## SPI

- One master. At most 4 slaves, one chip select each, and only one slave may be selected at a time.
- No setup or hold time. The model uses "whoever samples sees the level just before the edge", which makes mode mismatches produce garbage but cannot reproduce marginal timing problems.
- No clock jitter, no clock stretching, no dual or quad SPI, no 3-wire mode.

## Sensor and flash models

- They are written from memory of the register layout of the LM75/TMP102 family and the command set of 25-series NOR flash. They were not compared with a datasheet. The flash JEDEC id (`EF 40 15`) is the one used by a common W25Q16-class part so the driver looks like real firmware; the model is a simplification of that family, not that part.
- Flash busy time is counted in status reads, not in microseconds. There is no write-protect pin, no block protect bits, no power-down, no fast read, no erase suspend.
- The temperature model has one-shot and continuous modes but no alert pin, no comparator mode and no extended 13-bit mode.

## Firmware claims

- "No malloc" means no heap calls from the library. It says nothing about stack use; the CAN bus step keeps eight frame images (about 6.5 KB) on the stack. A real small MCU would need a different arrangement (static buffers in the bus struct).
- The code has not been checked against MISRA C, CERT C or any coding standard beyond the warnings, clang-tidy and cppcheck settings in this repo.
- The tests show the code behaves as described on x86-64 Linux with gcc. They say nothing about a 16-bit or 8-bit target, other compilers' sizes or alignment, or interrupts. The library does not use interrupts and is not thread-safe.
