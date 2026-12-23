/* canlite on FreeRTOS, on an emulated Cortex-M3 (QEMU mps2-an385).
 *
 * Three tasks and the path a temperature takes through them:
 *
 *   QEMU's TMP105 sensor
 *        | I2C (bit-banged, i2c_sbcon.c)
 *   sensor task  ----(can_queue)---->  can task  ----> canlite's CAN bus model
 *                                         ^            node 0 sends, node 1 receives
 *   UART RX interrupt --(rx queue)--> console task --(can_queue)--+
 *
 * The rule that keeps it simple: one task owns each thing. Only the sensor task
 * touches I2C, only the can task touches the CAN bus. Others send it a message.
 */
#include <stdbool.h>
#include <string.h>

#include "FreeRTOS.h"
#include "machine_regs.h"
#include "canlite/can_bus.h"
#include "canlite/isotp.h"
#include "i2c_sbcon.h"
#include "queue.h"
#include "task.h"
#include "temp_sensor.h"
#include "uart.h"

/* 1 when this firmware is built as an image for the bootloader (firmware/boot/). */
#ifndef FW_UPDATABLE
#define FW_UPDATABLE 0
#endif
#if FW_UPDATABLE
#include "boot/app.h"
#endif

#define SENSOR_ADDR 0x48U
#define SENSOR_PERIOD_MS 500U
#define ID_TEMPERATURE 0x100U
#define ID_TESTER 0x7E0U
#define ID_ECU 0x7E8U
#define ISOTP_BYTES 40U

/* Stack sizes in words (4 bytes). The can task needs the most: one step of the
 * bus model keeps the bits of up to 8 frames on the stack (about 7 KiB). */
#define SENSOR_STACK 512U
#define CAN_STACK 3072U
#define CONSOLE_STACK 512U

/* ---------------------------------------------------------- messages */

typedef enum {
    MSG_READING, /* from the sensor task: value = milli-degrees */
    MSG_PRINT_TEMP,
    MSG_PRINT_CAN,
    MSG_ISOTP,
    MSG_FAULT_FRAMES, /* value = how many frames to damage */
    MSG_RECOVER
} msg_kind_t;

typedef struct {
    msg_kind_t kind;
    int32_t value;
} msg_t;

#define CAN_QUEUE_LEN 8U
static StaticQueue_t can_queue_mem;
static uint8_t can_queue_storage[CAN_QUEUE_LEN * sizeof(msg_t)];
static QueueHandle_t can_queue;

static StaticTask_t sensor_tcb, can_tcb, console_tcb;
static StackType_t sensor_stack[SENSOR_STACK];
static StackType_t can_stack[CAN_STACK];
static StackType_t console_stack[CONSOLE_STACK];
static TaskHandle_t sensor_task_h, can_task_h, console_task_h;

static volatile uint32_t readings_dropped;

/* Two variables that prove the startup code did its job (command: selftest). */
static volatile uint32_t data_check = 0x12345678U; /* .data: copied from FLASH */
static volatile uint32_t bss_check;                /* .bss: cleared to zero */

/* ---------------------------------------------------------- sensor task */

static void say_sensor_error(cl_status_t st) {
    uart_lock();
    uart_puts("sensor error ");
    uart_puts(cl_status_str(st));
    uart_puts("\n");
    uart_unlock();
}

/* The driver is a state machine: poll until it is idle or has failed. Our
 * HAL finishes each transfer inside submit, so this takes a few turns only. */
static cl_status_t wait_for_driver(ts_t *ts) {
    cl_status_t st;
    do {
        st = ts_poll(ts);
    } while (st == CL_AGAIN);
    return st;
}

static void sensor_task(void *arg) {
    (void)arg;
    static ts_t ts;
    i2c_hal_t hal = i2c_sbcon_hal();
    cl_status_t reported = CL_OK;
    bool need_init = true;
    TickType_t wake = xTaskGetTickCount();

    for (;;) {
        cl_status_t st = CL_OK;
        if (need_init) {
            st = ts_init_config8(&ts, &hal, SENSOR_ADDR);
            if (st == CL_OK) {
                st = wait_for_driver(&ts);
            }
            need_init = (st != CL_OK);
        }
        if (st == CL_OK) {
            st = ts_start_read(&ts);
        }
        if (st == CL_OK) {
            st = wait_for_driver(&ts);
        }

        msg_t m = {MSG_READING, 0};
        if (st == CL_OK && ts_take(&ts, &m.value) == CL_OK) {
            /* Do not wait: an old temperature is worth less than a late task. */
            if (xQueueSend(can_queue, &m, 0) != pdPASS) {
                readings_dropped++;
            }
            reported = CL_OK;
        } else {
            need_init = true; /* bring the sensor up again next period */
            if (st != reported) {
                say_sensor_error(st);
                reported = st;
            }
        }
        /* Sleep until a fixed point in time, so the period does not drift. */
        (void)xTaskDelayUntil(&wake, pdMS_TO_TICKS(SENSOR_PERIOD_MS));
    }
}

