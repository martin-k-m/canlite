#include <stdio.h>

#include "minitest.h"
#include "tests.h"

int mt_tests_run;
int mt_checks;
int mt_failures;

int main(void) {
    run_status_tests();
    run_can_tests();
    run_can_bus_tests();
    run_isotp_tests();
    run_i2c_tests();
    run_spi_tests();
    run_driver_tests();
    run_boot_tests();
    run_bxcan_tests();
    printf("\n%d tests, %d checks, %d failures\n", mt_tests_run, mt_checks, mt_failures);
    return (mt_failures == 0) ? 0 : 1;
}
