/**
 * @file kernelLog.cpp
 * @brief Kernel log implementation (API documented in kernelLog.h).
 * @author Érick Radmann
 */

#include "kernelLog.h"
#include "clockDriver.h"
#include "spinlock.h"
#include "statusLed.h"
#include "uartDriver.h"

#define LOG_SIZE 4096u

static char logBuffer[LOG_SIZE];
static u32 logWritten = 0; /* total ever written; the buffer is circular */
static Spinlock logLock;
static bool booting = true; /* lines are also printed */

KernelLog::Line::Line(const char* subsystem, Level level) : length(0) {
    u32 now = ClockDriver::micros();
    *this << "[";
    number(now / 1000000u, 5, ' ');
    *this << ".";
    number(now % 1000000u, 6, '0');
    *this << "] " << subsystem << ": ";
    if (level == Level::Warning) *this << "warning: ";
    if (level == Level::Error) *this << "error: ";
    if (level != Level::Info) StatusLed::error();
}

KernelLog::Line::~Line() {
    text[length++] = '\n';
    /* held while printing, so lines from the two cores never mix */
    IrqSafeLockGuard guard(logLock);
    for (u32 i = 0; i < length; i++) {
        logBuffer[logWritten++ % LOG_SIZE] = text[i];
        if (!booting) continue;
        if (text[i] == '\n') UartDriver::putChar('\r');
        UartDriver::putChar(text[i]);
    }
}

KernelLog::Line& KernelLog::Line::operator<<(const char* s) {
    while (*s != '\0' && length < sizeof(text) - 1) text[length++] = *s++;
    return *this;
}

KernelLog::Line& KernelLog::Line::operator<<(u32 value) {
    number(value, 1, ' ');
    return *this;
}

void KernelLog::Line::number(u32 value, u32 width, char fill) {
    char digits[11];
    u32 at = sizeof(digits) - 1;
    digits[at] = '\0';
    do {
        digits[--at] = (char)('0' + value % 10);
        value /= 10;
    } while (value != 0);
    while (sizeof(digits) - 1 - at < width) digits[--at] = fill;
    *this << digits + at;
}

void KernelLog::endBoot() {
    IrqSafeLockGuard guard(logLock);
    booting = false;
}

void KernelLog::replay(void (*put)(char)) {
    u32 at = logWritten > LOG_SIZE ? logWritten - LOG_SIZE : 0;
    if (at > 0) {
        while (at < logWritten && logBuffer[at % LOG_SIZE] != '\n') at++; /* skip the cut line */
        at++;
    }
    for (; at < logWritten; at++) put(logBuffer[at % LOG_SIZE]);
}
