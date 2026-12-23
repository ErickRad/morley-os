/**
 * @file kernelHeap.h
 * @brief Kernel memory allocator.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/* Simple allocator for internal kernel use (thread stacks, VFS
 * nodes, buffers). Strategy: free list of blocks with first fit and basic
 * merging of adjacent free neighbours. It is not a sophisticated allocator,
 * but it is predictable and enough for a small teaching microkernel. */

extern "C" {
    /**
     * @brief Sets up the heap as a single free block.
     * @param heapStart start of the region
     * @param heapSize region size in bytes
     * @author Érick Radmann
     */
    void kernelHeapInit(u8* heapStart, u32 heapSize);
    /**
     * @brief Adds another region, used when the previous ones have no room.
     * @param start start of the region, multiple of 16
     * @param size region size in bytes, multiple of 4
     * @author Érick Radmann
     */
    void kernelHeapAdd(u8* start, u32 size);
    /**
     * @brief Memory that some hardware needs at a fixed address.
     * @author Érick Radmann
     */
    struct HeapPlace {
        u32 start;
        u32 end;
    };
    /**
     * @brief Tells which places kernelHeapAlloc should use only when there is no other room.
     * @param places list in order of address, which must remain valid
     * @param count places in the list
     * @author Érick Radmann
     */
    void kernelHeapAvoid(const HeapPlace* places, u32 count);
    /**
     * @brief Allocates one exact place.
     * @param place addresses, multiples of 4
     * @return false if any part of it is in use
     * @author Érick Radmann
     */
    bool kernelHeapTake(const HeapPlace* place);
    /**
     * @brief Allocates memory.
     * @param size size in bytes
     * @param alignment power-of-2 alignment; 0 uses 4
     * @return aligned pointer, or nullptr if there is no room
     * @author Érick Radmann
     */
    u8*  kernelHeapAlloc(u32 size, u32 alignment);
    /**
     * @brief Allocates memory that may be in the places of kernelHeapAvoid, which leaves larger pieces for the others.
     * @param size size in bytes; the caller must free it before the hardware needs the place
     * @return pointer, or nullptr if there is no room anywhere
     * @author Érick Radmann
     */
    u8*  kernelHeapBorrow(u32 size);
    /**
     * @brief Changes the size of a block without moving it.
     * @param ptr pointer returned by kernelHeapAlloc with alignment 4
     * @param size new size in bytes
     * @return false if there is no free memory right after it; the block stays as it was
     * @author Érick Radmann
     */
    bool kernelHeapResize(u8* ptr, u32 size);
    /**
     * @brief Frees memory and merges neighbouring free blocks.
     * @param ptr pointer returned by kernelHeapAlloc; nullptr is ignored
     * @author Érick Radmann
     */
    void kernelHeapFree(u8* ptr);
    /**
     * @brief Sum of the free blocks.
     * @return free bytes (may be fragmented)
     * @author Érick Radmann
     */
    u32  kernelHeapFreeBytes();
    /**
     * @brief Sum of the blocks in use.
     * @return bytes in use
     * @author Érick Radmann
     */
    u32  kernelHeapUsedBytes();
}
