# Bare-metal microkernel for the ESP32 (Xtensa LX6, dual-core)

A kernel written from scratch in C++ (no ESP-IDF, no Arduino, no FreeRTOS). The
chip's ROM loads the kernel into RAM; the shell and its commands stay in flash and
the kernel runs them from there.

## Features

- Bare-metal boot: Xtensa vectors, core detection through PRID and one stack
  per core.
- **Real SMP**: both cores (PRO_CPU and APP_CPU) are started and run the
  scheduler (`kernel/smpControl.cpp`, sequence based on ESP-IDF's official
  `cpu_start.c`).
- **Preemptive multithreaded scheduler with anti-starvation**: fixed priorities
  plus *aging* (a ready thread that does not run gains effective priority until
  it is chosen). A thread that receives what it waits for runs at once, on either
  core, without waiting for the next tick. See `kernel/scheduler.cpp`.
- **Semaphores and mutexes** that wait without using the processor
  (`include/semaphore.h`, `include/mutex.h`) and interrupts for the drivers
  (`include/interrupts.h`). `selftest` checks and times them.
- **Context switching under the CALL0 ABI**, which avoids the complexity of
  Xtensa's sliding register windows. See `boot/bootAsm.S`.
- **Spinlock and TicketLock** (`include/spinlock.h`) built on Xtensa's native
  atomic instruction, `S32C1I`.
- **240 MHz CPU**, with the PLL started by the kernel itself
  (`drivers/clockDriver.cpp`), and the FPU available to every thread.
- **Local AI**: the `ai` command continues a text with a language model that
  runs on the chip itself (see below).
- **Quiet console**: only the boot log is shown. Later messages (Wi-Fi, network, SSH,
  threads) are stored: `dmesg` shows them all, `dmesg | grep wifi` only one subsystem.
- **Programs in flash**: the shell, its commands and the SSH server are executed
  directly from flash through the cache (`kernel/programs.cpp`), so RAM only holds the
  kernel and the data of what is running. 1.7 MB is free for new commands.
- Own heap allocator (free list, first fit, merging of free blocks) in
  `kernel/kernelHeap.cpp`, over the 281 KB that the kernel does not use, in several regions. What is not in use
  (radio, SSH session, web page, Bluetooth) takes no memory.
- In-memory file system with directories, files and relative or absolute paths
  in `fs/vfs.cpp`.
- **Interactive shell on UART0** (115200 baud) with more than 120 commands, named and
  used as in Linux (see below), pipes (`|`), redirection (`>`, `>>`), `;`, `&&`, `||`,
  quotes, comments, scripts, history (arrow keys) and Ctrl+C.
- **Users and permissions**: `root` and `morley`, with passwords, login, `su`, `sudo`,
  `chmod` and `chown` (see Security).
- **Unix-style directories**: `/bin /dev /etc /home /proc /tmp /var`.
  `/dev/gpioN` and `/dev/led` control pins (`echo 1 > /dev/led`) and `/proc`
  shows the state of the kernel. Files live in RAM; `sync` (or `reboot`) saves a
  copy to flash, which is restored at boot. `/tmp` is not saved.
- **Status LED** (D2, GPIO 2): the number of blinks tells what Morley is doing
  (1 idle, 2 Wi-Fi connected, 3 SSH session), and commands, errors and a stopped
  kernel have their own patterns. `led` lists them; `led off` frees the pin.
- **Wi-Fi client**: scans, joins open and WPA2 networks, gets an address by DHCP,
  looks up names, pings, downloads and serves SSH, with Morley's own WPA2, IP and TCP code (see below).
- **Bluetooth Low Energy**: SSH without a network or cable, and a scan of the devices
  around, at the same time as the Wi-Fi (see below).
- **Web page** to see the board and control the pins you choose from a phone, with
  HTTPS and a password (see below).
- **SSH server** on the chip itself, over Wi-Fi, Bluetooth or the serial port (see below).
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
- `build/out/programs.bin` - shell and commands, which stay in flash
- `build/out/kernel.map` - memory and symbol map

The code builds without warnings under `-Wall -Wextra`. Kernel code goes to IRAM
(`0x40080000` onwards), heap and data to DRAM (`0x3FFAFFF0` onwards), and the programs
are seen at `0x400D0000` (code) and `0x3F400000` (constants).

| Flash      | Size   | Contents                              |
|------------|--------|---------------------------------------|
| `0x001000` | 252 KB | kernel, copied to RAM at boot         |
| `0x040000` | 1.7 MB | programs, run from flash              |
| `0x200000` | 256 KB | files saved by `sync`, two copies     |
| `0x240000` | 384 KB | language model                        |
| `0x2A0000` | 256 KB | radio module (Wi-Fi and Bluetooth), partly run from flash |

