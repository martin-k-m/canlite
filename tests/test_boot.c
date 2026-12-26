/* The bootloader core on the flash model. The big sweeps are in tools/boot_sim.c. */
#include <string.h>

#include "boot.h"
#include "minitest.h"
#include "nor_model.h"
#include "tests.h"

static uint8_t mem[BOOT_FLASH_SIZE];
static nor_model_t nor;
static uint32_t steps;
static boot_flash_t fl;
static boot_update_t up;
static uint8_t resp[BOOT_RESPONSE_MAX];

static void blank(void) {
    memset(mem, 0xFF, sizeof(mem));
    steps = 0U;
    nor_model_init(&nor, mem, sizeof(mem), &steps);
    fl = nor_model_flash(&nor);
    boot_update_init(&up, &fl);
}

static void header(uint8_t *out, uint32_t version, const uint8_t *body, uint32_t size) {
    boot_put32(&out[0], BOOT_IMAGE_MAGIC);
    boot_put32(&out[4], version);
    boot_put32(&out[8], size);
    boot_put32(&out[12], boot_crc32(0U, body, size));
    boot_put32(&out[16], boot_crc32(0U, out, 16U));
}

/* The refusal code, or 0 for a yes. */
static uint8_t ask(const uint8_t *req, size_t len) {
    (void)boot_update_handle(&up, req, len, resp);
    return (resp[0] == 0x7FU) ? resp[2] : 0U;
}

static uint8_t start(uint32_t version) {
    static const uint8_t body[4] = {1U, 2U, 3U, 4U};
    uint8_t req[1U + BOOT_HEADER_LEN] = {0x34U};
    header(&req[1], version, body, sizeof(body));
    return ask(req, sizeof(req));
}

/* A 4-byte image: one block. */
static uint8_t install(uint32_t version) {
    static const uint8_t body[4] = {1U, 2U, 3U, 4U};
    uint8_t req[2U + BOOT_HEADER_LEN + 4U] = {0x36U, 1U};
    const uint8_t finish[1] = {0x37U};
    const uint8_t no = start(version);
    if (no != 0U) {
        return no;
    }
    header(&req[2], version, body, sizeof(body));
    memcpy(&req[2U + BOOT_HEADER_LEN], body, sizeof(body));
    CHECK(ask(req, sizeof(req)) == 0U);
    return ask(finish, 1U);
}

static cl_status_t confirm(uint8_t running) {
    return boot_confirm(&fl, running);
}

static void test_crc32_published_check_value(void) {
    const uint8_t *text = (const uint8_t *)"123456789";
    CHECK(boot_crc32(0U, text, 9U) == 0xCBF43926U);
    CHECK(boot_crc32(boot_crc32(0U, text, 4U), &text[4], 5U) == 0xCBF43926U);
}

static void test_nor_model_flash_rules(void) {
    uint8_t b = 0x0FU;
    blank();
    CHECK(fl.program(fl.ctx, 10U, &b, 1U) == CL_OK);
    CHECK(mem[10] == 0x0FU && nor.misuse == 0U);
    b = 0xF1U; /* wants bits back that are 0 already */
    CHECK(fl.program(fl.ctx, 10U, &b, 1U) == CL_OK);
    CHECK(mem[10] == 0x01U && nor.misuse == 1U);
    const uint8_t two[2] = {0U, 0U};
    CHECK(fl.program(fl.ctx, 255U, two, 2U) == CL_ERR_RANGE); /* over a page end */
    CHECK(fl.erase(fl.ctx, 100U) == CL_ERR_RANGE);
    CHECK(fl.erase(fl.ctx, 0U) == CL_OK);
    CHECK(mem[10] == 0xFFU);
}

