/* SPDX-License-Identifier: GPL-2.0-only */
/* Included by the reader after its bounded NAND operation helpers. */
#include "z500_package_checkpoint_writer_a1.h"
#include "z500_package_journal_gate_a1.h"

struct z5_package_journal {
	struct z5_pcp_rotation rotation;
	unsigned char previous_bank[32];
	unsigned started, sealed;
};

static void journal_digest(const unsigned char *data, unsigned length, unsigned char *digest)
{
	struct sha256_ctx hash;
	sha256_init(&hash);
	sha256_update(&hash, data, length);
	sha256_final(&hash, digest);
}

static int journal_read_bank(struct z5_reader *chip, unsigned block, unsigned char *data)
{
	for (unsigned page_number = 0; page_number < 64; ++page_number) {
		int ret = physical_page(chip, block * 64 + page_number);
		if (ret)
			return ret;
		if (!page_number && chip->cache[2048] != 255)
			return -EBADMSG;
		memcpy(data + page_number * Z5_PCP_PAGE, chip->cache, Z5_PCP_PAGE);
	}
	return 0;
}

static int journal_scan_package(struct z5_reader *chip, const unsigned char *next, unsigned char *digest)
{
	struct sha256_ctx hash;
	sha256_init(&hash);
	for (unsigned block = 0; block < Z5_PACKAGE_BLOCKS; ++block) {
		if (next[block] > 64)
			return -EINVAL;
		for (unsigned page_number = 0; page_number < 64; ++page_number) {
			int ret = physical_page(chip, (Z5_PACKAGE_FIRST + block) * 64 + page_number);
			if (ret)
				return ret;
			if ((!page_number && chip->cache[2048] != 255) ||
			    (page_number >= next[block] && memchr_inv(chip->cache, 255, Z5_PCP_PAGE)))
				return -EBADMSG;
			sha256_update(&hash, chip->cache, Z5_PCP_PAGE);
		}
		cond_resched();
	}
	sha256_final(&hash, digest);
	return 0;
}

static int journal_program(struct z5_update_context *operation, unsigned row, unsigned char *tx,
			   const unsigned char *page_data)
{
	struct z5_reader *chip = operation->chip;
	int ret;

	memcpy(tx, page_data, Z5_PCP_PAGE);
	ret = z5_up_nand_operation(operation, 0, row, tx);
	if (!ret)
		ret = physical_page(chip, row);
	if (!ret && memcmp(chip->cache, tx, Z5_PCP_PAGE))
		ret = -EBADMSG;
	return ret;
}

/* The caller serializes this with actual package reads and writes. */
static int journal_open(struct z5_reader *chip, struct z5_package_journal *journal, unsigned char *tx)
{
	struct z5_update_context op = {.chip = chip, .gate_open = 1};
	struct z5_pcp_rotation *rotation = &journal->rotation;
	unsigned char digest[32];
	unsigned char *banks = kvmalloc(2 * Z5_PCP_BANK, GFP_KERNEL);
	unsigned target, retained;
	int ret = -ENOMEM;

	if (!banks)
		return ret;
	ret = journal_read_bank(chip, 450, banks);
	if (!ret)
		ret = journal_read_bank(chip, 451, banks + Z5_PCP_BANK);
	if (ret)
		goto out;
	if (!z5_pcp_read_rotation(banks, banks + Z5_PCP_BANK, journal_digest, rotation)) {
		ret = -EUCLEAN;
		goto out;
	}
	ret = journal_scan_package(chip, rotation->sealed_state.next, digest);
	if (ret)
		goto out;
	if (memcmp(digest, rotation->sealed_state.data, sizeof(digest))) {
		ret = -EBADMSG;
		goto out;
	}
	target = 450 + rotation->target;
	retained = 451 - rotation->target;
	journal_digest(banks + (1 - rotation->target) * Z5_PCP_BANK, Z5_PCP_BANK, journal->previous_bank);
	if (!z5_pcp_encode_open(banks, &rotation->opening, journal_digest)) {
		ret = -EINVAL;
		goto out;
	}
	ret = z5_spimem_journal_mode(chip->mem, Z5_JOURNAL_OPEN, target);
	if (ret)
		goto out;
	ret = z5_up_nand_operation(&op, 1, target * 64, NULL);
	for (unsigned n = 0; !ret && n < 64; ++n) {
		ret = physical_page(chip, target * 64 + n);
		if (!ret && memchr_inv(chip->cache, 255, 2112))
			ret = -EBADMSG;
	}
	if (!ret)
		ret = journal_program(&op, target * 64, tx, banks);
	if (!ret)
		ret = journal_read_bank(chip, target, banks + Z5_PCP_BANK);
	if (!ret && (memcmp(banks, banks + Z5_PCP_BANK, Z5_PCP_PAGE) ||
	    memchr_inv(banks + Z5_PCP_BANK + Z5_PCP_PAGE, 255, Z5_PCP_BANK - Z5_PCP_PAGE)))
		ret = -EBADMSG;
	if (!ret)
		ret = journal_read_bank(chip, retained, banks);
	if (!ret) {
		journal_digest(banks, Z5_PCP_BANK, digest);
		if (memcmp(digest, journal->previous_bank, sizeof(digest)))
			ret = -EBADMSG;
	}
	if (!ret) {
		ret = z5_spimem_journal_mode(chip->mem, Z5_JOURNAL_DATA, target);
		if (!ret)
			journal->started = 1;
	}
out:
	kvfree(banks);
	return ret;
}

