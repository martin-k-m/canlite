#include <string.h>

#include "canlite/can.h"
#include "minitest.h"
#include "tests.h"

/* Turn an ASCII string into MSB-first bits, to feed the CRC. */
static size_t str_to_bits(const char *s, uint8_t *bits) {
    size_t n = 0;
    for (; *s != '\0'; s++) {
        for (int i = 7; i >= 0; i--) {
            bits[n] = (uint8_t)(((unsigned char)*s >> i) & 1U);
            n++;
        }
    }
    return n;
}

static void test_dlc_table(void) {
    static const uint8_t expect[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 12, 16, 20, 24, 32, 48, 64};
    for (uint8_t d = 0; d < 16; d++) {
        CHECK(can_dlc_to_len(d, true) == expect[d]);
        CHECK(can_dlc_to_len(d, false) == (d > 8 ? 8 : d));
    }
    CHECK(can_dlc_to_len(200, true) == 64);
    uint8_t dlc = 99;
    CHECK(can_len_to_dlc(12, true, &dlc) == CL_OK && dlc == 9);
    CHECK(can_len_to_dlc(64, true, &dlc) == CL_OK && dlc == 15);
    CHECK(can_len_to_dlc(9, true, &dlc) == CL_ERR_RANGE);
    CHECK(can_len_to_dlc(9, false, &dlc) == CL_ERR_RANGE);
    CHECK(can_len_to_dlc(8, false, &dlc) == CL_OK && dlc == 8);
    CHECK(can_len_to_dlc(1, true, NULL) == CL_ERR_ARG);
    uint8_t up = 0;
    CHECK(can_fd_round_up(0, &up) == CL_OK && up == 0);
    CHECK(can_fd_round_up(9, &up) == CL_OK && up == 12);
    CHECK(can_fd_round_up(13, &up) == CL_OK && up == 16);
    CHECK(can_fd_round_up(49, &up) == CL_OK && up == 64);
    CHECK(can_fd_round_up(65, &up) == CL_ERR_RANGE);
}

/* Published check values (the "123456789" test string, start value 0) from the
 * CRC catalogue: CRC-15/CAN = 0x059E, CRC-17/CAN-FD = 0x04F03,
 * CRC-21/CAN-FD = 0x0ED841. These do not come from this repo's own code. */
static void test_crc_catalogue_values(void) {
    uint8_t bits[128];
    size_t n = str_to_bits("123456789", bits);
    CHECK(n == 72);
    CHECK(can_crc_init(bits, n, 15, 0) == 0x059EU);
    CHECK(can_crc_init(bits, n, 17, 0) == 0x04F03U);
    CHECK(can_crc_init(bits, n, 21, 0) == 0x0ED841U);
    CHECK(can_crc(bits, n, 16) == 0U); /* unsupported width */
}

/* A second, independent way to compute CRC-15: polynomial long division. */
static uint32_t crc15_by_division(const uint8_t *bits, size_t n) {
    uint8_t work[CAN_BITS_MAX + 15];
    memcpy(work, bits, n);
    memset(&work[n], 0, 15);
    const uint32_t poly = 0x4599U | 0x8000U; /* with the x^15 term */
    for (size_t i = 0; i < n; i++) {
        if (work[i] != 0) {
            for (unsigned k = 0; k <= 15; k++) {
                work[i + k] ^= (uint8_t)((poly >> (15U - k)) & 1U);
            }
        }
    }
    uint32_t r = 0;
    for (size_t i = 0; i < 15; i++) {
        r = (r << 1U) | work[n + i];
    }
    return r;
}

static void test_crc15_matches_long_division(void) {
    uint32_t seed = 12345;
    for (int round = 0; round < 200; round++) {
        uint8_t bits[200];
        size_t n = 1 + (seed % 150);
        for (size_t i = 0; i < n; i++) {
            seed = seed * 1664525U + 1013904223U;
            bits[i] = (uint8_t)((seed >> 24) & 1U);
        }
        CHECK(can_crc(bits, n, 15) == crc15_by_division(bits, n));
    }
}

static void test_validate(void) {
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = 0x7FF;
    f.len = 8;
    CHECK(can_frame_validate(&f) == CL_OK);
    f.id = 0x800;
    CHECK(can_frame_validate(&f) == CL_ERR_RANGE);
    f.flags = CAN_FLAG_EXT;
    CHECK(can_frame_validate(&f) == CL_OK);
    f.id = 0x20000000;
    CHECK(can_frame_validate(&f) == CL_ERR_RANGE);
    f.id = 1;
    f.flags = CAN_FLAG_BRS; /* BRS without FD */
    CHECK(can_frame_validate(&f) == CL_ERR_RANGE);
    f.flags = CAN_FLAG_FD | CAN_FLAG_RTR; /* no FD remote frames */
    CHECK(can_frame_validate(&f) == CL_ERR_RANGE);
    f.flags = CAN_FLAG_FD;
    f.len = 9;
    CHECK(can_frame_validate(&f) == CL_ERR_RANGE);
    f.len = 12;
    CHECK(can_frame_validate(&f) == CL_OK);
    f.flags = 0x80;
    CHECK(can_frame_validate(&f) == CL_ERR_RANGE);
    CHECK(can_frame_validate(NULL) == CL_ERR_ARG);
}

