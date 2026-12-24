/**
 * @file heapTest.cpp
 * @brief Random use of the kernel heap on the PC: no block may overlap or change, nothing may be lost, and the places
 * reserved for the hardware must remain free while there is other room.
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
    u32 base = (u32)(unsigned long)memory + 64;
    HeapPlace places[] = { { base, base + 10000 }, { base + 32000, base + 39000 }, { base + 55000, base + 55052 } };
    u32 whole = kernelHeapFreeBytes();
    kernelHeapAvoid(places, 3);
    u8* small[60];
    for (u8*& p : small) p = kernelHeapAlloc(1 + rand() % 1000, rand() % 2 ? 4 : 16);
    for (const HeapPlace& place : places) assert(kernelHeapTake(&place)); /* the others stayed away */
    assert(!kernelHeapTake(&places[1]));
    for (const HeapPlace& place : places) memset((void*)(unsigned long)place.start, 0xFF, place.end - place.start);
    for (u8* p : small) kernelHeapFree(p);
    for (const HeapPlace& place : places) kernelHeapFree((u8*)(unsigned long)place.start);
    assert(kernelHeapFreeBytes() == whole && kernelHeapUsedBytes() == 0);
    for (u32 round = 0; round < 3000; round++) { /* not even a few bytes may be left between a block and a place */
        u8* blocks[40];
        for (u8*& p : blocks) {
            p = kernelHeapAlloc(1 + rand() % 900, 4);
            if (rand() % 4 == 0) kernelHeapResize(p, 1 + rand() % 1500);
        }
        for (const HeapPlace& place : places) assert(kernelHeapTake(&place));
        for (const HeapPlace& place : places) kernelHeapFree((u8*)(unsigned long)place.start);
        for (u8* p : blocks) kernelHeapFree(p);
    }
    u8 *lent = kernelHeapBorrow(8192), *second = kernelHeapBorrow(8192);
    assert((u32)(unsigned long)lent < places[0].end && (u32)(unsigned long)second < places[1].start);
    kernelHeapFree(lent), kernelHeapFree(second);
    u8* all = kernelHeapAlloc(98304 - 100, 4); /* without other room, even those places are used */
    assert(all != nullptr && !kernelHeapTake(&places[0]));
    kernelHeapFree(all);
    /* another region right after the first one, except for a hole: no block may cross it */
    u8* other = (u8*)mmap(nullptr, 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    kernelHeapAdd(other, 65536);
    assert(kernelHeapAlloc(98304, 4) == nullptr);
    u8 *lower = kernelHeapAlloc(98304 - 100, 4), *upper = kernelHeapAlloc(65536 - 100, 4);
    assert(lower != nullptr && upper > other && upper < other + 65536 && !kernelHeapResize(lower, 98304 + 1000));
    kernelHeapFree(lower), kernelHeapFree(upper);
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
