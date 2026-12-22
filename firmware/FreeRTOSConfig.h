/* FreeRTOS settings. Every line here is one you can be asked about. */
#ifndef FREERTOS_CONFIG_H
#define FREERTOS_CONFIG_H

#define configCPU_CLOCK_HZ 25000000UL
#define configTICK_RATE_HZ 1000 /* one tick = 1 ms */
#define configTICK_TYPE_WIDTH_IN_BITS TICK_TYPE_WIDTH_32_BITS

#define configUSE_PREEMPTION 1 /* a ready higher-priority task runs at once */
#define configUSE_TIME_SLICING 1
#define configMAX_PRIORITIES 5
#define configMINIMAL_STACK_SIZE 256 /* in words, so 1 KiB: the idle task */
#define configMAX_TASK_NAME_LEN 12

#define configUSE_MUTEXES 1
#define configUSE_IDLE_HOOK 0
#define configUSE_TICK_HOOK 0

/* No heap at all: every task, queue and mutex is a static object. */
#define configSUPPORT_STATIC_ALLOCATION 1
#define configSUPPORT_DYNAMIC_ALLOCATION 0
#define configKERNEL_PROVIDED_STATIC_MEMORY 1

#define configCHECK_FOR_STACK_OVERFLOW 2 /* check the end of the stack at each switch */

/* Interrupt priorities. Cortex-M uses the top bits and a bigger number is less
 * urgent. The kernel (PendSV, SysTick) runs at the least urgent level.
 * Interrupts at 0x80 or a bigger number may call the ...FromISR functions;
 * more urgent ones are never delayed by the kernel and must not call it. */
#define configKERNEL_INTERRUPT_PRIORITY 0xFF
#define configMAX_SYSCALL_INTERRUPT_PRIORITY 0x80

#define INCLUDE_vTaskDelay 1
#define INCLUDE_xTaskDelayUntil 1
#define INCLUDE_uxTaskGetStackHighWaterMark 1

void fw_assert_failed(const char *file, int line);
#define configASSERT(x)                                                                            \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fw_assert_failed(__FILE__, __LINE__);                                                  \
        }                                                                                          \
    } while (0)

#endif
