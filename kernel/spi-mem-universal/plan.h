/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef Z500_PACKAGE_SEED_PLAN_H
#define Z500_PACKAGE_SEED_PLAN_H

#define Z5_PACKAGE_FIRST 456U
#define Z5_PACKAGE_BLOCKS 64U
#define Z5_PACKAGE_PAGES_PER_BLOCK 64U
#define Z5_PACKAGE_PAGE_BYTES 2048U
#define Z5_PACKAGE_FIRST_ROW (Z5_PACKAGE_FIRST * Z5_PACKAGE_PAGES_PER_BLOCK)
#define Z5_PACKAGE_END_ROW ((Z5_PACKAGE_FIRST + Z5_PACKAGE_BLOCKS) * Z5_PACKAGE_PAGES_PER_BLOCK)

struct z5_package_plan {
    unsigned completed_erases;
    unsigned completed_programs;
};

static inline int z5_package_allow_erase(const struct z5_package_plan *plan,
        const unsigned short *rows, unsigned count, unsigned long long row)
{
    unsigned block = Z5_PACKAGE_FIRST + plan->completed_erases;

    if (plan->completed_erases >= Z5_PACKAGE_BLOCKS || plan->completed_programs > count)
        return 0;
    if (row != block * Z5_PACKAGE_PAGES_PER_BLOCK)
        return 0;
    return plan->completed_programs < count && rows[plan->completed_programs] == row;
}

static inline int z5_package_allow_program(const struct z5_package_plan *plan,
        const unsigned short *rows, unsigned count, unsigned long long row)
{
    if (row < Z5_PACKAGE_FIRST_ROW || row >= Z5_PACKAGE_END_ROW ||
        !plan->completed_erases || plan->completed_erases > Z5_PACKAGE_BLOCKS ||
        plan->completed_programs >= count)
        return 0;
    return row == rows[plan->completed_programs] &&
           row / Z5_PACKAGE_PAGES_PER_BLOCK == Z5_PACKAGE_FIRST + plan->completed_erases - 1;
}

#endif
