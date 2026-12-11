/* Linked to run at KERNEL_BASE, loaded at LOAD_PA. OpenSBI jumps to LOAD_PA with
 * paging off, so boot.S runs position-independent until it can jump high. */
#include "kernel/layout.h"
#ifndef LOAD_PA
#define LOAD_PA 0x80200000
#endif
OUTPUT_ARCH(riscv)
ENTRY(_start)
SECTIONS
{
    . = KERNEL_BASE;
    _kernel_start = .;
    .text : AT(ADDR(.text) - KERNEL_BASE + LOAD_PA) {
        _text_start = .;
        KEEP(*(.head.text))
        *(.text .text.*)
        . = ALIGN(4096);
        _text_end = .;
    }
    .rodata : AT(ADDR(.rodata) - KERNEL_BASE + LOAD_PA) {
        _rodata_start = .;
        *(.rodata .rodata.* .srodata .srodata.*)
        . = ALIGN(4096);
        _rodata_end = .;
    }
    .data : AT(ADDR(.data) - KERNEL_BASE + LOAD_PA) {
        _data_start = .;
        *(.data .data.* .sdata .sdata.*)
        . = ALIGN(16);
        _data_end = .;
    }
    .bss : AT(ADDR(.bss) - KERNEL_BASE + LOAD_PA) {
        _bss_start = .;
        *(.bss .bss.* .sbss .sbss.* COMMON)
        . = ALIGN(4096);
        _bss_end = .;
    }
    _kernel_end = .;
    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) *(.riscv.attributes) }
}
