/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef Z500_PACKAGE_JOURNAL_GATE_H
#define Z500_PACKAGE_JOURNAL_GATE_H

enum z5_journal_phase {
	Z5_JOURNAL_IDLE,
	Z5_JOURNAL_OPEN,
	Z5_JOURNAL_DATA,
	Z5_JOURNAL_SEAL,
	Z5_JOURNAL_DISABLED,
	Z5_JOURNAL_SLOT2,
	Z5_JOURNAL_SLOT2_DONE,
};

struct z5_journal_gate {
	enum z5_journal_phase phase;
	unsigned bank;
	unsigned metadata_erases, metadata_programs;
	unsigned data_erases, data_programs;
	unsigned slot2_erases, slot2_programs, slot2_used;
};

/* Call with the controller lock held and the NAND write latch clear. */
static inline int z5_journal_enter(struct z5_journal_gate *gate, enum z5_journal_phase target,
				   unsigned bank)
{
	if (gate->phase == Z5_JOURNAL_SLOT2_DONE)
		return 0;
	if (target == Z5_JOURNAL_SLOT2_DONE) {
		if (bank || (gate->phase != Z5_JOURNAL_SLOT2 && gate->phase != Z5_JOURNAL_DISABLED))
			return 0;
		gate->phase = Z5_JOURNAL_SLOT2_DONE;
		return 1;
	}
	if (target == Z5_JOURNAL_SLOT2) {
		if (bank || gate->phase != Z5_JOURNAL_DISABLED || gate->slot2_used)
			return 0;
		gate->slot2_used = 1;
		gate->phase = Z5_JOURNAL_SLOT2;
		return 1;
	}
	if (target == Z5_JOURNAL_DISABLED) {
		gate->phase = target;
		return 1;
	}
	if (gate->phase >= Z5_JOURNAL_DISABLED)
		return 0;
	if (target == Z5_JOURNAL_OPEN && gate->phase == Z5_JOURNAL_IDLE && (bank == 450 || bank == 451)) {
		gate->bank = bank;
		gate->phase = target;
		return 1;
	}
	if (bank != gate->bank || gate->metadata_erases != 1 || gate->metadata_programs != 1)
		return 0;
	if ((target == Z5_JOURNAL_DATA && gate->phase == Z5_JOURNAL_OPEN) ||
	    (target == Z5_JOURNAL_SEAL && gate->phase == Z5_JOURNAL_DATA)) {
		gate->phase = target;
		return 1;
	}
	return 0;
}

/* The wire shape check still owns opcode lengths, directions and alignment. */
static inline int z5_journal_allow(struct z5_journal_gate *gate, unsigned opcode, unsigned row)
{
	if (gate->phase == Z5_JOURNAL_SLOT2) {
		if (opcode == 0x06 || opcode == 0x04 || opcode == 0x02)
			return row == 0;
		if (opcode == 0xd8)
			return (((row >= 256U * 64 && row < 284U * 64 && !(row % 64)) ||
				 row == 383U * 64) && gate->slot2_erases < 29U);
		if (opcode == 0x10)
			return (((row >= 256U * 64 && row < 284U * 64) ||
				 row == 383U * 64) && gate->slot2_programs < 1793U);
		return 0;
	}
	if (gate->phase < Z5_JOURNAL_OPEN || gate->phase > Z5_JOURNAL_SEAL)
		return 0;
	if (opcode == 0x06 || opcode == 0x04 || opcode == 0x02)
		return row == 0;
	if (gate->phase == Z5_JOURNAL_DATA) {
		if (row < 456U * 64 || row >= 520U * 64)
			return 0;
		if (opcode == 0xd8)
			return !(row % 64) && gate->data_erases < 64;
		return opcode == 0x10 && gate->data_programs < 2048;
	}
	if (gate->phase == Z5_JOURNAL_OPEN && row == gate->bank * 64) {
		if (opcode == 0xd8)
			return !gate->metadata_erases && !gate->metadata_programs;
		return opcode == 0x10 && gate->metadata_erases == 1 && !gate->metadata_programs;
	}
	return gate->phase == Z5_JOURNAL_SEAL && opcode == 0x10 &&
	       gate->metadata_programs >= 1 && gate->metadata_programs <= 2 &&
	       row == gate->bank * 64 + gate->metadata_programs;
}

/* Record an allowed wire attempt once. On failure the caller disables the gate. */
static inline void z5_journal_attempt(struct z5_journal_gate *gate, unsigned opcode)
{
	if (gate->phase == Z5_JOURNAL_SLOT2) {
		if (opcode == 0xd8)
			++gate->slot2_erases;
		if (opcode == 0x10)
			++gate->slot2_programs;
		return;
	}
	if (opcode == 0xd8) {
		if (gate->phase == Z5_JOURNAL_DATA)
			++gate->data_erases;
		else
			++gate->metadata_erases;
	}
	if (opcode == 0x10) {
		if (gate->phase == Z5_JOURNAL_DATA)
			++gate->data_programs;
		else
			++gate->metadata_programs;
	}
}

#endif
