/**
 * @file llama.cpp
 * @brief Llama inference engine (API documented in llama.h).
 * @author Érick Radmann
 */

#include "llama.h"
#include "clockDriver.h"
#include "crc32.h"
#include "flashDriver.h"
#include "kernelHeap.h"

#define MODEL_ADDRESS 0x240000u
#define MODEL_MAX_BYTES 0x1C0000u
#define MAX_LAYERS 5u
#define MAX_CONTEXT 256u
#define MAX_KV_DIM 32u
#define TOKEN_BYTES 11u
#define FIRST_BYTE_TOKEN 3u      /* ids 3..258 stand for the raw bytes 0..255 */
#define FIRST_TEXT_TOKEN 259u
#define TOKEN_BEGIN 1u
#define TOKEN_END 2u

/**
 * @brief Header written by tools/convert-model.py.
 * @author Érick Radmann
 */
struct ModelHeader {
    u32 magic; /* "MLM1" */
    u32 crc;   /* of everything after this field */
    u32 bodyLength;
    u32 dim, hidden, layers, heads, kvHeads, vocab, context;
};

/**
 * @brief Vocabulary entry.
 * @author Érick Radmann
 */
struct Token {
    float score;
    u8 length;
    char text[TOKEN_BYTES];
};

/**
 * @brief Quantized vector kept for past positions.
 * @author Érick Radmann
 */
struct CachedVector {
    float scale;
    s8 values[MAX_KV_DIM];
};

/* one block for each layer, only during a generation: large pieces may be missing when other tasks run */
static CachedVector* keyCache[MAX_LAYERS];
static CachedVector* valueCache[MAX_LAYERS];

/**
 * @brief Working memory, allocated for the duration of one generation.
 * @author Érick Radmann
 */
struct Workspace {
    Token vocab[512];
    float norms[(2 * MAX_LAYERS + 1) * 64];
    float logits[512];
    float x[64], normed[64], attended[64], query[64], key[MAX_KV_DIM], value[MAX_KV_DIM];
    float hidden1[172], hidden3[172];
    float scores[MAX_CONTEXT];
    float rope[8];
    s8 quantized[172] __attribute__((aligned(4)));
    u8 rows[2048] __attribute__((aligned(4)));
    u32 prompt[MAX_CONTEXT];
};

static ModelHeader model;
static Workspace* w = nullptr;
static u32 ropeAddress, embeddingAddress, layersAddress;

/* ---------------------------------------------- math without the C library */

/**
 * @brief Reinterprets bits as a float.
 * @param bits IEEE 754 bits
 * @return value
 * @author Érick Radmann
 */
static inline float fromBits(u32 bits) {
    union { u32 i; float f; } u = { bits };
    return u.f;
}

/**
 * @brief Reciprocal square root.
 * @param x positive value
 * @return 1 / sqrt(x)
 * @author Érick Radmann
 */
static inline float inverseSqrt(float x) {
    union { float f; u32 i; } u = { x };
    float y = fromBits(0x5F3759DFu - (u.i >> 1));
    for (u32 i = 0; i < 3; i++) y *= 1.5f - 0.5f * x * y * y;
    return y;
}

/**
 * @brief Reciprocal; the compiler's own division needs the windowed libgcc.
 * @param x positive value
 * @return 1 / x
 * @author Érick Radmann
 */
static inline float inverse(float x) {
    float y = inverseSqrt(x);
    return y * y;
}

/**
 * @brief Exponential, with a relative error below 1e-5.
 * @param x exponent
 * @return e^x, clamped outside [-80, 80]
 * @author Érick Radmann
 */
static float exponential(float x) {
    if (x < -80.0f) return 0.0f;
    if (x > 80.0f) x = 80.0f;
    float t = x * 1.44269504f; /* e^x = 2^t */
    s32 whole = (s32)t;
    if (t < 0.0f) whole--;
    float f = t - (float)whole;
    float p = 1.0f + f * (0.693147181f + f * (0.240226507f + f * (0.0555041087f +
              f * (0.00961812911f + f * (0.00133335581f + f * 0.000154035304f)))));
    return p * fromBits((u32)(whole + 127) << 23);
}