A new command is a function in one of the `shell/` files, a line in
`include/commands.h` and another in the table of `shell/shell.cpp`. Only core 0 can
run code from flash: tasks for core 1 belong in `kernel/`.

## Running on the board

### Option A - RAM (temporary, gone at the next reset or power cycle)

Good for quick iterations during development. It loads the kernel into RAM and
runs it, without writing anything to the flash. The programs in flash must be of the
same build; otherwise the kernel says so and stops. Use `make flash` after changing
anything in `shell/`:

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

This writes the kernel at `0x1000`, where the chip's ROM looks for the
second-stage bootloader, and the programs at `0x40000`. The kernel fits in RAM, so the
ROM itself loads and starts it: there is no separate bootloader and no partition table. **This
replaces the bootloader of any project already on the board.**

## Commands

`help | less` lists everything and `man NAME` explains one command.

| Group      | Commands |
|------------|----------|
| Files      | `ls tree find cd pwd mkdir rmdir touch rm cp mv stat file du df chmod chown basename dirname realpath sync` |
| Text       | `cat less more nano head tail grep sed sort uniq cut tr nl rev tac wc tee cmp diff hexdump base64 cksum sha256sum write append echo seq` |
| Users      | `sudo su passwd whoami id who` |
| Tasks      | `selftest ps top kill pkill pgrep renice run sh time watch xargs sleep test true false` |
| Hardware   | `gpio blink led adc pwm i2cdetect i2cget i2cset sensors lshw lscpu nproc arch lsblk mount free peek poke random` |
| Network    | `wifi bluetooth web ping traceroute host nslookup wget curl nc ntpdate ifconfig ip route arp netstat ss hostname sshd` |
| System     | `ai date uptime uname dmesg logger history help man which clear exit reboot poweroff halt panic` |

```
adc 34                          # voltage of an analog pin, 0 to about 3.1 V
pwm 18 50 7.5                   # 50 Hz with 7.5% of the time on: a servo in the middle
i2cdetect                       # devices on SDA 21 and SCL 22
ntpdate && date                 # the clock starts empty at every boot
echo -3 > /etc/timezone         # hours from UTC
wget http://192.168.1.10/a.txt  # http only
ps | grep net && echo running
nano start.sh; sh start.sh      # one command per line, # starts a comment
```

- The prompt ends in `#` for root and `$` for morley. `su morley` changes to the
  ordinary user, and `exit` goes back.
- `sed` replaces plain text (no regular expressions). The shell has no variables, no
  `*` in names, no `<` and no `&`; `blink` and `run` are the tasks for the background.
- Files, downloads and command output live in RAM: about 245 KB in total,
  or 200 KB with the Bluetooth on. An SSH session takes 18 KB while it is open. `ai` takes up to 115 KB of it while it writes, less with a small `-n`.
- PWM works on up to 4 pins at a time. The temperature of `sensors` is not calibrated.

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
and writes short children's stories in English at about 18 tokens per
second, also with Wi-Fi connected. **It is not an assistant**: it does not answer questions. The weights are
read from flash for every token, because they do not fit in RAM.

## Wi-Fi

```bash
make flash-radio     # once: builds the module of Wi-Fi and Bluetooth and writes it to flash at 0x2A0000
```

The kernel and this module must be of the same version: run it again after updating Morley.

```
wifi scan             # networks in range, with channel, signal and security
wifi join "My home"   # asks for the password; saved for the next boots
wifi status           # state, signal and address
wifi leave            # disconnects and forgets the network
```

- **Supported**: 2.4 GHz networks that are open or use WPA2 with a password
  (AES). In WPA/WPA2 mixed mode, broadcasts may still use TKIP; Morley's own
  traffic always uses AES. **Not supported**: 5 GHz, WPA3 only, company logins,
  WEP, WPA1, hidden networks and IPv6.
- `/etc/wifi` holds the network name and the key derived from the password. The
  key opens that network, but does not reveal the password.
- If the network disappears, Morley keeps trying to come back. Open SSH sessions
  survive interruptions of a few seconds.
- The radio is calibrated by Espressif's closed library (`libphy`, with parts of
  `libpp`; Apache-2.0). It uses another calling convention (the windowed ABI), so
  it is built as a separate module (`radio/`), loaded from flash when first
  needed and entered through `windowedCallAsm` in `boot/bootAsm.S`. `make radio`
  takes the libraries from PlatformIO's `framework-arduinoespressif32-libs` package.
