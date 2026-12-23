/* One declaration per test file; test_main.c calls them all. */
#ifndef CANLITE_TESTS_H
#define CANLITE_TESTS_H

void run_status_tests(void);
void run_can_tests(void);
void run_can_bus_tests(void);
void run_isotp_tests(void);
void run_i2c_tests(void);
void run_spi_tests(void);
void run_driver_tests(void);
void run_boot_tests(void);
void run_bxcan_tests(void);

#endif