static void test_nor_model_power_cut(void) {
    const uint8_t data[4] = {0U, 0U, 0U, 0U};
    uint8_t b;
    blank();
    nor.cut_at = 1U;
    nor.tear = 3U;
    CHECK(fl.program(fl.ctx, 0U, data, 4U) == CL_OK);
    CHECK(fl.program(fl.ctx, 256U, data, 4U) == CL_ERR_DEVICE);
    CHECK(mem[258] == 0U && mem[259] == 0xFFU); /* three bytes, not the fourth */
    CHECK(fl.program(fl.ctx, 512U, data, 4U) == CL_ERR_DEVICE && mem[512] == 0xFFU);
    CHECK(fl.erase(fl.ctx, 0U) == CL_ERR_DEVICE && mem[0] == 0U);
    CHECK(fl.read(fl.ctx, 0U, &b, 1U) == CL_ERR_DEVICE);
}

static void test_boot_new_image_is_on_trial_until_confirmed(void) {
    uint8_t slot = 9U;
    boot_record_t r;
    blank();
    CHECK(boot_select(&fl, &slot) == CL_ERR_STATE); /* blank: nothing to start */
    CHECK(install(1U) == 0U);
    CHECK(boot_select(&fl, &slot) == CL_OK && slot == 0U);
    CHECK(confirm(slot) == CL_OK);
    CHECK(install(2U) == 0U);
    CHECK(boot_select(&fl, &slot) == CL_OK && slot == 1U);
    CHECK(boot_record_load(&fl, &r) == CL_OK);
    CHECK(!r.confirmed && r.tries == BOOT_TRIES - 1U && r.prev == 0U);
    CHECK(confirm(slot) == CL_OK);
    const uint32_t before = steps;
    CHECK(confirm(slot) == CL_OK && boot_select(&fl, &slot) == CL_OK && slot == 1U);
    CHECK(steps == before); /* a normal start does not wear the flash */
    CHECK(nor.misuse == 0U);
}

static void test_boot_rolls_back_after_three_tries(void) {
    uint8_t slot = 9U;
    blank();
    CHECK(install(1U) == 0U && boot_select(&fl, &slot) == CL_OK && confirm(slot) == CL_OK);
    CHECK(install(2U) == 0U);
    for (unsigned i = 0; i < BOOT_TRIES; i++) {
        CHECK(boot_select(&fl, &slot) == CL_OK && slot == 1U);
    }
    CHECK(boot_select(&fl, &slot) == CL_OK && slot == 0U);
    CHECK(boot_select(&fl, &slot) == CL_OK && slot == 0U);
    CHECK(install(2U) == 0U); /* it may be tried again */
}

/* One record sector is broken: it cannot be erased any more. */
static uint32_t broken_sector;

static cl_status_t broken_erase(void *ctx, uint32_t addr) {
    return (addr == broken_sector) ? CL_ERR_DEVICE : fl.erase(ctx, addr);
}

/* Both images are good. A record that cannot be written must not stop the device: it starts the
 * old image. */
static void test_boot_broken_record_sector_starts_the_old_image(void) {
    boot_flash_t broken;
    boot_header_t h;
    for (unsigned used_up = 0; used_up < 2U; used_up++) {
        for (unsigned sector = 0; sector < 2U; sector++) {
            uint8_t slot = 9U;
            blank();
            CHECK(install(1U) == 0U && boot_select(&fl, &slot) == CL_OK);
            CHECK(confirm(slot) == CL_OK && install(2U) == 0U);
            for (unsigned i = 0; used_up == 1U && i < BOOT_TRIES; i++) {
                CHECK(boot_select(&fl, &slot) == CL_OK && slot == 1U);
            }
            broken = fl;
            broken.erase = broken_erase;
            broken_sector = BOOT_RECORD_ADDR(sector);
            for (unsigned i = 0; i < 6U; i++) {
                CHECK(boot_select(&broken, &slot) == CL_OK);
            }
            CHECK(slot == 0U);
            /* The flash works again. The old image runs, so it must not confirm the new one. */
            const uint32_t before = steps;
            CHECK(confirm(slot) == CL_OK && steps == before);
            CHECK(boot_image_check(&fl, 0U, &h) == CL_OK && boot_image_check(&fl, 1U, &h) == CL_OK);
        }
    }
}