static int journal_seal(struct z5_reader *chip, struct z5_package_journal *journal,
			const unsigned *next, const struct z5_update_context *data_op, unsigned char *tx)
{
	struct z5_update_context op = {.chip = chip, .gate_open = 1};
	struct z5_pcp_state *state = &journal->rotation.opening;
	unsigned target = 450 + journal->rotation.target, retained = 451 - journal->rotation.target;
	unsigned char digest[32], expected[32];
	unsigned char *bank;
	int ret = -EPERM;

	if (!journal->started || journal->sealed || data_op->cleanup_error ||
	    data_op->hw_erase_attempts != data_op->hw_erases_completed ||
	    data_op->hw_program_attempts != data_op->hw_programs_completed)
		return ret;
	for (unsigned n = 0; n < 64; ++n) {
		if (next[n] > 64)
			return -EINVAL;
		state->next[n] = next[n];
	}
	state->erases = data_op->hw_erases_completed;
	state->programs = data_op->hw_programs_completed;
	ret = journal_scan_package(chip, state->next, state->data);
	if (ret)
		return ret;
	bank = kvmalloc(Z5_PCP_BANK, GFP_KERNEL);
	if (!bank)
		return -ENOMEM;
	ret = journal_read_bank(chip, retained, bank);
	if (!ret) {
		journal_digest(bank, Z5_PCP_BANK, digest);
		if (memcmp(digest, journal->previous_bank, sizeof(digest)))
			ret = -EBADMSG;
	}
	if (!ret)
		ret = journal_read_bank(chip, target, bank);
	if (!ret && !memchr_inv(bank + Z5_PCP_PAGE, 255, Z5_PCP_BANK - Z5_PCP_PAGE)) {
		journal_digest(bank, Z5_PCP_PAGE, digest);
		if (!z5_pcp_encode_seal(bank, state, journal_digest)) {
			ret = -EINVAL;
			goto out;
		}
		unsigned char header_digest[32];
		journal_digest(bank, Z5_PCP_PAGE, header_digest);
		if (memcmp(digest, header_digest, sizeof(digest)))
			ret = -EBADMSG;
	} else if (!ret) {
		ret = -EBADMSG;
	}
	if (!ret) {
		journal_digest(bank, Z5_PCP_BANK, expected);
		ret = z5_spimem_journal_mode(chip->mem, Z5_JOURNAL_SEAL, target);
	}
	if (!ret)
		ret = journal_program(&op, target * 64 + 1, tx, bank + Z5_PCP_PAGE);
	if (!ret)
		ret = journal_program(&op, target * 64 + 2, tx, bank + 2 * Z5_PCP_PAGE);
	if (!ret)
		ret = journal_read_bank(chip, target, bank);
	if (!ret) {
		journal_digest(bank, Z5_PCP_BANK, digest);
		if (memcmp(digest, expected, sizeof(digest)))
			ret = -EBADMSG;
	}
	if (!ret)
		ret = journal_read_bank(chip, retained, bank);
	if (!ret) {
		journal_digest(bank, Z5_PCP_BANK, digest);
		if (memcmp(digest, journal->previous_bank, sizeof(digest)))
			ret = -EBADMSG;
	}
	if (!ret)
		journal->sealed = 1;
out:
	kvfree(bank);
	return ret;
}
