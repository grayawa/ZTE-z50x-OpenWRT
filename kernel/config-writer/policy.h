/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef Z500_CONFIG_FIRST_WRITE_POLICY_H
#define Z500_CONFIG_FIRST_WRITE_POLICY_H
#include "range.h"

#ifndef Z5_BOOT_UPDATE_ALLOW
#define Z5_BOOT_UPDATE_ALLOW 0
#endif

struct z5_boot_update_io {
    int (*verify_before)(void *);
    int (*erase)(void *, unsigned);
    int (*verify_erased)(void *, unsigned);
    int (*program)(void *, unsigned, const unsigned char *);
    int (*verify_data)(void *);
    int (*verify_protected)(void *);
    int (*verify_final)(void *);
    void *arg;
    const unsigned char *data, *commit;
};

struct z5_boot_update_state {
    unsigned attempted, complete, gate_closed, stage, block, page;
    unsigned erase_attempts, erases_completed, program_attempts, programs_completed;
    int error;
};

static int z5_boot_update(struct z5_boot_update_io *io, struct z5_boot_update_state *state)
{
    int result;

    if (!Z5_BOOT_UPDATE_ALLOW)
        return -1;
    if (!io || !state || !io->verify_before || !io->erase || !io->verify_erased ||
        !io->program || !io->verify_data || !io->verify_protected ||
        !io->verify_final || !io->data || !io->commit)
        return -22;
    if (state->attempted || state->complete || state->erase_attempts || state->program_attempts)
        return -114;

    state->attempted = 1;
    state->block = Z5_CONFIG_FIRST_BLOCK;
    state->stage = 1;
    result = io->verify_before(io->arg);
    if (result)
        goto done;
    state->stage = 2;
    state->erase_attempts++;
    result = io->erase(io->arg, state->block);
    if (result)
        goto done;
    state->erases_completed++;
    result = io->verify_erased(io->arg, state->block);
    if (result)
        goto done;
    state->stage = 3;
    state->page = Z5_CONFIG_PAGE_DATA;
    state->program_attempts++;
    result = io->program(io->arg, Z5_CONFIG_DATA_ROW, io->data);
    if (result)
        goto done;
    state->programs_completed++;
    state->stage = 4;
    result = io->verify_data(io->arg);
    if (result)
        goto done;
    state->stage = 5;
    result = io->verify_protected(io->arg);
    if (result)
        goto done;
    state->stage = 6;
    state->page = Z5_CONFIG_PAGE_COMMIT;
    state->program_attempts++;
    result = io->program(io->arg, Z5_CONFIG_COMMIT_ROW, io->commit);
    if (result)
        goto done;
    state->programs_completed++;
    state->stage = 7;
    result = io->verify_final(io->arg);
done:
    state->gate_closed = 1;
    state->error = result > 0 ? -5 : result;
    if (!state->error) {
        state->complete = 1;
        state->stage = 10;
    }
    return state->error;
}

#endif
