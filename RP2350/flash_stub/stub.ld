ENTRY(stub_entry)
MEMORY { RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 4K }
SECTIONS
{
    .text : { KEEP(*(.entry)) *(.text*) *(.rodata*) } > RAM
    .data : { *(.data*) } > RAM
    .bss  : { *(.bss*) *(COMMON) } > RAM
    /DISCARD/ : { *(.ARM.*) *(.comment) }
}