static void fill(can_frame_t *f, uint32_t id, uint8_t flags, uint8_t len, uint8_t seed) {
    memset(f, 0, sizeof(*f));
    f->id = id;
    f->flags = flags;
    f->len = len;
    if ((flags & CAN_FLAG_RTR) == 0U) {
        for (uint8_t i = 0; i < len; i++) {
            f->data[i] = (uint8_t)(seed + i * 37U);
        }
    }
}

static void expect_roundtrip(const can_frame_t *f) {
    can_bits_t w;
    can_frame_t back;
    bool acked = true;
    for (int ack = 0; ack < 2; ack++) {
        cl_status_t st = can_encode_bits(f, ack != 0, &w);
        REQUIRE(st == CL_OK);
        REQUIRE(w.n > CAN_TAIL_BITS);
        REQUIRE(w.arb_end > 12 && w.arb_end < w.n);
        st = can_decode_bits(w.bits, w.n, &back, &acked);
        REQUIRE(st == CL_OK);
        CHECK(can_frame_equal(f, &back));
        CHECK(acked == (ack != 0));
    }
}

static void test_roundtrip_classic(void) {
    can_frame_t f;
    for (uint8_t len = 0; len <= 8; len++) {
        fill(&f, 0x123, 0, len, 0x11);
        expect_roundtrip(&f);
        fill(&f, 0x1ABCDE01, CAN_FLAG_EXT, len, 0xA5);
        expect_roundtrip(&f);
    }
    fill(&f, 0x7FF, 0, 8, 0xFF);
    expect_roundtrip(&f);
    fill(&f, 0x000, 0, 8, 0x00); /* many zeros: heavy stuffing */
    memset(f.data, 0, sizeof(f.data));
    expect_roundtrip(&f);
    memset(f.data, 0xFF, sizeof(f.data));
    expect_roundtrip(&f);
}

static void test_roundtrip_remote(void) {
    can_frame_t f;
    fill(&f, 0x321, CAN_FLAG_RTR, 4, 0);
    expect_roundtrip(&f);
    fill(&f, 0x00112233, CAN_FLAG_EXT | CAN_FLAG_RTR, 8, 0);
    expect_roundtrip(&f);
}

static void test_roundtrip_fd(void) {
    static const uint8_t lens[] = {0, 1, 8, 12, 16, 20, 24, 32, 48, 64};
    can_frame_t f;
    for (size_t i = 0; i < sizeof(lens); i++) {
        fill(&f, 0x456, CAN_FLAG_FD, lens[i], 0x5A);
        expect_roundtrip(&f);
        fill(&f, 0x1FFFFFFF, CAN_FLAG_FD | CAN_FLAG_EXT | CAN_FLAG_BRS | CAN_FLAG_ESI, lens[i],
             0x33);
        expect_roundtrip(&f);
    }
}

static void test_known_layout_base_frame(void) {
    /* id 0x555 (10101010101), no data. Worked out by hand in docs/DESIGN.md:
     * SOF=0, id bits, RTR=0, IDE=0, r0=0, DLC=0000 ... */
    can_frame_t f;
    fill(&f, 0x555, 0, 0, 0);
    can_bits_t w;
    REQUIRE(can_encode_bits(&f, false, &w) == CL_OK);
    static const uint8_t head[] = {0, 1, 0, 1, 0, 1, 0, 1, 0, 1, 0, 1, /* SOF + id 0x555 */
                                   0, 0, 0};                            /* RTR IDE r0 */
    CHECK(memcmp(w.bits, head, sizeof(head)) == 0);
    /* DLC 0000 follows r0=0: that makes 0,0,0,0,0,0,... five zeros after RTR IDE r0 D3: a stuff
     * bit (1) must appear after the 5th equal bit. */
    CHECK(w.bits[15] == 0 && w.bits[16] == 0 && w.bits[17] == 1);
    /* Tail: CRC delimiter, ACK slot (recessive, nobody acked), ACK delimiter, 7 EOF. */
    for (size_t i = w.n - CAN_TAIL_BITS; i < w.n; i++) {
        CHECK(w.bits[i] == 1);
    }
}

