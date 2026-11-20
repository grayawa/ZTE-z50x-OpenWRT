/* SPDX-License-Identifier: MIT */
#include "record.h"

enum { HEADER_SIZE = 32, DIGEST_SIZE = 32 };

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
           (uint32_t)p[2] << 8 | p[3];
}

static int equal(const uint8_t *a, const uint8_t *b, size_t length)
{
    for (size_t index = 0; index < length; ++index) {
        if (a[index] != b[index])
            return 0;
    }
    return 1;
}

static uint32_t rotate_right(uint32_t word, unsigned bits)
{
    return word >> bits | word << (32 - bits);
}

static void sha256_block(uint32_t h[8], const uint8_t block[64])
{
    static const uint32_t round[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    uint32_t w[64];
    for (unsigned index = 0; index < 16; ++index)
        w[index] = be32(block + index * 4);
    for (unsigned index = 16; index < 64; ++index) {
        const uint32_t x = w[index - 15], y = w[index - 2];
        const uint32_t s0 = rotate_right(x, 7) ^ rotate_right(x, 18) ^ (x >> 3);
        const uint32_t s1 = rotate_right(y, 17) ^ rotate_right(y, 19) ^ (y >> 10);
        w[index] = w[index - 16] + s0 + w[index - 7] + s1;
    }

    uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
    uint32_t e = h[4], f = h[5], g = h[6], last = h[7];
    for (unsigned index = 0; index < 64; ++index) {
        const uint32_t s1 = rotate_right(e, 6) ^ rotate_right(e, 11) ^ rotate_right(e, 25);
        const uint32_t choose = (e & f) ^ (~e & g);
        const uint32_t t1 = last + s1 + choose + round[index] + w[index];
        const uint32_t s0 = rotate_right(a, 2) ^ rotate_right(a, 13) ^ rotate_right(a, 22);
        const uint32_t majority = (a & b) ^ (a & c) ^ (b & c);
        last = g;
        g = f;
        f = e;
        e = d + t1;
        d = c;
        c = b;
        b = a;
        a = t1 + s0 + majority;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d;
    h[4] += e; h[5] += f; h[6] += g; h[7] += last;
}

static void sha256(const uint8_t *data, size_t length, uint8_t digest[DIGEST_SIZE])
{
    uint32_t h[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
        0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    const uint32_t bits = (uint32_t)length * 8;
    while (length >= 64) {
        sha256_block(h, data);
        data += 64;
        length -= 64;
    }
    uint8_t tail[128] = {0};
    for (size_t index = 0; index < length; ++index)
        tail[index] = data[index];
    tail[length] = 0x80;
    const size_t end = length < 56 ? 64 : 128;
    for (unsigned index = 0; index < 4; ++index)
        tail[end - 1 - index] = (uint8_t)(bits >> (8 * index));
    sha256_block(h, tail);
    if (end == 128)
        sha256_block(h, tail + 64);
    for (unsigned index = 0; index < DIGEST_SIZE; ++index)
        digest[index] = (uint8_t)(h[index / 4] >> (24 - 8 * (index % 4)));
}

static int decode(const uint8_t *data, size_t length, struct z5_config_record *record)
{
    static const uint8_t magic[8] = {'Z','5','C','F','G','v','1',0};
    if (!data || length < HEADER_SIZE + DIGEST_SIZE || length > Z5_CONFIG_MAX_RECORD ||
        !equal(data, magic, sizeof(magic)) || be32(data + 8) != length)
        return 0;
    record->generation = (uint64_t)be32(data + 12) << 32 | be32(data + 16);
    if (!record->generation)
        return 0;
    size_t offset = HEADER_SIZE;
    const size_t payload_end = length - DIGEST_SIZE;
    for (unsigned index = 0; index < Z5_CONFIG_FILE_COUNT; ++index) {
        const uint32_t size = be32(data + 20 + index * 4);
        if (!size || size > Z5_CONFIG_MAX_FILE || size > payload_end - offset)
            return 0;
        record->files[index] = data + offset;
        record->lengths[index] = size;
        for (size_t byte = 0; byte < size; ++byte) {
            if (!data[offset + byte])
                return 0;
        }
        offset += size;
    }
    if (offset != payload_end)
        return 0;
    uint8_t digest[DIGEST_SIZE];
    sha256(data, payload_end, digest);
    return equal(digest, data + payload_end, DIGEST_SIZE);
}

int z5_config_choose(const uint8_t *a, size_t a_size, const uint8_t *b,
                     size_t b_size, struct z5_config_record *result)
{
    struct z5_config_record left, right;
    const int a_ok = decode(a, a_size, &left);
    const int b_ok = decode(b, b_size, &right);
    if (!a_ok && !b_ok)
        return 0;
    if (a_ok && b_ok && left.generation == right.generation &&
        (a_size != b_size || !equal(a, b, a_size)))
        return 0;
    if (a_ok && (!b_ok || left.generation >= right.generation)) {
        *result = left;
        return 1;
    }
    *result = right;
    return 2;
}

size_t z5_config_raw_size(const uint8_t page[2048])
{
    const size_t length = be32(page + 8);
    if (!equal(page, (const uint8_t *)"Z5CFGEND", 8) ||
        length < HEADER_SIZE + DIGEST_SIZE || length > Z5_CONFIG_MAX_RECORD)
        return 0;
    for (size_t offset = 52; offset < 2048; ++offset) {
        if (page[offset] != 0xff)
            return 0;
    }
    return length;
}

int z5_config_raw_committed(const uint8_t *record, size_t size, const uint8_t page[2048])
{
    if (!size || size != z5_config_raw_size(page) || !equal(record + 12, page + 12, 8))
        return 0;
    uint8_t digest[DIGEST_SIZE];
    sha256(record, size, digest);
    return equal(digest, page + 20, DIGEST_SIZE);
}
