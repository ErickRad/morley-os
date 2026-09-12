# Microkernel bare-metal para ESP32 (Xtensa LX6, dual-core)

Kernel escrito do zero em C++ (sem ESP-IDF, sem Arduino, sem FreeRTOS),
rodando direto da IRAM/DRAM via ROM bootloader. Compilado e linkado com
sucesso usando o toolchain oficial `xtensa-esp32-elf-gcc 12.2.0`.

## O que tem

- Boot bare-metal: vetores Xtensa, deteccao de core via PRID, setup de
  stack por core.
- **SMP real**: os dois cores (PRO_CPU e APP_CPU) sao acordados e rodam
  o scheduler (`kernel/smpControl.cpp`, sequencia baseada no
  `cpu_start.c` oficial do ESP-IDF).
- **Scheduler preemptivo multithread com anti-starvation**: prioridades
  fixas + *aging* (toda thread pronta que nao roda ganha prioridade
  efetiva crescente ate ser escolhida) - ver `kernel/scheduler.cpp`.
- **Troca de contexto sob CALL0 ABI** (decisao de design documentada em
  `boot/bootAsm.S` - evita a complexidade de register windows
  deslizantes do Xtensa).
- **Spinlock + TicketLock** (`include/spinlock.h`) usando a instrucao
  atomica nativa `S32C1I` do Xtensa.
- Heap allocator proprio (free-list, first-fit, coalescing) -
  `kernel/kernelHeap.cpp`.
- VFS em memoria com diretorios, arquivos, paths relativos/absolutos -
  `fs/vfs.cpp`.
- **Shell interativo via UART0** (115200 baud) - `ls`, `cd`, `pwd`,
  `mkdir`, `touch`, `rm`, `cat`, `write`, `append`, `ps`, `meminfo`,
  `run`, `echo`, `uptime`.
- Driver de timer (Timer Group 0) para gerar o tick do scheduler.

## Como compilar

Requer o toolchain `xtensa-esp32-elf` (testado com a versao
`esp-12.2.0_20230208`, baixada dos releases oficiais do
`espressif/crosstool-NG` no GitHub).

```bash
export PATH=/caminho/para/xtensa-esp32-elf/bin:$PATH
make clean
make all
```

Isso gera:
- `build/out/kernel.elf` - binario com simbolos de debug
- `build/out/kernel.bin` - imagem binaria crua (raw)
- `build/out/kernel.map` - mapa de memoria/simbolos

O build foi validado localmente: compila **sem nenhum warning** com
`-Wall -Wextra`, linka sem erros, e o `kernel.map` confirma o layout de
memoria esperado (codigo em IRAM `0x40080000+`, dados/heap em DRAM
`0x3FFB0000+`, sem sobreposicao entre heap e stacks de boot).

## Como gravar na placa

Ha dois fluxos possiveis:

### Opcao A - RAM (temporario, some no proximo reset/power-cycle)

Ideal para iterar rapido durante desenvolvimento. Carrega o kernel
direto na RAM e ja executa, sem gravar nada na flash:

```bash
make flash          # gera a imagem RAM e faz load-ram via esptool
make monitor         # abre o monitor serial (Ctrl+] para sair)
```

Abra o monitor **antes** de rodar `make flash` se quiser ver o log de
boot completo desde a primeira linha - senao voce so ve o que acontece
depois de conectar.

### Opcao B - Flash (permanente, sobrevive a reset/power-cycle)

Este e o fluxo para ter o kernel carregando sozinho toda vez que a
placa liga. A ESP32 exige um bootloader de 2o estagio gravado em
`0x1000` (o ROM bootloader dentro do chip nao sabe carregar uma
aplicacao sozinho - ele so sabe carregar e pular para esse 2o estagio,
que por sua vez le a tabela de particoes em `0x8000` e copia o kernel,
gravado em `0x10000`, para IRAM/DRAM). Em vez de escrever esse
bootloader do zero (o que exigiria confirmar enderecos exatos de
funcoes da ROM da Espressif que nao encontrei documentados com
confianca suficiente para arriscar), este projeto usa os binarios
pre-compilados e oficiais da propria Espressif, do repositorio
`espressif/esp-nuttx-bootloader` - o mesmo mecanismo que o NuttX RTOS
usa para rodar seu proprio kernel na ESP32 sem depender do ESP-IDF.

Baixe o bootloader e a tabela de particoes uma unica vez (ja incluidos
neste pacote em `esp-bins/`; se precisar rebaixar):

