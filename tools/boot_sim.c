/* Cut the power at every flash step of a firmware update, and damage every frame of
 * the transfer, on the host. The update travels from a tester node to the device
 * node over this repo's CAN bus model and ISO-TP, into the real bootloader code
 * (boot/), which writes to the flash model (models/nor_model.c).
 *
 *   boot_sim power SCENARIO SIZE [SHARD SHARDS]   one power cut, every step and byte
 *   boot_sim pairs SCENARIO SIZE [SHARD SHARDS]   a second cut during the recovery
 *   boot_sim transfer SIZE [SHARD SHARDS]         damaged, cut short, replayed, reordered
 *
 * Prints one JSON object. tools/boot_check.py runs it, adds the shards together and
 * runs it again on copies of the code with bugs planted in them.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "boot.h"
#include "canlite/can_bus.h"
#include "canlite/isotp.h"
#include "nor_model.h"

#define ID_TESTER 0x7E0U
#define ID_DEVICE 0x7E8U
#define IMAGE_MAX 32768U
#define STEPS_MAX 1024U
#define FRAMES_MAX 8192U
#define ANSWER_WAIT_MS 1500U
#define RESETS_MAX 10U

typedef struct {
    bool erase;
    uint32_t addr;
    uint32_t len;
} step_t;

/* The part of the world that keeps its state without power, and the switch. */
typedef struct {
    uint8_t mem[BOOT_FLASH_SIZE];
    nor_model_t nor;
    boot_flash_t inner;
    uint32_t steps;
    step_t log[STEPS_MAX];
} device_t;

static device_t dev;
static boot_flash_t flash;

/* ------------------------------------------------------------------ flash */

static void note_step(bool erase, uint32_t addr, size_t len) {
    if (dev.steps < STEPS_MAX) {
        dev.log[dev.steps] = (step_t){erase, addr, (uint32_t)len};
    }
}

static cl_status_t dev_read(void *ctx, uint32_t addr, uint8_t *buf, size_t len) {
    return dev.inner.read(ctx, addr, buf, len);
}

static cl_status_t dev_erase(void *ctx, uint32_t addr) {
    note_step(true, addr, BOOT_SECTOR);
    return dev.inner.erase(ctx, addr);
}

static cl_status_t dev_program(void *ctx, uint32_t addr, const uint8_t *data, size_t len) {
    note_step(false, addr, len);
    return dev.inner.program(ctx, addr, data, len);
}

/* Power comes back: the RAM is new, the flash is what it was. */
static void power_on(uint32_t cut_at, uint32_t tear) {
    nor_model_init(&dev.nor, dev.mem, sizeof(dev.mem), &dev.steps);
    dev.steps = 0U;
    dev.nor.cut_at = cut_at;
    dev.nor.tear = tear;
    dev.inner = nor_model_flash(&dev.nor);
    flash = (boot_flash_t){&dev.nor, dev_read, dev_erase, dev_program};
}

/* ----------------------------------------------------------------- images */

/* Every byte of an image follows from its version, so a copy can be checked. The
 * first byte says how the pretend firmware behaves: G works, H hangs. */
static uint8_t body_byte(uint32_t version, bool good, uint32_t i) {
    if (i == 0U) {
        return good ? (uint8_t)'G' : (uint8_t)'H';
    }
    uint32_t x = version * 2654435761U + i * 40503U;
    x ^= x >> 13U;
    x *= 1274126177U;
    return (uint8_t)(x >> 16U);
}

static size_t make_image(uint8_t *out, uint32_t version, bool good, uint32_t size) {
    for (uint32_t i = 0; i < size; i++) {
        out[BOOT_HEADER_LEN + i] = body_byte(version, good, i);
    }
    boot_put32(&out[0], BOOT_IMAGE_MAGIC);
    boot_put32(&out[4], version);
    boot_put32(&out[8], size);
    boot_put32(&out[12], boot_crc32(0U, &out[BOOT_HEADER_LEN], size));
    boot_put32(&out[16], boot_crc32(0U, out, 16U));
    return BOOT_HEADER_LEN + size;
}

