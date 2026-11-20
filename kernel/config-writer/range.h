/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef Z500_CONFIG_FIRST_WRITE_RANGE_H
#define Z500_CONFIG_FIRST_WRITE_RANGE_H

enum {
    Z5_CONFIG_FIRST_BLOCK = 446,
    Z5_CONFIG_PAGE_DATA = 2,
    Z5_CONFIG_PAGE_COMMIT = 27,
    Z5_CONFIG_FIRST_ROW = Z5_CONFIG_FIRST_BLOCK * 64,
    Z5_CONFIG_DATA_ROW = Z5_CONFIG_FIRST_ROW + Z5_CONFIG_PAGE_DATA,
    Z5_CONFIG_COMMIT_ROW = Z5_CONFIG_FIRST_ROW + Z5_CONFIG_PAGE_COMMIT,
};

static inline int z5_config_transport_order(unsigned opcode, unsigned long long row,
                                            unsigned erases, unsigned programs)
{
    switch (opcode) {
    case 0xd8:
        return row == Z5_CONFIG_FIRST_ROW && !erases && !programs;
    case 0x02:
        return row == 0 && erases == 1 && programs < 2;
    case 0x10:
        return erases == 1 && ((programs == 0 && row == Z5_CONFIG_DATA_ROW) ||
                              (programs == 1 && row == Z5_CONFIG_COMMIT_ROW));
    case 0x04:
    case 0x06:
        return row == 0;
    default:
        return 0;
    }
}

#endif