/* ---------------------------------------------------------- can task */

/* The simulated bus is large (about 14 KiB), so it is static, not on a stack. */
static can_bus_t bus;
static int node_a, node_b;
static int32_t seen_milli_c; /* the last temperature node B received */
static TickType_t seen_at;
static uint32_t seen_count;

/* Node B's side: take what arrived on the bus and remember temperatures. */
static void drain_bus(void) {
    can_frame_t f;
    while (can_bus_recv(&bus, node_b, &f) == CL_OK) {
        if (f.id == ID_TEMPERATURE && f.len == 4U) {
            uint32_t v = ((uint32_t)f.data[0] << 24U) | ((uint32_t)f.data[1] << 16U) |
                         ((uint32_t)f.data[2] << 8U) | (uint32_t)f.data[3];
            seen_milli_c = (int32_t)v;
            seen_at = xTaskGetTickCount();
            seen_count++;
#if FW_UPDATABLE
            /* Sensor, I2C, both queues, CAN: a temperature here means they all work. */
            app_update_healthy();
#endif
        }
    }
}

static void send_reading(int32_t milli_c) {
    can_frame_t f;
    memset(&f, 0, sizeof(f));
    f.id = ID_TEMPERATURE;
    f.len = 4U;
    uint32_t v = (uint32_t)milli_c;
    f.data[0] = (uint8_t)(v >> 24U);
    f.data[1] = (uint8_t)(v >> 16U);
    f.data[2] = (uint8_t)(v >> 8U);
    f.data[3] = (uint8_t)v;
    /* Fails when node A is bus-off; "can" shows that state. */
    (void)can_bus_send(&bus, node_a, &f);
    /* A damaged frame stays queued and is sent again, so run until idle. */
    (void)can_bus_run(&bus, 64U);
    drain_bus();
}

static const char *node_state_name(can_node_state_t s) {
    switch (s) {
    case CAN_NODE_ACTIVE:
        return "error-active";
    case CAN_NODE_PASSIVE:
        return "error-passive";
    case CAN_NODE_BUS_OFF:
        return "bus-off";
    }
    return "?";
}

static void print_temp(void) {
    uart_lock();
    if (seen_count == 0U) {
        uart_puts("temp: nothing received yet\n");
    } else {
        uart_puts("temp ");
        uart_put_milli(seen_milli_c);
        uart_puts(" C, ");
        uart_put_u32((uint32_t)(xTaskGetTickCount() - seen_at));
        uart_puts(" ms old\n");
    }
    uart_unlock();
}

static void print_can(void) {
    const can_node_t *a = &bus.node[node_a];
    uart_lock();
    uart_puts("can tx_ok=");
    uart_put_u32(a->tx_ok);
    uart_puts(" tx_errors=");
    uart_put_u32(a->tx_errors);
    uart_puts(" tec=");
    uart_put_u32(a->tec);
    uart_puts(" rx_ok=");
    uart_put_u32(bus.node[node_b].rx_ok);
    uart_puts(" state=");
    uart_puts(node_state_name(a->state));
    uart_puts("\n");
    uart_unlock();
}

/* Send 40 bytes from node A to node B with ISO-TP: a first frame, a flow
 * control frame back, then consecutive frames. */