/**
 * @brief Turns scores into probabilities in place.
 * @param v values
 * @param n number of values
 * @author Érick Radmann
 */
static void softmax(float* v, u32 n) {
    float max = v[0];
    for (u32 i = 1; i < n; i++) {
        if (v[i] > max) max = v[i];
    }
    float sum = 0.0f;
    for (u32 i = 0; i < n; i++) sum += v[i] = exponential(v[i] - max);
    float scale = inverse(sum);
    for (u32 i = 0; i < n; i++) v[i] *= scale;
}

/**
 * @brief Root-mean-square normalization.
 * @param out result
 * @param in input
 * @param weights learned gains
 * @param n number of values
 * @author Érick Radmann
 */
static void normalize(float* out, const float* in, const float* weights, u32 n) {
    float sum = 0.0f;
    for (u32 i = 0; i < n; i++) sum += in[i] * in[i];
    float scale = inverseSqrt(sum * inverse((float)n) + 1e-5f);
    for (u32 i = 0; i < n; i++) out[i] = in[i] * weights[i] * scale;
}

/**
 * @brief Quantizes a vector to 8 bits.
 * @param out result
 * @param in input
 * @param n number of values
 * @return scale that restores the values
 * @author Érick Radmann
 */
static float quantize(s8* out, const float* in, u32 n) {
    float max = 1e-9f;
    for (u32 i = 0; i < n; i++) {
        float a = in[i] < 0.0f ? -in[i] : in[i];
        if (a > max) max = a;
    }
    float toInt = 127.0f * inverse(max);
    for (u32 i = 0; i < n; i++) {
        float v = in[i] * toInt;
        out[i] = (s8)(s32)(v < 0.0f ? v - 0.5f : v + 0.5f);
    }
    return max * (1.0f / 127.0f);
}

/**
 * @brief Dot product of 8-bit vectors.
 * @param a first vector
 * @param b second vector
 * @param n number of values, a multiple of 4
 * @return sum of the products
 * @author Érick Radmann
 */
static inline s32 dot(const s8* a, const s8* b, u32 n) {
    s32 sum = 0;
    for (u32 i = 0; i < n; i += 4) {
        sum += a[i] * b[i] + a[i + 1] * b[i + 1] + a[i + 2] * b[i + 2] + a[i + 3] * b[i + 3];
    }
    return sum;
}

/* ------------------------------------------------------------------- model */

/**
 * @brief Multiplies a matrix stored in flash by a vector.
 * @param out result, one value per row
 * @param in vector
 * @param rows number of rows
 * @param columns number of columns
 * @param address first row in flash; moved past the matrix
 * @author Érick Radmann
 */
static void multiply(float* out, const float* in, u32 rows, u32 columns, u32* address) {
    float inputScale = quantize(w->quantized, in, columns);
    u32 rowBytes = 4 + columns;
    u32 perRead = sizeof(w->rows) / rowBytes;
    for (u32 row = 0; row < rows; row += perRead) {
        u32 count = rows - row < perRead ? rows - row : perRead;
        FlashDriver::read(*address, w->rows, count * rowBytes);
        *address += count * rowBytes;
        const u8* p = w->rows;
        for (u32 i = 0; i < count; i++, p += rowBytes) {
            out[row + i] = (float)dot(w->quantized, (const s8*)p + 4, columns) * *(const float*)p * inputScale;
        }
    }
}

/**
 * @brief Applies the rotary position embedding.
 * @param v vector made of whole heads
 * @param n number of values
 * @param headSize values per head
 * @author Érick Radmann
 */
static void rotate(float* v, u32 n, u32 headSize) {
    for (u32 i = 0; i < n; i += 2) {
        const float* r = w->rope + (i % headSize);
        float a = v[i], b = v[i + 1];
        v[i] = a * r[0] - b * r[1];
        v[i + 1] = a * r[1] + b * r[0];
    }
}

