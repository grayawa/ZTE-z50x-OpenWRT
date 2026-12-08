/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef Z5_BOOT_GATE_H
#define Z5_BOOT_GATE_H
#include <linux/types.h>
struct spi_mem;
#include "z500_package_journal_gate_a1.h"
int z5_spimem_journal_mode(struct spi_mem *mem,enum z5_journal_phase mode,unsigned bank);
int z5_spimem_data_quiesce(struct spi_mem *mem);
#endif