- Everything else is Morley's own code: frames (`net/wifi.cpp`), joining
  (`net/station.cpp`), WPA2 (`net/wpa.cpp`), names (`net/dns.cpp`) and ARP, DHCP, ping,
  UDP and TCP (`net/ip.cpp`). The register map comes from
  [esp32-open-mac](https://github.com/esp32-open-mac/esp32-open-mac) (MIT) and
  [esp-wifi-hal](https://github.com/esp32-open-mac/esp-wifi-hal) (MIT or Apache-2.0).
- `test/net/netTests.py` runs this code on the PC against a software access point
  and the TCP/IP of Linux, with lost, forged and corrupted frames. It needs no
  board and no root.

## Bluetooth

```bash
bluetooth on           # announces the board as "morley"
bluetooth scan         # devices around, with signal and name; it only listens
bluetooth status
bluetooth off
```

Then, on a Linux PC with Bluetooth (needs `python3-dbus` and `python3-gi`) and with
your key already installed (see SSH):

```bash
ssh -o ProxyCommand="tools/morley-ssh.py --bluetooth" root@morley
```

- **Wi-Fi and Bluetooth work at the same time.** They share one antenna: the Bluetooth has
  priority and the Wi-Fi takes it only to transmit. The two together leave about 200 KB of
  memory. It uses the same module as the Wi-Fi (`make flash-radio`). After a reboot the
  Bluetooth is off.
- Connecting takes about 1.3 seconds and files come at about 40 KB/s. One PC at a time.
- **The Bluetooth link has no password of its own.** Only SSH answers on it, with the
  same keys and encryption as over Wi-Fi. Someone near the board can still connect
  without logging in and keep the console waiting; Ctrl+C on the console ends that.
- **Not supported**: classic Bluetooth (audio, keyboards), pairing, and using other
  devices, such as sensors, from the board.
- The lower half (radio and timing) is Espressif's closed controller
  (`libbtdm_app`, Apache-2.0), in the radio module (`radio/bluetoothModule.c`).
  The upper half (HCI, L2CAP, ATT and GATT with the Nordic UART service) is Morley's own
  code in `net/bluetooth.cpp`. `test/bluetoothTest.cpp` gives it 400,000 malformed
  packets on the PC.

## SSH

The SSH server runs on the ESP32. Install your key once, through the USB port,
then connect over Wi-Fi to the address shown by `wifi status`:

```bash
tools/morley-ssh.py --setup ~/.ssh/id_ed25519.pub              # only once
ssh root@192.168.1.50                                          # over Wi-Fi
```

Without Wi-Fi, `tools/morley-ssh.py` (needs `pyserial`) carries the connection
through the USB port. Close `make monitor` first: only one program can use the
port at a time.

```bash
ssh -o ProxyCommand="tools/morley-ssh.py" root@morley          # shell
ssh -o ProxyCommand="tools/morley-ssh.py" root@morley ps       # one command
tools/morley-ssh.py --listen 0.0.0.0:2222                      # accept the network
```

- Algorithms: curve25519-sha256, ssh-ed25519 and chacha20-poly1305, with strict
  kex. Public key login only, as `root` or `morley`, one session at a time (a
  second client waits for its turn). Inside a session, `wget`, `curl` and `nc` open
  their own connections; there may be 3 at a time in all.
- The primitives come from [Monocypher](https://monocypher.org) 4.0.2
  (`third_party/`). The protocol was written for this project and **has not been
  externally audited**: do not expose it to the internet.
- `--setup` sends a random seed, because with the radio off the chip's generator
  has no guaranteed entropy. The seed is replaced in flash before the first
  connection of each boot.
- **The serial console waits while a Wi-Fi or Bluetooth session is open**, because they share the
  same shell. Any key shows a notice, and Ctrl+C ends the session. Anyone on the
  same network can also keep it waiting for up to 30 seconds by connecting without logging
  in; each new attempt then waits longer, up to 32 seconds.
- Keys in `/etc/ssh/authorized_keys` enter as either user; keys in
  `/home/.ssh/authorized_keys` enter only as `morley`.
- Always use `morley-ssh.py`, not a generic relay such as `socat`: it cuts the
  client off before the serial port becomes a console again.

## Web page

Shows the state of the board (memory, signal, temperature, tasks, analog inputs) and controls
pins, from any browser in the same network. It is off until you set it up:

```
web password            # its own password, not the one of root
web pins 2,4,18         # the only pins the page may show or change; none by default
web on                  # shows the address; stays on after a reboot
web status
web off
```

A pin that is allowed can be turned on and off or make a square wave (PWM). GPIO 34 to 39
are inputs, and only show their state; their voltage appears without being allowed.

- **It uses HTTPS** (TLS 1.3); `http://` only sends the browser there. Nobody but the board vouches for
  its certificate, so the browser shows a warning the first time. Compare the SHA-256 fingerprint in
  the details of the certificate with the one of `web status`, and only then accept it: if they are
  different, someone is in the middle. The certificate changes if the address of the board changes.
- **The password never travels**, not even encrypted: every request is signed with a key derived from
  it and numbered. Still, accepting a false certificate would let someone replace the page and
  receive what you type.
- The TLS code was written for this project, checked against OpenSSL and Chrome, and **has not been
  audited by others**: do not expose it to the internet.
- It takes about 6 KB of memory while on, and 14 KB more while a page is open. One connection is
  served at a time; with several pages open they take turns.

Programs can use the same interface. `GET /api/hello` gives a salt and a session; the other
requests are `GET /api/state`, `POST /api/pin?n=4&v=1` and `POST /api/pwm?n=4&hz=50&on=75`
(on for 75 thousandths of the time):

```python
import hashlib, hmac, json, ssl, urllib.request

address = "192.168.1.50"
certificate = ssl.get_server_certificate((address, 443))  # compare its fingerprint once, and keep it in a file
trust = ssl.create_default_context(cadata=certificate)

def ask(method, path, **headers):
    request = urllib.request.Request(f"https://{address}{path}", method=method, headers=headers)
    return json.load(urllib.request.urlopen(request, context=trust))

hello = ask("GET", "/api/hello")
key = hashlib.pbkdf2_hmac("sha256", b"the password", bytes.fromhex(hello["salt"]), 10000)

def call(number, method, path):  # number: 1, 2, 3...
    head = f"{hello['session']} {number} "
    signature = hmac.new(key, (head + method + " " + path).encode(), "sha256").hexdigest()
    return ask(method, path, **{"X-Morley": head + signature})

call(1, "POST", "/api/pin?n=4&v=1")
print(call(2, "GET", "/api/state"))
```

## Security

Morley comes **without passwords**: the serial console opens as root, and `su` and `sudo`
ask for nothing. To close it:

```
passwd root           # from now on the console asks for a login, also after a reboot
passwd morley         # optional: the password morley types in sudo
passwd -d root        # removes it again
```

- `sudo` asks for the password of the user, or of root if the user has none, and remembers
  it for 5 minutes; `dmesg | grep sudo` shows its use. Wrong passwords make the next
  attempt wait longer, up to 30 seconds.
- `/etc/web` keeps the key of the web page and only root reads it; whoever reads it can use the page.
- `/etc/shadow` keeps only a salted Argon2id hash, and only root reads it. It uses 8 KB of
  memory, far less than on a PC: choose a long password.
- SSH uses keys, never these passwords. An authorized root key still enters if you forget them.
- Morley's programs stop the kernel if a buffer on the stack is overrun, instead of going on.

What it does **not** protect from:

- **Physical access.** The flash is not encrypted and the chip accepts any firmware through the
  USB port, so whoever holds the board can read the SSH and Wi-Fi keys or remove the passwords.
  The chip can prevent this (flash encryption and secure boot), but that is irreversible.
- **Faults in the kernel.** The ESP32 has no memory protection between tasks as used here:
  permissions are checked by the commands, and a bug in one of them reaches everything.
- **The network.** `wget` and `curl` use http, without encryption, and the code has not been
  audited by others. Do not expose the board to the internet.

## Status on real hardware

Tested on a DevKit V1 (ESP32-D0WD-V3 rev 3.1) at 240 MHz: boot, UART shell,
1000 Hz tick and preemptive threads on both cores (TG0 on core 0, TG1 on core 1),
GPIO, analog inputs, PWM, booting from flash, programs and files in flash, SSH, the
language model, Wi-Fi, access to the Internet, Bluetooth and the web page. I2C was tested against a simulated
device and an empty bus, not yet with a real device.

- `make test` runs the tests of the PC: LED patterns, I2C, heap, cryptography, network and Bluetooth.
- `make test-board` tries the commands on the board through the serial port.

## Known limitations

- `wget` and `curl` have no HTTPS; only the web page does. The radio sends at 6 to 48 Mbit/s, with the power measured at boot: it is
  not corrected as the chip heats up.
- There is no USB: the ESP32 has no USB controller (nor xHCI). The connector of the
  board goes to a separate chip that only converts USB to serial.
- The UART baud rate uses only an integer divider (no fractional part). The error
  is negligible (below 0.3%) at common baud rates.
- Keys typed while `ai` or `sleep` is running are lost, except Ctrl+C.
- There is no MMU or memory protection between threads.