static void test_boot_no_update_while_an_image_is_on_trial(void) {
    uint8_t slot = 9U;
    blank();
    CHECK(install(1U) == 0U && boot_select(&fl, &slot) == CL_OK && confirm(slot) == CL_OK);
    CHECK(install(2U) == 0U);
    /* Slot 0 is now the only proven image. This update would erase it. */
    const uint32_t before = steps;
    CHECK(start(3U) == BOOT_NRC_CONDITIONS && steps == before);
    CHECK(boot_select(&fl, &slot) == CL_OK && confirm(slot) == CL_OK);
    CHECK(start(3U) == 0U);
}

static void test_boot_first_image_that_fails_can_be_replaced(void) {
    uint8_t slot = 9U;
    blank();
    CHECK(install(1U) == 0U);
    for (unsigned i = 0; i < BOOT_TRIES; i++) {
        CHECK(boot_select(&fl, &slot) == CL_OK);
    }
    CHECK(boot_select(&fl, &slot) == CL_ERR_STATE); /* nothing to go back to: wait */
    CHECK(install(1U) == 0U);
    CHECK(boot_select(&fl, &slot) == CL_OK && slot == 0U);
}

/* A first image has no old image to go back to, and it is in the slot an update would erase. */
static void test_boot_no_update_over_a_first_image_on_trial(void) {
    uint8_t slot = 9U;
    blank();
    CHECK(install(5U) == 0U);
    /* No reset yet: the tester still talks to the same bootloader. */
    const uint32_t before = steps;
    CHECK(start(1U) == BOOT_NRC_CONDITIONS);
    CHECK(start(6U) == BOOT_NRC_CONDITIONS);
    CHECK(steps == before); /* nothing was erased */
    /* The same after a start that did not confirm: tries are left. */
    CHECK(boot_select(&fl, &slot) == CL_OK && slot == 0U);
    const uint32_t tried = steps;
    CHECK(start(6U) == BOOT_NRC_CONDITIONS && steps == tried);
    CHECK(boot_select(&fl, &slot) == CL_OK && slot == 0U && confirm(slot) == CL_OK);
    CHECK(start(6U) == 0U);
}

/* But an image that cannot be started must not block the next one. */
static void test_boot_first_image_that_is_broken_can_be_replaced(void) {
    uint8_t slot = 9U;
    blank();
    CHECK(install(5U) == 0U);
    mem[BOOT_SLOT_ADDR(0U) + BOOT_HEADER_LEN] ^= 1U;
    CHECK(start(1U) == 0U); /* damaged: accepted, and this erases it */
    CHECK(boot_select(&fl, &slot) == CL_ERR_STATE);
    CHECK(install(1U) == 0U); /* missing: that start sent nothing */
    CHECK(boot_select(&fl, &slot) == CL_OK && slot == 0U);
}

static void test_boot_refuses_old_versions_and_bad_headers(void) {
    uint8_t slot = 9U;
    uint8_t req[1U + BOOT_HEADER_LEN] = {0x34U};
    const uint8_t body[1] = {0U};
    blank();
    CHECK(install(5U) == 0U && boot_select(&fl, &slot) == CL_OK && confirm(slot) == CL_OK);
    const uint32_t before = steps;
    CHECK(start(5U) == BOOT_NRC_CONDITIONS);
    CHECK(start(4U) == BOOT_NRC_CONDITIONS);
    header(&req[1], 6U, body, 1U);
    CHECK(ask(req, sizeof(req) - 1U) == BOOT_NRC_LENGTH);
    req[5] ^= 1U; /* version changed, header CRC not */
    CHECK(ask(req, sizeof(req)) == BOOT_NRC_RANGE);
    header(&req[1], 6U, body, 1U);
    boot_put32(&req[9], BOOT_BODY_MAX + 1U);
    boot_put32(&req[17], boot_crc32(0U, &req[1], 16U));
    CHECK(ask(req, sizeof(req)) == BOOT_NRC_RANGE); /* does not fit the slot */
    CHECK(steps == before);                         /* nothing was erased for any of them */
}

