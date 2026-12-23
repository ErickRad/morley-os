/**
 * @file radioModule.c
 * @brief Radio module: the only code built for the windowed ABI, linked with Espressif's PHY library.
 *
 * The kernel loads this module from flash and calls the functions in radioEntry
 * through windowedCallAsm, with interrupts blocked on the current core.
 * @author Érick Radmann
 */
#include <stdint.h>

#define REG(address) (*(volatile uint32_t*)(address))

#define DPORT_WIFI_CLK_EN_REG 0x3FF000CC
#define DPORT_CORE_RST_EN_REG 0x3FF000D0
#define RTC_CNTL_DIG_PWC_REG  0x3FF48084
#define RTC_CNTL_DIG_ISO_REG  0x3FF48088
#define MAC_CONTROL_REG       0x3FF73CB8
#define APB_SAFE_REG          0x3FF40078

#define WIFI_CLOCKS     0x000007CF /* Wi-Fi bits and the ones shared with Bluetooth */
#define MODEM_RESETS    0x0000021D /* baseband and MAC, for Wi-Fi and Bluetooth */
#define WIFI_MAC_RESET  0x00000004
#define FULL_CALIBRATION 2
#define NO_SAVED_DATA    1 /* ESP_CAL_DATA_CHECK_FAIL: calibration was still done */

/* Espressif libphy, libpp and ROM */
int register_chipv7_phy(const uint8_t* initData, void* calibration, int mode);
void hal_init(void);
void ic_enable_rx(void);
void chip_v7_set_chan_nomac(uint8_t channel, uint8_t secondary);
void disable_wifi_agc(void);
void enable_wifi_agc(void);
void tx_pwctrl_background(int unknown0, int unknown1);
void ets_delay_us(uint32_t microseconds);
extern uint32_t g_ticks_per_us_pro;

#include "phyInitData.h"

static uint32_t calibration[476]; /* esp_phy_calibration_data_t */

/**
 * @brief Powers, calibrates and starts the radio and the MAC receiver.
 * @return 0, or the PHY library error
 * @author Érick Radmann
 */
static int radioStart(void) {
    g_ticks_per_us_pro = 240; /* used by the ROM delay function */
    REG(RTC_CNTL_DIG_PWC_REG) &= ~(1u << 17);
    REG(DPORT_WIFI_CLK_EN_REG) |= WIFI_CLOCKS;
    ets_delay_us(10);
    REG(DPORT_CORE_RST_EN_REG) |= MODEM_RESETS;
    REG(DPORT_CORE_RST_EN_REG) &= ~MODEM_RESETS;
    REG(RTC_CNTL_DIG_ISO_REG) &= ~(1u << 28);

    int error = register_chipv7_phy(phyInitData, calibration, FULL_CALIBRATION);
    if (error != 0 && error != NO_SAVED_DATA) return error;

    REG(DPORT_CORE_RST_EN_REG) |= WIFI_MAC_RESET;
    REG(DPORT_CORE_RST_EN_REG) &= ~WIFI_MAC_RESET;
    REG(0x3FF73084) &= 0x7FFFFFFF;
    REG(MAC_CONTROL_REG) &= 0xFFFFE800;
    hal_init();
    ic_enable_rx();
    return 0;
}

/**
 * @brief Tunes to a 20 MHz channel, with the MAC paused.
 * @param channel 1 to 13
 * @return always 0
 * @author Érick Radmann
 */
static int radioSetChannel(int channel) {
    REG(MAC_CONTROL_REG) |= 0x17FF;
    for (int i = 0; i < 1000 && (REG(MAC_CONTROL_REG) & 0x2000) != 0; i++) ets_delay_us(1);
    chip_v7_set_chan_nomac(channel, 0);
    disable_wifi_agc();
    REG(MAC_CONTROL_REG) &= 0xFFFFE800;
    enable_wifi_agc();
    return 0;
}

/**
 * @brief Corrects the transmit power, which drifts with temperature.
 * @return always 0
 * @author Érick Radmann
 */
static int radioAdjustPower(int unused) {
    (void)unused;
    tx_pwctrl_background(1, 0);
    return 0;
}

static uint32_t receiveMemory[2016]; /* 5 buffers of 1600 bytes and their descriptors */

/** What the kernel may use; the layout must match RadioEntry in net/wifi.cpp. */
__attribute__((section(".entry"), used)) const struct {
    int (*start)(void);
    int (*setChannel)(int channel);
    void* receiveMemory;
    uint32_t receiveBytes;
    int (*adjustPower)(int unused);
} radioEntry = { radioStart, radioSetChannel, receiveMemory, sizeof(receiveMemory), radioAdjustPower };

/* Services the libraries expect from the operating system */

/**
 * @brief Reads a register safely while the other core uses the APB bus.
 * @param address register address
 * @return value read
 * @author Érick Radmann
 */
uint32_t esp_dport_access_reg_read(uint32_t address) {
    (void)REG(APB_SAFE_REG);
    return REG(address);
}

/**
 * @brief Does nothing: the module always runs with interrupts blocked.
 * @author Érick Radmann
 */
void phy_enter_critical(void) {}

/**
 * @brief Does nothing: the module always runs with interrupts blocked.
 * @author Érick Radmann
 */
void phy_exit_critical(void) {}

/**
 * @brief Drops the library's debug messages.
 * @return always 0
 * @author Érick Radmann
 */
int phy_printf(const char* format, ...) {
    (void)format;
    return 0;
}

/**
 * @brief Crystal frequency.
 * @return MHz
 * @author Érick Radmann
 */
int rtc_get_xtal(void) { return 40; }