static void run_isotp(void) {
    static isotp_t tester, ecu;
    static uint8_t tester_rx[64], ecu_rx[64], message[ISOTP_BYTES];
    isotp_cfg_t cfg = {
        .tx_id = ID_TESTER, .rx_id = ID_ECU, .frame_len = 8U, .stmin = 1U, .pad_byte = 0xCCU};
    cl_status_t st = isotp_init(&tester, &cfg, tester_rx, sizeof(tester_rx));
    cfg.tx_id = ID_ECU;
    cfg.rx_id = ID_TESTER;
    if (st == CL_OK) {
        st = isotp_init(&ecu, &cfg, ecu_rx, sizeof(ecu_rx));
    }
    for (unsigned i = 0; i < ISOTP_BYTES; i++) {
        message[i] = (uint8_t)i;
    }
    if (st == CL_OK) {
        st = isotp_send(&tester, message, sizeof(message), xTaskGetTickCount());
    }

    const uint32_t frames_before = bus.node[node_a].tx_ok + bus.node[node_b].tx_ok;
    const uint8_t *got = NULL;
    size_t got_len = 0;
    for (unsigned ms = 0; st == CL_OK && ms < 200U; ms++) {
        const uint32_t now = xTaskGetTickCount(); /* 1 tick = 1 ms */
        can_frame_t f;
        if (isotp_poll(&tester, now, &f) == CL_OK) {
            (void)can_bus_send(&bus, node_a, &f);
        }
        if (isotp_poll(&ecu, now, &f) == CL_OK) {
            (void)can_bus_send(&bus, node_b, &f);
        }
        (void)can_bus_run(&bus, 64U);
        while (can_bus_recv(&bus, node_b, &f) == CL_OK) {
            (void)isotp_on_frame(&ecu, &f, now);
        }
        while (can_bus_recv(&bus, node_a, &f) == CL_OK) {
            (void)isotp_on_frame(&tester, &f, now);
        }
        if (isotp_rx_take(&ecu, &got, &got_len) == CL_OK) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(1)); /* let time pass for STmin, let others run */
    }

    const bool ok =
        got != NULL && got_len == sizeof(message) && memcmp(got, message, sizeof(message)) == 0;
    uart_lock();
    if (ok) {
        uart_puts("isotp ok: ");
        uart_put_u32((uint32_t)got_len);
        uart_puts(" bytes in ");
        uart_put_u32(bus.node[node_a].tx_ok + bus.node[node_b].tx_ok - frames_before);
        uart_puts(" CAN frames\n");
    } else {
        uart_puts("isotp failed\n");
    }
    uart_unlock();
}

static void can_task(void *arg) {
    (void)arg;
    cl_status_t st = can_bus_init(&bus, 500000U);
    configASSERT(st == CL_OK);
    node_a = can_bus_add_node(&bus, false);
    node_b = can_bus_add_node(&bus, false);
    configASSERT(node_a >= 0 && node_b >= 0);

    for (;;) {
        msg_t m;
        if (xQueueReceive(can_queue, &m, portMAX_DELAY) != pdPASS) {
            continue;
        }
        switch (m.kind) {
        case MSG_READING:
            send_reading(m.value);
            break;
        case MSG_PRINT_TEMP:
            print_temp();
            break;
        case MSG_PRINT_CAN:
            print_can();
            break;
        case MSG_ISOTP:
            run_isotp();
            break;
        case MSG_FAULT_FRAMES:
            /* Flip wire bit 20 in the next N frames: receivers see an error. */
            can_bus_inject_bit_flip(&bus, 20U, (uint32_t)m.value);
            break;
        case MSG_RECOVER:
            (void)can_bus_recover(&bus, node_a);
            print_can();
            break;
        }
    }
}

/* ---------------------------------------------------------- console task */

static void print_line(const char *s) {
    uart_lock();
    uart_puts(s);
    uart_puts("\n");
    uart_unlock();
}

static void ask_can_task(msg_kind_t kind, int32_t value) {
    msg_t m = {kind, value};
    if (xQueueSend(can_queue, &m, pdMS_TO_TICKS(500)) != pdPASS) {
        print_line("busy, try again");
    }
}

static void stat_field(const char *name, uint32_t value) {
    uart_puts(name);
    uart_put_u32(value);
}

static void print_stats(void) {
    uart_lock();
    stat_field("uptime_ms=", (uint32_t)xTaskGetTickCount());
    stat_field(" rx_irq=", uart_rx_interrupts());
    stat_field(" rx_dropped=", uart_rx_dropped());
    stat_field(" readings_dropped=", readings_dropped);
    /* Words of stack each task has never used. 0 would mean overflow. */
    stat_field("\nstack_free_words sensor=", uxTaskGetStackHighWaterMark(sensor_task_h));
    stat_field(" can=", uxTaskGetStackHighWaterMark(can_task_h));
    stat_field(" console=", uxTaskGetStackHighWaterMark(console_task_h));
    uart_puts("\n");
    uart_unlock();
}

/* Write to an address where nothing exists, to practise reading a fault. */
static __attribute__((noinline)) void cause_fault(void) {
    REG32(0xCAFE0000U) = 1U;
    __asm volatile("dsb");
}

