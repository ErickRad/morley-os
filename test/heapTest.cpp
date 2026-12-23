/**
 * @file heapTest.cpp
 * @brief Random use of the kernel heap on the PC: no block may overlap or change, and nothing may be lost.
 * @author Érick Radmann
 */

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include "kernelHeap.h"

/* one thread: locks have nothing to do */
extern "C" u32 disableIrqReturnState() { return 0; }
extern "C" void restoreIrqState(u32) {}
extern "C" void spinlockAcquireAsm(volatile u32*) {}
extern "C" void spinlockReleaseAsm(volatile u32*) {}

/**
 * @brief Runs every check.
 * @return 0; a failed check aborts
 * @author Érick Radmann
 */
int main() {
    /* the heap keeps addresses in 32 bits */
    u8* memory = (u8*)mmap(nullptr, 98304, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    kernelHeapInit(memory, 98304);
    u32 empty = kernelHeapFreeBytes(), moved = 0, resized = 0;
    struct { u8* p; u32 size; u8 mark; } blocks[40] = {};
    for (u32 i = 0; i < 300000; i++) {
        auto& b = blocks[rand() % 40];
        for (u32 k = 0; k < b.size; k += 7) assert(b.p[k] == b.mark);
        if (b.size > 0) assert(b.p[b.size - 1] == b.mark);
        u32 size = 1 + rand() % (rand() % 8 == 0 ? 20000 : 600);
        if (b.p != nullptr && rand() % 2 == 0) {
            if (!kernelHeapResize(b.p, size)) continue;
            resized++;
        } else {
            kernelHeapFree(b.p);
            b.p = kernelHeapAlloc(size, 4);
            moved++;
        }
        b.size = b.p != nullptr ? size : 0;
        b.mark = (u8)rand();
        if (b.p != nullptr) memset(b.p, b.mark, b.size);
        assert(((unsigned long)b.p & 3) == 0);
    }
    for (auto& b : blocks) kernelHeapFree(b.p);
    assert(kernelHeapFreeBytes() == empty && kernelHeapUsedBytes() == 0 && moved > 1000 && resized > 1000);
    puts("heap: ok");
}
