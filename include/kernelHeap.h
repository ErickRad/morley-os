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
     * @brief Allocates memory.
     * @param size size in bytes
     * @param alignment power-of-2 alignment; 0 uses 4
     * @return aligned pointer, or nullptr if there is no room
     * @author Érick Radmann
     */
    u8*  kernelHeapAlloc(u32 size, u32 alignment);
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
