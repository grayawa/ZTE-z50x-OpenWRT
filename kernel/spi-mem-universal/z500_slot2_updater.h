/* SPDX-License-Identifier: GPL-2.0-only */
/* Sealed-only single-shot onboard second-slot updater and stock rollback for ZX279128S Z500. */
#ifndef Z500_SLOT2_UPDATER_H
#define Z500_SLOT2_UPDATER_H

#include <crypto/sha2.h>
#include <linux/sched.h>
#include <linux/vmalloc.h>
#include "z500_slot2_layout.h"

#if Z5_UNIVERSAL_LAYOUT
#define Z5_SLOT2_PROTECTED_BLOCKS 53U
#else
#define Z5_SLOT2_PROTECTED_BLOCKS 161U
#endif

struct z5_slot2_runtime {
	unsigned char *image;
	size_t image_len;
	unsigned attempted, complete, gate_closed, stage;
	unsigned erases, programs, protected_verified, corrected_protected;
	u32 source_sequence, target_sequence;
	int error, cleanup_error;
};

static inline unsigned z5_slot2_protected_block(unsigned index)
{
#if Z5_UNIVERSAL_LAYOUT
	if (index < 24U)
		return index;            /* 0..7 bootloader, 8..15 tag, 16..23 wifi */
	index -= 24U;
	if (index < 28U)
		return 56U + index;      /* 56..83 primary slot 1 kernel */
	return 183U;                 /* 183 primary slot 1 version */
#else
	if (index < 28U)
		return 56U + index; /* primary slot 1 kernel: 56..83 */
	index -= 28U;
	if (index == 0U)
		return 183U;        /* primary slot 1 version */
	index -= 1U;
	if (index < 66U)
		return 384U + index; /* root lower (384..445), A/B config (446..447), recovery (448..449) */
	index -= 66U;
	if (index < 2U)
		return 450U + index; /* package checkpoint banks (450..451) */
	index -= 2U;
	return 456U + index;     /* z500-packages UBIFS (456..519) */
#endif
}

static inline unsigned char *z5_slot2_tx_buf(struct z5_reader *c)
{
#if !Z5_UNIVERSAL_LAYOUT
	if (c->package && c->package->tx)
		return c->package->tx;
#endif
	if (c->data && c->data->tx)
		return c->data->tx;
	return NULL;
}

static inline int z5_slot2_package_closed(struct z5_reader *c)
{
#if Z5_UNIVERSAL_LAYOUT
	(void)c;
	return 0;
#else
	return c->package && c->package->closed;
#endif
}

static inline int z5_slot2_package_active(struct z5_reader *c)
{
#if Z5_UNIVERSAL_LAYOUT
	(void)c;
	return 0;
#else
	return c->package && c->package->active;
#endif
}

static int z5_slot2_read_block(struct z5_reader *c, unsigned block, unsigned char *main_buf,
			       int allow_euclean, unsigned *corrected_pages)
{
	for (unsigned p = 0; p < 64U; ++p) {
		int ret = physical_page(c, block * 64U + p);
		if (ret == -EUCLEAN) {
			if (!allow_euclean)
				return -EBADMSG;
			if (corrected_pages)
				(*corrected_pages)++;
		} else if (ret) {
			return ret;
		}
		if (!p && c->cache[Z5_SLOT2_PAGE_BYTES] != 0xff)
			return -EBADMSG;
		if (main_buf)
			memcpy(main_buf + p * Z5_SLOT2_PAGE_BYTES, c->cache, Z5_SLOT2_PAGE_BYTES);
	}
	cond_resched();
	return 0;
}

static int z5_slot2_verify_erased(struct z5_reader *c, unsigned block)
{
	for (unsigned p = 0; p < 64U; ++p) {
		int ret = physical_page(c, block * 64U + p);
		if (ret)
			return ret == -EUCLEAN ? -EBADMSG : ret;
		if (memchr_inv(c->cache, 0xff, Z5_SLOT2_SPARE_VIEW_BYTES))
			return -EBADMSG;
	}
	cond_resched();
	return 0;
}

