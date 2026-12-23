/**
 * @file kernelHeap.cpp
 * @brief Heap first-fit com juncao de blocos livres.
 * @author Érick Radmann
 */

#include "kernelHeap.h"
#include "spinlock.h"

/**
 * @brief Cabecalho gravado antes de cada bloco.
 * @author Érick Radmann
 */
struct HeapBlockHeader {
    u32 size;              /* tamanho utilizavel (sem contar o header) */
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
 * @brief Arredonda para cima.
 * @param value valor
 * @param alignment potencia de 2
 * @return valor alinhado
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
                /* divide o bloco se sobrar espaco suficiente para outro
                   bloco util depois da alocacao (evita fragmentacao
                   excessiva em blocos minusculos) */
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

    return nullptr; /* sem memoria disponivel */
}

/**
 * @brief Junta o bloco com o seguinte, se este estiver livre.
 * @param block bloco do heap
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

    /* varre a lista procurando o bloco cujo espaco de dados contem ptr,
       pois pode haver padding de alinhamento entre o header e ptr */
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
