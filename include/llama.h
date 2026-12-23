/**
 * @file llama.h
 * @brief Local language model.
 * @author Érick Radmann
 */

#pragma once

#include "kernelTypes.h"

/**
 * @brief Runs a small Llama language model stored in flash.
 * | The weights are 8-bit and are read from flash as they are needed, so the
 * model does not have to fit in RAM. Use from a single thread.
 * @author Érick Radmann
 */
class Llama {
public:
    /**
     * @brief Options of one generation.
     * @author Érick Radmann
     */
    struct Options {
        u32 maxTokens;
        float temperature; /* 0 always picks the most likely token */
        u32 seed;
    };

    /**
     * @brief Measurements of one generation.
     * @author Érick Radmann
     */
    struct Stats {
        u32 tokens;
        u32 microseconds;
    };

    /**
     * @brief Receives generated text.
     * @param text bytes, not zero-terminated
     * @param length number of bytes
     * @return false to stop
     * @author Érick Radmann
     */
    typedef bool (*EmitFn)(const char* text, u32 length);

    /**
     * @brief Continues a text.
     * @param prompt start of the text
     * @param options generation options
     * @param emit receives the prompt and the generated text
     * @param stats receives the measurements
     * @return nullptr, or the reason it failed
     * @author Érick Radmann
     */
    static const char* generate(const char* prompt, const Options& options, EmitFn emit, Stats* stats);
};
