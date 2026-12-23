/**
 * @file kernelHeap.h
 * @brief Alocador de memoria do kernel.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/* Alocador simples para uso interno do kernel (stacks de thread, nos do
 * VFS, buffers). Estrategia: free list de blocos com first-fit + coalescing
 * basico ao liberar vizinhos adjacentes. Nao e um allocator sofisticado,
 * mas e determinístico e suficiente para um microkernel didático. */

extern "C" {
    /**
     * @brief Prepara o heap com um unico bloco livre.
     * @param heapStart inicio da regiao
     * @param heapSize tamanho da regiao em bytes
     * @author Érick Radmann
     */
    void kernelHeapInit(u8* heapStart, u32 heapSize);
    /**
     * @brief Reserva memoria.
     * @param size tamanho em bytes
     * @param alignment alinhamento em potencia de 2; 0 usa 4
     * @return ponteiro alinhado, ou nullptr se nao houver espaco
     * @author Érick Radmann
     */
    u8*  kernelHeapAlloc(u32 size, u32 alignment);
    /**
     * @brief Libera memoria e junta blocos livres vizinhos.
     * @param ptr ponteiro devolvido por kernelHeapAlloc; nullptr e ignorado
     * @author Érick Radmann
     */
    void kernelHeapFree(u8* ptr);
    /**
     * @brief Soma dos blocos livres.
     * @return bytes livres (podem estar fragmentados)
     * @author Érick Radmann
     */
    u32  kernelHeapFreeBytes();
    /**
     * @brief Soma dos blocos em uso.
     * @return bytes em uso
     * @author Érick Radmann
     */
    u32  kernelHeapUsedBytes();
}