static int z5_slot2_nand_op(struct z5_update_context *u, int erase, unsigned row, const unsigned char *data)
{
	struct z5_reader *c = u->chip;
	unsigned char *tx = z5_slot2_tx_buf(c);
	unsigned status = 0, a, b, i, armed = 0;
	int ret, clean;

	if (!Z5_SLOT2_UPDATE_ALLOW || !u->gate_open)
		return -EPERM;
	if (erase ? (!z5_slot2_erase_row(row) || row % 64U) : !z5_slot2_program_row(row))
		return -EPERM;
	if (!erase && row > Z5_SLOT2_VERSION_BLOCK * 64U && row < (Z5_SLOT2_VERSION_BLOCK + 1U) * 64U)
		return -EPERM;

	ret = z5_up_chip_identity(u);
	if (ret)
		return ret;
	ret = feature(c, 0xc0, &status);
	if (ret)
		return ret;
	if (status & 0xcf)
		return -EBUSY;

	ret = z5_up_command(c, 0x06, 0, NULL);
	if (ret)
		return ret;
	armed = 1;
	ret = feature(c, 0xc0, &status);
	if (ret)
		goto cleanup;
	if ((status & 0xcf) != 2) {
		ret = -EIO;
		goto cleanup;
	}
	if (!erase) {
		if (!data || !tx) {
			ret = -EINVAL;
			goto cleanup;
		}
		memcpy(tx, data, Z5_SLOT2_PAGE_BYTES);
		ret = z5_up_command(c, 0x02, 0, tx);
		if (ret)
			goto cleanup;
		ret = z5_up_command(c, 0x06, 0, NULL);
		if (ret)
			goto cleanup;
		ret = feature(c, 0xc0, &status);
		if (ret)
			goto cleanup;
		if ((status & 0xcf) != 2) {
			ret = -EIO;
			goto cleanup;
		}
	}
	if (erase)
		u->hw_erase_attempts++;
	else
		u->hw_program_attempts++;

	ret = z5_up_command(c, erase ? 0xd8 : 0x10, row, NULL);
	if (ret)
		goto cleanup;
	for (i = 0; i < 10000; i++) {
		ret = feature(c, 0xc0, &status);
		if (ret)
			goto cleanup;
		u->busy_polls++;
		if (!(status & 1))
			break;
		udelay(1);
	}
	if (i == 10000) {
		ret = -ETIMEDOUT;
		goto cleanup;
	}
	ret = 0;

cleanup:
	u->last_status = status;
	if (armed) {
		clean = feature(c, 0xc0, &status);
		if (!clean && (status & 1))
			clean = -EBUSY;
		if (!clean && (status & 2)) {
			clean = z5_up_command(c, 0x04, 0, NULL);
			if (!clean)
				clean = feature(c, 0xc0, &status);
			if (!clean && (status & 3))
				clean = -EIO;
		}
		if (clean) {
			u->cleanup_error = clean;
			if (!ret)
				ret = clean;
		}
		if (!ret && (status & 0xcf))
			ret = -EIO;
	}
	if (!ret) {
		ret = feature(c, 0xa0, &a);
		if (!ret)
			ret = feature(c, 0xb0, &b);
		if (!ret && (a || b != 0x10))
			ret = -EIO;
	}
	u->last_status = status;
	if (!ret) {
		if (erase)
			u->hw_erases_completed++;
		else
			u->hw_programs_completed++;
	}
	return ret;
}

static int z5_slot2_verify_target_kernel(struct z5_reader *c, const unsigned char *expected_slot,
					 unsigned written_pages, unsigned char *block_buf)
{
	for (unsigned b = 0; b < Z5_SLOT2_BLOCKS; ++b) {
		unsigned block = Z5_SLOT2_KERNEL_FIRST_BLOCK + b;
		for (unsigned p = 0; p < 64U; ++p) {
			unsigned abs_page = b * 64U + p;
			int ret = physical_page(c, block * 64U + p);
			if (ret)
				return ret == -EUCLEAN ? -EBADMSG : ret;
			if (!p && c->cache[Z5_SLOT2_PAGE_BYTES] != 0xff)
				return -EBADMSG;
			if (abs_page < written_pages) {
				if (memcmp(c->cache, expected_slot + abs_page * Z5_SLOT2_PAGE_BYTES,
					   Z5_SLOT2_PAGE_BYTES) != 0)
					return -EBADMSG;
			} else {
				if (memchr_inv(c->cache, 0xff, Z5_SLOT2_SPARE_VIEW_BYTES))
					return -EBADMSG;
			}
		}
		cond_resched();
	}
	(void)block_buf;
	return 0;
}

