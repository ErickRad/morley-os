ENTRY(_resetVector)

MEMORY
{
    /* the last 47 KB of IRAM and 7 KB of dram2 belong to the radio module (radio/radio.ld) */
    iram_seg (RWX) : ORIGIN = 0x40080000, LENGTH = 0x14400
    /* constants and code of the programs, seen through the flash cache */
    flash_const (R) : ORIGIN = 0x3F400000, LENGTH = 0x10000
    flash_code (RX) : ORIGIN = 0x400D0000, LENGTH = 0x100000
    /* where they are in the flash: 0x40000 to 0x1FFFFF */
    flash_image (R) : ORIGIN = 0x40000, LENGTH = 0x1C0000
    /* 16 bytes earlier than the bank, for the header of a heap block that starts exactly there */
    dram_seg (RW)  : ORIGIN = 0x3FFAFFF0, LENGTH = 0x30010
    /* end of the memory of the radio module */
    dram4_seg (RW) : ORIGIN = 0x3FFFC800, LENGTH = 0x1800
    /* between the variables of the ROM for each core */
    dram3_seg (RW) : ORIGIN = 0x3FFE0440, LENGTH = 0x3AE0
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
     * Programs: run from flash through the cache (kernel/programs.cpp).
     * First in the list, so the wildcards below do not take them. The load
     * addresses are offsets in the flash.
     */
    .flash.rodata :
    {
        *shell/*.o(.rodata .rodata.*)
        *net/sshServer.o(.rodata .rodata.*)
        *net/dns.o(.rodata .rodata.*)
        *net/bluetooth.o(.rodata .rodata.*)
        *net/web.o(.rodata .rodata.*)
        *net/tls.o(.rodata .rodata.*)
        *crypto/p256.o(.rodata .rodata.*)
        *drivers/i2cDriver.o(.rodata .rodata.*)
        *monocypher*.o(.rodata .rodata.*)
        . = ALIGN(4);
    } > flash_const AT> flash_image

    .flash.text : AT(ALIGN(LOADADDR(.flash.rodata) + SIZEOF(.flash.rodata), 0x10000))
    {
        *shell/*.o(.literal .literal.* .text .text.*)
        *net/sshServer.o(.literal .literal.* .text .text.*)
        *net/dns.o(.literal .literal.* .text .text.*)
        *net/bluetooth.o(.literal .literal.* .text .text.*)
        *net/web.o(.literal .literal.* .text .text.*)
        *net/tls.o(.literal .literal.* .text .text.*)
        *crypto/p256.o(.literal .literal.* .text .text.*)
        *drivers/i2cDriver.o(.literal .literal.* .text .text.*)
        . = ALIGN(4);
    } > flash_code
    _programsConstPages = (LOADADDR(.flash.text) - LOADADDR(.flash.rodata)) / 0x10000;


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
     * Kernel heap. First, because the Bluetooth controller needs fixed places
     * from 0x3FFB0000 to 0x3FFBDB5C while it is on, and only the heap can lend
     * them (net/bluetoothController.cpp).
     */
    .heap (NOLOAD) :
    {
        _heapStart = .;

        . += 0x27600; /* the largest that still leaves room for the kernel, below */

        _heapEnd = .;
    } > dram_seg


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


    .programsId :
    {
        KEEP(*(.programsId))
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
     * Stacks of the boot. The one of core 0 later serves the interrupts of the
     * Bluetooth controller.
     */
    .stack :
    {
        . = ALIGN(16);

        _core0StackBottom = .;
        . += 0x2000;
        _core0StackTop = .;

        . = ALIGN(16);

        _core1StackBottom = .;
        . += 0x1000;
        _core1StackTop = .;

        . = ALIGN(16);
    } > dram_seg


    /* second part of the heap */
    _upperHeapStart = ORIGIN(dram2_seg);
    _upperHeapEnd = ORIGIN(dram2_seg) + LENGTH(dram2_seg);

    /* the others: small memories between those of the ROM and of the radio module */
    _thirdHeapStart = ORIGIN(dram3_seg);
    _thirdHeapEnd = ORIGIN(dram3_seg) + LENGTH(dram3_seg);
    _fourthHeapStart = ORIGIN(dram4_seg);
    _fourthHeapEnd = ORIGIN(dram4_seg) + LENGTH(dram4_seg);

    /DISCARD/ :
    {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
        *(.xtensa.info)
    }
}
