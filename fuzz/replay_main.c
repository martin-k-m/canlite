/* Runs the fuzz target without libFuzzer, so it works with plain gcc or clang:
 *
 *   fuzz_replay DIR                 run every file in DIR through the target
 *   fuzz_replay --seeded N SEED     run N random inputs from a fixed seed (always the same ones)
 *   fuzz_replay --write-seeds DIR   write a small set of valid frames as seed files
 *
 * Built with AddressSanitizer and UBSan, so memory errors and undefined
 * behaviour show up as crashes, the same as property failures (abort).
 */
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "canlite/can.h"
#include "fuzz_decode.h"

static uint32_t g_state;

static uint32_t next_random(void) {
    g_state = g_state * 1664525U + 1013904223U;
    return g_state >> 8U;
}

static int replay_dir(const char *dir) {
    DIR *d = opendir(dir);
    if (d == NULL) {
        (void)fprintf(stderr, "cannot open %s\n", dir);
        return 2;
    }
    unsigned files = 0U;
    const struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') {
            continue;
        }
        char path[512];
        (void)snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        FILE *fp = fopen(path, "rb");
        if (fp == NULL) {
            continue;
        }
        static uint8_t buf[4096];
        const size_t n = fread(buf, 1, sizeof(buf), fp);
        (void)fclose(fp);
        (void)LLVMFuzzerTestOneInput(buf, n);
        files++;
    }
    (void)closedir(d);
    (void)printf("replayed %u corpus files, no property broken\n", files);
    return 0;
}

/* Random inputs of both kinds. Raw inputs are mostly junk; to get past the first
 * few checks some of them start from a real frame and have a few bits flipped. */
static int run_seeded(unsigned long iterations, uint32_t seed) {
    g_state = seed;
    unsigned long accepted = 0UL;
    for (unsigned long i = 0; i < iterations; i++) {
        static uint8_t buf[900];
        size_t n;
        const uint32_t kind = next_random() % 4U;
        if (kind == 0U) { /* pure noise, raw */
            n = 1U + (next_random() % 300U);
            for (size_t k = 0; k < n; k++) {
                buf[k] = (uint8_t)next_random();
            }
            buf[0] &= 0x7FU;
        } else if (kind == 1U) { /* structured, no flips */
            n = 7U + (next_random() % 80U);
            for (size_t k = 0; k < n; k++) {
                buf[k] = (uint8_t)next_random();
            }
            buf[0] |= 0x80U;
            n = 7U + 64U + 1U; /* room for the payload; no flip bytes follow */
            memset(&buf[8], 0x5A, 8);
        } else if (kind == 2U) { /* structured, with flips */
            n = 8U + (next_random() % 120U);
            for (size_t k = 0; k < n; k++) {
                buf[k] = (uint8_t)next_random();
            }
            buf[0] |= 0x80U;
        } else { /* a real frame as raw bits, then a few flips */
            can_frame_t f;
            memset(&f, 0, sizeof(f));
            f.flags = (uint8_t)((next_random() % 2U) != 0U ? CAN_FLAG_EXT : 0U);
            f.id = next_random() &
                   ((f.flags & CAN_FLAG_EXT) != 0U ? CAN_ID_EXT_MASK : CAN_ID_STD_MASK);
            f.len = (uint8_t)(next_random() % 9U);
            for (uint8_t k = 0; k < f.len; k++) {
                f.data[k] = (uint8_t)next_random();
            }
            can_bits_t w;
            if (can_encode_bits(&f, (next_random() & 1U) != 0U, &w) != CL_OK) {
                continue;
            }
            memcpy(buf, w.bits, w.n);
            n = w.n;
            const uint32_t flips = next_random() % 3U;
            for (uint32_t k = 0; k < flips; k++) {
                buf[next_random() % n] ^= 1U;
            }
            if ((next_random() % 8U) == 0U && n > 4U) {
                n -= next_random() % 4U; /* chop the end */
            }
        }
        (void)LLVMFuzzerTestOneInput(buf, n);
        accepted++;
    }
    (void)printf("ran %lu seeded inputs (seed %u), no property broken\n", accepted, (unsigned)seed);
    return 0;
}