static int z5_slot2_verify_version(struct z5_reader *c, const unsigned char *ver_page)
{
	for (unsigned p = 0; p < 64U; ++p) {
		int ret = physical_page(c, Z5_SLOT2_VERSION_BLOCK * 64U + p);
		if (ret)
			return ret == -EUCLEAN ? -EBADMSG : ret;
		if (p == 0U) {
			if (c->cache[Z5_SLOT2_PAGE_BYTES] != 0xff ||
			    memcmp(c->cache, ver_page, Z5_SLOT2_PAGE_BYTES) != 0)
				return -EBADMSG;
		} else {
			if (memchr_inv(c->cache, 0xff, Z5_SLOT2_SPARE_VIEW_BYTES))
				return -EBADMSG;
		}
	}
	return 0;
}

static int z5_slot2_snapshot_protected(struct z5_reader *c, unsigned char *block_buf,
				       unsigned char (*hashes)[32], unsigned *corrected)
{
	for (unsigned i = 0; i < Z5_SLOT2_PROTECTED_BLOCKS; ++i) {
		struct sha256_ctx ctx;
		int ret = z5_slot2_read_block(c, z5_slot2_protected_block(i), block_buf, 1, corrected);
		if (ret)
			return ret;
		sha256_init(&ctx);
		sha256_update(&ctx, block_buf, Z5_SLOT2_ERASE_BYTES);
		sha256_final(&ctx, hashes[i]);
	}
	return 0;
}

static int z5_slot2_verify_protected(struct z5_reader *c, unsigned char *block_buf,
				     unsigned char (*expected)[32], unsigned *verified, unsigned *corrected)
{
	*verified = 0;
	for (unsigned i = 0; i < Z5_SLOT2_PROTECTED_BLOCKS; ++i) {
		struct sha256_ctx ctx;
		unsigned char digest[32];
		int ret = z5_slot2_read_block(c, z5_slot2_protected_block(i), block_buf, 1, corrected);
		if (ret)
			return ret;
		sha256_init(&ctx);
		sha256_update(&ctx, block_buf, Z5_SLOT2_ERASE_BYTES);
		sha256_final(&ctx, digest);
		if (memcmp(digest, expected[i], 32) != 0)
			return -EBADMSG;
		(*verified)++;
	}
	return 0;
}

static void z5_slot2_free_image(void *ptr)
{
	vfree(ptr);
}

static ssize_t slot2_image_write(struct file *file, struct kobject *kobj,
				 const struct bin_attribute *attr, char *buf, loff_t off, size_t count)
{
	struct device *dev = kobj_to_dev(kobj);
	struct z5_reader *c = context(dev);
	struct z5_slot2_runtime *s = c->slot2;
	int ret = 0;

	(void)file;
	(void)attr;
	if (!Z5_SLOT2_UPDATE_ALLOW || !s)
		return -EPERM;
	mutex_lock(&c->lock);
	if (s->attempted || z5_slot2_package_active(c) || (c->data && c->data->active) ||
	    (!z5_slot2_package_closed(c) && !(c->data && c->data->quiesced))) {
		ret = -EPERM;
		goto out;
	}
	if (off == 0)
		s->image_len = 0;
	if (off < 0 || (size_t)off != s->image_len || count > Z5_SLOT2_MAX_IMAGE_BYTES - s->image_len) {
		ret = -EINVAL;
		goto out;
	}
	if (!s->image) {
		s->image = vzalloc(Z5_SLOT2_MAX_IMAGE_BYTES);
		if (!s->image) {
			ret = -ENOMEM;
			goto out;
		}
		ret = devm_add_action_or_reset(dev, z5_slot2_free_image, s->image);
		if (ret) {
			s->image = NULL;
			goto out;
		}
	}
	memcpy(s->image + off, buf, count);
	s->image_len += count;
	ret = (int)count;
out:
	mutex_unlock(&c->lock);
	return ret;
}

static struct bin_attribute bin_attr_slot2_image =
	__BIN_ATTR(slot2_image, 0200, NULL, slot2_image_write, Z5_SLOT2_MAX_IMAGE_BYTES);