/* Looks at the flash from outside, not through the code under test. Returns the
 * version if the slot holds a complete image, 0 if not. */
static uint32_t slot_content(uint8_t slot, uint32_t size, bool *good) {
    static uint8_t want[BOOT_HEADER_LEN + IMAGE_MAX];
    *good = false;
    if (slot > 1U) {
        return 0U; /* a damaged record can name a slot that does not exist */
    }
    const uint8_t *have = &dev.mem[BOOT_SLOT_ADDR(slot)];
    const uint32_t version = boot_get32(&have[4]);
    *good = have[BOOT_HEADER_LEN] == (uint8_t)'G';
    const size_t len = make_image(want, version, *good, size);
    return (memcmp(have, want, len) == 0) ? version : 0U;
}

/* -------------------------------------------------------------- the tester */

typedef enum {
    F_NONE,
    F_FRAME_DROP,
    F_FRAME_TWICE,
    F_FRAME_SWAP,
    F_FRAME_FLIP, /* one bit, after the CAN CRC: as if a gateway damaged it */
    F_FRAME_STOP, /* the tester disappears */
    F_BLOCK_SKIP,
    F_BLOCK_TWICE,
    F_BLOCK_SWAP,
    F_BLOCK_STOP, /* no more blocks, but asks to finish */
    F_KINDS
} fault_t;

static const char *const fault_name[F_KINDS] = {
    "none",         "frame lost",    "frame sent twice", "two frames swapped", "bit flipped",
    "tester stops", "block skipped", "block sent twice", "blocks swapped",     "finish early"};

typedef struct {
    can_bus_t bus;
    int tester_node, device_node;
    isotp_t tester, device;
    uint8_t tester_rx[64], device_rx[BOOT_REQUEST_MAX];
    uint8_t answer[BOOT_RESPONSE_MAX];
    boot_update_t update;
    uint32_t now;
    fault_t fault;
    uint32_t fault_at;
    uint32_t frames; /* sent by the tester */
    bool stopped;
    bool holding;
    uint32_t held_at;
    can_frame_t held;
} link_t;

static link_t lk;
static can_frame_t recorded[FRAMES_MAX];
static uint32_t recorded_n;
static bool recording;

static void link_open(fault_t fault, uint32_t at) {
    memset(&lk, 0, sizeof(lk));
    lk.fault = fault;
    lk.fault_at = at;
    (void)can_bus_init(&lk.bus, 500000U);
    lk.tester_node = can_bus_add_node(&lk.bus, false);
    lk.device_node = can_bus_add_node(&lk.bus, false);
    isotp_cfg_t cfg = {.tx_id = ID_TESTER, .rx_id = ID_DEVICE, .frame_len = 8U, .pad_byte = 0xCCU};
    (void)isotp_init(&lk.tester, &cfg, lk.tester_rx, sizeof(lk.tester_rx));
    cfg.tx_id = ID_DEVICE;
    cfg.rx_id = ID_TESTER;
    cfg.block_size = 8U;
    (void)isotp_init(&lk.device, &cfg, lk.device_rx, sizeof(lk.device_rx));
    boot_update_init(&lk.update, &flash);
}

static void put(const can_frame_t *f) {
    (void)can_bus_send(&lk.bus, lk.tester_node, f);
    (void)can_bus_run(&lk.bus, 16U);
}

/* One frame leaves the tester. This is where frame faults happen. */
static void tester_frame(can_frame_t *f) {
    const uint32_t n = lk.frames++;
    if (recording && recorded_n < FRAMES_MAX) {
        recorded[recorded_n++] = *f;
    }
    const bool here = (n == lk.fault_at);
    if (lk.fault == F_FRAME_STOP && n >= lk.fault_at) {
        lk.stopped = true;
        return;
    }
    if (here && lk.fault == F_FRAME_DROP) {
        return;
    }
    if (here && lk.fault == F_FRAME_SWAP) {
        lk.held = *f;
        lk.holding = true;
        lk.held_at = lk.now;
        return;
    }
    if (here && lk.fault == F_FRAME_FLIP) {
        const uint32_t bit = (n * 7919U) % (8U * f->len);
        f->data[bit / 8U] ^= (uint8_t)(1U << (bit % 8U));
    }
    put(f);
    if (here && lk.fault == F_FRAME_TWICE) {
        put(f);
    }
    if (lk.holding) {
        lk.holding = false;
        put(&lk.held);
    }
}

