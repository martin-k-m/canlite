# The step after QEMU: a physical board and sensor

Nothing here has been bought or done. Prices checked 22 December 2026.

## What to buy

| Item | Price (USD) | Note |
|---|---|---|
| [ST NUCLEO-G474RE](https://www.st.com/en/evaluation-tools/nucleo-g474re.html) from [DigiKey](https://www.digikey.com/en/products/detail/stmicroelectronics/NUCLEO-G474RE/10231585) or [Mouser](https://www.mouser.com/ProductDetail/STMicroelectronics/NUCLEO-G474RE) | about 20 | **Not confirmed live**: both shops block automated reading; search results showed 19.90 to 20.13. Check before ordering |
| [Adafruit SHT45 breakout, product 5665](https://www.adafruit.com/product/5665) | 12.50 | In stock when read. The cheaper [SHT40, product 4885](https://www.adafruit.com/product/4885) is 5.95 but was out of stock. Same datasheet family, same driver |
| [SparkFun Qwiic breadboard jumper, PRT-17912](https://www.sparkfun.com/products/17912) | 1.95 | Plugs into the sensor and the board's headers. No soldering |
| USB cable for the board | - | Look at the connector on the board's page before buying; sources disagreed (Micro-B or Mini-B) |

About 34 dollars plus shipping and any tariff.

Why this board: a debug probe is built in (so the gdb steps carry over), it is a Cortex-M4 (close to the M3 here), and it has CAN FD controllers for a later step (CAN also needs a transceiver chip, not listed).

Datasheet for the sensor: [Sensirion SHT4x](https://sensirion.com/products/catalog/SHT40).

## The sensor driver is yours to write

`drivers/sht4x.c` and `drivers/sht4x.h` do not exist, on purpose. Write them from the datasheet, not from a vendor library or an AI.

1. **Find five facts** and write them as `#define`s with the datasheet page beside each: the I2C address of your part number, the command for a high-precision measurement, how long it takes at most, the CRC-8 polynomial and starting value, and the two conversion formulas.
2. **CRC first, on your laptop.** Write `sht4x_crc8` and test it against the example value in the datasheet before any board is involved.
3. **Conversion** from the raw 16-bit values to milli-degrees and milli-percent, in integer arithmetic. Test the lowest, highest and a middle value. Watch for overflow in the multiplication.
4. **The transaction.** Write the command, stop, wait, then read 6 bytes. There is no register pointer and no repeated START. canlite's `i2c_txn_t` can say this: one transfer with `rlen = 0`, a later one with `wlen = 0`.
5. **The wait.** `vTaskDelay`, not a busy loop. Say why.
6. **Errors.** No answer, wrong CRC, a bounded number of retries, then report.
7. **A fake sensor for host tests**, like `models/temp_model.c`, that can also send a wrong CRC.

## The rest of the port (not the sensor driver)

- Memory sizes in the linker script and the vector table for the STM32G474.
- Clock setup, and a UART and I2C layer for the STM32 peripherals in place of `uart.c` and `i2c_sbcon.c`. These come from ST's reference manual. The FreeRTOS port changes from `ARM_CM3` to `ARM_CM4F`, and the FPU must be switched on in startup.
- The I2C layer needs timeouts: a physical bus can hang.
- The CAN bus model stays a model until there is an FDCAN driver and a transceiver.