static ssize_t slot2_commit_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t len)
{
	struct z5_reader *c = context(dev);
	struct z5_slot2_runtime *s = c->slot2;
	struct z5_update_context op = { .chip = c, .gate_open = 0 };
	unsigned char *old_slot = NULL, *new_slot = NULL, *old_ver = NULL, *block_buf = NULL, *ver_page = NULL;
	unsigned char (*prot_hashes)[32] = NULL;
	unsigned written_pages = 0, dummy_corr = 0, verified_prot = 0;
	u32 old_seq = 0, new_seq = 0;
	int ret = 0, close_ret = 0, gate_entered = 0;
	int pkg_ok = 0, data_ok = 0;

	(void)attr;
	if (!Z5_SLOT2_UPDATE_ALLOW || !s || len != 7 || memcmp(buf, "commit\n", 7) != 0)
		return -EPERM;

	mutex_lock(&c->lock);
	if (!c->registered || c->error || c->mtd.flags || s->attempted || !s->image || s->image_len < 64) {
		mutex_unlock(&c->lock);
		return -EPERM;
	}
#if !Z5_UNIVERSAL_LAYOUT
	if (c->package) {
		struct package_runtime *pkg = c->package;
		pkg_ok = (pkg->opened && !pkg->active && pkg->closed && pkg->journal.started &&
			  pkg->journal.sealed && !pkg->error && !pkg->operation.cleanup_error && !pkg->mtd.flags);
	}
#endif
	data_ok = (!z5_slot2_package_active(c) && c->data &&
		   c->data->quiesced && !c->data->active && !c->data->error &&
		   !(c->data->mtd.flags & MTD_WRITEABLE));
#if !Z5_UNIVERSAL_LAYOUT
	if (c->package && c->package->opened)
		data_ok = 0;
#endif
	if ((!pkg_ok && !data_ok) || (c->data && c->data->active)) {
		mutex_unlock(&c->lock);
		return -EPERM;
	}
	s->attempted = 1;
	s->gate_closed = 0;
	s->stage = 1;

	ret = z5_slot2_verify_uimage(s->image, s->image_len, 1, NULL);
	if (ret)
		goto out;

	old_slot = vzalloc(Z5_SLOT2_KERNEL_BYTES);
	new_slot = vzalloc(Z5_SLOT2_KERNEL_BYTES);
	old_ver = vzalloc(Z5_SLOT2_ERASE_BYTES);
	block_buf = vzalloc(Z5_SLOT2_ERASE_BYTES);
	ver_page = vzalloc(Z5_SLOT2_PAGE_BYTES);
	prot_hashes = vzalloc(Z5_SLOT2_PROTECTED_BLOCKS * 32U);
	if (!old_slot || !new_slot || !old_ver || !block_buf || !ver_page || !prot_hashes) {
		ret = -ENOMEM;
		goto out;
	}

	s->stage = 2;
	ret = z5_up_chip_identity(&op);
	if (ret)
		goto out;
	for (unsigned b = 0; b < Z5_SLOT2_BLOCKS; ++b) {
		ret = z5_slot2_read_block(c, Z5_SLOT2_KERNEL_FIRST_BLOCK + b,
					  old_slot + b * Z5_SLOT2_ERASE_BYTES, 1, &dummy_corr);
		if (ret)
			goto out;
	}
	ret = z5_slot2_read_block(c, Z5_SLOT2_VERSION_BLOCK, old_ver, 1, &dummy_corr);
	if (ret)
		goto out;

	ret = z5_slot2_prepare_update(old_slot, old_ver, s->image, s->image_len,
				      new_slot, ver_page, &written_pages, &old_seq, &new_seq);
	if (ret)
		goto out;
	s->source_sequence = old_seq;
	s->target_sequence = new_seq;

	s->stage = 3;
	ret = z5_slot2_snapshot_protected(c, block_buf, prot_hashes, &s->corrected_protected);
	if (ret)
		goto out;

	ret = z5_spimem_journal_mode(c->mem, Z5_JOURNAL_SLOT2, 0);
	if (ret)
		goto out;
	gate_entered = 1;
	op.gate_open = 1;

	/* Erase version block 383 first so an incomplete write cannot boot a half-written kernel. */
	s->stage = 4;
	s->erases++;
	ret = z5_slot2_nand_op(&op, 1, Z5_SLOT2_VERSION_BLOCK * 64U, NULL);
	if (ret)
		goto out;
	ret = z5_slot2_verify_erased(c, Z5_SLOT2_VERSION_BLOCK);
	if (ret)
		goto out;

	s->stage = 5;
	for (unsigned b = 0; b < Z5_SLOT2_BLOCKS; ++b) {
		unsigned block = Z5_SLOT2_KERNEL_FIRST_BLOCK + b;
		s->erases++;
		ret = z5_slot2_nand_op(&op, 1, block * 64U, NULL);
		if (ret)
			goto out;
		ret = z5_slot2_verify_erased(c, block);
		if (ret)
			goto out;
		for (unsigned p = 0; p < 64U; ++p) {
			unsigned abs_page = b * 64U + p;
			if (abs_page >= written_pages)
				break;
			s->programs++;
			ret = z5_slot2_nand_op(&op, 0, block * 64U + p,
					       new_slot + abs_page * Z5_SLOT2_PAGE_BYTES);
			if (ret)
				goto out;
		}
	}

	s->stage = 6;
	ret = z5_slot2_verify_target_kernel(c, new_slot, written_pages, block_buf);
	if (ret)
		goto out;
	ret = z5_slot2_verify_protected(c, block_buf, prot_hashes, &verified_prot, &s->corrected_protected);
	s->protected_verified = verified_prot;
	if (ret)
		goto out;

	/* Version page 0 of block 383 is strictly the final NAND write. */
	s->stage = 7;
	s->programs++;
	ret = z5_slot2_nand_op(&op, 0, Z5_SLOT2_VERSION_BLOCK * 64U, ver_page);
	if (ret)
		goto out;
	ret = z5_slot2_verify_version(c, ver_page);
	if (ret)
		goto out;

	s->stage = 8;
	ret = z5_slot2_verify_target_kernel(c, new_slot, written_pages, block_buf);
	if (ret)
		goto out;
	ret = z5_slot2_verify_protected(c, block_buf, prot_hashes, &verified_prot, &s->corrected_protected);
	s->protected_verified = verified_prot;
	if (ret)
		goto out;

	s->complete = 1;
	s->stage = 9;
out:
	op.gate_open = 0;
	if (gate_entered || z5_slot2_package_closed(c)) {
		close_ret = z5_spimem_journal_mode(c->mem, Z5_JOURNAL_SLOT2_DONE, 0);
		if (!close_ret)
			s->gate_closed = 1;
		else
			s->cleanup_error = close_ret;
	}
	if (op.cleanup_error && !s->cleanup_error)
		s->cleanup_error = op.cleanup_error;
	s->error = ret;
	vfree(old_slot);
	vfree(new_slot);
	vfree(old_ver);
	vfree(block_buf);
	vfree(ver_page);
	vfree(prot_hashes);
	mutex_unlock(&c->lock);
	return ret ? ret : (ssize_t)len;
}