/* The device's main loop, once: frames in, requests handled, frames out. */
static void device_turn(void) {
    can_frame_t f;
    while (can_bus_recv(&lk.bus, lk.device_node, &f) == CL_OK) {
        (void)isotp_on_frame(&lk.device, &f, lk.now);
        const uint8_t *req;
        size_t len;
        if (isotp_rx_take(&lk.device, &req, &len) == CL_OK) {
            const size_t n = boot_update_handle(&lk.update, req, len, lk.answer);
            isotp_rx_release(&lk.device);
            if (dev.nor.dead) {
                return;
            }
            if (n > 0U) {
                (void)isotp_send(&lk.device, lk.answer, n, lk.now);
            }
        }
    }
    while (isotp_poll(&lk.device, lk.now, &f) == CL_OK) {
        (void)can_bus_send(&lk.bus, lk.device_node, &f);
        (void)can_bus_run(&lk.bus, 16U);
    }
}

/* Send a request and wait for the answer. false: refused, no answer, or power cut. */
static bool ask(const uint8_t *req, size_t len) {
    const uint32_t start = lk.now;
    if (isotp_send(&lk.tester, req, len, lk.now) != CL_OK) {
        return false;
    }
    while (lk.now - start < ANSWER_WAIT_MS && !lk.stopped) {
        can_frame_t f;
        for (unsigned i = 0; i < 8U && isotp_poll(&lk.tester, lk.now, &f) == CL_OK; i++) {
            tester_frame(&f);
        }
        if (lk.holding && lk.now - lk.held_at > 20U) {
            lk.holding = false; /* nothing followed it: it is only late */
            put(&lk.held);
        }
        device_turn();
        if (dev.nor.dead) {
            return false;
        }
        while (can_bus_recv(&lk.bus, lk.tester_node, &f) == CL_OK) {
            (void)isotp_on_frame(&lk.tester, &f, lk.now);
        }
        const uint8_t *got;
        size_t got_len;
        if (isotp_rx_take(&lk.tester, &got, &got_len) == CL_OK) {
            const bool yes = got[0] == (uint8_t)(req[0] + 0x40U);
            isotp_rx_release(&lk.tester);
            return yes;
        }
        lk.now++;
    }
    return false;
}

static bool send_block(const uint8_t *image, size_t len, uint32_t block) {
    uint8_t req[BOOT_REQUEST_MAX];
    const size_t off = (size_t)block * BOOT_PAGE;
    const size_t n = (len - off < BOOT_PAGE) ? len - off : BOOT_PAGE;
    req[0] = 0x36U;
    req[1] = (uint8_t)(block + 1U);
    memcpy(&req[2], &image[off], n);
    return ask(req, 2U + n);
}

/* The whole update. true if the device said yes to the switch. */
static bool run_update(const uint8_t *image, size_t len, fault_t fault, uint32_t at) {
    link_open(fault, at);
    uint8_t req[1U + BOOT_HEADER_LEN] = {0x34U};
    memcpy(&req[1], image, BOOT_HEADER_LEN);
    if (!ask(req, sizeof(req))) {
        return false;
    }
    const uint32_t blocks = (uint32_t)((len + BOOT_PAGE - 1U) / BOOT_PAGE);
    for (uint32_t b = 0; b < blocks; b++) {
        if (b == at && fault == F_BLOCK_STOP) {
            break;
        }
        if (b == at && fault == F_BLOCK_SKIP) {
            continue;
        }
        if (b == at && fault == F_BLOCK_SWAP && b + 1U < blocks) {
            /* This tester does not listen to refusals: the device must cope alone. */
            (void)send_block(image, len, b + 1U);
            (void)send_block(image, len, b);
            b++;
            continue;
        }
        const bool ok = send_block(image, len, b);
        if (!ok && (fault == F_NONE || lk.stopped || dev.nor.dead)) {
            return false;
        }
        if (b == at && fault == F_BLOCK_TWICE) {
            (void)send_block(image, len, b);
        }
    }
    const uint8_t finish[1] = {0x37U};
    return ask(finish, sizeof(finish));
}