static void test_no_six_equal_bits_on_wire(void) {
    /* Stuffing property: no run of 6 equal bits from SOF to the end of the CRC. */
    can_frame_t f;
    for (int variant = 0; variant < 40; variant++) {
        uint8_t flags = (uint8_t)((variant & 1) ? CAN_FLAG_EXT : 0);
        if ((variant & 2) != 0) {
            flags |= CAN_FLAG_FD;
        }
        uint8_t len = (uint8_t)((flags & CAN_FLAG_FD) != 0U ? 64U : 8U);
        fill(&f, (variant & 1) ? 0x1FFFFFFFU : 0U, flags, len, 0);
        memset(f.data, (variant & 4) ? 0xFF : 0x00, sizeof(f.data));
        can_bits_t w;
        REQUIRE(can_encode_bits(&f, false, &w) == CL_OK);
        size_t run = 1;
        for (size_t i = 1; i < w.n - CAN_TAIL_BITS; i++) {
            run = (w.bits[i] == w.bits[i - 1]) ? run + 1 : 1;
            CHECK(run <= 5);
        }
    }
}

static void test_decode_rejects_damage(void) {
    can_frame_t f;
    fill(&f, 0x123, 0, 8, 0x42);
    can_bits_t w;
    REQUIRE(can_encode_bits(&f, true, &w) == CL_OK);
    can_frame_t out;

    /* Flip every single bit before the tail: must never decode to the same frame. */
    for (size_t i = 0; i < w.n; i++) {
        uint8_t copy[CAN_BITS_MAX] = {0};
        memcpy(copy, w.bits, w.n);
        copy[i] ^= 1U;
        cl_status_t st = can_decode_bits(copy, w.n, &out, NULL);
        if (i == w.n - CAN_TAIL_BITS + 1U) {
            CHECK(st == CL_OK); /* the ACK slot may be either value */
        } else if (st == CL_OK) {
            CHECK(!can_frame_equal(&f, &out));
        }
    }

    /* Specific error codes. */
    uint8_t copy[CAN_BITS_MAX] = {0};
    memcpy(copy, w.bits, w.n);
    copy[0] = 1; /* SOF recessive */
    CHECK(can_decode_bits(copy, w.n, &out, NULL) == CL_ERR_FORM);
    memcpy(copy, w.bits, w.n);
    CHECK(can_decode_bits(copy, w.n - 1, &out, NULL) != CL_OK);
    CHECK(can_decode_bits(copy, 5, &out, NULL) == CL_ERR_TRUNC);
    CHECK(can_decode_bits(copy, 0, &out, NULL) == CL_ERR_TRUNC);
    copy[3] = 7; /* not a bit */
    CHECK(can_decode_bits(copy, w.n, &out, NULL) == CL_ERR_ARG);
    CHECK(can_decode_bits(NULL, 10, &out, NULL) == CL_ERR_ARG);
    CHECK(can_decode_bits(w.bits, w.n, NULL, NULL) == CL_ERR_ARG);

    /* Six dominant bits in a row: stuff error. */
    const uint8_t six[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    CHECK(can_decode_bits(six, 8, &out, NULL) == CL_ERR_STUFF);

    /* Damage the CRC without breaking stuffing: find a flip that gives CL_ERR_CRC. */
    int saw_crc = 0;
    for (size_t i = 1; i < w.n - CAN_TAIL_BITS; i++) {
        memcpy(copy, w.bits, w.n);
        copy[i] ^= 1U;
        if (can_decode_bits(copy, w.n, &out, NULL) == CL_ERR_CRC) {
            saw_crc = 1;
        }
    }
    CHECK(saw_crc == 1);
}

static void test_encode_rejects_bad_frames(void) {
    can_frame_t f;
    can_bits_t w;
    fill(&f, 0x800, 0, 1, 0);
    CHECK(can_encode_bits(&f, false, &w) == CL_ERR_RANGE);
    CHECK(can_encode_bits(NULL, false, &w) == CL_ERR_ARG);
    fill(&f, 1, 0, 1, 0);
    CHECK(can_encode_bits(&f, false, NULL) == CL_ERR_ARG);
}

static void test_frame_equal(void) {
    can_frame_t a;
    can_frame_t b;
    fill(&a, 1, 0, 3, 9);
    b = a;
    CHECK(can_frame_equal(&a, &b));
    b.data[2] ^= 1U;
    CHECK(!can_frame_equal(&a, &b));
    b = a;
    b.id = 2;
    CHECK(!can_frame_equal(&a, &b));
    CHECK(!can_frame_equal(&a, NULL));
    /* remote frames compare without looking at data */
    fill(&a, 1, CAN_FLAG_RTR, 3, 0);
    b = a;
    b.data[0] = 99;
    CHECK(can_frame_equal(&a, &b));
}

void run_can_tests(void) {
    RUN(test_dlc_table);
    RUN(test_crc_catalogue_values);
    RUN(test_crc15_matches_long_division);
    RUN(test_validate);
    RUN(test_roundtrip_classic);
    RUN(test_roundtrip_remote);
    RUN(test_roundtrip_fd);
    RUN(test_known_layout_base_frame);
    RUN(test_no_six_equal_bits_on_wire);
    RUN(test_decode_rejects_damage);
    RUN(test_encode_rejects_bad_frames);
    RUN(test_frame_equal);
}
