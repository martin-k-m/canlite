/* Erase a sector, program a page, read it back, and show how long the chip
 * stayed busy, using the SPI flash driver on the simulated SPI bus. */
#include <stdio.h>
#include <string.h>

#include "canlite/hal_sim.h"
#include "flash_model.h"
#include "spi_flash.h"

static cl_status_t run_job(flash_drv_t *d, unsigned *polls) {
    cl_status_t st;
    *polls = 0U;
    do {
        st = flash_drv_poll(d); /* one SPI transaction per call */
        (*polls)++;
    } while (st == CL_AGAIN && *polls < 1000U);
    return st;
}

int main(void) {
    static spi_bus_t bus;
    static spi_slave_t slave;
    static flash_model_t chip;
    static spi_sim_port_t port;
    static flash_drv_t drv;
    (void)spi_bus_init(&bus, 4000000, SPI_MODE0);
    flash_model_init(&chip);
    spi_slave_init(&slave, SPI_MODE0, flash_model_ops(), &chip);
    port.bus = &bus;
    port.cs = spi_bus_add_slave(&bus, &slave);
    const spi_hal_t hal = spi_sim_hal(&port);

    cl_status_t st = flash_drv_init(&drv, &hal);
    (void)printf("init: %s\n", cl_status_str(st));
    if (st != CL_OK) {
        return 1;
    }
    const char msg[] = "hello from a simulated flash chip";
    uint8_t back[sizeof(msg)];
    unsigned polls;

    st = flash_drv_start_erase_sector(&drv, 0x1000);
    (void)printf("erase sector 0x1000: start %s, ", cl_status_str(st));
    st = run_job(&drv, &polls);
    (void)printf("done %s after %u SPI transactions\n", cl_status_str(st), polls);

    st = flash_drv_start_program(&drv, 0x10F0, (const uint8_t *)msg,
                                 sizeof(msg)); /* crosses a page */
    (void)printf("program %zu bytes at 0x10F0: start %s, ", sizeof(msg), cl_status_str(st));
    st = run_job(&drv, &polls);
    (void)printf("done %s after %u SPI transactions (%u page programs)\n", cl_status_str(st), polls,
                 chip.programs);

    st = flash_drv_read(&drv, 0x10F0, back, sizeof(back));
    (void)printf("read back: %s, \"%s\", %s\n", cl_status_str(st), (const char *)back,
                 memcmp(back, msg, sizeof(msg)) == 0 ? "matches" : "DIFFERS");
    (void)printf("simulated bus time used: %llu us\n", (unsigned long long)(bus.now_ns / 1000ULL));
    return memcmp(back, msg, sizeof(msg)) == 0 ? 0 : 1;
}