/* ------------------------------------------------------------ the device */

#define RUN_NOTHING 0 /* waits in the bootloader */
#define RUN_CUT (-1)
#define RUN_HANGS (-2) /* resets for ever */

static uint32_t damaged_starts; /* times the bootloader started an incomplete image */

/* Reset until something works: the bootloader picks, the pretend firmware confirms
 * or hangs, and the watchdog resets a device that hangs. Returns the version that
 * works, or one of the codes above. */
static int run_device(uint32_t size) {
    for (unsigned reset = 0; reset < RESETS_MAX; reset++) {
        uint8_t slot = BOOT_NO_SLOT;
        const cl_status_t st = boot_select(&flash, &slot);
        if (dev.nor.dead) {
            return RUN_CUT;
        }
        if (st != CL_OK) {
            return RUN_NOTHING;
        }
        bool good;
        const uint32_t version = slot_content(slot, size, &good);
        if (version == 0U) {
            damaged_starts++; /* it could do anything; here it hangs */
        } else if (good) {
            (void)boot_confirm(&flash, slot);
            return dev.nor.dead ? RUN_CUT : (int)version;
        }
    }
    return RUN_HANGS;
}

/* --------------------------------------------------------------- one story */

typedef struct {
    const char *name;
    uint32_t before; /* updates done before the story: 0 = blank flash */
    bool good;       /* does the new image work? */
} scenario_t;

static const scenario_t scenarios[] = {
    {"good", 1U, true},   /* version 1 in slot 0, a good version 2 arrives */
    {"hangs", 1U, false}, /* the same, but version 2 never confirms */
    {"back", 2U, true},   /* version 2 in slot 1, version 3 goes to slot 0 */
    {"first", 0U, true},  /* nothing installed yet */
};

typedef struct {
    uint32_t cases, old_runs, new_runs, waits;
    uint32_t bricked;       /* no working image runs although there was one */
    uint32_t wrong_version; /* a working image runs, but neither the old nor the new one */
    uint32_t damaged;       /* an image that is not complete was started */
    uint32_t bad_switch;    /* the record names an image that is not complete */
    uint32_t lost;          /* the device said yes to a good image, then dropped it */
    uint32_t stuck;         /* the next update does not work */
    uint32_t misuse;        /* flash rules broken */
    uint32_t wrong_accept;  /* transfer: said yes to something that was not the image */
} tally_t;

static uint8_t start_mem[BOOT_FLASH_SIZE];
static uint8_t image[BOOT_HEADER_LEN + IMAGE_MAX];
static uint8_t next_image[BOOT_HEADER_LEN + IMAGE_MAX];

static void set_up(const scenario_t *s, uint32_t size) {
    memset(dev.mem, 0xFF, sizeof(dev.mem));
    power_on(NOR_NEVER, 0U);
    for (uint32_t v = 1U; v <= s->before; v++) {
        const size_t len = make_image(image, v, true, size);
        if (!run_update(image, len, F_NONE, 0U) || run_device(size) != (int)v) {
            (void)fprintf(stderr, "cannot set up scenario %s\n", s->name);
            exit(2);
        }
    }
    memcpy(start_mem, dev.mem, sizeof(start_mem));
}

/* Whenever the power goes, a record on trial must name a complete image. */
static bool switch_is_sound(uint32_t size) {
    boot_record_t r;
    bool good;
    power_on(NOR_NEVER, 0U);
    return boot_record_load(&flash, &r) != CL_OK || slot_content(r.slot, size, &good) != 0U;
}