static void run_command(const char *cmd) {
    if (strcmp(cmd, "help") == 0) {
        print_line("commands: temp can isotp canfault recover stats selftest fault help");
    } else if (strcmp(cmd, "temp") == 0) {
        ask_can_task(MSG_PRINT_TEMP, 0);
    } else if (strcmp(cmd, "can") == 0) {
        ask_can_task(MSG_PRINT_CAN, 0);
    } else if (strcmp(cmd, "isotp") == 0) {
        ask_can_task(MSG_ISOTP, 0);
    } else if (strcmp(cmd, "canfault") == 0) {
        ask_can_task(MSG_FAULT_FRAMES, 32); /* 32 errors x 8 = bus-off */
        print_line("damaging the next 32 frames");
    } else if (strcmp(cmd, "recover") == 0) {
        ask_can_task(MSG_RECOVER, 0);
    } else if (strcmp(cmd, "stats") == 0) {
        print_stats();
    } else if (strcmp(cmd, "selftest") == 0) {
        print_line(data_check == 0x12345678U && bss_check == 0U ? "selftest ok: .data and .bss"
                                                                : "selftest FAILED");
    } else if (strcmp(cmd, "fault") == 0) {
        cause_fault();
#if FW_UPDATABLE
    } else if (strcmp(cmd, "version") == 0) {
        app_update_print();
    } else if (strcmp(cmd, "update") == 0) {
        app_update_request();
#endif
    } else if (cmd[0] != '\0') {
        print_line("unknown command, try help");
    }
}

static void console_task(void *arg) {
    (void)arg;
    static char line[32];
    size_t n = 0;
    bool too_long = false;
    char prev = '\0';
    print_line("canlite-rtos ready, type help");

    for (;;) {
        char c = uart_getc(); /* sleeps here until the interrupt delivers */
        const bool second_half = (c == '\n' && prev == '\r'); /* CR LF is one Enter */
        prev = c;
        if (second_half) {
            continue;
        }
        if (c == '\r' || c == '\n') {
            line[n] = '\0';
            print_line("");
            if (too_long) {
                print_line("line too long");
            } else {
                run_command(line);
            }
            n = 0;
            too_long = false;
        } else if (c == '\b' || c == 0x7F) {
            if (n > 0U) {
                n--;
                uart_lock();
                uart_puts("\b \b"); /* rub it out on the screen too */
                uart_unlock();
            }
        } else if (n + 1U < sizeof(line)) {
            line[n++] = c;
            uart_lock();
            char echo[2] = {c, '\0'};
            uart_puts(echo);
            uart_unlock();
        } else {
            too_long = true;
        }
    }
}

/* ---------------------------------------------------------- faults */

/* These print without the lock: the system is broken and nothing else runs. */
static __attribute__((noreturn)) void halt(void) {
    __asm volatile("cpsid i");
    for (;;) {
    }
}

void hardfault_report(const uint32_t *frame);
void hardfault_report(const uint32_t *frame) {
    uart_puts("\nHARDFAULT pc=0x");
    uart_put_hex(frame[6]);
    uart_puts(" lr=0x");
    uart_put_hex(frame[5]);
    uart_puts(" cfsr=0x");
    uart_put_hex(SCB_CFSR);
    uart_puts(" bfar=0x");
    uart_put_hex(SCB_BFAR);
    uart_puts("\n");
    halt();
}

void fw_assert_failed(const char *file, int line) {
    uart_puts("\nASSERT ");
    uart_puts(file);
    uart_puts(":");
    uart_put_u32((uint32_t)line);
    uart_puts("\n");
    halt();
}

void vApplicationStackOverflowHook(TaskHandle_t task, char *name);
void vApplicationStackOverflowHook(TaskHandle_t task, char *name) {
    (void)task;
    uart_puts("\nSTACK OVERFLOW in ");
    uart_puts(name);
    uart_puts("\n");
    halt();
}

/* ---------------------------------------------------------- main */

int main(void) {
    uart_init();
#if FW_UPDATABLE
    app_update_init();
#endif
    can_queue = xQueueCreateStatic(CAN_QUEUE_LEN, sizeof(msg_t), can_queue_storage, &can_queue_mem);
    configASSERT(can_queue != NULL);

    /* Bigger number = more important. The console should answer at once, the
     * sensor must keep its period, the CAN work can wait a moment. */
    can_task_h = xTaskCreateStatic(can_task, "can", CAN_STACK, NULL, 1U, can_stack, &can_tcb);
    sensor_task_h =
        xTaskCreateStatic(sensor_task, "sensor", SENSOR_STACK, NULL, 2U, sensor_stack, &sensor_tcb);
    console_task_h = xTaskCreateStatic(console_task, "console", CONSOLE_STACK, NULL, 3U,
                                       console_stack, &console_tcb);

    vTaskStartScheduler(); /* never returns */
    for (;;) {
    }
}
