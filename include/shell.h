/**
 * @file shell.h
 * @brief Shell interativo.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Shell com comandos no estilo Unix.
 * @author Érick Radmann
 */
class Shell {
public:
    /**
     * @brief Prepara os diretorios e arquivos iniciais.
     *
     * cria a arvore de diretorios (/bin /dev /etc /home /proc /tmp /var)
     * @author Érick Radmann
     */
    static void init();

    /**
     * @brief Le e executa linhas para sempre.
     *
     * funcao de entrada de thread (loop infinito)
     * @param arg nao usado
     * @author Érick Radmann
     */
    static void runLoop(void* arg);
};
