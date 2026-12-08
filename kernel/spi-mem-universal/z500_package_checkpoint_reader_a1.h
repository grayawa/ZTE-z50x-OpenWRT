/* SPDX-License-Identifier: GPL-2.0-only */
/* Decode only the fixed package-range checkpoint. The caller verifies NAND. */
#ifndef Z500_PACKAGE_CHECKPOINT_READER_H
#define Z500_PACKAGE_CHECKPOINT_READER_H

#define Z5_PCP_PAGE 2048U
#define Z5_PCP_BANK (64U * Z5_PCP_PAGE)

struct z5_pcp_state {
	unsigned long long generation;
	unsigned erases, programs;
	unsigned char source[32], data[32], next[64];
	int sealed;
};

typedef void (*z5_pcp_hash)(const unsigned char *, unsigned, unsigned char *);

static inline unsigned z5_pcp_le32(const unsigned char *p)
{
	return p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24;
}

static inline int z5_pcp_equal(const unsigned char *a, const unsigned char *b, unsigned len)
{
	for (unsigned i = 0; i < len; ++i)
		if (a[i] != b[i])
			return 0;
	return 1;
}

static inline int z5_pcp_blank(const unsigned char *p, unsigned len)
{
	for (unsigned i = 0; i < len; ++i)
		if (p[i] != 0xff)
			return 0;
	return 1;
}

static inline int z5_pcp_page(const unsigned char *p, unsigned kind, unsigned content,
			      const struct z5_pcp_state *state, z5_pcp_hash hash)
{
	static const unsigned char magic[8] = {'Z', '5', 'P', 'K', 'G', 'J', '1', 0};
	unsigned char digest[32];
	unsigned long long generation = z5_pcp_le32(p + 12) | (unsigned long long)z5_pcp_le32(p + 16) << 32;
	if (!z5_pcp_equal(p, magic, 8) || z5_pcp_le32(p + 8) != (kind << 16 | 1U) ||
	    generation != state->generation || z5_pcp_le32(p + 20) != 456 || z5_pcp_le32(p + 24) != 64 ||
	    !z5_pcp_equal(p + 28, state->source, 32) || !z5_pcp_blank(p + 60 + content, 1956 - content))
		return 0;
	hash(p, 2016, digest);
	return z5_pcp_equal(digest, p + 2016, 32);
}

/* Return zero for a malformed bank. Blank and valid OPEN banks are unsealed. */
static inline int z5_pcp_decode(const unsigned char *bank, unsigned len, z5_pcp_hash hash,
				struct z5_pcp_state *state)
{
	const unsigned char *second, *third;
	unsigned char digest[32];
	*state = (struct z5_pcp_state){0};
	if (len != Z5_PCP_BANK)
		return 0;
	if (z5_pcp_blank(bank, len))
		return 1;
	second = bank + Z5_PCP_PAGE;
	third = bank + 2 * Z5_PCP_PAGE;
	state->generation = z5_pcp_le32(bank + 12) | (unsigned long long)z5_pcp_le32(bank + 16) << 32;
	for (unsigned i = 0; i < 32; ++i)
		state->source[i] = bank[28 + i];
	if (!state->generation || !z5_pcp_page(bank, 1, 0, state, hash) ||
	    !z5_pcp_blank(bank + 3 * Z5_PCP_PAGE, len - 3 * Z5_PCP_PAGE))
		return 0;
	if (!z5_pcp_page(second, 2, 104, state, hash) || !z5_pcp_page(third, 3, 32, state, hash))
		return 1;
	hash(bank, 2 * Z5_PCP_PAGE, digest);
	if (!z5_pcp_equal(digest, third + 60, 32))
		return 1;
	for (unsigned i = 0; i < 64; ++i) {
		state->next[i] = second[92 + i];
		if (state->next[i] > 64)
			return 1;
	}
	for (unsigned i = 0; i < 32; ++i)
		state->data[i] = second[60 + i];
	state->erases = z5_pcp_le32(second + 156);
	state->programs = z5_pcp_le32(second + 160);
	state->sealed = 1;
	return 1;
}

static inline const struct z5_pcp_state *z5_pcp_newest(const struct z5_pcp_state *left,
						       const struct z5_pcp_state *right)
{
	const struct z5_pcp_state *next = left->generation > right->generation ? left : right;
	const struct z5_pcp_state *previous = next == left ? right : left;

	if (!next->sealed || next->generation - previous->generation != 1 ||
	    (previous->generation && (!previous->sealed || !z5_pcp_equal(next->source, previous->data, 32))))
		return 0;
	return next;
}

#endif
