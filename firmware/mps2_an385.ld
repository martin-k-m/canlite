/* Linker script for QEMU's mps2-an385 machine (an emulated Cortex-M3).
 *
 * A linker script answers two questions for every piece of the program:
 *   LMA, the load address: where the bytes are stored in the image
 *   VMA, the run address:  where the code expects to find them
 * They differ only for .data: initial values are stored in FLASH and the
 * startup code copies them to RAM before main runs.
 */

ENTRY(Reset_Handler)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x00000000, LENGTH = 4M
    RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 4M
}

/* The main stack sits at the very top of RAM and grows down. Before the
 * scheduler starts, main() runs on it; afterwards only interrupts use it.
 * Each task has its own stack, a static array in .bss. */
_estack = ORIGIN(RAM) + LENGTH(RAM);
_main_stack_size = 8K;

SECTIONS
{
    /* The Cortex-M reads the first two words of address 0 at reset: the first
     * stack pointer and the address of Reset_Handler. So the table goes first.
     * KEEP stops --gc-sections from removing it: no C code refers to it. */
    .isr_vector :
    {
        KEEP(*(.isr_vector))
    } > FLASH

    /* Code starts at 4 KiB, not right after the table. --gc-sections throws
     * away unused functions, but their debug information stays behind and is
     * parked at address 0. If real code lived there too, gdb and addr2line
     * could name the wrong line for a fault address. */
    .text ORIGIN(FLASH) + 4K :
    {
        . = ALIGN(4);
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > FLASH

    /* Unwind tables the toolchain may emit. */
    .ARM.exidx :
    {
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
    } > FLASH

    .data :
    {
        . = ALIGN(4);
        _sdata = .;
        *(.data .data.*)
        . = ALIGN(4);
        _edata = .;
    } > RAM AT > FLASH            /* runs in RAM, stored in FLASH */

    _sidata = LOADADDR(.data);    /* where the copy starts from */

    .bss (NOLOAD) :
    {
        . = ALIGN(4);
        _sbss = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(8);
        _ebss = .;
    } > RAM

    ASSERT(_ebss <= _estack - _main_stack_size, "RAM is full: no room for the main stack")
}