/**
 * @brief Attention of one layer over all positions so far; reads w->normed, writes w->attended.
 * @param layer layer number
 * @param position current position
 * @author Érick Radmann
 */
static void attend(u32 layer, u32 position) {
    u32 headSize = model.dim / model.heads;
    u32 sharing = model.heads / model.kvHeads; /* query heads per key/value head */
    s8 q[16] __attribute__((aligned(4)));
    float rootScale = inverseSqrt((float)headSize);
    for (u32 i = 0; i < model.dim; i++) w->attended[i] = 0.0f;

    for (u32 head = 0; head < model.heads; head++) {
        float queryScale = quantize(q, w->query + head * headSize, headSize) * rootScale;
        u32 offset = head / sharing * headSize;
        for (u32 p = 0; p <= position; p++) {
            const CachedVector& k = keyCache[layer][p];
            w->scores[p] = (float)dot(q, k.values + offset, headSize) * queryScale * k.scale;
        }
        softmax(w->scores, position + 1);
        float* out = w->attended + head * headSize;
        for (u32 p = 0; p <= position; p++) {
            const CachedVector& v = valueCache[layer][p];
            float weight = w->scores[p] * v.scale;
            for (u32 i = 0; i < headSize; i++) out[i] += weight * (float)v.values[offset + i];
        }
    }
}

/**
 * @brief Runs the network for one token; leaves the next-token scores in w->logits.
 * @param token current token
 * @param position its position
 * @param needLogits false skips the output layer (prompt tokens)
 * @author Érick Radmann
 */
static void forward(u32 token, u32 position, bool needLogits) {
    const u32 dim = model.dim, kvDim = dim / model.heads * model.kvHeads, headSize = dim / model.heads;
    FlashDriver::read(embeddingAddress + token * (4 + dim), w->rows, 4 + dim);
    float scale = *(const float*)w->rows;
    for (u32 i = 0; i < dim; i++) w->x[i] = scale * (float)((const s8*)w->rows)[4 + i];
    FlashDriver::read(ropeAddress + position * headSize * 4, (u8*)w->rope, headSize * 4);

    u32 address = layersAddress;
    for (u32 layer = 0; layer < model.layers; layer++) {
        normalize(w->normed, w->x, w->norms + layer * dim, dim);
        multiply(w->query, w->normed, dim, dim, &address);
        multiply(w->key, w->normed, kvDim, dim, &address);
        multiply(w->value, w->normed, kvDim, dim, &address);
        rotate(w->query, dim, headSize);
        rotate(w->key, kvDim, headSize);
        CachedVector& k = keyCache[layer][position];
        CachedVector& v = valueCache[layer][position];
        k.scale = quantize(k.values, w->key, kvDim);
        v.scale = quantize(v.values, w->value, kvDim);
        attend(layer, position);
        multiply(w->normed, w->attended, dim, dim, &address);
        for (u32 i = 0; i < dim; i++) w->x[i] += w->normed[i];

        /* feed-forward: w2(silu(w1 x) * w3 x) */
        normalize(w->normed, w->x, w->norms + (model.layers + layer) * dim, dim);
        u32 second = address + model.hidden * (4 + dim);
        u32 third = second + dim * (4 + model.hidden);
        multiply(w->hidden1, w->normed, model.hidden, dim, &address);
        multiply(w->hidden3, w->normed, model.hidden, dim, &third);
        for (u32 i = 0; i < model.hidden; i++) {
            float h = w->hidden1[i];
            w->hidden1[i] = h * inverse(1.0f + exponential(-h)) * w->hidden3[i];
        }
        multiply(w->normed, w->hidden1, dim, model.hidden, &second);
        for (u32 i = 0; i < dim; i++) w->x[i] += w->normed[i];
        address = third;
    }
    if (!needLogits) return;
    normalize(w->normed, w->x, w->norms + 2 * model.layers * dim, dim);
    address = embeddingAddress;
    multiply(w->logits, w->normed, model.vocab, dim, &address);
}

