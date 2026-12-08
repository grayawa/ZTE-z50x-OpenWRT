#include <linux/mtd/ubi.h>
/* SPDX-License-Identifier: GPL-2.0-only */
#include <crypto/sha2.h>
#include <linux/sched.h>
#include "boot_gate.h"
#include "shape.h"
#include "plan.h"
#include "target_media.h"

#define Z5_PKG_SIZE (Z5_PACKAGE_BLOCKS * 131072U)
#define Z5_PKG_ERASE_CAP 64U
#define Z5_PKG_PROGRAM_CAP 2048U

struct z5_update_context {
    struct z5_reader *chip;
    unsigned gate_open, last_status, busy_polls;
    unsigned hw_erase_attempts, hw_erases_completed;
    unsigned hw_program_attempts, hw_programs_completed;
    int cleanup_error;
};

static int z5_up_chip_identity(struct z5_update_context *u)
{
 struct z5_reader *c=u->chip;unsigned a,b,status;int ret;
 struct spi_mem_op id=SPI_MEM_OP(SPI_MEM_OP_CMD(0x9f,1),SPI_MEM_OP_NO_ADDR,SPI_MEM_OP_DUMMY(1,1),SPI_MEM_OP_DATA_IN(3,c->reply,1));
 if(!c->registered||c->mtd.flags||c->error)return -EPERM;
 ret=spi_mem_exec_op(c->mem,&id);if(ret)return ret;
 if((c->reply[0]|c->reply[1]<<8|c->reply[2]<<16)!=0x7fa1c9)return -ENODEV;
 ret=feature(c,0xa0,&a);if(ret)return ret;ret=feature(c,0xb0,&b);if(ret)return ret;
 ret=feature(c,0xc0,&status);if(ret)return ret;u->last_status=status;
 return a||b!=0x10||(status&0xcf)?-EBUSY:0;
}
static int z5_up_command(struct z5_reader *c,unsigned opcode,unsigned row,const unsigned char *data)
{
 struct spi_mem_op op=SPI_MEM_OP(SPI_MEM_OP_CMD(opcode,1),SPI_MEM_OP_NO_ADDR,SPI_MEM_OP_NO_DUMMY,SPI_MEM_OP_NO_DATA);
 if(opcode==0xd8||opcode==0x10){op.addr.nbytes=3;op.addr.buswidth=1;op.addr.val=row;}
 else if(opcode==0x02){op.addr.nbytes=2;op.addr.buswidth=1;op.addr.val=0;op.data.dir=SPI_MEM_DATA_OUT;op.data.nbytes=2048;op.data.buswidth=1;op.data.buf.out=data;}
 else if(opcode!=0x06&&opcode!=0x04)return -EINVAL;
 return spi_mem_exec_op(c->mem,&op);
}
static int z5_up_nand_operation(struct z5_update_context *u,int erase,unsigned row,const unsigned char *data)
{
 struct z5_reader *c=u->chip;unsigned status=0,a,b,i,armed=0;int ret,clean;
 if(erase?(!z5_boot_write_row(row)||row%64):!z5_boot_program_row(row))return -EPERM;
 if(!u->gate_open)return -EPERM;
 ret=z5_up_chip_identity(u);if(ret)return ret;
 ret=feature(c,0xc0,&status);if(ret)return ret;if(status)return -EBUSY;
 ret=z5_up_command(c,0x06,0,NULL);if(ret)return ret;armed=1;
 ret=feature(c,0xc0,&status);if(ret)goto cleanup;if(status!=2){ret=-EIO;goto cleanup;}
 if(!erase){
  ret=z5_up_command(c,0x02,0,data);if(ret)goto cleanup;
  ret=z5_up_command(c,0x06,0,NULL);if(ret)goto cleanup;
  ret=feature(c,0xc0,&status);if(ret)goto cleanup;if(status!=2){ret=-EIO;goto cleanup;}
 }
 if(erase)u->hw_erase_attempts++;else u->hw_program_attempts++;
 ret=z5_up_command(c,erase?0xd8:0x10,row,NULL);if(ret)goto cleanup;
 for(i=0;i<10000;i++){
  ret=feature(c,0xc0,&status);if(ret)goto cleanup;u->busy_polls++;
  if(!(status&1))break;
  udelay(1);
 }
 if(i==10000){ret=-ETIMEDOUT;goto cleanup;}
 ret=0;
cleanup:
 u->last_status=status;
 if(armed){
  clean=feature(c,0xc0,&status);
  if(!clean&&(status&1))clean=-EBUSY;
  if(!clean&&(status&2)){
   clean=z5_up_command(c,0x04,0,NULL);if(!clean)clean=feature(c,0xc0,&status);
   if(!clean&&(status&3))clean=-EIO;
  }
  if(clean){u->cleanup_error=clean;if(!ret)ret=clean;}
  if(!ret&&(status&~(erase?4U:8U)))ret=-EIO;
  if(!ret&&(status&(erase?4U:8U)))ret=-EIO;
 }
 if(!ret){
  ret=feature(c,0xa0,&a);if(!ret)ret=feature(c,0xb0,&b);
  if(!ret&&(a||b!=0x10))ret=-EIO;
 }
 u->last_status=status;
 if(!ret){if(erase)u->hw_erases_completed++;else u->hw_programs_completed++;}
 return ret;
}

