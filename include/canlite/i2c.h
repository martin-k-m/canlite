/* An I2C bus model with a clock. Two wires, SDA and SCL, both open-drain: every
 * device can only pull a wire low, and the wire is high only when nobody pulls
 * it. So the level of a wire is the AND of all devices. That one rule gives
 * you START and STOP conditions, ACK and NACK, clock stretching and
 * multi-master arbitration, just like the real bus.
 *
 * The bus advances in ticks. One SCL period is 4 ticks when nobody stretches
 * the clock. In each tick, every device looks at the wire levels and then sets
 * what it pulls for the next tick.
 *
 * Devices:
 *   i2c_master_t   a master state machine that runs one transaction at a time
 *   i2c_slave_t    a slave state machine; the behaviour comes from your callbacks
 * The bus also contains a passive monitor (a protocol decoder, like the one in
 * a logic analyser) that reports every START, address, data byte and STOP.
 *
 * Not modelled: rise times and pull-up resistors, 10-bit addresses, general
 * call, high-speed mode, SMBus timeouts. See docs/LIMITS.md.
 */
#ifndef CANLITE_I2C_H
#define CANLITE_I2C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "canlite/status.h"

#define I2C_MAX_MASTERS 2U
#define I2C_MAX_SLAVES 4U

/* One transaction. Both buffers may be used: write wlen bytes, then (after a
 * repeated START) read rlen bytes. wlen = 0 and rlen = 0 is an address probe. */
typedef struct {
    uint8_t addr7;
    const uint8_t *wbuf;
    size_t wlen;
    uint8_t *rbuf;
    size_t rlen;
} i2c_txn_t;

/* ---- slave side ---- */

/* Callbacks of a slave device. Any of them may be NULL. */
typedef struct {
    /* The master addressed us. Return true to ACK. NULL = ACK. */
    bool (*on_addr)(void *ctx, bool is_read);
    /* The master wrote a byte. Return true to ACK. NULL = ACK. */
    bool (*on_write)(void *ctx, uint8_t byte);
    /* The master wants a byte. NULL = 0xFF. */
    uint8_t (*on_read)(void *ctx);
    /* A STOP or repeated START ended our transfer. */
    void (*on_end)(void *ctx);
} i2c_slave_ops_t;

typedef enum {
    I2C_S_IDLE = 0, /* waiting for START */
    I2C_S_ADDR,     /* receiving the address byte */
    I2C_S_ADDR_ACK, /* the ACK bit of our address is on the wire */
    I2C_S_RX,       /* receiving a byte from the master */
    I2C_S_RX_ACK,   /* our ACK bit for a received byte is on the wire */
    I2C_S_TX,       /* sending a byte to the master */
    I2C_S_TX_ACK,   /* the master's ACK bit for our byte */
    I2C_S_IGNORE    /* not for us, or the master NACKed: wait for STOP or START */
} i2c_slave_state_t;

typedef struct {
    uint8_t addr7;
    const i2c_slave_ops_t *ops;
    void *ctx;
    uint32_t stretch_ticks; /* hold SCL low this long at the end of each byte (0 = never) */
    /* outputs and state; set by the bus, read them in tests */
    bool pull_sda;
    bool pull_scl;
    i2c_slave_state_t state;
    uint8_t shift;
    uint8_t bits;
    uint8_t tx_byte;
    bool is_read;
    bool master_ack;
    bool prev_sda;
    bool prev_scl;
    uint32_t stretch_left;
    bool addressed;
} i2c_slave_t;

/* ---- master side ---- */

typedef enum {
    I2C_M_IDLE = 0,
    I2C_M_WAIT_BUS,   /* waiting for SDA and SCL to be high */
    I2C_M_START_SDA,  /* pulling SDA low: START */
    I2C_M_START_SCL,  /* pulling SCL low */
    I2C_M_RSTART_SDA, /* repeated START: release SDA */
    I2C_M_RSTART_SCL, /* release SCL and wait until it is high */
    I2C_M_BIT_SETUP,  /* SCL low: put the bit on SDA */
    I2C_M_BIT_RISE,   /* release SCL */
    I2C_M_BIT_HIGH,   /* wait for SCL high, then read SDA */
    I2C_M_BIT_FALL,   /* pull SCL low */
    I2C_M_STOP_SDA,   /* SCL low: pull SDA low */
    I2C_M_STOP_SCL,   /* release SCL and wait until it is high */
    I2C_M_STOP_DONE,  /* release SDA while SCL is high: STOP */
    I2C_M_BCLR_LOW,   /* bus clear: pull SCL low */
    I2C_M_BCLR_RISE,  /* bus clear: release SCL */
    I2C_M_BCLR_HIGH,  /* bus clear: SCL is high, look at SDA */
    I2C_M_BCLR_FALL   /* bus clear: pull SCL low again, then repeat or finish with a STOP */
} i2c_master_state_t;

