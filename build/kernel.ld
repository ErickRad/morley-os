ENTRY(_resetVector)

MEMORY
{
    iram_seg (RWX) : ORIGIN = 0x40080000, LENGTH = 0x20000
    dram_seg (RW)  : ORIGIN = 0x3FFB0000, LENGTH = 0x30000
}

SECTIONS
{
    /*
     * Absolute first section of the kernel image.
     */
    .iram.entry :
    {
        . = ALIGN(4);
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
     * ALIGN(1024): o registrador VECBASE do Xtensa tem bits baixos
     * fixados por hardware (a contagem exata depende da config, mas
     * 1024 e um alinhamento conservador que cobre qualquer config XEA2
     * usada pelo ESP32 e ainda da folga de sobra para os offsets fixos
     * 0x180/0x1C0 usados dentro da secao).
     *
     * _vectorsStart e _vectorsEnd agora sao definidos como labels
     * dentro do proprio boot/bootAsm.S (nao mais aqui), para que o
     * .org usado para os offsets fixos dos vetores fique relativo ao
     * inicio real da secao sem depender de dois lugares concordarem.
     */
    .iram.vectors :
    {
        . = ALIGN(1024);
        KEEP(*(.iram.vectors))
    } > iram_seg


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
    } > iram_seg


    /*
     * Read-only kernel data. Em DRAM: a IRAM so aceita acesso de 32 bits,
     * e ler strings byte a byte de la gera LoadStoreError.
     */
    .rodata :
    {
        . = ALIGN(4);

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
     * Zero-initialized data. Inclui .bss.bootSync (flag de sincronismo
     * core0/core1 do boot), capturada pelo wildcard *(.bss.*) abaixo.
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


    /DISCARD/ :
    {
        *(.comment)
        *(.note*)
        *(.eh_frame*)
        *(.xtensa.info)
    }
}
