TOOLCHAIN_PREFIX := xtensa-esp32-elf-
# uses toolchain/bin/ if present; otherwise the toolchain installed by PlatformIO
TOOLCHAIN_BIN_DIR := $(firstword $(wildcard toolchain/bin/ \
    $(HOME)/.platformio/packages/toolchain-xtensa-esp-elf/bin/) toolchain/bin/)

.DEFAULT_GOAL := all

CC      := $(TOOLCHAIN_BIN_DIR)$(TOOLCHAIN_PREFIX)gcc
CXX     := $(TOOLCHAIN_BIN_DIR)$(TOOLCHAIN_PREFIX)g++
AS      := $(TOOLCHAIN_BIN_DIR)$(TOOLCHAIN_PREFIX)gcc
LD      := $(TOOLCHAIN_BIN_DIR)$(TOOLCHAIN_PREFIX)g++
OBJCOPY := $(TOOLCHAIN_BIN_DIR)$(TOOLCHAIN_PREFIX)objcopy
SIZE    := $(TOOLCHAIN_BIN_DIR)$(TOOLCHAIN_PREFIX)size

BUILD_DIR := build/obj
OUT_DIR   := build/out
TARGET    := $(OUT_DIR)/kernel

INCLUDES := -Iinclude -Ithird_party/monocypher

COMMON_FLAGS := -DBLAKE2_NO_UNROLLING -mabi=call0 -mlongcalls -mtext-section-literals \
                -ffreestanding -fno-builtin \
                -Wall -Wextra -Os -g -MMD $(INCLUDES)

# one section per function: the linker drops the unused parts of Monocypher
CFLAGS := $(COMMON_FLAGS) -std=c11 -ffunction-sections -fdata-sections

CXXFLAGS := $(COMMON_FLAGS) \
            -std=c++17 \
            -fno-exceptions \
            -fno-rtti \
            -fno-threadsafe-statics

ASFLAGS := $(COMMON_FLAGS) -x assembler-with-cpp

LDFLAGS := -mabi=call0 \
           -nostdlib \
           -Wl,--gc-sections \
           -Wl,-T,build/kernel.ld \
           -Wl,-Map,$(OUT_DIR)/kernel.map

SRCS_C_CXX := \
    kernel/kernelMain.cpp \
    kernel/scheduler.cpp \
    kernel/kernelHeap.cpp \
    kernel/interruptCore.cpp \
    kernel/smpControl.cpp \
    kernel/memFuncs.cpp \
    drivers/uartDriver.cpp \
    drivers/timerDriver.cpp \
    drivers/gpioDriver.cpp \
    drivers/flashDriver.cpp \
    drivers/clockDriver.cpp \
    drivers/i2cDriver.cpp \
    kernel/kernelLog.cpp \
    kernel/statusLed.cpp \
    kernel/programs.cpp \
    kernel/demoTasks.cpp \
    fs/persist.cpp \
    crypto/sha256.cpp \
    crypto/random.cpp \
    crypto/crc32.cpp \
    crypto/sha1.cpp \
    crypto/aes.cpp \
    crypto/tkip.cpp \
    ai/llama.cpp \
    net/sshServer.cpp \
    net/radioModule.cpp \
    net/wifi.cpp \
    net/bluetoothController.cpp \
    net/bluetooth.cpp \
    net/wpa.cpp \
    net/station.cpp \
    net/ip.cpp \
    net/dns.cpp \
    fs/vfs.cpp \
    shell/shell.cpp \
    shell/textCommands.cpp \
    shell/systemCommands.cpp \
    shell/hardwareCommands.cpp \
    shell/networkCommands.cpp \
    shell/selfTest.cpp

SRCS_C := \
    third_party/monocypher/monocypher.c \
    third_party/monocypher/monocypher-ed25519.c

SRCS_ASM := \
    boot/bootAsm.S

OBJS := $(patsubst %.cpp,$(BUILD_DIR)/%.o,$(SRCS_C_CXX))
OBJS += $(patsubst %.c,$(BUILD_DIR)/%.o,$(SRCS_C))
OBJS += $(patsubst %.S,$(BUILD_DIR)/%.o,$(SRCS_ASM))