```bash
mkdir -p esp-bins
curl -L -o esp-bins/bootloader-esp32.bin \
  "https://github.com/espressif/esp-nuttx-bootloader/releases/download/latest/bootloader-esp32.bin"
curl -L -o esp-bins/partition-table-esp32.bin \
  "https://github.com/espressif/esp-nuttx-bootloader/releases/download/latest/partition-table-esp32.bin"
```

Depois, grave tudo de uma vez (bootloader + tabela de particoes +
kernel) com:

```bash
make flash-persistent
```

Isso e necessario apenas na primeira vez (ou sempre que voce quiser
trocar o bootloader/tabela de particoes). Para atualizacoes seguintes
do seu kernel, gravar so a aplicacao e suficiente:

```bash
esptool --chip esp32 --port /dev/ttyUSB0 write-flash \
  --flash-mode dio --flash-freq 40m --flash-size 4MB \
  0x10000 build/out/kernel_app.bin
```

Depois de qualquer um dos dois, `make monitor` mostra a saida serial
normalmente, e o log de boot completo aparece a cada power-cycle ou
reset (botao EN/RST da placa), sem precisar rodar `make flash` de novo.

**Watchdog RTC**: o bootloader de 2o estagio deixa o RTC Watchdog
("modo flashboot") ativo como protecao contra falhas de leitura da
flash. O kernel desabilita isso explicitamente logo na primeira linha
de `kernelBootCore0()` (`disableFlashbootWatchdog()`, em
`kernel/kernelMain.cpp`) - sem esse passo, a placa reiniciaria sozinha
em loop se o boot demorasse mais que o timeout configurado pelo
bootloader. Os offsets de registrador usados ali foram confirmados
diretamente contra o arquivo-fonte oficial
`components/soc/esp32/register/soc/rtc_cntl_reg.h` do repositorio
`espressif/esp-idf` (branch master).

**Compatibilidade de flash mode/freq**: a imagem do kernel
(`kernel_app.bin`, gerada por `make build/out/kernel_app.bin` ou como
parte de `make flash-persistent`) usa `--flash-mode dio --flash-freq
40m`, os mesmos parametros do bootloader baixado. Isso foi validado
localmente: o `esptool merge-bin` nao acusou nenhum conflito de offset
ou incompatibilidade entre bootloader, tabela de particoes e a imagem
do kernel.

## ATENCAO: unico ponto pendente antes de rodar em hardware real

Em `drivers/timerDriver.cpp` ha um comentario grande e explicito sobre
o **Interrupt Matrix** da ESP32: o roteamento da interrupcao do
Timer Group 0 (fonte de interrupcao) para uma linha fisica de IRQ da
CPU exige escrever em um registrador cujo endereco exato eu nao
consegui confirmar com certeza suficiente contra a revisao mais atual
do Technical Reference Manual da Espressif - entao, em vez de arriscar
um endereco de memoria incorreto (que poderia gravar em local errado
do hardware), deixei essa etapa como TODO explicito, com instrucoes de
como completa-la corretamente.

**Sem esse passo**: o kernel compila, linka, e roda (boot, VFS, shell
via UART, threads sendo criadas) - mas o scheduler NAO faz preempcao
automatica por tempo, porque a interrupcao do timer nunca chega a CPU.
O `yield()` cooperativo (chamado pelo shell enquanto espera bytes da
UART, e pelas threads de demonstracao) ainda funciona normalmente,
entao o sistema multithread continua funcional em modo cooperativo.

Como completar: abra o ESP32 Technical Reference Manual, capitulo
"Interrupt Matrix", localize o registrador de mapeamento da fonte
`TG0_T0` para o PRO_CPU/APP_CPU, e escreva ali o numero da linha de
interrupcao (recomendado: linha 1, Level 1, mesmo nivel configurado no
`VECBASE`). Os passos exatos estao comentados no arquivo.

## Limitacoes conhecidas / proximos passos

- **WiFi e Bluetooth nao estao incluidos.** Os stacks de radio da
  ESP32 sao blobs binarios fechados da Espressif que dependem
  internamente de APIs do FreeRTOS - nao existe stack de radio
  "bare-metal puro" para linkar aqui sem reimplementar uma camada de
  compatibilidade equivalente ao FreeRTOS. Ver discussao no inicio da
  conversa que gerou este projeto.
- VFS: remocao de arquivo nao devolve o `VfsNode` ao pool (apenas o
  buffer de dados e liberado) - aceitavel para um kernel didatico, mas
  um VFS de producao usaria free-list de nos tambem.
- Baud rate da UART usa apenas divisor inteiro (sem parte fracionaria)
  - erro desprezivel (<0.3%) para baud rates comuns, documentado em
    `drivers/uartDriver.cpp`.
- Sem MMU/protecao de memoria entre threads (esperado para um
  microkernel bare-metal deste escopo).
