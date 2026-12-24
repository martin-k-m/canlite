# Put it on two real boards

**Nothing on this page has been run on a board.** The firmware builds in CI and runs in the Renode emulator. Prices were read on 23 December 2026 and change; shipping and tax are not included.

## Buy

| Qty | Part | About | Where the price was seen |
|---|---|---|---|
| 2 | ST NUCLEO-F446RE (has CAN and a built-in programmer) | $15 to $19 each | [DigiKey](https://www.digikey.com/product-detail/en/NUCLEO-F446RE/497-15882-ND/5347712) |
| 2 | Waveshare SN65HVD230 CAN board (3.3 V transceiver) | $6 each | [RobotShop](https://www.robotshop.com/products/waveshare-can-board-sn65hvd230) |
| 1 pack | Female-to-female and male-to-female jumper wires | not checked | |
| 2 | USB-A to **Mini**-B cables that carry data | not checked | |

Boards and transceivers: about $42 to $50. A multimeter helps.

Do not buy an F401 or F411 board ("Black Pill"): they have no CAN.

## Wire (USB unplugged)

The same on both boards. Use the names printed on the Nucleo.

| Nucleo | Transceiver |
|---|---|
| 3V3 | 3V3 |
| GND | GND |
| D14 (PB9, CAN1_TX) | CAN TX |
| D15 (PB8, CAN1_RX) | CAN RX |

Between the two transceivers: CANH to CANH and CANL to CANL. Then join a spare GND pin of one Nucleo to a spare GND pin of the other.

## Build and flash

Once, on the Mac:

```sh
brew install --cask gcc-arm-embedded
brew install stlink
st-info --probe          # one serial number per plugged-in board
```

Then, from the repository root, one command per board:

```sh
make nucleo-flash-ecu SERIAL=<first serial>
make nucleo-flash-tester SERIAL=<second serial>
```

The build was not tried with the Mac compiler. If it stops on a warning, keep the message.

A Nucleo takes its 8 MHz from the programmer chip, so these targets build with `BOARD_HSE_BYPASS`.

## 30-minute checklist

| Min | Do | Good | If not |
|---|---|---|---|
| 0 to 5 | Wire. USB unplugged, measure CANH to CANL | about 60 ohms (two 120 ohm resistors) | 120: one resistor is missing. Open: check the wires |
| 5 to 10 | Plug in, `st-info --probe` | two programmers | try another cable; many only charge |
| 10 to 15 | Flash the ECU, then the tester | both say the write was verified | flash one board at a time, with `SERIAL=` |
| 15 to 18 | `ls /dev/cu.usbmodem*`, then `screen <tester port> 115200`, and press the black button on the ECU, then on the tester | `tester`, `prescaler 1`, `ts1 13`, `ts2 2`, `can up` | `FAIL no crystal`: your Nucleo revision does not pass the 8 MHz on; see UM1724, "OSC clock" |
| 18 to 25 | Read the run | `echo ok` 9 times, `ecu_foreign 0`, later `ecu_overruns` above 0, one more `echo ok`, `DONE` | no echo: check D14 to CAN TX and D15 to CAN RX (`can up` prints even with a loose RX wire), then CANH and CANL, then ground. Nothing at all, or `ecu`: use the other serial port |
| 25 to 30 | Save the whole terminal text, a photo of the wiring and the commit hash (`git rev-parse HEAD`) | you have proof | |

`FAIL bxcan_init, minus 8` is a timeout: usually the RX wire or the transceiver.

Leave `screen` with Ctrl-A, then K.

## What you may say afterwards

Only what you saw. For example: "ISO-TP messages up to 4095 bytes between two STM32F446 boards at 500 kbit/s." Bus-off, abort and error counters are **not** exercised by this program. A good next test is to pull CANH off during a run and write down what happens.

Before you power it, compare `drivers/bxcan_regs.h` with the CAN chapter of RM0390 (the F446 manual). That has not been done.