-include $(OBJS:.o=.d)

ESPTOOL := esptool
PORT ?= /dev/ttyUSB0

.PHONY: all clean test test-board checktoolchain flash flash-erase flash-model radio flash-radio bluetooth flash-bluetooth run-ram monitor

all: checktoolchain $(TARGET).elf $(TARGET).bin $(TARGET)_esp.bin
	$(SIZE) $(TARGET).elf

checktoolchain:
	@if [ ! -x "$(CC)" ]; then \
		echo ""; \
		echo "ERROR: compiler not found or not executable:"; \
		echo "  $(CC)"; \
		echo ""; \
		exit 1; \
	fi
	@MACHINE=$$($(CC) -dumpmachine 2>/dev/null); \
	case "$$MACHINE" in \
		*lx106*) \
			echo ""; \
			echo "ERROR: LX106 toolchain detected."; \
			echo "This project requires the Xtensa LX6 ESP32 toolchain."; \
			echo ""; \
			exit 1; \
			;; \
		*esp32*|*xtensa*) \
			echo "Toolchain: $$MACHINE"; \
			;; \
		*) \
			echo ""; \
			echo "WARNING: could not verify ESP32 toolchain."; \
			echo "Target: '$$MACHINE'"; \
			echo ""; \
			;; \
	esac

# the inference loops and the encryption of every packet are worth the extra code size
$(BUILD_DIR)/ai/%.o $(BUILD_DIR)/crypto/aes.o: CXXFLAGS += -O2

$(BUILD_DIR)/%.o: %.cpp
	@mkdir -p $(dir $@)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: %.S
	@mkdir -p $(dir $@)
	$(AS) $(ASFLAGS) -c $< -o $@

$(TARGET).elf: $(OBJS)
	@mkdir -p $(OUT_DIR)
	$(LD) $(LDFLAGS) $(OBJS) -o $@

$(TARGET).bin: $(OUT_DIR)/kernelRam.elf
	$(OBJCOPY) -O binary $< $@

# the programs stay in flash; the kernel receives their size and CRC, to refuse those of another build
$(OUT_DIR)/programs.bin: $(TARGET).elf
	$(OBJCOPY) -O binary --gap-fill 0xFF -j .flash.rodata -j .flash.text $< $@

$(OUT_DIR)/kernelRam.elf: $(TARGET).elf $(OUT_DIR)/programs.bin
	python3 -c "import struct,sys,zlib; d=open(sys.argv[1],'rb').read(); open(sys.argv[2],'wb').write(struct.pack('<II',len(d),zlib.crc32(d)))" $(OUT_DIR)/programs.bin $(OUT_DIR)/programs.id
	$(OBJCOPY) -R .flash.rodata -R .flash.text --update-section .programsId=$(OUT_DIR)/programs.id $< $@

$(TARGET)_esp.bin: $(OUT_DIR)/kernelRam.elf
	$(ESPTOOL) --chip esp32 elf2image \
		--flash-mode dio \
		--flash-freq 20m \
		--flash-size 4MB \
		--min-rev-full 0 \
		--max-rev-full 399 \
		-o $@ \
		$<

# on the PC: LED patterns, I2C against a simulated device, heap, Bluetooth protocols, and network code against a software access point
test:
	@mkdir -p $(OUT_DIR)
	g++ -std=c++17 -w -fpermissive -Iinclude test/ledTest.cpp -o $(OUT_DIR)/ledTest && $(OUT_DIR)/ledTest
	g++ -std=c++17 -w -fpermissive -Iinclude test/i2cTest.cpp -o $(OUT_DIR)/i2cTest && $(OUT_DIR)/i2cTest
	g++ -std=c++17 -w -fpermissive -Iinclude -include test/net/host.h test/heapTest.cpp kernel/kernelHeap.cpp -o $(OUT_DIR)/heapTest && $(OUT_DIR)/heapTest
	g++ -std=c++17 -w -fpermissive -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -Iinclude -include vector -include test/net/host.h test/bluetoothTest.cpp -o $(OUT_DIR)/bluetoothTest && $(OUT_DIR)/bluetoothTest
	test/net/netTests.py

# on the board, through the serial port; creates and removes files only in /tmp
test-board:
	test/boardTests.py $(PORT)

