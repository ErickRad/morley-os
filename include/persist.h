/**
 * @file persist.h
 * @brief Copia dos arquivos na flash.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Salva e restaura os arquivos do VFS.
 * 
 * Usa duas areas alternadas: se faltar energia durante save(), a copia anterior continua valida.
 * /tmp nao e salvo.
 * @author Érick Radmann
 */
class Persist {
public:
    /**
     * @brief Resultado de save().
     * @author Érick Radmann
     */
    enum class Result { Ok, NoFlash, TooBig, WriteError };

    /**
     * @brief Grava todos os arquivos e diretorios do usuario.
     * @return Ok, ou o motivo da falha
     * @author Érick Radmann
     */
    static Result save();

    /**
     * @brief Recria os arquivos da copia mais recente.
     * @return false se nao houver copia valida
     * @author Érick Radmann
     */
    static bool load();
};
