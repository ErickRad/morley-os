/* Addresses reserved in build/kernel.ld */
MEMORY
{
    code (RWX) : ORIGIN = 0x40094400, LENGTH = 0xBC00
    data (RW)  : ORIGIN = 0x3FFFAC00, LENGTH = 0x3400
}

SECTIONS
{
    .text : { *(.literal .literal.* .text .text.* .iram1 .iram1.* .phyiram .phyiram.*) . = ALIGN(4); } > code
    .data : { KEEP(*(.entry)) *(.rodata .rodata.* .data .data.* .dram1 .dram1.*) . = ALIGN(4); } > data
    .bss (NOLOAD) : { _bssStart = .; *(.bss .bss.* COMMON) . = ALIGN(4); _bssEnd = .; } > data
}