flash-erase:
	$(ESPTOOL) --chip esp32 --port $(PORT) erase-flash

flash: $(TARGET)_esp.bin
	$(ESPTOOL) --chip esp32 --port $(PORT) write-flash \
		--flash-mode dio \
		--flash-freq 20m \
		--flash-size 4MB \
		0x1000 $(TARGET)_esp.bin 0x40000 $(OUT_DIR)/programs.bin

# language model used by the ai command (address must match ai/llama.cpp)
flash-model:
	$(ESPTOOL) --chip esp32 --port $(PORT) write-flash 0x240000 models/stories260K.mlm

# radio module: Espressif's PHY library (windowed ABI) plus a small bridge, kept out of the kernel image
RADIO_LIBS ?= $(HOME)/.platformio/packages/framework-arduinoespressif32-libs/esp32
RADIO      := $(OUT_DIR)/radio

radio: $(RADIO).mrf

$(RADIO).mrf: radio/radioModule.c radio/phyInitData.h radio/radio.ld tools/make-radio.py
	@mkdir -p $(OUT_DIR)
	$(CC) -mabi=windowed -mlongcalls -mtext-section-literals -ffreestanding -std=c11 -Wall -Wextra -Os \
		-ffunction-sections -fdata-sections -nostdlib -Wl,--gc-sections -Wl,-e,radioEntry \
		-Wl,-T,radio/radio.ld -Wl,-Map,$(RADIO).map radio/radioModule.c -L$(RADIO_LIBS)/lib \
		-Wl,--start-group -lpp -lphy -lrtc -lgcc -Wl,--end-group \
		-Wl,$(RADIO_LIBS)/ld/esp32.rom.ld -Wl,$(RADIO_LIBS)/ld/esp32.rom.libc-funcs.ld -o $(RADIO).elf
	tools/make-radio.py $(RADIO).elf $(OBJCOPY) $@

# address must match net/radioModule.cpp
flash-radio: $(RADIO).mrf
	$(ESPTOOL) --chip esp32 --port $(PORT) write-flash 0x2A0000 $<

# Bluetooth module: Espressif's controller library, loaded in the place of the radio module; a part runs from flash
BLUETOOTH := $(OUT_DIR)/bluetooth

bluetooth: $(BLUETOOTH).mrf

$(BLUETOOTH).mrf: radio/bluetoothModule.c radio/phyInitData.h radio/bluetooth.ld tools/make-radio.py
	@mkdir -p $(OUT_DIR)
	$(CC) -mabi=windowed -mlongcalls -mtext-section-literals -ffreestanding -std=gnu11 -Wall -Wextra -Os \
		-ffunction-sections -fdata-sections -nostdlib -Wl,--gc-sections -Wl,-e,bluetoothEntry \
		-Wl,-T,radio/bluetooth.ld -Wl,-Map,$(BLUETOOTH).map radio/bluetoothModule.c -L$(RADIO_LIBS)/lib \
		-Wl,--start-group -lbtdm_app -lphy -lrtc -lgcc -Wl,--end-group \
		-Wl,$(RADIO_LIBS)/ld/esp32.rom.ld -Wl,$(RADIO_LIBS)/ld/esp32.rom.libc-funcs.ld \
		-Wl,$(RADIO_LIBS)/ld/esp32.rom.newlib-nano.ld -Wl,$(RADIO_LIBS)/ld/esp32.rom.libgcc.ld -o $(BLUETOOTH).elf
	tools/make-radio.py $(BLUETOOTH).elf $(OBJCOPY) $@

# address must match net/radioModule.cpp
flash-bluetooth: $(BLUETOOTH).mrf
	$(ESPTOOL) --chip esp32 --port $(PORT) write-flash 0x2C0000 $<

# runs the kernel from RAM without writing the flash; the programs in flash must be of the same build
run-ram: $(TARGET)_esp.bin
	$(ESPTOOL) --chip esp32 --port $(PORT) --no-stub --after no-reset load-ram $<

monitor:
	python3 -m serial.tools.miniterm $(PORT) 115200 --raw

clean:
	rm -rf $(BUILD_DIR) $(OUT_DIR)