static int write_file(const char *dir, const char *name, const uint8_t *data, size_t n) {
    char path[512];
    (void)snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *fp = fopen(path, "wb");
    if (fp == NULL) {
        return 1;
    }
    (void)fwrite(data, 1, n, fp);
    (void)fclose(fp);
    return 0;
}

/* Valid frames, written as raw bit files (one byte per bit) and structured files. */
static int write_seeds(const char *dir) {
    static const struct {
        uint32_t id;
        uint8_t flags;
        uint8_t len;
        const char *name;
    } frames[] = {
        {0x123, 0, 8, "classic-8"},
        {0x7FF, 0, 0, "classic-0"},
        {0x1ABCDE01, CAN_FLAG_EXT, 3, "ext-3"},
        {0x321, CAN_FLAG_RTR, 4, "remote"},
        {0x456, CAN_FLAG_FD, 12, "fd-12"},
        {0x1FFFFFFF, CAN_FLAG_FD | CAN_FLAG_EXT | CAN_FLAG_BRS | CAN_FLAG_ESI, 64, "fd-ext-64"},
        {0x000, 0, 8, "classic-zeros"},
    };
    for (size_t i = 0; i < sizeof(frames) / sizeof(frames[0]); i++) {
        can_frame_t f;
        memset(&f, 0, sizeof(f));
        f.id = frames[i].id;
        f.flags = frames[i].flags;
        f.len = frames[i].len;
        if (strcmp(frames[i].name, "classic-zeros") != 0 && (f.flags & CAN_FLAG_RTR) == 0U) {
            for (uint8_t k = 0; k < f.len; k++) {
                f.data[k] = (uint8_t)(0x11U * (k + 1U));
            }
        }
        can_bits_t w;
        if (can_encode_bits(&f, true, &w) != CL_OK) {
            return 1;
        }
        char name[128];
        (void)snprintf(name, sizeof(name), "raw-%s", frames[i].name);
        if (write_file(dir, name, w.bits, w.n) != 0) {
            return 1;
        }
        /* the same frame as a structured input with one flip at bit 20 */
        uint8_t s[80];
        size_t n = 0U;
        s[n++] = 0x80U;
        s[n++] = (uint8_t)(((f.flags & CAN_FLAG_EXT) != 0U ? 1U : 0U) |
                           ((f.flags & CAN_FLAG_RTR) != 0U ? 2U : 0U) |
                           ((f.flags & CAN_FLAG_FD) != 0U ? 4U : 0U) |
                           ((f.flags & CAN_FLAG_BRS) != 0U ? 8U : 0U) |
                           ((f.flags & CAN_FLAG_ESI) != 0U ? 16U : 0U));
        s[n++] = (uint8_t)f.id;
        s[n++] = (uint8_t)(f.id >> 8U);
        s[n++] = (uint8_t)(f.id >> 16U);
        s[n++] = (uint8_t)(f.id >> 24U);
        uint8_t dlc = 0U;
        (void)can_len_to_dlc(f.len, (f.flags & CAN_FLAG_FD) != 0U, &dlc);
        s[n++] = dlc;
        if ((f.flags & CAN_FLAG_RTR) == 0U) {
            for (uint8_t k = 0; k < f.len; k++) {
                s[n++] = f.data[k];
            }
        }
        (void)snprintf(name, sizeof(name), "struct-%s", frames[i].name);
        if (write_file(dir, name, s, n) != 0) {
            return 1;
        }
        s[n++] = 20U;
        s[n++] = 0U;
        (void)snprintf(name, sizeof(name), "struct-flip-%s", frames[i].name);
        if (write_file(dir, name, s, n) != 0) {
            return 1;
        }
    }
    return 0;
}

int main(int argc, char **argv) {
    if (argc == 2) {
        return replay_dir(argv[1]);
    }
    if (argc == 4 && strcmp(argv[1], "--seeded") == 0) {
        return run_seeded(strtoul(argv[2], NULL, 10), (uint32_t)strtoul(argv[3], NULL, 10));
    }
    if (argc == 3 && strcmp(argv[1], "--write-seeds") == 0) {
        return write_seeds(argv[2]);
    }
    (void)fprintf(stderr, "usage: fuzz_replay DIR | --seeded N SEED | --write-seeds DIR\n");
    return 64;
}