static ssize_t slot2_invalidate_store(struct device *dev, struct device_attribute *attr,
				      const char *buf, size_t len)
{
	struct z5_reader *c = context(dev);
	struct z5_slot2_runtime *s = c->slot2;
	struct z5_update_context op = { .chip = c, .gate_open = 0 };
	unsigned char *slot1_buf = NULL, *ver1_buf = NULL, *block_buf = NULL;
	unsigned char (*prot_hashes)[32] = NULL;
	unsigned dummy_corr = 0, verified_prot = 0;
	u32 seq1 = 0;
	int ret = 0, close_ret = 0, gate_entered = 0;

	(void)attr;
	if (!Z5_SLOT2_UPDATE_ALLOW || !s || len != 20 || memcmp(buf, "invalidate-to-stock\n", 20) != 0)
		return -EPERM;

	mutex_lock(&c->lock);
	if (!c->registered || c->error || c->mtd.flags || s->attempted ||
	    z5_slot2_package_active(c) || !c->data || !c->data->quiesced || c->data->active ||
	    c->data->error || (c->data->mtd.flags & MTD_WRITEABLE)) {
		mutex_unlock(&c->lock);
		return -EPERM;
	}
	s->attempted = 1;
	s->gate_closed = 0;
	s->stage = 1;

	slot1_buf = vzalloc(Z5_SLOT2_KERNEL_BYTES);
	ver1_buf = vzalloc(Z5_SLOT2_ERASE_BYTES);
	block_buf = vzalloc(Z5_SLOT2_ERASE_BYTES);
	prot_hashes = vzalloc(Z5_SLOT2_PROTECTED_BLOCKS * 32U);
	if (!slot1_buf || !ver1_buf || !block_buf || !prot_hashes) {
		ret = -ENOMEM;
		goto out;
	}

	s->stage = 2;
	ret = z5_up_chip_identity(&op);
	if (ret)
		goto out;
	for (unsigned b = 0; b < Z5_SLOT2_BLOCKS; ++b) {
		ret = z5_slot2_read_block(c, Z5_SLOT1_KERNEL_FIRST_BLOCK + b,
					  slot1_buf + b * Z5_SLOT2_ERASE_BYTES, 1, &dummy_corr);
		if (ret)
			goto out;
	}
	ret = z5_slot2_read_block(c, Z5_SLOT1_VERSION_BLOCK, ver1_buf, 1, &dummy_corr);
	if (ret)
		goto out;
	ret = z5_slot1_verify(slot1_buf, ver1_buf, &seq1);
	if (ret)
		goto out;
	s->source_sequence = seq1;
	s->target_sequence = 0;

	s->stage = 3;
	ret = z5_slot2_snapshot_protected(c, block_buf, prot_hashes, &s->corrected_protected);
	if (ret)
		goto out;

	ret = z5_spimem_journal_mode(c->mem, Z5_JOURNAL_SLOT2, 0);
	if (ret)
		goto out;
	gate_entered = 1;
	op.gate_open = 1;

	s->stage = 4;
	s->erases++;
	ret = z5_slot2_nand_op(&op, 1, Z5_SLOT2_VERSION_BLOCK * 64U, NULL);
	if (ret)
		goto out;
	ret = z5_slot2_verify_erased(c, Z5_SLOT2_VERSION_BLOCK);
	if (ret)
		goto out;

	s->stage = 8;
	ret = z5_slot2_verify_protected(c, block_buf, prot_hashes, &verified_prot, &s->corrected_protected);
	s->protected_verified = verified_prot;
	if (ret)
		goto out;

	s->complete = 1;
	s->stage = 9;
out:
	op.gate_open = 0;
	if (gate_entered || z5_slot2_package_closed(c)) {
		close_ret = z5_spimem_journal_mode(c->mem, Z5_JOURNAL_SLOT2_DONE, 0);
		if (!close_ret)
			s->gate_closed = 1;
		else
			s->cleanup_error = close_ret;
	}
	if (op.cleanup_error && !s->cleanup_error)
		s->cleanup_error = op.cleanup_error;
	s->error = ret;
	vfree(slot1_buf);
	vfree(ver1_buf);
	vfree(block_buf);
	vfree(prot_hashes);
	mutex_unlock(&c->lock);
	return ret ? ret : (ssize_t)len;
}

