/* The fuzz target: one function that takes arbitrary bytes and checks the CAN
 * bit-level decoder and encoder against each other.
 *
 * Two kinds of input (the first byte decides):
 *   raw        every byte is one wire bit (its lowest bit). The decoder must not
 *              crash on any of it, and if it accepts the input, encoding the frame
 *              it found must give back exactly the same bits. That is the "canonical
 *              form" property: the decoder accepts only what the encoder could have made.
 *   structured the bytes describe a valid frame (flags, id, length, data) and some bit
 *              positions to flip. The frame must survive encode -> decode unchanged; after
 *              the flips the same canonical property must hold if the decoder still accepts it.
 *
 * Any broken property calls abort(), which is what libFuzzer and the replay
 * tool treat as a finding.
 */
#ifndef CANLITE_FUZZ_DECODE_H
#define CANLITE_FUZZ_DECODE_H

#include <stddef.h>
#include <stdint.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

#endif
