/**
 * @file kernelHeap.cpp
 * @brief First-fit heap that merges free blocks.
 * @author Érick Radmann
 */

#include "kernelHeap.h"
#include "spinlock.h"

/**
 * @brief Header stored before each block.
 * @author Érick Radmann
 */
struct HeapBlockHeader {
    u32 size;              /* usable size (without the header) */
    bool isFree;
    HeapBlockHeader* next;
    HeapBlockHeader* prev;
};

static HeapBlockHeader* heapListHead = nullptr;
static u8* heapRegionStart = nullptr;
static u32 heapRegionSize = 0;
static Spinlock heapLock;
static u32 totalUsed = 0;

#define HEAP_HEADER_SIZE (sizeof(HeapBlockHeader))
#define HEAP_MIN_SPLIT_SIZE 32

extern "C" void kernelHeapInit(u8* heapStart, u32 heapSize) {
    heapRegionStart = heapStart;
    heapRegionSize = heapSize;

    heapListHead = (HeapBlockHeader*)heapStart;
    heapListHead->size = heapSize - HEAP_HEADER_SIZE;
    heapListHead->isFree = true;
    heapListHead->next = nullptr;
    heapListHead->prev = nullptr;
    totalUsed = 0;
}

/**
 * @brief Rounds up.
 * @param value value
 * @param alignment power of 2
 * @return aligned value
 * @author Érick Radmann
 */
static u32 alignUp(u32 value, u32 alignment) {
    return (value + (alignment - 1)) & ~(alignment - 1);
}

extern "C" u8* kernelHeapAlloc(u32 size, u32 alignment) {
    if (alignment == 0) alignment = 4;

    IrqSafeLockGuard guard(heapLock);

    HeapBlockHeader* block = heapListHead;
    while (block != nullptr) {
        if (block->isFree) {
            u8* dataStart = (u8*)block + HEAP_HEADER_SIZE;
            u8* alignedStart = (u8*)alignUp((u32)dataStart, alignment);
            u32 paddingForAlign = (u32)(alignedStart - dataStart);
            u32 neededSize = size + paddingForAlign;

            if (block->size >= neededSize) {
                /* split the block if enough room is left for another
                   useful block after the allocation (avoids excessive
                   fragmentation into tiny blocks) */
                if (block->size >= neededSize + HEAP_HEADER_SIZE + HEAP_MIN_SPLIT_SIZE) {
                    HeapBlockHeader* newBlock =
                        (HeapBlockHeader*)((u8*)block + HEAP_HEADER_SIZE + neededSize);
                    newBlock->size = block->size - neededSize - HEAP_HEADER_SIZE;
                    newBlock->isFree = true;
                    newBlock->next = block->next;
                    newBlock->prev = block;
                    if (block->next != nullptr) {
                        block->next->prev = newBlock;
                    }
                    block->next = newBlock;
                    block->size = neededSize;
                }

                block->isFree = false;
                totalUsed += block->size;
                return alignedStart;
            }
        }
        block = block->next;
    }

    return nullptr; /* out of memory */
}

/**
 * @brief Merges the block with the next one, if that is free.
 * @param block heap block
 * @author Érick Radmann
 */
static void tryCoalesceWithNext(HeapBlockHeader* block) {
    if (block->next != nullptr && block->next->isFree) {
        HeapBlockHeader* nextBlock = block->next;
        block->size += HEAP_HEADER_SIZE + nextBlock->size;
        block->next = nextBlock->next;
        if (nextBlock->next != nullptr) {
            nextBlock->next->prev = block;
        }
    }
}

extern "C" void kernelHeapFree(u8* ptr) {
    if (ptr == nullptr) return;

    IrqSafeLockGuard guard(heapLock);

    /* walks the list looking for the block whose data area contains ptr,
       since there may be alignment padding between the header and ptr */
    HeapBlockHeader* block = heapListHead;
    while (block != nullptr) {
        u8* dataStart = (u8*)block + HEAP_HEADER_SIZE;
        u8* dataEnd = dataStart + block->size;
        if (!block->isFree && ptr >= dataStart && ptr < dataEnd) {
            block->isFree = true;
            if (totalUsed >= block->size) {
                totalUsed -= block->size;
            }
            tryCoalesceWithNext(block);
            if (block->prev != nullptr && block->prev->isFree) {
                tryCoalesceWithNext(block->prev);
            }
            return;
        }
        block = block->next;
    }
}

extern "C" u32 kernelHeapFreeBytes() {
    IrqSafeLockGuard guard(heapLock);
    u32 free = 0;
    HeapBlockHeader* block = heapListHead;
    while (block != nullptr) {
        if (block->isFree) free += block->size;
        block = block->next;
    }
    return free;
}

extern "C" u32 kernelHeapUsedBytes() {
    IrqSafeLockGuard guard(heapLock);
    return totalUsed;
}
