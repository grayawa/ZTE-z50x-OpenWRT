/* SPDX-License-Identifier: MIT */
#ifndef Z500_CONFIG_RECORD_H
#define Z500_CONFIG_RECORD_H
#include <stddef.h>
#include <stdint.h>

enum {
    Z5_CONFIG_FILE_COUNT = 3,
    Z5_CONFIG_MAX_FILE = 16384,
    Z5_CONFIG_MAX_RECORD = 64 + Z5_CONFIG_FILE_COUNT * Z5_CONFIG_MAX_FILE,
};

struct z5_config_record {
    uint64_t generation;
    const uint8_t *files[Z5_CONFIG_FILE_COUNT];
    uint32_t lengths[Z5_CONFIG_FILE_COUNT];
};

/* Returns 0 for defaults, 1 for bank A, or 2 for bank B. */
int z5_config_choose(const uint8_t *a, size_t a_size, const uint8_t *b,
                     size_t b_size, struct z5_config_record *result);

/* A raw bank is visible only after its separate 2 KiB commit page is valid. */
size_t z5_config_raw_size(const uint8_t page[2048]);
int z5_config_raw_committed(const uint8_t *record, size_t size, const uint8_t page[2048]);

#endif
