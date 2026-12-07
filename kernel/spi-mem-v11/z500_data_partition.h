/* SPDX-License-Identifier: GPL-2.0-only */
/* 60 MiB power-loss self-healing SPI-NAND data partition (blocks 520..999) for ZX279128S Z500. */
#ifndef Z500_DATA_PARTITION_H
#define Z500_DATA_PARTITION_H

#include <linux/sched.h>

#define Z5_DATA_FIRST_BLOCK 520U
#define Z5_DATA_BLOCKS 480U
#define Z5_DATA_ERASE_BYTES 131072U
#define Z5_DATA_PAGE_BYTES 2048U
#define Z5_DATA_SPARE_VIEW_BYTES 2112U
#define Z5_DATA_SIZE ((loff_t)Z5_DATA_BLOCKS * Z5_DATA_ERASE_BYTES)
#ifndef Z5_DATA_FIRST_ROW
#define Z5_DATA_FIRST_ROW (Z5_DATA_FIRST_BLOCK * 64U)
#define Z5_DATA_END_ROW ((Z5_DATA_FIRST_BLOCK + Z5_DATA_BLOCKS) * 64U)
#endif
#define Z5_DATA_TOTAL_PAGES (Z5_DATA_BLOCKS * 64U)

struct data_runtime {
	struct mtd_info mtd;
	unsigned char *tx;
	unsigned char bad[Z5_DATA_BLOCKS];
	unsigned writable, active, quiesced;
	unsigned erases, programs, reads, corrected, uncorrectable;
	int error;
};

static int z5_data_read_oob(struct mtd_info *mtd, loff_t from, struct mtd_oob_ops *ops)
{
	struct z5_reader *c = mtd->priv;
	struct data_runtime *d = c->data;
	int ret = 0, worst = 0;
	size_t done = 0;

	ops->retlen = 0;
	ops->oobretlen = 0;
	if (!d || from < 0 || from > Z5_DATA_SIZE || ops->len > (size_t)(Z5_DATA_SIZE - from))
		return -EINVAL;
	if (!ops->len)
		return 0;
	if ((ops->mode != MTD_OPS_PLACE_OOB && ops->mode != MTD_OPS_AUTO_OOB) ||
	    ops->ooblen || ops->oobbuf || !ops->datbuf)
		return -EOPNOTSUPP;

	mutex_lock(&c->lock);
	if (!c->registered || !d->mtd.dev.parent) {
		mutex_unlock(&c->lock);
		return -EINVAL;
	}
	d->reads++;
	while (done < ops->len) {
		unsigned at = (unsigned)from + (unsigned)done;
		unsigned within = at % Z5_DATA_PAGE_BYTES;
		size_t chunk = min_t(size_t, ops->len - done, Z5_DATA_PAGE_BYTES - within);
		unsigned rel_page = at / Z5_DATA_PAGE_BYTES;

		if (rel_page >= Z5_DATA_TOTAL_PAGES) {
			ret = -EINVAL;
			break;
		}
		ret = physical_page(c, Z5_DATA_FIRST_ROW + rel_page);
		if (ret == -EUCLEAN) {
			d->corrected++;
			worst = -EUCLEAN;
		} else if (ret == -EBADMSG) {
			d->uncorrectable++;
			break;
		} else if (ret) {
			d->error = ret;
			break;
		}
		memcpy(ops->datbuf + done, c->cache + within, chunk);
		done += chunk;
		if ((rel_page & 15U) == 15U)
			cond_resched();
	}
	ops->retlen = done;
	mutex_unlock(&c->lock);
	return (ret && ret != -EUCLEAN) ? ret : worst;
}

static int z5_data_bad(struct mtd_info *mtd, loff_t ofs)
{
	struct z5_reader *c = mtd->priv;
	struct data_runtime *d = c->data;
	unsigned blk;
	int ret;

	if (!d || ofs < 0 || ofs >= Z5_DATA_SIZE)
		return -EINVAL;
	blk = (unsigned)(ofs / Z5_DATA_ERASE_BYTES);
	mutex_lock(&c->lock);
	if (!c->registered || !d->mtd.dev.parent) {
		ret = -EINVAL;
		goto out;
	}
	if (d->bad[blk]) {
		ret = d->bad[blk] - 1;
		goto out;
	}
	ret = physical_page(c, Z5_DATA_FIRST_ROW + blk * 64U);
	if (ret && ret != -EUCLEAN && ret != -EBADMSG) {
		d->error = ret;
		goto out;
	}
	ret = (ret == -EBADMSG || c->cache[Z5_DATA_PAGE_BYTES] != 0xff) ? 1 : 0;
	d->bad[blk] = (unsigned char)(ret + 1);
out:
	mutex_unlock(&c->lock);
	return ret;
}