#include "z500_package_journal_session_a1.h"

struct package_runtime {
    struct mtd_info mtd;
    struct z5_update_context operation;
    struct z5_package_journal journal;
    unsigned opened, active, closed, users, sealing;
    unsigned next[Z5_PACKAGE_BLOCKS];
    unsigned char *tx;
    int error;
};

static int package_get(struct mtd_info *mtd)
{
    struct z5_reader *chip = mtd->priv;
    mutex_lock(&chip->lock);
    if (chip->package->sealing) {
        mutex_unlock(&chip->lock);
        return -EBUSY;
    }
    ++chip->package->users;
    mutex_unlock(&chip->lock);
    return 0;
}

static void package_put(struct mtd_info *mtd)
{
    struct z5_reader *chip = mtd->priv;
    mutex_lock(&chip->lock);
    --chip->package->users;
    mutex_unlock(&chip->lock);
}

static int package_read(struct mtd_info *mtd, loff_t from, struct mtd_oob_ops *ops)
{
    if (from < 0 || from > Z5_PKG_SIZE || ops->len > Z5_PKG_SIZE - from)
        return -EINVAL;
    return z5_mtd_read_oob(mtd, from + Z5_PKG_SIZE, ops);
}

static int package_bad(struct mtd_info *mtd, loff_t from)
{
    if (from < 0 || from >= Z5_PKG_SIZE)
        return -EINVAL;
    return mtd_bad(mtd, from + Z5_PKG_SIZE);
}

static void package_disable(struct z5_reader *chip, int error)
{
    struct package_runtime *p = chip->package;
    int ret = z5_spimem_journal_mode(chip->mem, Z5_JOURNAL_DISABLED, 0);
    p->mtd.flags &= ~MTD_WRITEABLE;
    p->operation.gate_open = 0;
    p->active = 0;
    p->closed = 1;
    p->error = error ? error : ret;
}

