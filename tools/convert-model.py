#!/usr/bin/env python3
"""Converts a llama2.c model to the 8-bit format read by ai/llama.cpp.

  tools/convert-model.py stories260K.bin tok512.bin models/stories260K.mlm

@author Érick Radmann
"""
import re
import struct
import sys
import zlib

import numpy as np

CONTEXT = 256          # positions kept by the kernel (KV cache size)
TOKEN_BYTES = 11       # longest token text


def quantize(matrix):
    """Quantizes each row to int8 with its own scale.

    @param matrix two-dimensional float array
    @return bytes: for every row, a float32 scale followed by the int8 values
    @author Érick Radmann
    """
    out = bytearray()
    for row in matrix:
        scale = float(np.abs(row).max()) / 127 or 1.0
        out += struct.pack("<f", scale) + np.round(row / scale).astype(np.int8).tobytes()
    return bytes(out)


def read_vocabulary(path, size):
    """Reads a llama2.c tokenizer.

    @param path tokenizer file
    @param size number of tokens
    @return bytes: per token, float32 score, length and text padded to TOKEN_BYTES
    @author Érick Radmann
    """
    data = open(path, "rb").read()
    at, out = 4, bytearray()
    for _ in range(size):
        score, length = struct.unpack_from("<fi", data, at)
        text = data[at + 8:at + 8 + length]
        at += 8 + length
        raw = re.fullmatch(rb"<0x([0-9A-F]{2})>", text)
        if raw:
            text = bytes([int(raw.group(1), 16)])
        if len(text) > TOKEN_BYTES:
            raise SystemExit(f"token too long: {text!r}")
        out += struct.pack("<fB", score, len(text)) + text.ljust(TOKEN_BYTES, b"\0")
    return bytes(out)


def main(model_path, tokenizer_path, output_path):
    """Converts the files.

    @param model_path llama2.c checkpoint (float32)
    @param tokenizer_path llama2.c tokenizer
    @param output_path file to create
    @author Érick Radmann
    """
    data = open(model_path, "rb").read()
    dim, hidden, layers, heads, kv_heads, vocab, _ = struct.unpack_from("<7i", data)
    if vocab < 0:
        raise SystemExit("models with a separate output matrix are not supported")
    weights = np.frombuffer(data, dtype="<f4", offset=28)
    head = dim // heads
    kv_dim = head * kv_heads
    at = 0

    def take(*shape):
        nonlocal at
        count = int(np.prod(shape))
        at += count
        return weights[at - count:at].reshape(shape)

    embedding = take(vocab, dim)
    norm_attention = take(layers, dim)
    wq, wk = take(layers, dim, dim), take(layers, kv_dim, dim)
    wv, wo = take(layers, kv_dim, dim), take(layers, dim, dim)
    norm_ffn = take(layers, dim)
    w1, w2, w3 = take(layers, hidden, dim), take(layers, dim, hidden), take(layers, hidden, dim)
    norm_final = take(1, dim)

    # rotary embedding: cos and sin per position and pair
    angles = np.outer(np.arange(CONTEXT), 1.0 / 10000 ** (np.arange(0, head, 2) / head))
    rope = np.stack([np.cos(angles), np.sin(angles)], axis=2).astype("<f4")

    body = read_vocabulary(tokenizer_path, vocab)
    body += np.concatenate([norm_attention, norm_ffn, norm_final]).astype("<f4").tobytes()
    body += rope.tobytes() + quantize(embedding)
    for i in range(layers):
        for matrix in (wq, wk, wv, wo, w1, w2, w3):
            body += quantize(matrix[i])

    header = struct.pack("<8I", len(body), dim, hidden, layers, heads, kv_heads, vocab, CONTEXT)
    with open(output_path, "wb") as f:
        f.write(b"MLM1" + struct.pack("<I", zlib.crc32(header + body)) + header + body)
    print(f"{output_path}: {40 + len(body)} bytes")


if len(sys.argv) != 4:
    raise SystemExit(__doc__)
main(*sys.argv[1:])
