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
- **Shell interativo via UART0** (115200 baud) com cerca de 40 comandos
  (`help` lista todos): arquivos, tarefas (`ps`, `kill`, `renice`), pinos
  (`gpio`, `blink`), registradores (`peek`, `poke`), pipes (`|`),
  redirecionamento (`>`, `>>`), aspas, historico (setas) e Ctrl+C.
- **Diretorios no estilo Unix**: `/bin /dev /etc /home /proc /tmp /var`.
  `/dev/gpioN` e `/dev/led` controlam pinos (`echo 1 > /dev/led`) e
  `/proc` mostra o estado do kernel. Tudo fica na RAM e some no reset.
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
make run-ram        # gera a imagem e faz load-ram via esptool
make monitor         # abre o monitor serial (Ctrl+] para sair)
```

O monitor so mostra o que acontece depois de conectar; aperte Enter para
ver o prompt.

### Opcao B - Flash (permanente, sobrevive a reset/power-cycle)

```bash
make flash
```

Grava a imagem em `0x1000`, onde a ROM do chip procura o bootloader de 2o
estagio. A imagem cabe inteira na RAM, entao a propria ROM a carrega e
executa: nao ha bootloader separado nem tabela de particoes. **Isso
substitui o bootloader de qualquer projeto que ja esteja na placa.**

## Estado em hardware real

Testado num DevKit V1 (ESP32-D0WD-V3 rev 3.1), carregado na RAM: boot,
shell via UART, tick de 1000 Hz nos dois cores (TG0 no core 0, TG1 no
core 1), threads preemptivas nos dois cores, GPIO e boot pela flash.

## Limitacoes conhecidas / proximos passos

- **WiFi e Bluetooth nao estao incluidos.** Os stacks de radio da
  ESP32 sao blobs binarios fechados da Espressif que dependem
  internamente de APIs do FreeRTOS - nao existe stack de radio
  "bare-metal puro" para linkar aqui sem reimplementar uma camada de
  compatibilidade equivalente ao FreeRTOS. Ver discussao no inicio da
  conversa que gerou este projeto.
- Baud rate da UART usa apenas divisor inteiro (sem parte fracionaria)
  - erro desprezivel (<0.3%) para baud rates comuns, documentado em
    `drivers/uartDriver.cpp`.
- Sem MMU/protecao de memoria entre threads (esperado para um
  microkernel bare-metal deste escopo).
