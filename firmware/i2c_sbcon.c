#include "i2c_sbcon.h"

#include <stddef.h>

#include "machine_regs.h"

/* Result of the last transaction. There is one bus and one task that uses it. */
static cl_status_t last_result = CL_OK;

/* The lines are open-drain: "high" means stop pulling, "low" means pull. */
static void scl(bool high) {
    if (high) {
        SBCON_CONTROL = SBCON_SCL;
    } else {
        SBCON_CONTROLC = SBCON_SCL;
    }
}

static void sda(bool high) {
    if (high) {
        SBCON_CONTROL = SBCON_SDA;
    } else {
        SBCON_CONTROLC = SBCON_SDA;
    }
}

static bool sda_read(void) {
    return (SBCON_CONTROL & SBCON_SDA) != 0U;
}

/* QEMU does not care about timing. A physical bus would need a delay after
 * each edge here, about 5 microseconds for 100 kHz. */

/* START: SDA falls while SCL is high. Also used as a repeated START. */
static void start(void) {
    sda(true);
    scl(true);
    sda(false);
    scl(false);
}

/* STOP: SDA rises while SCL is high. */
static void stop(void) {
    sda(false);
    scl(true);
    sda(true);
}

/* Send 8 bits, most significant first, then read the ACK bit. */
static bool write_byte(uint8_t b) {
    for (unsigned i = 0; i < 8U; i++) {
        sda((b & (0x80U >> i)) != 0U); /* data changes while SCL is low */
        scl(true);                     /* and is read while SCL is high */
        scl(false);
    }
    sda(true); /* let go so the slave can answer */
    scl(true);
    bool ack = !sda_read(); /* low = acknowledged */
    scl(false);
    return ack;
}

/* Read 8 bits, then answer: ACK = send me more, NACK = that was the last. */
static uint8_t read_byte(bool ack) {
    uint8_t b = 0;
    sda(true);
    for (unsigned i = 0; i < 8U; i++) {
        scl(true);
        b = (uint8_t)((b << 1U) | (sda_read() ? 1U : 0U));
        scl(false);
    }
    sda(!ack);
    scl(true);
    scl(false);
    sda(true);
    return b;
}

/* Write wlen bytes, then (after a repeated START) read rlen bytes. */
static cl_status_t transfer(const i2c_txn_t *t) {
    if (t->wlen > 0U || t->rlen == 0U) {
        start();
        if (!write_byte((uint8_t)(t->addr7 << 1U))) {
            return CL_ERR_NACK_ADDR;
        }
        for (size_t i = 0; i < t->wlen; i++) {
            if (!write_byte(t->wbuf[i])) {
                return CL_ERR_NACK_DATA;
            }
        }
    }
    if (t->rlen > 0U) {
        start();
        if (!write_byte((uint8_t)((t->addr7 << 1U) | 1U))) {
            return CL_ERR_NACK_ADDR;
        }
        for (size_t i = 0; i < t->rlen; i++) {
            t->rbuf[i] = read_byte(i + 1U < t->rlen);
        }
    }
    return CL_OK;
}

static cl_status_t hal_submit(void *ctx, const i2c_txn_t *txn) {
    (void)ctx;
    if (txn == NULL) {
        return CL_ERR_ARG;
    }
    last_result = transfer(txn);
    stop(); /* always leave the bus free, also after a NACK */
    return CL_OK;
}

static bool hal_busy(void *ctx) {
    (void)ctx;
    return false;
}

static cl_status_t hal_result(void *ctx) {
    (void)ctx;
    return last_result;
}

i2c_hal_t i2c_sbcon_hal(void) {
    sda(true);
    scl(true);
    i2c_hal_t hal = {hal_submit, hal_busy, hal_result, NULL};
    return hal;
}
