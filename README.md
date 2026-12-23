# Bare-metal microkernel for the ESP32 (Xtensa LX6, dual-core)

A kernel written from scratch in C++ (no ESP-IDF, no Arduino, no FreeRTOS). The
chip's ROM loads it straight into RAM and it runs from there.

## Features

- Bare-metal boot: Xtensa vectors, core detection through PRID and one stack
  per core.
- **Real SMP**: both cores (PRO_CPU and APP_CPU) are started and run the
  scheduler (`kernel/smpControl.cpp`, sequence based on ESP-IDF's official
  `cpu_start.c`).
- **Preemptive multithreaded scheduler with anti-starvation**: fixed priorities
  plus *aging* (a ready thread that does not run gains effective priority until
  it is chosen). See `kernel/scheduler.cpp`.
- **Context switching under the CALL0 ABI**, which avoids the complexity of
  Xtensa's sliding register windows. See `boot/bootAsm.S`.
- **Spinlock and TicketLock** (`include/spinlock.h`) built on Xtensa's native
  atomic instruction, `S32C1I`.
- **240 MHz CPU**, with the PLL started by the kernel itself
  (`drivers/clockDriver.cpp`), and the FPU available to every thread.
- **Local AI**: the `ai` command continues a text with a language model that
  runs on the chip itself (see below).
- **Boot log** with the time and subsystem of each line; `dmesg` shows it again.
- Own heap allocator (free list, first fit, merging of free blocks) in
  `kernel/kernelHeap.cpp`.
- In-memory file system with directories, files and relative or absolute paths
  in `fs/vfs.cpp`.
- **Interactive shell on UART0** (115200 baud) with more than 40 commands
  (`help` lists them all): files, tasks (`ps`, `kill`, `renice`), pins (`gpio`,
  `blink`), registers (`peek`, `poke`), pipes (`|`), redirection (`>`, `>>`),
  quotes, history (arrow keys) and Ctrl+C.
- **Unix-style directories**: `/bin /dev /etc /home /proc /tmp /var`.
  `/dev/gpioN` and `/dev/led` control pins (`echo 1 > /dev/led`) and `/proc`
  shows the state of the kernel. Files live in RAM; `sync` (or `reboot`) saves a
  copy to flash, which is restored at boot. `/tmp` is not saved.
- **Wi-Fi scan** (`wifi scan`): receive only for now (see below).
- **SSH server** on the chip itself, through the serial port (see below).
- Timer driver (Timer Groups 0 and 1) that generates the scheduler tick on each
  core.

## Building

You need the `xtensa-esp32-elf` toolchain and `esptool`. The Makefile looks for
the toolchain in `toolchain/bin/` and then in PlatformIO's
`toolchain-xtensa-esp-elf` package. Last tested with GCC 15.2.0.

```bash
make clean
make all
```

This produces:
- `build/out/kernel.elf` - binary with debug symbols
- `build/out/kernel.bin` - raw binary image
- `build/out/kernel_esp.bin` - image in the format the ESP32 ROM loads
- `build/out/kernel.map` - memory and symbol map

The code builds without warnings under `-Wall -Wextra`. Code goes to IRAM
(`0x40080000` onwards), data and heap to DRAM (`0x3FFB0000` onwards).

## Running on the board

### Option A - RAM (temporary, gone at the next reset or power cycle)

Good for quick iterations during development. It loads the kernel into RAM and
runs it, without writing anything to the flash:

```bash
make run-ram         # builds the image and loads it with esptool
make monitor         # opens the serial monitor (Ctrl+] to quit)
```

The monitor only shows what happens after it connects; press Enter to see the
prompt.

### Option B - Flash (permanent, survives reset and power cycle)

```bash
make flash
```

This writes the image at `0x1000`, where the chip's ROM looks for the
second-stage bootloader. The whole image fits in RAM, so the ROM itself loads and
starts it: there is no separate bootloader and no partition table. **This
replaces the bootloader of any project already on the board.**

## Local AI

```bash
make flash-model     # once: writes the model (290 KB) to flash at 0x240000
```

```
ai Once upon a time              # continues the text; Ctrl+C stops it
ai -n 100 -t 0 The little dog    # up to 100 tokens, always the same answer
ai -t 80 -s 7 One day            # temperature 0.80, seed 7
```

The model is stories260K by Andrej Karpathy
([tinyllamas](https://huggingface.co/karpathy/tinyllamas), MIT licence),
converted to 8 bits by `tools/convert-model.py`. It has 260 thousand parameters
and writes short children's stories in English at about 15 to 18 tokens per
second. **It is not an assistant**: it does not answer questions. The weights are
read from flash for every token, because they do not fit in RAM.

## Wi-Fi

```bash
make flash-radio     # once: builds the radio module and writes it to flash at 0x2A0000
```

`wifi scan` lists the networks in range, with channel, signal and whether they
are secured. **That is all for now**: Morley cannot transmit or join a network yet.

- The radio is calibrated by Espressif's closed library (`libphy`, with parts of
  `libpp`; Apache-2.0). It uses another calling convention (the windowed ABI), so
  it is built as a separate 47 KB module (`radio/`), loaded from flash on the first
  scan and entered through `windowedCallAsm` in `boot/bootAsm.S`. `make radio` takes
  the libraries from PlatformIO's `framework-arduinoespressif32-libs` package.
- Receiving frames is Morley's own code (`net/wifi.cpp`), based on the registers
  documented by [esp32-open-mac](https://github.com/esp32-open-mac/esp32-open-mac) (MIT).
- After the first scan the radio stays on until the next reboot.

## SSH

The SSH server runs on the ESP32 and uses the USB port as its transport.
`tools/morley-ssh.py` (needs `pyserial`) connects the PC's `ssh` to it. Close
`make monitor` first: only one program can use the port at a time.

```bash
tools/morley-ssh.py --setup ~/.ssh/id_ed25519.pub              # only once
ssh -o ProxyCommand="tools/morley-ssh.py" root@morley          # shell
ssh -o ProxyCommand="tools/morley-ssh.py" root@morley ps       # one command
tools/morley-ssh.py --listen 0.0.0.0:2222                      # accept the network
```

- Algorithms: curve25519-sha256, ssh-ed25519 and chacha20-poly1305, with strict
  kex. Public key login only, user `root`, one session at a time.
- The primitives come from [Monocypher](https://monocypher.org) 4.0.2
  (`third_party/`). The protocol was written for this project and **has not been
  externally audited**: do not expose it to the internet.
- `--setup` sends a random seed, because with the radio off the chip's generator
  has no guaranteed entropy. The seed is replaced in flash before each connection.
- The server key and the seed are stored **unencrypted** in flash, and the serial
  console is root without a password: anyone with physical access controls the
  board.
- Always use `morley-ssh.py`, not a generic relay such as `socat`: it cuts the
  client off before the serial port becomes a console again.

## Status on real hardware

Tested on a DevKit V1 (ESP32-D0WD-V3 rev 3.1) at 240 MHz: boot, UART shell,
1000 Hz tick and preemptive threads on both cores (TG0 on core 0, TG1 on core 1),
GPIO, booting from flash, files in flash, SSH, the language model and Wi-Fi scan.

## Known limitations

- **Wi-Fi only receives**: no transmitting, joining networks or TCP/IP. There is
  no Bluetooth.
- The UART baud rate uses only an integer divider (no fractional part). The error
  is negligible (below 0.3%) at common baud rates.
- Keys typed while `ai` or `sleep` is running are lost, except Ctrl+C.
- There is no MMU or memory protection between threads.