/* Did the device end up well? Then: can it still be updated? */
static void judge(const scenario_t *s, uint32_t size, bool said_yes, int runs, tally_t *t) {
    const uint32_t old = s->before;
    const uint32_t fresh = s->before + 1U;
    t->damaged += (damaged_starts > 0U) ? 1U : 0U;
    damaged_starts = 0U;
    const bool runs_new = s->good && runs == (int)fresh;
    if (runs_new) {
        t->new_runs++;
    } else if (old > 0U && runs == (int)old) {
        t->old_runs++;
        t->lost += (said_yes && s->good) ? 1U : 0U;
    } else if (old == 0U && runs == RUN_NOTHING) {
        t->waits++;
    } else if (runs > 0) {
        t->wrong_version++;
    } else {
        t->bricked++;
        return;
    }
    t->misuse += dev.nor.misuse;
    const uint32_t v = (uint32_t)runs + 1U;
    const size_t len = make_image(next_image, v, true, size);
    if (!run_update(next_image, len, F_NONE, 0U) || run_device(size) != (int)v) {
        t->stuck++;
    }
    t->misuse += dev.nor.misuse;
}

/* The tears to try at one step. Programs: after every byte. Erases: every 256 bytes.
 * Both: also 8 random patterns of bits. */
static uint32_t tear_count(const step_t *st) {
    return (st->erase ? 17U : st->len + 1U) + 8U;
}
static uint32_t tear_value(const step_t *st, uint32_t i) {
    const uint32_t in_order = st->erase ? 17U : st->len + 1U;
    if (i >= in_order) {
        return NOR_TEAR_RANDOM | (i - in_order + 1U);
    }
    return st->erase ? i * 256U : i;
}

static const char *step_kind(const step_t *st) {
    if (st->addr < BOOT_SLOT_ADDR(0U)) {
        return st->erase ? "erase record" : "write record";
    }
    return st->erase ? "erase slot" : "write slot";
}

static void add(tally_t *a, const tally_t *b) {
    a->cases += b->cases;
    a->old_runs += b->old_runs;
    a->new_runs += b->new_runs;
    a->waits += b->waits;
    a->bricked += b->bricked;
    a->wrong_version += b->wrong_version;
    a->damaged += b->damaged;
    a->bad_switch += b->bad_switch;
    a->lost += b->lost;
    a->stuck += b->stuck;
    a->misuse += b->misuse;
    a->wrong_accept += b->wrong_accept;
}

static void print_tally(const tally_t *t) {
    printf("\"cases\": %u, \"old runs\": %u, \"new runs\": %u, \"waits for first image\": %u, "
           "\"bricked\": %u, \"wrong version runs\": %u, \"damaged image started\": %u, \"bad "
           "switch\": %u, \"lost update\": "
           "%u, \"stuck\": %u, "
           "\"flash misuse\": %u, \"wrong image accepted\": %u",
           t->cases, t->old_runs, t->new_runs, t->waits, t->bricked, t->wrong_version, t->damaged,
           t->bad_switch, t->lost, t->stuck, t->misuse, t->wrong_accept);
}

/* The update and the starts after it, with a cut. Returns what runs, or RUN_CUT. */
static int story(const scenario_t *s, uint32_t size, uint32_t cut_at, uint32_t tear,
                 bool *said_yes) {
    memcpy(dev.mem, start_mem, sizeof(dev.mem));
    power_on(cut_at, tear);
    const size_t len = make_image(image, s->before + 1U, s->good, size);
    *said_yes = run_update(image, len, F_NONE, 0U);
    return dev.nor.dead ? RUN_CUT : run_device(size);
}

/* After a cut: start, and send the update again if the old image still runs. */
static int recover(const scenario_t *s, uint32_t size, uint32_t cut_at, uint32_t tear) {
    power_on(cut_at, tear);
    const int runs = run_device(size);
    if (runs == RUN_CUT || runs > (int)s->before) {
        return runs;
    }
    const size_t len = make_image(image, s->before + 1U, s->good, size);
    (void)run_update(image, len, F_NONE, 0U);
    return dev.nor.dead ? RUN_CUT : run_device(size);
}