static int z5_data_markbad(struct mtd_info *mtd, loff_t ofs)
{
	struct z5_reader *c = mtd->priv;
	struct data_runtime *d = c->data;
	unsigned blk;

	if (!d || ofs < 0 || ofs >= Z5_DATA_SIZE)
		return -EINVAL;
	blk = (unsigned)(ofs / Z5_DATA_ERASE_BYTES);
	mutex_lock(&c->lock);
	d->bad[blk] = 2;
	mutex_unlock(&c->lock);
	return 0;
}

static int z5_data_command(struct z5_reader *c, unsigned opcode, unsigned row, const unsigned char *data)
{
	struct spi_mem_op op = SPI_MEM_OP(
		SPI_MEM_OP_CMD(opcode, 1),
		SPI_MEM_OP_NO_ADDR,
		SPI_MEM_OP_NO_DUMMY,
		SPI_MEM_OP_NO_DATA
	);
	if (opcode == 0xd8 || opcode == 0x10) {
		op.addr.nbytes = 3;
		op.addr.buswidth = 1;
		op.addr.val = row;
	} else if (opcode == 0x02) {
		op.addr.nbytes = 2;
		op.addr.buswidth = 1;
		op.addr.val = 0;
		op.data.dir = SPI_MEM_DATA_OUT;
		op.data.nbytes = Z5_DATA_PAGE_BYTES;
		op.data.buswidth = 1;
		op.data.buf.out = data;
	} else if (opcode != 0x06 && opcode != 0x04) {
		return -EINVAL;
	}
	return spi_mem_exec_op(c->mem, &op);
}

static int z5_data_nand_op(struct z5_reader *c, int erase, unsigned row, const unsigned char *data)
{
	struct data_runtime *d = c->data;
	unsigned status = 0, a = 0, b = 0, i, armed = 0;
	int ret, clean;
	struct spi_mem_op id = SPI_MEM_OP(
		SPI_MEM_OP_CMD(0x9f, 1),
		SPI_MEM_OP_NO_ADDR,
		SPI_MEM_OP_DUMMY(1, 1),
		SPI_MEM_OP_DATA_IN(3, c->reply, 1)
	);

	if (!Z5_BOOT_WRITE_TRANSPORT_ALLOW || !d || !d->writable || !d->active || d->quiesced)
		return -EROFS;
	if (!c->registered || c->error)
		return -EIO;
	if (erase ? (row < Z5_DATA_FIRST_ROW || row >= Z5_DATA_END_ROW || (row % 64U)) :
		    (row < Z5_DATA_FIRST_ROW || row >= Z5_DATA_END_ROW))
		return -EINVAL;

	ret = spi_mem_exec_op(c->mem, &id);
	if (ret)
		return ret;
	if ((c->reply[0] | (c->reply[1] << 8) | (c->reply[2] << 16)) != 0x7fa1c9U)
		return -ENODEV;
	ret = feature(c, 0xa0, &a);
	if (ret)
		return ret;
	ret = feature(c, 0xb0, &b);
	if (ret)
		return ret;
	ret = feature(c, 0xc0, &status);
	if (ret)
		return ret;
	if (a || b != 0x10 || (status & 0xcf))
		return -EBUSY;

	ret = z5_data_command(c, 0x06, 0, NULL);
	if (ret)
		return ret;
	armed = 1;
	ret = feature(c, 0xc0, &status);
	if (ret)
		goto cleanup;
	if ((status & 0xcf) != 2U) {
		ret = -EIO;
		goto cleanup;
	}
	if (!erase) {
		ret = z5_data_command(c, 0x02, 0, data);
		if (ret)
			goto cleanup;
		ret = z5_data_command(c, 0x06, 0, NULL);
		if (ret)
			goto cleanup;
		ret = feature(c, 0xc0, &status);
		if (ret)
			goto cleanup;
		if ((status & 0xcf) != 2U) {
			ret = -EIO;
			goto cleanup;
		}
	}
	ret = z5_data_command(c, erase ? 0xd8 : 0x10, row, NULL);
	if (ret)
		goto cleanup;
	for (i = 0; i < 10000U; ++i) {
		ret = feature(c, 0xc0, &status);
		if (ret)
			goto cleanup;
		if (!(status & 1U))
			break;
		udelay(1);
		if ((i & 255U) == 255U)
			cond_resched();
	}
	if (i == 10000U) {
		ret = -ETIMEDOUT;
		goto cleanup;
	}
	ret = 0;

cleanup:
	if (armed) {
		clean = feature(c, 0xc0, &status);
		if (!clean && (status & 1U))
			clean = -EBUSY;
		if (!clean && (status & 2U)) {
			clean = z5_data_command(c, 0x04, 0, NULL);
			if (!clean)
				clean = feature(c, 0xc0, &status);
			if (!clean && (status & 3U))
				clean = -EIO;
		}
		if (clean && !ret)
			ret = clean;
		if (!ret && (status & (erase ? 4U : 8U)))
			ret = -EIO;
		if (!ret && (status & ~(erase ? 4U : 8U)))
			ret = -EIO;
	}
	if (!ret) {
		ret = feature(c, 0xa0, &a);
		if (!ret)
			ret = feature(c, 0xb0, &b);
		if (!ret && (a || b != 0x10))
			ret = -EIO;
	}
	return ret;
}