typedef struct {
    bool pull_sda;
    bool pull_scl;
    i2c_master_state_t state;
    i2c_txn_t txn;
    /* what the transaction is doing now */
    bool in_read_phase; /* false: address-write and write bytes; true: address-read and reads */
    bool sending_addr;
    bool sending;        /* true: we drive the 8 data bits; false: we read them */
    size_t index;        /* byte index inside the current phase */
    uint8_t cur_byte;    /* byte being sent or collected */
    uint8_t bit;         /* 0..7 data bits, 8 = the ACK bit */
    bool ack_to_send;    /* for read bytes: true = ACK (more to come), false = NACK */
    bool slave_acked;    /* for bytes we send: did the slave pull the ACK bit low */
    cl_status_t pending; /* result to report after the STOP (OK, NACK, ...) */
    size_t written;
    size_t read_done;
    uint32_t waited;
    uint32_t timeout_ticks; /* limit for waiting on a busy bus or a stretched clock */
    bool busy;
    cl_status_t result;
    /* bus-busy detection: set by a START on the wires, cleared by a STOP */
    bool prev_sda;
    bool prev_scl;
    bool bus_busy;
} i2c_master_t;

typedef enum {
    I2C_EV_START = 0,
    I2C_EV_REPEATED_START,
    I2C_EV_ADDRESS,
    I2C_EV_DATA,
    I2C_EV_STOP
} i2c_event_kind_t;

typedef struct {
    i2c_event_kind_t kind;
    uint64_t t_ns;
    uint8_t value; /* 7-bit address for ADDRESS, the byte for DATA */
    bool read;     /* ADDRESS and DATA: direction of the transaction */
    bool ack;      /* ADDRESS and DATA: was the 9th bit an ACK */
} i2c_event_t;

typedef void (*i2c_event_fn)(void *ctx, const i2c_event_t *ev);

typedef struct {
    i2c_master_t *masters[I2C_MAX_MASTERS];
    unsigned nmasters;
    i2c_slave_t *slaves[I2C_MAX_SLAVES];
    unsigned nslaves;
    uint32_t tick_ns;
    uint64_t tick;
    bool sda;
    bool scl;
    /* monitor */
    i2c_event_fn on_event;
    void *event_ctx;
    bool mon_prev_sda;
    bool mon_prev_scl;
    bool mon_active; /* between a START and the next STOP */
    uint8_t mon_bits;
    uint8_t mon_shift;
    bool mon_first;
    bool mon_read;
} i2c_bus_t;

/* scl_hz: nominal clock, 1000 to 1000000. */
cl_status_t i2c_bus_init(i2c_bus_t *bus, uint32_t scl_hz);
void i2c_bus_set_event_sink(i2c_bus_t *bus, i2c_event_fn fn, void *ctx);
cl_status_t i2c_bus_add_master(i2c_bus_t *bus, i2c_master_t *m);
cl_status_t i2c_bus_add_slave(i2c_bus_t *bus, i2c_slave_t *s);
/* Advance one tick. */
void i2c_bus_tick(i2c_bus_t *bus);
/* Tick until every master is idle and the bus has been quiet for a few ticks.
 * Returns false if max_ticks ran out first. */
bool i2c_bus_run_until_idle(i2c_bus_t *bus, uint32_t max_ticks);

void i2c_master_init(i2c_master_t *m);
void i2c_slave_init(i2c_slave_t *s, uint8_t addr7, const i2c_slave_ops_t *ops, void *ctx);

/* Start a transaction. CL_ERR_BUSY if one is running, CL_ERR_RANGE for a bad
 * address or length, CL_ERR_ARG for NULL buffers that are needed. */
cl_status_t i2c_master_submit(i2c_master_t *m, const i2c_txn_t *txn);
bool i2c_master_busy(const i2c_master_t *m);
/* Bus clear: the recovery in the I2C-bus specification (UM10204, section 3.1.16,
 * "bus clear") for a slave that holds SDA low in the middle of a byte. The master
 * sends up to 9 clock pulses, stops as soon as SDA is high, then sends a STOP.
 * Result (i2c_master_result): CL_OK if SDA came free, CL_ERR_BUSY if it was still
 * low after 9 pulses (a dead device: nothing a master can do), CL_ERR_TIMEOUT if
 * a slave held the clock low for longer than the master's timeout.
 * CL_ERR_BUSY from this call itself means a transaction is running. */
cl_status_t i2c_master_bus_clear(i2c_master_t *m);
/* Result of the last transaction: CL_OK, CL_ERR_NACK_ADDR, CL_ERR_NACK_DATA,
 * CL_ERR_ARB_LOST, CL_ERR_BUSY (bus never became free) or CL_ERR_TIMEOUT
 * (clock stretched too long). */
cl_status_t i2c_master_result(const i2c_master_t *m);

/* Format an event as one line of the text trace, e.g.
 *   0.000125 i2c0 ADDR 48 W ACK
 * See docs/TRACE-FORMAT.md. Returns the length, or 0 if buf is too small. */
size_t i2c_event_format(const i2c_event_t *ev, const char *busname, char *buf, size_t cap);

#endif
