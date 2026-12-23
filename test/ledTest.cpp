/**
 * @file ledTest.cpp
 * @brief Checks each pattern of the status LED on the PC.
 * @author Érick Radmann
 */

#include <cassert>
#include <cstdio>
#include <string>

#define writeReg32 hardwareWrite /* replaced below */
#include "kernelTypes.h"
#undef writeReg32
#include "hwRegs.h"

static bool lit;
static u32 now;

/**
 * @brief Records what the LED code writes to the pin.
 * @param address register
 * @author Érick Radmann
 */
static void writeReg32(u32 address, u32) { lit = address == GPIO_OUT_W1TS_REG; }

#include "clockDriver.h"
#include "gpioDriver.h"
#include "scheduler.h"
#include "station.h"
static Station::State network;
Station::State Station::state() { return network; }
u32 Scheduler::currentTick() { return now; }
u32 ClockDriver::micros() { return now * 1000; }
#include "../kernel/statusLed.cpp"
void GpioDriver::write(u32, bool high) {
    StatusLed::release();
    lit = high;
}

/**
 * @brief Watches the LED.
 * @param ms time to watch
 * @param step time between looks
 * @return one character per look: # lit, . dark
 * @author Érick Radmann
 */
static std::string watch(u32 ms, u32 step) {
    std::string seen;
    for (u32 i = 0; i < ms; i++) {
        StatusLed::tick(now++);
        if (i % step == 0) seen += lit ? '#' : '.';
    }
    return seen;
}

/**
 * @brief Runs the checks.
 * @return 0
 * @author Érick Radmann
 */
int main() {
    StatusLed::start();
    assert(lit);
    assert(watch(2000, 100) == "#...................");
    network = Station::State::Joining;
    assert(watch(2000, 100) == "#.#.#.#.#.#.#.#.#.#.");
    network = Station::State::Waiting;
    assert(watch(2000, 100) == "##########..........");
    network = Station::State::Joined;
    assert(watch(2000, 100) == "#..#................");
    StatusLed::session(true);
    assert(watch(2000, 100) == "#..#..#.............");
    StatusLed::command(true);
    assert(watch(2000, 100) == std::string(20, '#'));
    StatusLed::command(false);
    StatusLed::session(false);
    now = 1000; /* in the dark part */
    StatusLed::command(true);
    StatusLed::command(false);
    assert(watch(100, 10) == "########..");
    now = 1000;
    StatusLed::error();
    assert(watch(700, 50).find("#.#.#.#.#") != std::string::npos && !lit);
    now = 0xFFFFFF00u; /* the tick counter wraps around */
    StatusLed::error();
    watch(700, 50);
    assert((s32)(errorUntil - now) <= 0);
    GpioDriver::write(StatusLed::PIN, true); /* someone else uses the pin */
    watch(2000, 100);
    assert(lit && !StatusLed::isActive());
    puts("ok   status LED");
}