static int sweep(const scenario_t *s, uint32_t size, bool pairs, uint32_t shard, uint32_t shards) {
    static step_t log[STEPS_MAX];
    static step_t log2[STEPS_MAX];
    static uint8_t after_cut[BOOT_FLASH_SIZE];
    bool said_yes;
    set_up(s, size);

    /* Once without a cut, to learn the steps. */
    const int plain = story(s, size, NOR_NEVER, 0U, &said_yes);
    const uint32_t steps = dev.steps;
    if (steps > STEPS_MAX) {
        return 2;
    }
    memcpy(log, dev.log, sizeof(log));

    tally_t all = {0};
    uint32_t number = 0U;
    printf("{\"scenario\": \"%s\", \"size\": %u, \"steps\": %u, \"runs without a cut\": %d, "
           "\"per step\": [",
           s->name, size, steps, plain);
    for (uint32_t c = 0; c < steps; c++) {
        tally_t t = {0};
        const uint32_t tears = tear_count(&log[c]);
        for (uint32_t i = 0; i < tears; i++) {
            /* For pairs: nothing done, half done, one random pattern. */
            if (pairs && i != 0U && i != (tears - 8U) / 2U && i != tears - 1U) {
                continue;
            }
            if (number++ % shards != shard) {
                continue;
            }
            (void)story(s, size, c, tear_value(&log[c], i), &said_yes);
            if (!pairs) {
                t.cases++;
                t.bad_switch += switch_is_sound(size) ? 0U : 1U;
                power_on(NOR_NEVER, 0U);
                judge(s, size, said_yes, run_device(size), &t);
                continue;
            }
            /* The recovery is: start, then try the update again. Cut that too. */
            memcpy(after_cut, dev.mem, sizeof(after_cut));
            (void)recover(s, size, NOR_NEVER, 0U);
            const uint32_t steps2 = dev.steps;
            memcpy(log2, dev.log, sizeof(log2));
            for (uint32_t c2 = 0; c2 < steps2; c2++) {
                const uint32_t tears2 = tear_count(&log2[c2]);
                const uint32_t pick[3] = {0U, (tears2 - 8U) / 2U, tears2 - 1U};
                for (unsigned k = 0; k < 3U; k++) {
                    memcpy(dev.mem, after_cut, sizeof(dev.mem));
                    (void)recover(s, size, c2, tear_value(&log2[c2], pick[k]));
                    t.cases++;
                    t.bad_switch += switch_is_sound(size) ? 0U : 1U;
                    power_on(NOR_NEVER, 0U);
                    judge(s, size, false, run_device(size), &t);
                }
            }
        }
        printf("%s\n  {\"kind\": \"%s\", \"bytes\": %u, ", (c == 0U) ? "" : ",", step_kind(&log[c]),
               log[c].len);
        print_tally(&t);
        printf("}");
        add(&all, &t);
    }
    printf("],\n ");
    print_tally(&all);
    printf("}\n");
    return 0;
}

/* --------------------------------------------------------- bad transfers */

