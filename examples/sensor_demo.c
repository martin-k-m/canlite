/* A tiny "firmware" for the I2C temperature sensor: a main loop that ticks the
 * simulated bus and polls the driver, and prints what a logic analyser would
 * show (one line per START, address, data byte and STOP).
 *
 * Usage: sensor_demo [tracefile]    (the trace goes to the file; readings to stdout)
 */
#include <stdio.h>
#include <string.h>

#include "canlite/hal_sim.h"
#include "temp_model.h"
#include "temp_sensor.h"

static void on_event(void *ctx, const i2c_event_t *ev) {
    FILE *out = (FILE *)ctx;
    char line[96];
    if (i2c_event_format(ev, "i2c0", line, sizeof(line)) > 0) {
        (void)fprintf(out, "%s\n", line);
    }
}

int main(int argc, char **argv) {
    FILE *trace = stdout;
    if (argc > 1) {
        trace = fopen(argv[1], "w");
        if (trace == NULL) {
            (void)fprintf(stderr, "cannot open %s\n", argv[1]);
            return 1;
        }
    }
    static i2c_bus_t bus;
    static i2c_master_t master;
    static i2c_slave_t slave;
    static temp_model_t model;
    static ts_t ts;
    (void)i2c_bus_init(&bus, 100000);
    i2c_master_init(&master);
    temp_model_init(&model, 21500);
    i2c_slave_init(&slave, TEMP_ADDR_DEFAULT, temp_model_ops(), &model);
    (void)i2c_bus_add_master(&bus, &master);
    (void)i2c_bus_add_slave(&bus, &slave);
    i2c_bus_set_event_sink(&bus, on_event, trace);
    const i2c_hal_t hal = i2c_sim_hal(&master);

    (void)fprintf(trace,
                  "# canlite sensor_demo: simulated I2C bus at 100 kHz, not real hardware\n");
    if (ts_init(&ts, &hal, TEMP_ADDR_DEFAULT) != CL_OK) {
        return 1;
    }
    unsigned readings = 0U;
    const int32_t world[3] = {21500, 22750, 19312}; /* the "room" temperature, milli-degC */
    for (uint32_t tick = 0; tick < 400000U && readings < 3U; tick++) {
        i2c_bus_tick(&bus);
        const cl_status_t st = ts_poll(&ts);
        if (st < 0) {
            (void)fprintf(stderr, "driver failed: %s\n", cl_status_str(st));
            return 2;
        }
        if (st == CL_OK) { /* idle and healthy: ask for the next reading */
            int32_t mc;
            if (ts_take(&ts, &mc) == CL_OK) {
                (void)printf("reading %u: %d.%03d C  (world was %d.%03d C)\n", readings + 1U,
                             mc / 1000, (mc < 0 ? -mc : mc) % 1000, world[readings] / 1000,
                             world[readings] % 1000);
                readings++;
            }
            if (readings < 3U) {
                temp_model_set_milli_c(&model, world[readings]);
                (void)ts_start_read(&ts);
            }
        }
    }
    /* The driver has its answer as soon as the master lets go of the bus. Run a few more ticks so
     * the monitor sees the STOP and the trace ends with a complete transaction. */
    (void)i2c_bus_run_until_idle(&bus, 1000U);
    if (trace != stdout) {
        (void)fclose(trace);
    }
    return (readings == 3U) ? 0 : 3;
}
