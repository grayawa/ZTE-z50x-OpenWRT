// SPDX-License-Identifier: GPL-2.0-only
/* Main-area geometry and ECC classes are observed. Full OOB/ECC strength are not. */
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/property.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/spi/spi-mem.h>
#include <linux/mtd/mtd.h>
#ifndef Z5_SPI_MEM_RO_ALLOW
#define Z5_SPI_MEM_RO_ALLOW 0
#endif
struct z5_reader {
 struct spi_mem *mem;struct mtd_info mtd;struct mutex lock;struct z5_update_context *update;
 unsigned char *cache,*reply,bad[64];unsigned attempted,registered,id,a0,b0;
 unsigned requests,pages,corrected_events,uncorrectable_events,unknown_events,bad_queries,bad_completed;
 unsigned long long bytes;int error;
 unsigned char *boot;unsigned boot_attempted,boot_done,boot_pages;int boot_error;
};
static int feature(struct z5_reader *c,unsigned address,unsigned *value)
{
 struct spi_mem_op op=SPI_MEM_OP(SPI_MEM_OP_CMD(0x0f,1),SPI_MEM_OP_ADDR(1,address,1),SPI_MEM_OP_NO_DUMMY,SPI_MEM_OP_DATA_IN(1,c->reply,1));
 int ret=spi_mem_exec_op(c->mem,&op);if(!ret)*value=c->reply[0];return ret;
}
static int physical_page(struct z5_reader *c,unsigned row)
{
 struct spi_mem_op fetch=SPI_MEM_OP(SPI_MEM_OP_CMD(0x13,1),SPI_MEM_OP_ADDR(3,row,1),SPI_MEM_OP_NO_DUMMY,SPI_MEM_OP_NO_DATA);
 struct spi_mem_op cache=SPI_MEM_OP(SPI_MEM_OP_CMD(0x03,1),SPI_MEM_OP_ADDR(2,0,1),SPI_MEM_OP_DUMMY(1,1),SPI_MEM_OP_DATA_IN(2112,c->cache,1));
 unsigned status,i;int ret;if(row>=65536||c->error)return -EIO;
 ret=feature(c,0xc0,&status);if(ret)goto failed;
 if(status&0xcf){ret=-EBUSY;goto failed;}
 ret=spi_mem_exec_op(c->mem,&fetch);if(ret)goto failed;
 for(i=0;i<1000;i++){ret=feature(c,0xc0,&status);if(ret)goto failed;if(!(status&1))break;udelay(1);}
 if(i==1000){ret=-ETIMEDOUT;goto failed;}
 if(status&0xce){ret=-EIO;goto failed;}
 ret=spi_mem_exec_op(c->mem,&cache);if(ret)goto failed;c->pages++;
 switch((status>>4)&3){case 0:return 0;case 1:c->corrected_events++;return -EUCLEAN;case 2:c->uncorrectable_events++;return -EBADMSG;default:c->unknown_events++;ret=-EIO;}
failed:c->error=ret;return ret;
}
static int page(struct z5_reader *c,unsigned relative)
{return relative>=4096?-EINVAL:physical_page(c,24576+relative);}
static int read_bytes(struct z5_reader *c,loff_t off,size_t len,size_t *done,unsigned char *buf)
{
 int ret=0,worst=0;*done=0;
 if(!c->registered||off<0||off>8388608U||len>8388608U-off||len>131072U)return -EINVAL;
 c->requests++;
 while(*done<len){unsigned at=(unsigned)off+*done,within=at%2048,n=min_t(size_t,len-*done,2048-within);ret=page(c,at/2048);if(ret&&ret!=-EUCLEAN)return ret;if(ret)worst=ret;memcpy(buf+*done,c->cache+within,n);*done+=n;c->bytes+=n;}
 return worst;
}
static int z5_mtd_read_oob(struct mtd_info *mtd,loff_t off,struct mtd_oob_ops *ops)
{
 struct z5_reader *c=mtd->priv;int ret;ops->retlen=ops->oobretlen=0;
 if((ops->mode!=MTD_OPS_PLACE_OOB&&ops->mode!=MTD_OPS_AUTO_OOB)||ops->ooblen||ops->oobbuf||!ops->datbuf)return -EOPNOTSUPP;
 mutex_lock(&c->lock);ret=read_bytes(c,off,ops->len,&ops->retlen,ops->datbuf);mutex_unlock(&c->lock);return ret;
}
static int mtd_bad(struct mtd_info *mtd,loff_t off)
{
 struct z5_reader *c=mtd->priv;unsigned b;int ret;mutex_lock(&c->lock);c->bad_queries++;
 if(!c->registered||off<0||off>=8388608U){ret=-EINVAL;goto out;}b=(unsigned)off/131072;
 if(c->bad[b]){ret=c->bad[b]-1;goto out;}
 ret=page(c,b*64);if(ret&&ret!=-EUCLEAN&&ret!=-EBADMSG)goto out;
 ret=(ret==-EBADMSG||c->cache[2048]!=255)?1:0;c->bad[b]=ret+1;c->bad_completed++;
out:mutex_unlock(&c->lock);return ret;
}
static int no_erase(struct mtd_info *mtd,struct erase_info *erase){(void)mtd;(void)erase;return -EROFS;}
static void unregister_mtd(void *arg){struct z5_reader *c=arg;mtd_device_unregister(&c->mtd);c->registered=0;}
static struct z5_reader *context(struct device *dev)
{struct spi_mem *mem=spi_get_drvdata(to_spi_device(dev));return spi_mem_get_drvdata(mem);}
#include "update_backend.h"
static ssize_t read_state_show(struct device *dev,struct device_attribute *attr,char *buf)
{
 struct z5_reader *c=context(dev);ssize_t n;(void)attr;mutex_lock(&c->lock);
 n=sysfs_emit(buf,"{\"schema\":1,\"role\":\"C9A1_READONLY_SPI_MEM_MTD\",\"attempted\":%u,\"registered\":%u,\"id\":%u,\"features\":[%u,%u],\"requests\":%u,\"pages\":%u,\"bytes\":%llu,\"corrected_events\":%u,\"uncorrectable_events\":%u,\"unknown_events\":%u,\"bad_queries\":%u,\"bad_completed\":%u,\"error\":%d,\"physical_OOB_bytes_known\":false,\"ecc_bits_known\":false,\"software_spare_view_bytes\":64,\"NAND_programs\":%u,\"NAND_erases\":%u}\n",c->attempted,c->registered,c->id,c->a0,c->b0,c->requests,c->pages,c->bytes,c->corrected_events,c->uncorrectable_events,c->unknown_events,c->bad_queries,c->bad_completed,c->error,c->update?c->update->hw_program_attempts:0,c->update?c->update->hw_erase_attempts:0);
 mutex_unlock(&c->lock);return n;
}
static ssize_t run_store(struct device *dev,struct device_attribute *attr,const char *buf,size_t len)
{
 static const char * const no_parsers[]={NULL};struct z5_reader *c=context(dev);unsigned status;int ret;(void)attr;
 struct spi_mem_op id=SPI_MEM_OP(SPI_MEM_OP_CMD(0x9f,1),SPI_MEM_OP_NO_ADDR,SPI_MEM_OP_DUMMY(1,1),SPI_MEM_OP_DATA_IN(3,c->reply,1));
 if(!Z5_SPI_MEM_RO_ALLOW||len!=2||memcmp(buf,"1\n",2))return -EPERM;
 mutex_lock(&c->lock);if(c->attempted){ret=-EALREADY;goto out;}c->attempted=1;
 ret=spi_mem_exec_op(c->mem,&id);if(ret)goto fail;c->id=c->reply[0]|c->reply[1]<<8|c->reply[2]<<16;
 if(c->id!=0x7fa1c9){ret=-ENODEV;goto fail;}
 ret=feature(c,0xa0,&c->a0);if(ret)goto fail;ret=feature(c,0xb0,&c->b0);if(ret)goto fail;ret=feature(c,0xc0,&status);if(ret)goto fail;
 if(c->a0||c->b0!=0x10||(status&0xcf)){ret=-EBUSY;goto fail;}
 c->mtd=(struct mtd_info){.name="z500-c9a1-spimem-ro",.type=MTD_NANDFLASH,.flags=0,.size=8388608,.erasesize=131072,.writesize=2048,.writebufsize=2048,.oobsize=0,.owner=THIS_MODULE,.priv=c,._read_oob=z5_mtd_read_oob,._erase=no_erase,._block_isbad=mtd_bad};
 c->mtd.dev.parent=dev;c->registered=1;mutex_unlock(&c->lock);
 ret=mtd_device_parse_register(&c->mtd,no_parsers,NULL,NULL,0);
 if(!ret)ret=devm_add_action_or_reset(dev,unregister_mtd,c);
 mutex_lock(&c->lock);if(ret){c->registered=0;c->error=ret;}goto out;
fail:c->error=ret;
out:mutex_unlock(&c->lock);return ret?ret:(ssize_t)len;
}