static int transfers(uint32_t size, uint32_t shard, uint32_t shards) {
    const scenario_t *s = &scenarios[0];
    set_up(s, size);
    const size_t len = make_image(image, 2U, true, size);
    power_on(NOR_NEVER, 0U);
    recording = true;
    const bool plain = run_update(image, len, F_NONE, 0U);
    recording = false;
    const uint32_t frames = lk.frames;
    const uint32_t blocks = (uint32_t)((len + BOOT_PAGE - 1U) / BOOT_PAGE);

    uint32_t number = 0U;
    printf("{\"size\": %u, \"frames\": %u, \"blocks\": %u, \"runs without a fault\": %d, "
           "\"faults\": [",
           size, frames, blocks, plain ? run_device(size) : 0);
    for (int kind = F_FRAME_DROP; kind < F_KINDS; kind++) {
        uint32_t cases = (kind <= F_FRAME_STOP) ? frames : blocks;
        cases -= (kind == F_BLOCK_SWAP) ? 1U : 0U; /* the last block has no partner */
        tally_t t = {0};
        for (uint32_t at = 0; at < cases; at++) {
            if (number++ % shards != shard) {
                continue;
            }
            memcpy(dev.mem, start_mem, sizeof(dev.mem));
            power_on(NOR_NEVER, 0U);
            (void)make_image(image, 2U, true, size);
            const bool yes = run_update(image, len, (fault_t)kind, at);
            t.cases++;
            bool good;
            /* It may say yes only if the free slot holds exactly the image. */
            t.wrong_accept += (yes && slot_content(1U, size, &good) != 2U) ? 1U : 0U;
            t.bad_switch += switch_is_sound(size) ? 0U : 1U;
            judge(s, size, yes, run_device(size), &t);
        }
        printf("%s\n  {\"fault\": \"%s\", ", (kind == F_FRAME_DROP) ? "" : ",", fault_name[kind]);
        print_tally(&t);
        printf("}");
    }

    /* Replay: version 2 runs. Then someone plays back a recording of the frames that
     * installed it, and a tester offers versions 1 and 2 again. No flash step allowed. */
    memcpy(dev.mem, start_mem, sizeof(dev.mem));
    power_on(NOR_NEVER, 0U);
    (void)make_image(image, 2U, true, size);
    const bool installed = run_update(image, len, F_NONE, 0U) && run_device(size) == 2;
    power_on(NOR_NEVER, 0U);
    link_open(F_NONE, 0U);
    for (uint32_t i = 0; i < recorded_n; i++) {
        put(&recorded[i]);
        device_turn();
        lk.now++;
    }
    const uint32_t steps_replay = dev.steps;
    bool refused = true;
    for (uint32_t v = 1U; v <= 2U; v++) {
        (void)make_image(image, v, true, size);
        refused = !run_update(image, len, F_NONE, 0U) && refused;
    }
    printf("],\n \"replay\": {\"frames played back\": %u, \"flash steps\": %u, "
           "\"old versions refused\": %s, \"flash steps for old versions\": %u, \"runs\": %d}}\n",
           recorded_n, steps_replay, (installed && refused) ? "true" : "false",
           dev.steps - steps_replay, run_device(size));
    return 0;
}

/* ------------------------------------------------------------------- main */

static uint32_t number_arg(int argc, char **argv, int i, uint32_t fallback) {
    return (i < argc) ? (uint32_t)strtoul(argv[i], NULL, 10) : fallback;
}

int main(int argc, char **argv) {
    if (argc >= 3 && strcmp(argv[1], "transfer") == 0) {
        const uint32_t size = number_arg(argc, argv, 2, 0U);
        const uint32_t shards = number_arg(argc, argv, 4, 1U);
        if (size > 0U && size <= IMAGE_MAX && shards > 0U) {
            return transfers(size, number_arg(argc, argv, 3, 0U), shards);
        }
    }
    if (argc >= 4 && (strcmp(argv[1], "power") == 0 || strcmp(argv[1], "pairs") == 0)) {
        const uint32_t size = number_arg(argc, argv, 3, 0U);
        const uint32_t shards = number_arg(argc, argv, 5, 1U);
        for (size_t i = 0; i < sizeof(scenarios) / sizeof(scenarios[0]); i++) {
            if (strcmp(argv[2], scenarios[i].name) == 0 && size > 0U && size <= IMAGE_MAX &&
                shards > 0U) {
                return sweep(&scenarios[i], size, strcmp(argv[1], "pairs") == 0,
                             number_arg(argc, argv, 4, 0U), shards);
            }
        }
    }
    (void)fprintf(stderr, "usage: boot_sim power|pairs good|hangs|back|first SIZE [SHARD SHARDS]\n"
                          "       boot_sim transfer SIZE [SHARD SHARDS]\n");
    return 2;
}