/* --------------------------------------------------------- tokens and text */

/**
 * @brief Finds a token by its text.
 * @param a first part
 * @param aLength bytes in a
 * @param b second part
 * @param bLength bytes in b
 * @return token id, or 0 if there is none
 * @author Érick Radmann
 */
static u32 findToken(const char* a, u32 aLength, const char* b, u32 bLength) {
    for (u32 id = FIRST_TEXT_TOKEN; id < model.vocab; id++) {
        const Token& t = w->vocab[id];
        if (t.length != aLength + bLength) continue;
        u32 i = 0;
        while (i < t.length && t.text[i] == (i < aLength ? a[i] : b[i - aLength])) i++;
        if (i == t.length) return id;
    }
    return 0;
}

/**
 * @brief Splits the prompt into tokens (byte-pair encoding), into w->prompt.
 * @param text prompt
 * @return number of tokens, or 0 if the prompt is too long
 * @author Érick Radmann
 */
static u32 tokenizePrompt(const char* text) {
    u32 count = 0;
    w->prompt[count++] = TOKEN_BEGIN;
    if (*text != '\0') w->prompt[count++] = findToken(" ", 1, "", 0);
    while (*text != '\0') {
        u32 length = 1; /* one UTF-8 character */
        while (((u8)text[length] & 0xC0) == 0x80 && length < 4) length++;
        if (count + length > model.context / 2) return 0;
        u32 id = findToken(text, length, "", 0);
        if (id != 0) {
            w->prompt[count++] = id;
        } else {
            for (u32 i = 0; i < length; i++) w->prompt[count++] = FIRST_BYTE_TOKEN + (u8)text[i];
        }
        text += length;
    }
    /* keep joining the pair with the best score */
    for (;;) {
        float bestScore = -1e10f;
        u32 bestAt = 0, bestId = 0;
        for (u32 i = 1; i + 1 < count; i++) {
            const Token& a = w->vocab[w->prompt[i]];
            const Token& b = w->vocab[w->prompt[i + 1]];
            u32 id = findToken(a.text, a.length, b.text, b.length);
            if (id != 0 && w->vocab[id].score > bestScore) {
                bestScore = w->vocab[id].score;
                bestAt = i;
                bestId = id;
            }
        }
        if (bestId == 0) return count;
        w->prompt[bestAt] = bestId;
        count--;
        for (u32 i = bestAt + 1; i < count; i++) w->prompt[i] = w->prompt[i + 1];
    }
}

/**
 * @brief Chooses the next token from w->logits.
 * @param temperature randomness; 0 picks the best
 * @param random generator state
 * @return token id
 * @author Érick Radmann
 */
static u32 sample(float temperature, u32* random) {
    u32 best = 0;
    for (u32 i = 1; i < model.vocab; i++) {
        if (w->logits[i] > w->logits[best]) best = i;
    }
    if (temperature <= 0.0f) return best;

    float scale = inverse(temperature);
    for (u32 i = 0; i < model.vocab; i++) w->logits[i] *= scale;
    softmax(w->logits, model.vocab);
    /* ignore unlikely tokens, which derail a model this small */
    float cutoff = w->logits[best] * 0.05f, total = 0.0f;
    for (u32 i = 0; i < model.vocab; i++) {
        if (w->logits[i] < cutoff) w->logits[i] = 0.0f;
        total += w->logits[i];
    }
    *random ^= *random << 13; /* xorshift32 */
    *random ^= *random >> 17;
    *random ^= *random << 5;
    float target = (float)(*random >> 8) * (1.0f / 16777216.0f) * total;
    for (u32 i = 0; i < model.vocab; i++) {
        target -= w->logits[i];
        if (target < 0.0f) return i;
    }
    return best;
}

/**
 * @brief Checks the model in flash and loads the parts kept in RAM.
 * @return nullptr, or the reason it failed
 * @author Érick Radmann
 */