static int z5_data_write(struct mtd_info *mtd, loff_t to, size_t len, size_t *retlen, const u_char *buf)
{
	struct z5_reader *c = mtd->priv;
	struct data_runtime *d = c->data;
	unsigned first_page, count;
	int ret = 0;

	*retlen = 0;
	if (!d || to < 0 || to >= Z5_DATA_SIZE || len > (size_t)(Z5_DATA_SIZE - to) || !len ||
	    (to % Z5_DATA_PAGE_BYTES) || (len % Z5_DATA_PAGE_BYTES) || !buf)
		return -EINVAL;
	first_page = (unsigned)to / Z5_DATA_PAGE_BYTES;
	count = (unsigned)(len / Z5_DATA_PAGE_BYTES);

	mutex_lock(&c->lock);
	if (!d->active || d->quiesced || !d->writable) {
		ret = -EROFS;
		goto out;
	}
	for (unsigned i = 0; i < count; ++i) {
		unsigned row = Z5_DATA_FIRST_ROW + first_page + i;
		memcpy(d->tx, buf + *retlen, Z5_DATA_PAGE_BYTES);
		ret = z5_data_nand_op(c, 0, row, d->tx);
		if (!ret) {
			ret = physical_page(c, row);
			if (ret == -EUCLEAN) {
				d->corrected++;
				ret = 0;
			}
		}
		if (!ret && memcmp(c->cache, d->tx, Z5_DATA_PAGE_BYTES) != 0)
			ret = -EIO;
		if (ret) {
			if (ret != -EIO && ret != -EBADMSG)
				d->error = ret;
			goto out;
		}
		d->programs++;
		*retlen += Z5_DATA_PAGE_BYTES;
		if ((i & 7U) == 7U)
			cond_resched();
	}
out:
	mutex_unlock(&c->lock);
	return ret;
}

static int z5_data_erase(struct mtd_info *mtd, struct erase_info *instr)
{
	struct z5_reader *c = mtd->priv;
	struct data_runtime *d = c->data;
	unsigned first_blk, num_blks;
	int ret = 0;

	if (!d || instr->addr >= (uint64_t)Z5_DATA_SIZE || !instr->len ||
	    (instr->addr % Z5_DATA_ERASE_BYTES) || (instr->len % Z5_DATA_ERASE_BYTES) ||
	    instr->len > (uint64_t)Z5_DATA_SIZE - instr->addr)
		return -EINVAL;
	first_blk = (unsigned)(instr->addr / Z5_DATA_ERASE_BYTES);
	num_blks = (unsigned)(instr->len / Z5_DATA_ERASE_BYTES);

	for (unsigned b = 0; b < num_blks; ++b) {
		unsigned blk = first_blk + b;
		unsigned row = Z5_DATA_FIRST_ROW + blk * 64U;
		mutex_lock(&c->lock);
		if (!d->active || d->quiesced || !d->writable) {
			ret = -EROFS;
			mutex_unlock(&c->lock);
			return ret;
		}
		ret = z5_data_nand_op(c, 1, row, NULL);
		for (unsigned p = 0; !ret && p < 64U; ++p) {
			ret = physical_page(c, row + p);
			if (ret == -EUCLEAN)
				ret = -EIO;
			if (!ret && memchr_inv(c->cache, 0xff, Z5_DATA_SPARE_VIEW_BYTES))
				ret = -EIO;
		}
		if (ret) {
			instr->fail_addr = instr->addr + (uint64_t)b * Z5_DATA_ERASE_BYTES;
			if (ret != -EIO)
				d->error = ret;
			mutex_unlock(&c->lock);
			return ret;
		}
		d->bad[blk] = 1;
		d->erases++;
		mutex_unlock(&c->lock);
		cond_resched();
	}
	return 0;
}

