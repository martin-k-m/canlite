#include <string.h>

#include "canlite/status.h"
#include "minitest.h"
#include "tests.h"

static const cl_status_t k_all[] = {
    CL_AGAIN,        CL_OK,           CL_ERR_ARG,       CL_ERR_RANGE,
    CL_ERR_TRUNC,    CL_ERR_STUFF,    CL_ERR_CRC,       CL_ERR_FORM,
    CL_ERR_BUSY,     CL_ERR_TIMEOUT,  CL_ERR_NACK_ADDR, CL_ERR_NACK_DATA,
    CL_ERR_ARB_LOST, CL_ERR_OVERFLOW, CL_ERR_SEQ,       CL_ERR_STATE,
    CL_ERR_BUS_OFF,  CL_ERR_NO_ACK,   CL_ERR_DEVICE,
};

static void test_every_status_has_a_distinct_name(void) {
    const size_t n = sizeof(k_all) / sizeof(k_all[0]);
    for (size_t i = 0; i < n; i++) {
        const char *a = cl_status_str(k_all[i]);
        REQUIRE(a != NULL);
        CHECK(strncmp(a, "CL_", 3) == 0);
        CHECK(strcmp(a, "CL_UNKNOWN") != 0);
        for (size_t j = i + 1U; j < n; j++) {
            CHECK(strcmp(a, cl_status_str(k_all[j])) != 0);
        }
    }
    CHECK(strcmp(cl_status_str(CL_OK), "CL_OK") == 0);
    CHECK(strcmp(cl_status_str(CL_ERR_CRC), "CL_ERR_CRC") == 0);
    CHECK(strcmp(cl_status_str((cl_status_t)-99), "CL_UNKNOWN") == 0);
}

/* Zero is success, errors are negative, CL_AGAIN is the only positive one. */
static void test_sign_convention(void) {
    const size_t n = sizeof(k_all) / sizeof(k_all[0]);
    for (size_t i = 0; i < n; i++) {
        const int v = (int)k_all[i];
        if (k_all[i] == CL_OK) {
            CHECK(v == 0);
        } else if (k_all[i] == CL_AGAIN) {
            CHECK(v > 0);
        } else {
            CHECK(v < 0);
        }
    }
}

void run_status_tests(void) {
    RUN(test_every_status_has_a_distinct_name);
    RUN(test_sign_convention);
}