static ssize_t slot2_state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct z5_reader *c = context(dev);
	struct z5_slot2_runtime *s = c->slot2;
	ssize_t n;

	(void)attr;
	mutex_lock(&c->lock);
	if (!s) {
		n = sysfs_emit(buf, "{\"schema\":1,\"role\":\"Z500_ONBOARD_SLOT2_UPDATER\",\"enabled\":false}\n");
	} else {
		n = sysfs_emit(buf,
			"{\"schema\":1,\"role\":\"Z500_ONBOARD_SLOT2_UPDATER\","
			"\"attempted\":%u,\"complete\":%u,\"gate_closed\":%u,\"stage\":%u,"
			"\"source_sequence\":%u,\"target_sequence\":%u,"
			"\"erases\":%u,\"programs\":%u,\"protected_verified\":%u,"
			"\"corrected_protected\":%u,\"image_bytes\":%zu,"
			"\"error\":%d,\"cleanup_error\":%d}\n",
			s->attempted, s->complete, s->gate_closed, s->stage,
			s->source_sequence, s->target_sequence,
			s->erases, s->programs, s->protected_verified,
			s->corrected_protected, s->image_len,
			s->error, s->cleanup_error);
	}
	mutex_unlock(&c->lock);
	return n;
}

static DEVICE_ATTR_WO(slot2_commit);
static DEVICE_ATTR_WO(slot2_invalidate);
static DEVICE_ATTR_RO(slot2_state);

#endif
