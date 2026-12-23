ENTRY(_resetVector)

MEMORY
{
    /* the last 47 KB of IRAM and 13 KB of dram2 belong to the radio module (radio/radio.ld) */
    iram_seg (RWX) : ORIGIN = 0x40080000, LENGTH = 0x14400
    /* flash cache of core 1, free because the kernel never enables that cache */
    iram2_seg (RWX): ORIGIN = 0x40078000, LENGTH = 0x8000
    dram_seg (RW)  : ORIGIN = 0x3FFB0000, LENGTH = 0x30000
    /* the ROM uses the start of this bank, and more of it only while booting */
    dram2_seg (RW) : ORIGIN = 0x3FFE4400, LENGTH = 0x16800
}

SECTIONS
{
    /*
     * Absolute first section of the kernel image.
     */
    .iram.entry :
    {
        . = ALIGN(4);
        _iramStart = .;
        KEEP(*(.iram.entry))
        . = ALIGN(4);
    } > iram_seg


    /*
     * Early boot code.
     *
     * This section contains the watchdog/boot literal pool (before the
     * L32R users in _bootStart) and the level-1 interrupt handler.
     */
    .iram.text.boot :
    {
        . = ALIGN(4);
        KEEP(*(.iram.text.boot))
        . = ALIGN(4);
    } > iram_seg


    /*
     * Exception vectors.
     *
     * ALIGN(1024): the low bits of the Xtensa VECBASE register are
     * fixed by hardware (how many depends on the configuration, but
     * 1024 is a conservative alignment that covers any XEA2 config
     * used by the ESP32 and leaves plenty of room for the fixed
     * offsets used inside the section).
     *
     * _vectorsStart and _vectorsEnd are defined as labels inside
     * boot/bootAsm.S itself (not here), so that the .org used for
     * the fixed vector offsets is relative to the real start of the
     * section, without two places having to agree.
     */
    .iram.vectors :
    {
        . = ALIGN(1024);
        KEEP(*(.iram.vectors))
    } > iram_seg


    /*
     * Shell and SSH code, in the second bank.
     */
    .iram2.text :
    {
        . = ALIGN(4);
        _iram2Start = .;

        *shell/*.o(.literal .literal.* .text .text.*)
        *net/sshServer.o(.literal .literal.* .text .text.*)

        . = ALIGN(4);
        _iram2End = .;
    } > iram2_seg


    /*
     * Normal executable kernel code.
     */
    .iram.text :
    {
        . = ALIGN(4);

        *(.iram.text)
        *(.iram.text.*)
        *(.literal .literal.* .text .text.*)

        . = ALIGN(4);
        _iramEnd = .;
    } > iram_seg


    /*
     * Read-only kernel data. In DRAM: IRAM only accepts 32-bit access,
     * and reading strings byte by byte from it raises LoadStoreError.
     */
    .rodata :
    {
        . = ALIGN(4);
        _rodataStart = .;

        *(.rodata)
        *(.rodata.*)

        . = ALIGN(4);
    } > dram_seg


    /*
     * Initialized data.
     */
    .data :
    {
        . = ALIGN(4);

        _dataStart = .;

        *(.data)
        *(.data.*)
        *(.sdata)
        *(.sdata.*)

        . = ALIGN(4);

        _dataEnd = .;
    } > dram_seg


    /*
     * Zero-initialized data. Includes .bss.bootSync (the core 0/core 1
     * boot sync flag), matched by the *(.bss.*) wildcard below.
     */
    .bss :
    {
        . = ALIGN(4);

        _bssStart = .;

        *(.bss)
        *(.bss.*)
        *(.sbss)
        *(.sbss.*)
        *(COMMON)

        . = ALIGN(4);

        _bssEnd = .;
    } > dram_seg


    /*
     * Kernel heap.
     */
    .heap :
    {
        . = ALIGN(16);

        _heapStart = .;

        . += 0x18000;

        _heapEnd = .;

        . = ALIGN(16);
    } > dram_seg


    /*
     * Per-core stacks.
     */
    .stack :
    {
        . = ALIGN(16);

        _core0StackBottom = .;
        . += 0x2000;
        _core0StackTop = .;

        . = ALIGN(16);

        _core1StackBottom = .;
        . += 0x2000;
        _core1StackTop = .;

        . = ALIGN(16);
    } > dram_seg


    /*
     * Large buffers. Not loaded and not cleared at startup.
     */
    .dram2 (NOLOAD) :
    {
        *(.dram2)
    } > dram2_seg


    /DISCARD/ :
    {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
        *(.xtensa.info)
    }
}
