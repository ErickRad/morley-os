#pragma once

#include "kernelTypes.h"

/* Alocador simples para uso interno do kernel (stacks de thread, nos do
 * VFS, buffers). Estrategia: free list de blocos com first-fit + coalescing
 * basico ao liberar vizinhos adjacentes. Nao e um allocator sofisticado,
 * mas e determinístico e suficiente para um microkernel didático. */

extern "C" {
    void kernelHeapInit(u8* heapStart, u32 heapSize);
    u8*  kernelHeapAlloc(u32 size, u32 alignment);
    void kernelHeapFree(u8* ptr);
    u32  kernelHeapFreeBytes();
    u32  kernelHeapUsedBytes();
}
