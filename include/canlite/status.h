/* Status codes used by every canlite module.
 *
 * Rule for the whole library: a function that can fail returns cl_status_t.
 * Zero is success. Negative is an error. Positive is "not an error, but no
 * result yet" (CL_AGAIN). Results come back through pointer arguments.
 */
#ifndef CANLITE_STATUS_H
#define CANLITE_STATUS_H

typedef enum {
    CL_AGAIN = 1, /* nothing to do right now, call again later */
    CL_OK = 0,
    CL_ERR_ARG = -1,        /* NULL pointer or a value that is not 0 or 1 */
    CL_ERR_RANGE = -2,      /* value outside what the protocol allows */
    CL_ERR_TRUNC = -3,      /* input ended early, or output buffer too small */
    CL_ERR_STUFF = -4,      /* CAN bit-stuffing rule broken */
    CL_ERR_CRC = -5,        /* CAN CRC does not match */
    CL_ERR_FORM = -6,       /* a fixed-form bit has the wrong value */
    CL_ERR_BUSY = -7,       /* a transfer is already running, or the bus is busy */
    CL_ERR_TIMEOUT = -8,    /* waited too long */
    CL_ERR_NACK_ADDR = -9,  /* I2C: nobody answered the address */
    CL_ERR_NACK_DATA = -10, /* I2C: slave refused a data byte */
    CL_ERR_ARB_LOST = -11,  /* I2C: another master won the bus */
    CL_ERR_OVERFLOW = -12,  /* message does not fit the receive buffer */
    CL_ERR_SEQ = -13,       /* ISO-TP: wrong sequence number or unexpected frame */
    CL_ERR_STATE = -14,     /* call not allowed in the current state */
    CL_ERR_BUS_OFF = -15,   /* CAN node is bus-off */
    CL_ERR_NO_ACK = -16,    /* CAN: nobody acknowledged the frame */
    CL_ERR_DEVICE = -17     /* the device answered with something unexpected */
} cl_status_t;

/* Short stable name for a status code, e.g. "CL_ERR_CRC". Never returns NULL. */
const char *cl_status_str(cl_status_t s);

#endif