static void test_boot_requests_out_of_place(void) {
    const uint8_t finish[1] = {0x37U};
    const uint8_t block[3] = {0x36U, 1U, 0U};
    const uint8_t second[3] = {0x36U, 2U, 0U};
    const uint8_t version[3] = {0x22U, 0xF1U, 0x89U};
    const uint8_t unknown[1] = {0x99U};
    blank();
    CHECK(ask(finish, 1U) == BOOT_NRC_SEQUENCE);
    CHECK(ask(block, 3U) == BOOT_NRC_SEQUENCE);
    CHECK(ask(unknown, 1U) == BOOT_NRC_UNKNOWN);
    CHECK(start(1U) == 0U);
    CHECK(ask(second, 3U) == BOOT_NRC_BLOCK);
    CHECK(ask(block, 3U) == BOOT_NRC_LENGTH);    /* 24 bytes are expected, not 1 */
    CHECK(ask(finish, 1U) == BOOT_NRC_SEQUENCE); /* cut short */
    CHECK(ask(version, 3U) == 0U && resp[7] == BOOT_NO_SLOT);
    CHECK(boot_update_handle(&up, finish, 0U, resp) == 0U);
}

/* The switch was made, but our answer got lost, so the tester asks again. */
static void test_boot_finish_sent_again(void) {
    const uint8_t finish[1] = {0x37U};
    uint8_t slot = 9U;
    blank();
    CHECK(install(1U) == 0U);
    const uint32_t before = steps;
    CHECK(ask(finish, 1U) == 0U && ask(finish, 1U) == 0U);
    CHECK(steps == before); /* the record is not written again */
    CHECK(boot_select(&fl, &slot) == CL_OK && slot == 0U && confirm(slot) == CL_OK);
    /* Not for an update that never finished. */
    CHECK(start(2U) == 0U);
    CHECK(ask(finish, 1U) == BOOT_NRC_SEQUENCE);
    CHECK(ask(finish, 1U) == BOOT_NRC_SEQUENCE);
}

static void test_boot_damaged_running_image_is_not_started(void) {
    uint8_t slot = 9U;
    blank();
    CHECK(install(1U) == 0U && boot_select(&fl, &slot) == CL_OK && confirm(slot) == CL_OK);
    mem[BOOT_SLOT_ADDR(0U) + BOOT_HEADER_LEN] ^= 1U;
    CHECK(boot_select(&fl, &slot) == CL_ERR_CRC);
    CHECK(install(1U) == 0U); /* the version of a damaged image does not count */
    CHECK(boot_select(&fl, &slot) == CL_OK && slot == 1U);
}

void run_boot_tests(void) {
    RUN(test_crc32_published_check_value);
    RUN(test_nor_model_flash_rules);
    RUN(test_nor_model_power_cut);
    RUN(test_boot_new_image_is_on_trial_until_confirmed);
    RUN(test_boot_rolls_back_after_three_tries);
    RUN(test_boot_broken_record_sector_starts_the_old_image);
    RUN(test_boot_no_update_while_an_image_is_on_trial);
    RUN(test_boot_no_update_over_a_first_image_on_trial);
    RUN(test_boot_first_image_that_fails_can_be_replaced);
    RUN(test_boot_first_image_that_is_broken_can_be_replaced);
    RUN(test_boot_refuses_old_versions_and_bad_headers);
    RUN(test_boot_requests_out_of_place);
    RUN(test_boot_finish_sent_again);
    RUN(test_boot_damaged_running_image_is_not_started);
}
