/**
 * @file persist.h
 * @brief Copy of the files in flash.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Saves and restores the VFS files.
 * 
 * Alternates between two slots: if power fails during save(), the previous copy stays valid.
 * /tmp is not saved.
 * @author Érick Radmann
 */
class Persist {
public:
    /**
     * @brief Result of save().
     * @author Érick Radmann
     */
    enum class Result { Ok, NoFlash, TooBig, WriteError };

    /**
     * @brief Writes all user files and directories.
     * @return Ok, or the reason for the failure
     * @author Érick Radmann
     */
    static Result save();

    /**
     * @brief Recreates the files of the newest copy.
     * @return false if there is no valid copy
     * @author Érick Radmann
     */
    static bool load();
};
