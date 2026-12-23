/* Code and data in RAM: the memory of the Wi-Fi module (build/kernel.ld). The rest runs from flash, at addresses that
   the programs of the kernel do not use (net/radioModule.cpp maps them) */
MEMORY
{
    code (RWX)      : ORIGIN = 0x40094400, LENGTH = 0xBC00
    data (RW)       : ORIGIN = 0x3FFFAC00, LENGTH = 0x3400
    flashConst (R)  : ORIGIN = 0x3F500000, LENGTH = 0x10000
    flashCode (RX)  : ORIGIN = 0x40200000, LENGTH = 0x20000
}

SECTIONS
{
    .text : { *(.iram1.literal* .iram1.*.literal .iram1 .iram1.* .phyiram .phyiram.* .wifi0iram.* .wifiextrairam.*) . = ALIGN(4); } > code
    .data : { KEEP(*(.entry)) *(.dram1 .dram1.* .data .data.*) . = ALIGN(4); } > data
    _bss_start = ADDR(.bss);
    .bss (NOLOAD) : { _bssStart = .; *(.bss .bss.* COMMON) . = ALIGN(4); _bssEnd = .; } > data
    .flash.rodata : { *(.rodata .rodata.*) . = ALIGN(4); } > flashConst
    .flash.text : { *(.literal .literal.* .text .text.* .xt.prop .xt.lit) . = ALIGN(4); } > flashCode
}