static int package_write(struct mtd_info *mtd, loff_t from, size_t size, size_t *done, const u_char *data)
{
    struct z5_reader *chip = mtd->priv;
    struct package_runtime *p = chip->package;
    unsigned first, count;
    int ret = 0;

    *done = 0;
    if (from < 0 || from >= Z5_PKG_SIZE || size > Z5_PKG_SIZE - from || !size || size > 131072 ||
        from % Z5_PACKAGE_PAGE_BYTES || size % Z5_PACKAGE_PAGE_BYTES || !data)
        return -EINVAL;
    first = (unsigned)from / Z5_PACKAGE_PAGE_BYTES;
    count = size / Z5_PACKAGE_PAGE_BYTES;
    mutex_lock(&chip->lock);
    if (!p->active) {
        ret = -EROFS;
        goto out;
    }
    if (count > Z5_PKG_PROGRAM_CAP - p->operation.hw_program_attempts) {
        ret = -EDQUOT;
        goto out;
    }
    for (unsigned i = 0; i < count; ++i) {
        unsigned row = first + i;
        if (row % 64 < p->next[row / 64]) {
            ret = -EIO;
            goto out;
        }
    }
    for (unsigned i = 0; i < count; ++i) {
        unsigned row = first + i;
        p->next[row / 64] = row % 64 + 1;
        memcpy(p->tx, data + *done, Z5_PACKAGE_PAGE_BYTES);
        ret = z5_up_nand_operation(&p->operation, 0, Z5_PACKAGE_FIRST_ROW + row, p->tx);
        if (!ret)
            ret = page(chip, 4096 + row);
        if (!ret && memcmp(chip->cache, p->tx, Z5_PACKAGE_PAGE_BYTES))
            ret = -EBADMSG;
        if (ret) {
            package_disable(chip, ret);
            goto out;
        }
        *done += Z5_PACKAGE_PAGE_BYTES;
    }
out:
    mutex_unlock(&chip->lock);
    return ret;
}

static int package_erase(struct mtd_info *mtd, struct erase_info *erase)
{
    struct z5_reader *chip = mtd->priv;
    struct package_runtime *p = chip->package;
    int ret;

    if (erase->addr >= Z5_PKG_SIZE || erase->addr % 131072 || erase->len != 131072)
        return -EINVAL;
    unsigned block = erase->addr / 131072;
    unsigned first = block * 64;
    mutex_lock(&chip->lock);
    if (!p->active) {
        ret = -EROFS;
        goto out;
    }
    if (p->operation.hw_erase_attempts >= Z5_PKG_ERASE_CAP) {
        ret = -EDQUOT;
        goto out;
    }
    ret = z5_up_nand_operation(&p->operation, 1, Z5_PACKAGE_FIRST_ROW + first, NULL);
    for (unsigned i = 0; !ret && i < 64; ++i) {
        ret = page(chip, 4096 + first + i);
        if (!ret && memchr_inv(chip->cache, 255, 2112))
            ret = -EBADMSG;
    }
    if (ret) {
        erase->fail_addr = erase->addr;
        package_disable(chip, ret);
    } else {
        p->next[block] = 0;
    }
out:
    mutex_unlock(&chip->lock);
    cond_resched();
    return ret;
}

static int package_token_equal(const char *buf, size_t len)
{
    return len == sizeof(z5_package_token) && buf[len - 1] == '\n' &&
           !memcmp(buf, z5_package_token, len - 1);
}


static ssize_t package_open_store(struct device *dev, struct device_attribute *attr,
        const char *buf, size_t len)
{
    struct z5_reader *chip = context(dev);
    struct package_runtime *p = chip->package;
    int ret;

    if (!package_token_equal(buf, len))
        return -EPERM;
    mutex_lock(&chip->lock);
    if (!p->mtd.dev.parent || p->opened || p->closed || p->users) {
        ret = -EPERM;
        goto out;
    }
    p->opened = 1;
    ret = z5_up_chip_identity(&p->operation);
    if (!ret)
        ret = journal_open(chip, &p->journal, p->tx);
    if (ret) {
        package_disable(chip, ret);
        goto out;
    }
    for (unsigned i = 0; i < Z5_PACKAGE_BLOCKS; ++i)
        p->next[i] = p->journal.rotation.sealed_state.next[i];
    p->operation.gate_open = 1;
    p->mtd.flags |= MTD_WRITEABLE;
    p->active = 1;
out:
    mutex_unlock(&chip->lock);
    return ret ? ret : (ssize_t)len;
}

