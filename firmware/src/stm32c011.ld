/* 32 KB flash, 6 KB RAM */
MEMORY { FLASH (rx) : ORIGIN = 0x08000000, LENGTH = 32K  RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 6K }
ENTRY(reset)
_estack = ORIGIN(RAM) + LENGTH(RAM);
SECTIONS {
 .text : { KEEP(*(.vec)) *(.text*) *(.rodata*) . = ALIGN(4); _sidata = .; } > FLASH
 .data : AT(_sidata) { _sdata = .; *(.data*) . = ALIGN(4); _edata = .; } > RAM
 .bss : { _sbss = .; *(.bss*) *(COMMON) . = ALIGN(4); _ebss = .; } > RAM
 .stack (NOLOAD) : { . = . + 640; } > RAM   /* stack */
 /DISCARD/ : { *(.ARM.exidx*) *(.comment) }
}