static ssize_t data_state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct z5_reader *c = context(dev);
	struct data_runtime *d = c->data;
	ssize_t n;

	(void)attr;
	mutex_lock(&c->lock);
	if (!d) {
		n = sysfs_emit(buf, "{\"schema\":1,\"role\":\"Z500_DATA_PARTITION\",\"registered\":0}\n");
	} else {
		n = sysfs_emit(buf,
			"{\"schema\":1,\"role\":\"Z500_DATA_PARTITION\","
			"\"first_block\":%u,\"blocks\":%u,"
			"\"writable\":%u,\"active\":%u,\"quiesced\":%u,"
			"\"erases\":%u,\"programs\":%u,\"reads\":%u,"
			"\"corrected\":%u,\"uncorrectable\":%u,\"error\":%d}\n",
			Z5_DATA_FIRST_BLOCK, Z5_DATA_BLOCKS,
			d->writable, d->active, d->quiesced,
			d->erases, d->programs, d->reads,
			d->corrected, d->uncorrectable, d->error);
	}
	mutex_unlock(&c->lock);
	return n;
}

static ssize_t data_quiesce_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t len)
{
	struct z5_reader *c = context(dev);
	struct data_runtime *d = c->data;
	int ret;

	(void)attr;
	if (!d || len != 8 || memcmp(buf, "quiesce\n", 8) != 0)
		return -EINVAL;
	mutex_lock(&c->lock);
	if (!d->mtd.dev.parent) {
		mutex_unlock(&c->lock);
		return -ENODEV;
	}
	if (d->quiesced && !d->active) {
		mutex_unlock(&c->lock);
		return (ssize_t)len;
	}
	mutex_unlock(&c->lock);

	ret = ubi_quiesce_mtd(&d->mtd);
	if (ret)
		return ret;
	z5_spimem_data_quiesce(c->mem);

	mutex_lock(&c->lock);
	d->mtd.flags &= ~MTD_WRITEABLE;
	d->active = 0;
	d->quiesced = 1;
	mutex_unlock(&c->lock);
	return (ssize_t)len;
}

static DEVICE_ATTR_RO(data_state);
static DEVICE_ATTR_WO(data_quiesce);

static int data_register(struct device *dev, struct z5_reader *chip)
{
	struct data_runtime *d = chip->data;
	int ret;

	if (!d)
		return 0;
	d->writable = Z5_BOOT_WRITE_TRANSPORT_ALLOW &&
		      (device_property_read_bool(&chip->mem->spi->dev, "zte,allow-data-partition") ||
		       of_property_read_bool(chip->mem->spi->controller->dev.of_node, "zte,allow-data-partition"));
	d->active = d->writable;
	d->quiesced = 0;
	d->mtd = (struct mtd_info){
		.name = "z500-data",
		.type = MTD_NANDFLASH,
		.flags = d->writable ? MTD_WRITEABLE : 0,
		.size = Z5_DATA_SIZE,
		.erasesize = Z5_DATA_ERASE_BYTES,
		.writesize = Z5_DATA_PAGE_BYTES,
		.writebufsize = Z5_DATA_PAGE_BYTES,
		.oobsize = 0,
		.owner = THIS_MODULE,
		.priv = chip,
		._read_oob = z5_data_read_oob,
		._write = z5_data_write,
		._erase = z5_data_erase,
		._block_isbad = z5_data_bad,
		._block_markbad = z5_data_markbad,
	};
	d->mtd.dev.parent = dev;
	ret = mtd_device_register(&d->mtd, NULL, 0);
	if (ret)
		d->mtd.dev.parent = NULL;
	return ret;
}

#endif
