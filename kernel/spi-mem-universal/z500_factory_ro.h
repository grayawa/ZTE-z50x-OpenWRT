/* SPDX-License-Identifier: GPL-2.0-only */
/* Strictly read-only SPI-MEM MTD partitions for factory tag and Wi-Fi calibration on Z500. */
#ifndef Z500_FACTORY_RO_H
#define Z500_FACTORY_RO_H

#include <linux/sched.h>

#define Z5_FACTORY_TAG_FIRST_BLOCK 8U
#define Z5_FACTORY_TAG_BLOCKS 8U
#define Z5_FACTORY_WIFI_FIRST_BLOCK 16U
#define Z5_FACTORY_WIFI_BLOCKS 8U
#define Z5_FACTORY_ERASE_BYTES 131072U
#define Z5_FACTORY_PAGE_BYTES 2048U

struct factory_ro_part {
	struct mtd_info mtd;
	const char *name;
	unsigned first_block, blocks, first_row;
	loff_t size;
	unsigned char bad[16];
};

static int z5_factory_read_oob(struct mtd_info *mtd, loff_t from, struct mtd_oob_ops *ops)
{
	struct z5_reader *c = mtd->priv;
	struct factory_ro_part *f = container_of(mtd, struct factory_ro_part, mtd);
	int ret = 0, worst = 0;
	size_t done = 0;

	ops->retlen = 0;
	ops->oobretlen = 0;
	if (!f || from < 0 || from > f->size || ops->len > (size_t)(f->size - from))
		return -EINVAL;
	if (!ops->len)
		return 0;
	if ((ops->mode != MTD_OPS_PLACE_OOB && ops->mode != MTD_OPS_AUTO_OOB) ||
	    ops->ooblen || ops->oobbuf || !ops->datbuf)
		return -EOPNOTSUPP;

	mutex_lock(&c->lock);
	if (!c->registered || !f->mtd.dev.parent) {
		mutex_unlock(&c->lock);
		return -EINVAL;
	}
	c->requests++;
	while (done < ops->len) {
		unsigned at = (unsigned)from + (unsigned)done;
		unsigned within = at % Z5_FACTORY_PAGE_BYTES;
		size_t chunk = min_t(size_t, ops->len - done, Z5_FACTORY_PAGE_BYTES - within);
		unsigned rel_page = at / Z5_FACTORY_PAGE_BYTES;

		if (rel_page >= f->blocks * 64U) {
			ret = -EINVAL;
			break;
		}
		ret = physical_page(c, f->first_row + rel_page);
		if (ret == -EUCLEAN) {
			worst = -EUCLEAN;
		} else if (ret) {
			break;
		}
		memcpy(ops->datbuf + done, c->cache + within, chunk);
		done += chunk;
		c->bytes += chunk;
		if ((rel_page & 15U) == 15U)
			cond_resched();
	}
	ops->retlen = done;
	mutex_unlock(&c->lock);
	return (ret && ret != -EUCLEAN) ? ret : worst;
}

static int z5_factory_bad(struct mtd_info *mtd, loff_t ofs)
{
	struct z5_reader *c = mtd->priv;
	struct factory_ro_part *f = container_of(mtd, struct factory_ro_part, mtd);
	unsigned blk;
	int ret;

	if (!f || ofs < 0 || ofs >= f->size)
		return -EINVAL;
	blk = (unsigned)(ofs / Z5_FACTORY_ERASE_BYTES);
	if (blk >= f->blocks || blk >= ARRAY_SIZE(f->bad))
		return -EINVAL;

	mutex_lock(&c->lock);
	c->bad_queries++;
	if (!c->registered || !f->mtd.dev.parent) {
		ret = -EINVAL;
		goto out;
	}
	if (f->bad[blk]) {
		ret = f->bad[blk] - 1;
		goto out;
	}
	ret = physical_page(c, f->first_row + blk * 64U);
	if (ret && ret != -EUCLEAN && ret != -EBADMSG)
		goto out;
	ret = (ret == -EBADMSG || c->cache[Z5_FACTORY_PAGE_BYTES] != 0xff) ? 1 : 0;
	f->bad[blk] = (unsigned char)(ret + 1);
	c->bad_completed++;
out:
	mutex_unlock(&c->lock);
	return ret;
}

static int z5_factory_no_erase(struct mtd_info *mtd, struct erase_info *erase)
{
	(void)mtd;
	(void)erase;
	return -EROFS;
}

static int z5_factory_register_one(struct device *dev, struct z5_reader *chip,
				   struct factory_ro_part *f, const char *name,
				   unsigned first_block, unsigned blocks)
{
	int ret;

	if (!f)
		return -ENOMEM;
	memset(f, 0, sizeof(*f));
	f->name = name;
	f->first_block = first_block;
	f->blocks = blocks;
	f->first_row = first_block * 64U;
	f->size = (loff_t)blocks * Z5_FACTORY_ERASE_BYTES;
	f->mtd = (struct mtd_info){
		.name = name,
		.type = MTD_NANDFLASH,
		.flags = 0,
		.size = f->size,
		.erasesize = Z5_FACTORY_ERASE_BYTES,
		.writesize = Z5_FACTORY_PAGE_BYTES,
		.writebufsize = Z5_FACTORY_PAGE_BYTES,
		.oobsize = 0,
		.owner = THIS_MODULE,
		.priv = chip,
		._read_oob = z5_factory_read_oob,
		._erase = z5_factory_no_erase,
		._block_isbad = z5_factory_bad,
	};
	f->mtd.dev.parent = dev;
	ret = mtd_device_register(&f->mtd, NULL, 0);
	if (ret)
		f->mtd.dev.parent = NULL;
	return ret;
}

#endif