static const char* load() {
    static bool verified = false;
    FlashDriver::read(MODEL_ADDRESS, (u8*)&model, sizeof(model));
    if (model.magic != 0x314D4C4Du || model.bodyLength > MODEL_MAX_BYTES) return "no model in flash (run: make flash-model)";
    /* sizes are fixed by the static buffers above */
    if (model.dim != 64 || model.hidden != 172 || model.layers > MAX_LAYERS || model.layers == 0 || model.heads != 8 ||
        model.kvHeads != 4 || model.vocab != 512 || model.context > MAX_CONTEXT || model.context < 2) {
        return "unsupported model size";
    }
    if (!verified) {
        u32 crc = crc32(0, &model.bodyLength, sizeof(model) - 8);
        for (u32 at = 0; at < model.bodyLength; at += sizeof(w->rows)) {
            u32 n = model.bodyLength - at < sizeof(w->rows) ? model.bodyLength - at : sizeof(w->rows);
            FlashDriver::read(MODEL_ADDRESS + sizeof(model) + at, w->rows, n);
            crc = crc32(crc, w->rows, n);
        }
        if (crc != model.crc) return "model is corrupted (run: make flash-model)";
        verified = true;
    }
    u32 address = MODEL_ADDRESS + sizeof(model);
    FlashDriver::read(address, (u8*)w->vocab, sizeof(w->vocab));
    address += sizeof(w->vocab);
    u32 normBytes = (2 * model.layers + 1) * model.dim * 4;
    FlashDriver::read(address, (u8*)w->norms, normBytes);
    ropeAddress = address + normBytes;
    embeddingAddress = ropeAddress + model.context * model.dim / model.heads * 4;
    layersAddress = embeddingAddress + model.vocab * (4 + model.dim);
    return nullptr;
}

/**
 * @brief Allocates the caches.
 * @param positions tokens that they must hold
 * @return false if there is no room; what was allocated must still be freed
 * @author Érick Radmann
 */
static bool allocateCaches(u32 positions) {
    for (u32 layer = 0; layer < model.layers; layer++) {
        keyCache[layer] = (CachedVector*)kernelHeapAlloc(2 * positions * sizeof(CachedVector), 4);
        if (keyCache[layer] == nullptr) return false;
        valueCache[layer] = keyCache[layer] + positions;
    }
    return true;
}

const char* Llama::generate(const char* prompt, const Options& options, EmitFn emit, Stats* stats) {
    *stats = {};
    w = (Workspace*)kernelHeapAlloc(sizeof(Workspace), 4);
    if (w == nullptr) return "not enough memory";
    const char* problem = load();
    u32 promptLength = problem == nullptr ? tokenizePrompt(prompt) : 0;
    if (problem == nullptr && promptLength == 0) problem = "prompt too long";
    u32 positions = options.maxTokens < model.context - promptLength ? promptLength + options.maxTokens : model.context;
    if (problem == nullptr && !allocateCaches(positions)) problem = "not enough memory";
    if (problem == nullptr) {
        u32 random = options.seed != 0 ? options.seed : 1;
        u32 token = TOKEN_BEGIN;
        u32 start = ClockDriver::micros();
        for (u32 position = 0; position < positions; position++) {
            bool inPrompt = position + 1 < promptLength;
            forward(token, position, !inPrompt);
                        u32 next = inPrompt ? w->prompt[position + 1] : sample(options.temperature, &random);
            if (next == TOKEN_BEGIN || next == TOKEN_END) break;
            const Token& t = w->vocab[next];
            /* the tokenizer adds a space before the first word */
            u32 skip = token == TOKEN_BEGIN && t.length > 0 && t.text[0] == ' ' ? 1 : 0;
            if (!emit(t.text + skip, t.length - skip)) break;
            token = next;
            if (!inPrompt && ++stats->tokens >= options.maxTokens) break;
        }
        stats->microseconds = ClockDriver::micros() - start;
    }
    for (CachedVector*& keys : keyCache) {
        kernelHeapFree((u8*)keys);
        keys = nullptr;
    }
    kernelHeapFree((u8*)w);
    w = nullptr;
    return problem;
}
