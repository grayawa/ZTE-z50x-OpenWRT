/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef Z500_PACKAGE_CHECKPOINT_WRITER_H
#define Z500_PACKAGE_CHECKPOINT_WRITER_H

#ifdef __KERNEL__
#include <linux/string.h>
#else
#include <string.h>
#endif
#include "z500_package_checkpoint_reader_a1.h"

struct z5_pcp_rotation {
	unsigned target;
	struct z5_pcp_state sealed_state;
	struct z5_pcp_state opening;
};

/* Treat this result as provisional until every package page has been verified. */
static inline int z5_pcp_read_rotation(const unsigned char *bank_a, const unsigned char *bank_b,
				       z5_pcp_hash hash, struct z5_pcp_rotation *plan)
{
	struct z5_pcp_state banks[2];
	const struct z5_pcp_state *active;

	memset(plan, 0, sizeof(*plan));
	if (!z5_pcp_decode(bank_a, Z5_PCP_BANK, hash, &banks[0]) ||
	    !z5_pcp_decode(bank_b, Z5_PCP_BANK, hash, &banks[1]))
		return 0;
	active = z5_pcp_newest(&banks[0], &banks[1]);
	if (!active || active->generation == ~0ULL)
		return 0;

	plan->sealed_state = *active;
	plan->target = active == &banks[0] ? 1 : 0;
	plan->opening.generation = active->generation + 1;
	memcpy(plan->opening.source, active->data, 32);
	return 1;
}

static inline int z5_pcp_plan(const unsigned char *bank_a, const unsigned char *bank_b,
			      const unsigned char *media_digest, z5_pcp_hash hash,
			      struct z5_pcp_rotation *plan)
{
	return z5_pcp_read_rotation(bank_a, bank_b, hash, plan) &&
	       z5_pcp_equal(plan->sealed_state.data, media_digest, 32);
}

static inline void z5_pcp_set_le32(unsigned char *p, unsigned value)
{
	for (unsigned i = 0; i < 4; ++i)
		p[i] = value >> (8 * i);
}

static inline void z5_pcp_encode_header(unsigned char *p, unsigned kind,
				       const struct z5_pcp_state *state)
{
	memset(p, 0xff, Z5_PCP_PAGE);
	memcpy(p, "Z5PKGJ1", 8);
	z5_pcp_set_le32(p + 8, kind << 16 | 1U);
	z5_pcp_set_le32(p + 12, (unsigned)state->generation);
	z5_pcp_set_le32(p + 16, (unsigned)(state->generation >> 32));
	z5_pcp_set_le32(p + 20, 456);
	z5_pcp_set_le32(p + 24, 64);
	memcpy(p + 28, state->source, 32);
}

static inline int z5_pcp_encode_open(unsigned char *p, const struct z5_pcp_state *state,
				     z5_pcp_hash hash)
{
	if (!state->generation)
		return 0;
	z5_pcp_encode_header(p, 1, state);
	hash(p, 2016, p + 2016);
	return 1;
}

/* The first page in this buffer is compared with NAND before pages 1 and 2 are used. */
static inline int z5_pcp_encode_seal(unsigned char *record, const struct z5_pcp_state *state,
				     z5_pcp_hash hash)
{
	unsigned char *second = record + Z5_PCP_PAGE;
	unsigned char *third = second + Z5_PCP_PAGE;

	for (unsigned i = 0; i < 64; ++i)
		if (state->next[i] > 64)
			return 0;
	if (!z5_pcp_encode_open(record, state, hash))
		return 0;
	z5_pcp_encode_header(second, 2, state);
	memcpy(second + 60, state->data, 32);
	memcpy(second + 92, state->next, 64);
	z5_pcp_set_le32(second + 156, state->erases);
	z5_pcp_set_le32(second + 160, state->programs);
	hash(second, 2016, second + 2016);
	z5_pcp_encode_header(third, 3, state);
	hash(record, 2 * Z5_PCP_PAGE, third + 60);
	hash(third, 2016, third + 2016);
	return 1;
}

#endif
