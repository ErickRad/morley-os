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
- **CPU a 240 MHz** com o PLL ligado pelo proprio kernel
  (`drivers/clockDriver.cpp`) e FPU disponivel em todas as threads.
- **IA local**: o comando `ai` continua um texto com um modelo de linguagem
  que roda no proprio chip (veja abaixo).
- **Log de boot** com tempo e subsistema de cada linha; `dmesg` mostra de novo.
- Heap allocator proprio (free-list, first-fit, coalescing) -
  `kernel/kernelHeap.cpp`.
- VFS em memoria com diretorios, arquivos, paths relativos/absolutos -
  `fs/vfs.cpp`.
- **Shell interativo via UART0** (115200 baud) com mais de 40 comandos
  (`help` lista todos): arquivos, tarefas (`ps`, `kill`, `renice`), pinos
  (`gpio`, `blink`), registradores (`peek`, `poke`), pipes (`|`),
  redirecionamento (`>`, `>>`), aspas, historico (setas) e Ctrl+C.
- **Diretorios no estilo Unix**: `/bin /dev /etc /home /proc /tmp /var`.
  `/dev/gpioN` e `/dev/led` controlam pinos (`echo 1 > /dev/led`) e
  `/proc` mostra o estado do kernel. Os arquivos ficam na RAM; `sync` (ou
  `reboot`) grava uma copia na flash, restaurada no boot. `/tmp` nao e salvo.
- **Servidor SSH** no proprio chip, pela porta serial (veja abaixo).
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

## IA local

```bash
make flash-model     # uma vez: grava o modelo (290 KB) na flash, em 0x240000
```

```
ai Once upon a time              # continua o texto; Ctrl+C interrompe
ai -n 100 -t 0 The little dog    # ate 100 tokens, sempre a mesma resposta
ai -t 80 -s 7 One day            # temperatura 0.80, semente 7
```

O modelo e o stories260K, de Andrej Karpathy
([tinyllamas](https://huggingface.co/karpathy/tinyllamas), licenca MIT),
convertido para 8 bits por `tools/convert-model.py`. Tem 260 mil parametros:
escreve historias infantis curtas em ingles, cerca de 15 a 17 tokens por
segundo. **Nao e um assistente**: nao responde perguntas nem entende portugues.
Os pesos sao lidos da flash a cada token, porque nao cabem na RAM.

## SSH

O servidor SSH roda na ESP32 e usa a porta USB como transporte. O programa
`tools/morley-ssh.py` (precisa de `pyserial`) liga o `ssh` do PC a ela. Feche
o `make monitor` antes: a porta so aceita um programa por vez.

```bash
tools/morley-ssh.py --setup ~/.ssh/id_ed25519.pub              # uma unica vez
ssh -o ProxyCommand="tools/morley-ssh.py" root@morley          # shell
ssh -o ProxyCommand="tools/morley-ssh.py" root@morley ps       # um comando
tools/morley-ssh.py --listen 0.0.0.0:2222                      # aceita a rede
```

- Algoritmos: curve25519-sha256, ssh-ed25519 e chacha20-poly1305, com strict
  kex. Login so por chave publica, usuario `root`, uma sessao por vez.
- As primitivas sao do [Monocypher](https://monocypher.org) 4.0.2
  (`third_party/`). O protocolo foi escrito para este projeto e **nao passou
  por auditoria externa**: nao exponha a internet.
- `--setup` envia uma semente aleatoria, porque com o radio desligado o
  gerador do chip nao tem entropia garantida. Ela e trocada na flash antes de cada conexao.
- A chave do servidor e a semente ficam **sem cifra** na flash, e o console
  serial e root sem senha: quem tem acesso fisico controla a placa.
- Use sempre `morley-ssh.py`, nao um repassador generico como `socat`: ele
  corta o cliente antes de a serial voltar a ser um console.

## Estado em hardware real

Testado num DevKit V1 (ESP32-D0WD-V3 rev 3.1), a 240 MHz: boot,
shell via UART, tick de 1000 Hz nos dois cores (TG0 no core 0, TG1 no
core 1), threads preemptivas nos dois cores, GPIO, boot pela
flash, arquivos na flash, SSH e o modelo de linguagem.

## Limitacoes conhecidas / proximos passos

- **WiFi e Bluetooth nao estao incluidos.** As bibliotecas da Espressif sao
  binarios fechados que dependem de um RTOS e usam a ABI "windowed"; este
  kernel usa CALL0.
- Baud rate da UART usa apenas divisor inteiro (sem parte fracionaria)
  - erro desprezivel (<0.3%) para baud rates comuns, documentado em
    `drivers/uartDriver.cpp`.
- Sem MMU/protecao de memoria entre threads (esperado para um
  microkernel bare-metal deste escopo).