static ssize_t package_close_store(struct device *dev, struct device_attribute *attr,
        const char *buf, size_t len)
{
    struct z5_reader *chip = context(dev);
    struct package_runtime *p = chip->package;
    int ret;

    if (!package_token_equal(buf, len))
        return -EPERM;
    mutex_lock(&chip->lock);
    if (!p->active || p->users > 1 || p->sealing) {
        mutex_unlock(&chip->lock);
        return -EBUSY;
    }
    p->sealing = 1;
    mutex_unlock(&chip->lock);

    /* The UBI worker may need chip->lock to complete an admitted write. */
    ret = ubi_quiesce_mtd(&p->mtd);
    mutex_lock(&chip->lock);
    if (!ret && !p->active)
        ret = p->error ? p->error : -EIO;
    if (!ret) {
        p->mtd.flags &= ~MTD_WRITEABLE;
        p->active = 0;
        ret = journal_seal(chip, &p->journal, p->next, &p->operation, p->tx);
        package_disable(chip, ret);
        ret = p->error;
    }
    p->sealing = 0;
    mutex_unlock(&chip->lock);
    return ret ? ret : (ssize_t)len;
}

static ssize_t package_state_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct z5_reader *chip = context(dev);
    struct package_runtime *p = chip->package;
    ssize_t size;

    mutex_lock(&chip->lock);
    size = sysfs_emit(buf, "{\"opened\":%u,\"active\":%u,\"closed\":%u,\"users\":%u,"
                      "\"erases\":%u,\"erase_attempts\":%u,\"programs\":%u,\"program_attempts\":%u,"
                      "\"error\":%d,\"cleanup_error\":%d,\"journal_open\":%u,\"journal_sealed\":%u,\"generation\":%llu}\n", p->opened, p->active, p->closed, p->users,
                      p->operation.hw_erases_completed, p->operation.hw_erase_attempts,
                      p->operation.hw_programs_completed, p->operation.hw_program_attempts,
                      p->error, p->operation.cleanup_error, p->journal.started, p->journal.sealed,
                      p->journal.rotation.opening.generation);
    mutex_unlock(&chip->lock);
    return size;
}

static ssize_t package_next_pages_show(struct device *dev, struct device_attribute *attr, char *buf)
{
    struct z5_reader *chip = context(dev);
    struct package_runtime *p = chip->package;
    ssize_t size = -EPERM;

    mutex_lock(&chip->lock);
    if (p->closed && !p->active && !p->error) {
        size = sysfs_emit(buf, "[");
        for (unsigned block = 0; block < Z5_PACKAGE_BLOCKS; ++block)
            size += sysfs_emit_at(buf, size, "%s%u", block ? "," : "", p->next[block]);
        size += sysfs_emit_at(buf, size, "]\n");
    }
    mutex_unlock(&chip->lock);
    return size;
}

static DEVICE_ATTR_WO(package_open);
static DEVICE_ATTR_WO(package_close);
static DEVICE_ATTR_RO(package_state);
static DEVICE_ATTR_RO(package_next_pages);

static int package_register(struct device *dev, struct z5_reader *chip)
{
    struct package_runtime *p = chip->package;

    p->mtd = (struct mtd_info){
        .name = "z500-package-runtime", .type = MTD_NANDFLASH, .flags = 0,
        .size = Z5_PKG_SIZE, .erasesize = 131072, .writesize = 2048, .writebufsize = 2048,
        .owner = THIS_MODULE, .priv = chip, ._read_oob = package_read, ._write = package_write,
        ._erase = package_erase, ._block_isbad = package_bad, ._get_device = package_get, ._put_device = package_put,
    };
    p->mtd.dev.parent = dev;
    int ret = mtd_device_register(&p->mtd, NULL, 0);
    if (ret)
        p->mtd.dev.parent = NULL;
    return ret;
}
