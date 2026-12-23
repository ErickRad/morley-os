/**
 * @file statusLed.cpp
 * @brief Status LED implementation (API documented in statusLed.h).
 * @author Érick Radmann
 */

#include "statusLed.h"
#include "clockDriver.h"
#include "gpioDriver.h"
#include "hwRegs.h"
#include "scheduler.h"
#include "station.h"

#define SLOT_MS       100u
#define SLOTS         20u  /* a pattern lasts 2 s; bit 0 comes first */
#define ONE_BLINK     0x00001u
#define TWO_BLINKS    0x00009u
#define THREE_BLINKS  0x00049u
#define SLOW          0x003FFu
#define FAST          0x55555u
#define COMMAND_MIN_MS 80u /* makes the shortest command visible */
#define ERROR_MS      600u
#define FLASH_MS      50u

static volatile bool active, commandRuns, sessionOpen, panicked;
static volatile u32 commandUntil, errorUntil; /* ticks */

/**
 * @brief Changes the LED without releasing it.
 * @param on true to light it
 * @author Érick Radmann
 */
static void light(bool on) {
    writeReg32(on ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, 1u << StatusLed::PIN);
}

void StatusLed::start() {
    GpioDriver::write(PIN, true);
    active = true;
}

void StatusLed::release() { active = false; }

bool StatusLed::isActive() { return active; }

void StatusLed::tick(u32 now) {
    if (!active || panicked) return;
    if ((s32)(errorUntil - now) > 0) return light((errorUntil - now) / FLASH_MS % 2 == 0);
    Station::State network = Station::state();
    u32 pattern = ONE_BLINK;
    if (network == Station::State::Joining) pattern = FAST;
    else if (commandRuns || (s32)(commandUntil - now) > 0) return light(true);
    else if (sessionOpen) pattern = THREE_BLINKS;
    else if (network == Station::State::Joined) pattern = TWO_BLINKS;
    else if (network != Station::State::Off) pattern = SLOW;
    light(pattern >> now / SLOT_MS % SLOTS & 1);
}

void StatusLed::command(bool running) {
    if (running) commandUntil = Scheduler::currentTick() + COMMAND_MIN_MS;
    commandRuns = running;
}

void StatusLed::session(bool open) { sessionOpen = open; }

void StatusLed::error() { errorUntil = Scheduler::currentTick() + ERROR_MS; }

void StatusLed::panic() {
    panicked = true;
    GpioDriver::write(PIN, true);
    for (;;) light(ClockDriver::micros() / (FLASH_MS * 1000u) % 2 == 0);
}
