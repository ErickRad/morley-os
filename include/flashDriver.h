/**
 * @file flashDriver.h
 * @brief Acesso direto a flash SPI.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Leitura, escrita e apagamento da flash pelo controlador SPI1.
 * 
 * Seguro porque o kernel roda todo da RAM: nada le a flash pelo cache.
 * Usar de uma unica thread.
 * @author Érick Radmann
 */
class FlashDriver {
public:
    static constexpr u32 SECTOR_SIZE = 4096;

    /**
     * @brief Configura o SPI1 e identifica o chip.
     * @return false se a flash nao responder
     * @author Érick Radmann
     */
    static bool init();

    /**
     * @brief Le bytes.
     * @param address endereco na flash
     * @param out destino
     * @param length quantidade de bytes
     * @author Érick Radmann
     */
    static void read(u32 address, u8* out, u32 length);

    /**
     * @brief Apaga um setor (todos os bytes viram 0xFF).
     * @param address endereco dentro do setor
     * @return false se passar do tempo limite
     * @author Érick Radmann
     */
    static bool eraseSector(u32 address);

    /**
     * @brief Grava em area ja apagada.
     * @param address endereco na flash
     * @param data bytes de origem
     * @param length quantidade de bytes
     * @return false se passar do tempo limite
     * @author Érick Radmann
     */
    static bool write(u32 address, const u8* data, u32 length);
};
