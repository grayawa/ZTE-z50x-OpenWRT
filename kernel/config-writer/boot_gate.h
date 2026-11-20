/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef Z5_BOOT_GATE_H
#define Z5_BOOT_GATE_H
#include <linux/types.h>
struct spi_mem;
int z5_spimem_set_boot_write(struct spi_mem *mem,bool enable);
#endif