#define Z5_BOOT_VIEW_BYTES (29U*64U*2112U)
static void boot_release(void *ptr){vfree(ptr);}
static ssize_t boot_capture_store(struct device *dev,struct device_attribute *attr,const char *buf,size_t len)
{
 struct z5_reader *c=context(dev);unsigned char *view;unsigned block,page_index;int ret=0;(void)attr;
 if(!Z5_SPI_MEM_RO_ALLOW||len!=2||memcmp(buf,"1\n",2))return -EPERM;
 mutex_lock(&c->lock);if(!c->registered||c->error){mutex_unlock(&c->lock);return -EIO;}
 if(c->boot_attempted){mutex_unlock(&c->lock);return -EALREADY;}c->boot_attempted=1;mutex_unlock(&c->lock);
 /* Allocation and devres registration precede the transport lock. */
 view=vzalloc(Z5_BOOT_VIEW_BYTES);
 if(!view)ret=-ENOMEM;else ret=devm_add_action_or_reset(dev,boot_release,view);
 mutex_lock(&c->lock);if(ret)goto out;c->boot=view;
 for(block=0;block<29;block++)for(page_index=0;page_index<64;page_index++){
  unsigned physical_block=block<28?256+block:383;
  ret=physical_page(c,physical_block*64+page_index);if(ret&&ret!=-EUCLEAN)goto out;
  memcpy(view+(block*64+page_index)*2112,c->cache,2112);c->boot_pages++;
 }
 ret=0;c->boot_done=1;
out:c->boot_error=ret;mutex_unlock(&c->lock);return ret?ret:(ssize_t)len;
}
static ssize_t boot_state_show(struct device *dev,struct device_attribute *attr,char *buf)
{
 struct z5_reader *c=context(dev);ssize_t n;(void)attr;mutex_lock(&c->lock);
 n=sysfs_emit(buf,"{\"schema\":1,\"role\":\"FIXED_SECOND_KERNEL_VERSION_READONLY\",\"attempted\":%u,\"done\":%u,\"pages\":%u,\"error\":%d,\"kernel_first_block\":256,\"kernel_blocks\":28,\"version_block\":383,\"view_bytes\":%u,\"main_bytes\":3801088,\"software_spare_bytes\":64,\"full_physical_OOB_known\":false,\"NAND_programs\":%u,\"NAND_erases\":%u}\n",c->boot_attempted,c->boot_done,c->boot_pages,c->boot_error,Z5_BOOT_VIEW_BYTES,c->update?c->update->hw_program_attempts:0,c->update?c->update->hw_erase_attempts:0);
 mutex_unlock(&c->lock);return n;
}
static ssize_t boot_view_read(struct file *file,struct kobject *kobj,const struct bin_attribute *attr,char *buf,loff_t off,size_t count)
{
 struct z5_reader *c=context(kobj_to_dev(kobj));ssize_t ret;(void)file;(void)attr;mutex_lock(&c->lock);
 if(!c->boot_done){ret=-ENODATA;goto out;}if(off<0){ret=-EINVAL;goto out;}
 if(off>=Z5_BOOT_VIEW_BYTES){ret=0;goto out;}if(count>Z5_BOOT_VIEW_BYTES-off)count=Z5_BOOT_VIEW_BYTES-off;
 memcpy(buf,c->boot+off,count);ret=count;
out:mutex_unlock(&c->lock);return ret;
}
static struct bin_attribute boot_view=__BIN_ATTR(boot_view,0400,boot_view_read,NULL,Z5_BOOT_VIEW_BYTES);
static const struct bin_attribute *const boot_bins[]={&boot_view,&update_payload,&update_capture,NULL};
static DEVICE_ATTR_RO(boot_state);static DEVICE_ATTR_WO(boot_capture);
static DEVICE_ATTR_RO(read_state);static DEVICE_ATTR_WO(run);
static struct attribute *attrs[]={&dev_attr_read_state.attr,&dev_attr_run.attr,&dev_attr_boot_state.attr,&dev_attr_boot_capture.attr,&dev_attr_update_state.attr,&dev_attr_update_preview.attr,&dev_attr_update_apply.attr,NULL};
static const struct attribute_group group={.attrs=attrs,.bin_attrs=boot_bins};
static const struct attribute_group *groups[]={&group,NULL};
static int probe(struct spi_mem *mem)
{
 struct z5_reader *c;u32 first,blocks;
 if(!Z5_SPI_MEM_RO_ALLOW||!of_machine_is_compatible("zte,zxhn-z500")||!of_machine_is_compatible("zte,zx279128s")||!device_property_read_bool(&mem->spi->dev,"zte,allow-readonly-spimem"))return -ENODEV;
 if(device_property_read_u32(&mem->spi->dev,"zte,readonly-first-block",&first)||device_property_read_u32(&mem->spi->dev,"zte,readonly-blocks",&blocks)||first!=384||blocks!=64)return -EINVAL;
 c=devm_kzalloc(&mem->spi->dev,sizeof(*c),GFP_KERNEL);if(!c)return -ENOMEM;
 c->cache=devm_kmalloc(&mem->spi->dev,2112,GFP_KERNEL);c->reply=devm_kmalloc(&mem->spi->dev,4,GFP_KERNEL);if(!c->cache||!c->reply)return -ENOMEM;
 c->mem=mem;mutex_init(&c->lock);spi_mem_set_drvdata(mem,c);return z5_update_prepare(&mem->spi->dev,c);
}
static const struct of_device_id matches[]={{.compatible="zte,z500-c9a1-fixed-native-update"},{}};
static const struct spi_device_id ids[]={{"z500-c9a1-fixed-native-update",0},{}};
MODULE_DEVICE_TABLE(of,matches);MODULE_DEVICE_TABLE(spi,ids);
static struct spi_mem_driver z5_spimem_reader_driver={.spidrv={.driver={.name="z500-c9a1-fixed-native-update",.of_match_table=matches,.dev_groups=groups,.suppress_bind_attrs=true},.id_table=ids},.probe=probe};
module_spi_mem_driver(z5_spimem_reader_driver);
MODULE_LICENSE("GPL");
