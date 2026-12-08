// SPDX-License-Identifier: GPL-2.0-only
/* Main-area geometry and ECC classes are observed. Full OOB/ECC strength are not. */
#include <linux/delay.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/property.h>
#include <linux/slab.h>
#include <linux/spi/spi-mem.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/partitions.h>
#include <linux/mtd/ubi.h>
#ifndef Z5_SPI_MEM_RO_ALLOW
#define Z5_SPI_MEM_RO_ALLOW 0
#endif
#ifndef Z5_UNIVERSAL_LAYOUT
#define Z5_UNIVERSAL_LAYOUT 0
#endif
struct z5_slot2_runtime;
struct data_runtime;
struct factory_ro_part;
struct z5_reader {
 struct spi_mem *mem;struct mtd_info mtd;struct mutex lock;
 unsigned char *cache,*reply,bad[128];unsigned attempted,registered,universal,id,a0,b0;
 unsigned requests,pages,corrected_events,uncorrectable_events,unknown_events,bad_queries,bad_completed;
 unsigned long long bytes;int error;struct package_runtime *package;struct z5_slot2_runtime *slot2;
 struct data_runtime *data;
 struct factory_ro_part *factory_tag,*factory_wifi;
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
#if !Z5_UNIVERSAL_LAYOUT
static int page(struct z5_reader *c,unsigned relative)
{
 if(relative>=8192)return -EINVAL;
 return physical_page(c,relative < 4096 ? 24576 + relative : 456 * 64 + relative - 4096);
}
static int read_bytes(struct z5_reader *c,loff_t off,size_t len,size_t *done,unsigned char *buf)
{
 int ret=0,worst=0;*done=0;
 if(!c->registered||off<0||off>16777216U||len>16777216U-off||len>131072U)return -EINVAL;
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
 if(!c->registered||off<0||off>=16777216U){ret=-EINVAL;goto out;}b=(unsigned)off/131072;
 if(c->bad[b]){ret=c->bad[b]-1;goto out;}
 ret=page(c,b*64);if(ret&&ret!=-EUCLEAN&&ret!=-EBADMSG)goto out;
 ret=(ret==-EBADMSG||c->cache[2048]!=255)?1:0;c->bad[b]=ret+1;c->bad_completed++;
out:mutex_unlock(&c->lock);return ret;
}
static int no_erase(struct mtd_info *mtd,struct erase_info *erase){(void)mtd;(void)erase;return -EROFS;}
#endif
static struct z5_reader *context(struct device *dev)
{struct spi_mem *mem=spi_get_drvdata(to_spi_device(dev));return spi_mem_get_drvdata(mem);}
#if !Z5_UNIVERSAL_LAYOUT
#include "install.h"
#else
#include "boot_gate.h"
#include "shape.h"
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
#endif
#include "z500_factory_ro.h"
#include "z500_data_partition.h"
#include "z500_slot2_updater.h"
static void unregister_mtd(void *arg){struct z5_reader *c=arg;
 if(c->data&&c->data->mtd.dev.parent)mtd_device_unregister(&c->data->mtd);
 if(c->factory_wifi&&c->factory_wifi->mtd.dev.parent)mtd_device_unregister(&c->factory_wifi->mtd);
 if(c->factory_tag&&c->factory_tag->mtd.dev.parent)mtd_device_unregister(&c->factory_tag->mtd);
#if !Z5_UNIVERSAL_LAYOUT
 if(c->package&&c->package->mtd.dev.parent)mtd_device_unregister(&c->package->mtd);
#endif
 if(c->mtd.dev.parent)mtd_device_unregister(&c->mtd);
 c->registered=0;}
static ssize_t read_state_show(struct device *dev,struct device_attribute *attr,char *buf)
{
 struct z5_reader *c=context(dev);ssize_t n;(void)attr;mutex_lock(&c->lock);
 n=sysfs_emit(buf,"{\"schema\":1,\"role\":\"C9A1_READONLY_SPI_MEM_MTD\",\"universal\":%u,\"attempted\":%u,\"registered\":%u,\"id\":%u,\"features\":[%u,%u],\"requests\":%u,\"pages\":%u,\"bytes\":%llu,\"corrected_events\":%u,\"uncorrectable_events\":%u,\"unknown_events\":%u,\"bad_queries\":%u,\"bad_completed\":%u,\"error\":%d,\"physical_OOB_bytes_known\":false,\"ecc_bits_known\":false,\"software_spare_view_bytes\":64,\"NAND_programs\":%u,\"NAND_erases\":%u}\n",c->universal,c->attempted,c->registered,c->id,c->a0,c->b0,c->requests,c->pages,c->bytes,c->corrected_events,c->uncorrectable_events,c->unknown_events,c->bad_queries,c->bad_completed,c->error,c->slot2?c->slot2->programs:0,c->slot2?c->slot2->erases:0);
 mutex_unlock(&c->lock);return n;
}
static ssize_t run_store(struct device *dev,struct device_attribute *attr,const char *buf,size_t len)
{
 struct z5_reader *c=context(dev);unsigned status;int ret;(void)attr;
 struct spi_mem_op id=SPI_MEM_OP(SPI_MEM_OP_CMD(0x9f,1),SPI_MEM_OP_NO_ADDR,SPI_MEM_OP_DUMMY(1,1),SPI_MEM_OP_DATA_IN(3,c->reply,1));
 if(!Z5_SPI_MEM_RO_ALLOW||len!=2||memcmp(buf,"1\n",2))return -EPERM;
 mutex_lock(&c->lock);if(c->attempted){ret=-EALREADY;goto out;}c->attempted=1;
 ret=spi_mem_exec_op(c->mem,&id);if(ret)goto fail;c->id=c->reply[0]|c->reply[1]<<8|c->reply[2]<<16;
 if(c->id!=0x7fa1c9){ret=-ENODEV;goto fail;}
 ret=feature(c,0xa0,&c->a0);if(ret)goto fail;ret=feature(c,0xb0,&c->b0);if(ret)goto fail;ret=feature(c,0xc0,&status);if(ret)goto fail;
 if(c->a0||c->b0!=0x10||(status&0xcf)){ret=-EBUSY;goto fail;}
 if(c->universal){
  c->mtd=(struct mtd_info){.flags=0};
  c->registered=1;mutex_unlock(&c->lock);
  ret=z5_factory_register_one(dev,c,c->factory_tag,"z500-tag-ro",Z5_FACTORY_TAG_FIRST_BLOCK,Z5_FACTORY_TAG_BLOCKS);
  if(!ret){
   ret=z5_factory_register_one(dev,c,c->factory_wifi,"z500-wifi-ro",Z5_FACTORY_WIFI_FIRST_BLOCK,Z5_FACTORY_WIFI_BLOCKS);
   if(ret)mtd_device_unregister(&c->factory_tag->mtd);
  }
  if(!ret){
   ret=data_register(dev,c);
   if(ret){
    mtd_device_unregister(&c->factory_wifi->mtd);
    mtd_device_unregister(&c->factory_tag->mtd);
   }
  }
 }else{
#if !Z5_UNIVERSAL_LAYOUT
  static const char * const no_parsers[] = {NULL};
  static const struct mtd_partition partitions[] = {
   {.name = "z500-c9a1-spimem-ro", .offset = 0, .size = 8126464, .mask_flags = MTD_WRITEABLE},
   {.name = "z500-c9a1-config-ro", .offset = 8126464, .size = 262144, .mask_flags = MTD_WRITEABLE},
  };
  c->mtd=(struct mtd_info){.name="z500-c9a1-spimem-ro",.type=MTD_NANDFLASH,.flags=0,.size=8388608,.erasesize=131072,.writesize=2048,.writebufsize=2048,.oobsize=0,.owner=THIS_MODULE,.priv=c,._read_oob=z5_mtd_read_oob,._erase=no_erase,._block_isbad=mtd_bad};
  c->mtd.dev.parent=dev;c->registered=1;mutex_unlock(&c->lock);
  ret=mtd_device_parse_register(&c->mtd,no_parsers,NULL,partitions,ARRAY_SIZE(partitions));
  if(!ret){ret=package_register(dev,c);if(ret)mtd_device_unregister(&c->mtd);}
  if(!ret){ret=data_register(dev,c);if(ret){mtd_device_unregister(&c->package->mtd);mtd_device_unregister(&c->mtd);}}
#else
  mutex_unlock(&c->lock);
  ret=-EINVAL;
#endif
 }
 if(!ret)ret=devm_add_action_or_reset(dev,unregister_mtd,c);
 mutex_lock(&c->lock);if(ret){c->registered=0;c->error=ret;}goto out;
fail:c->error=ret;
out:mutex_unlock(&c->lock);return ret?ret:(ssize_t)len;
}
static DEVICE_ATTR_RO(read_state);static DEVICE_ATTR_WO(run);
static struct attribute *attrs[]={
 &dev_attr_read_state.attr,&dev_attr_run.attr,
#if !Z5_UNIVERSAL_LAYOUT
 &dev_attr_package_open.attr,&dev_attr_package_close.attr,&dev_attr_package_state.attr,&dev_attr_package_next_pages.attr,
#endif
 &dev_attr_data_state.attr,&dev_attr_data_quiesce.attr,
 &dev_attr_slot2_commit.attr,&dev_attr_slot2_invalidate.attr,&dev_attr_slot2_state.attr,NULL
};
static const struct bin_attribute *const slot2_bins[]={&bin_attr_slot2_image,NULL};
static const struct attribute_group group={.attrs=attrs,.bin_attrs=slot2_bins};
static const struct attribute_group *groups[]={&group,NULL};
static int probe(struct spi_mem *mem)
{
 struct z5_reader *c;bool universal;u32 first,blocks,package_first,package_count;
 if(!Z5_SPI_MEM_RO_ALLOW||!of_machine_is_compatible("zte,zxhn-z500")||!of_machine_is_compatible("zte,zx279128s")||!device_property_read_bool(&mem->spi->dev,"zte,allow-readonly-spimem"))return -ENODEV;
 universal=device_property_read_bool(&mem->spi->dev,"zte,universal-layout");
 if(!universal){
#if Z5_UNIVERSAL_LAYOUT
  return -EINVAL;
#else
  if(device_property_read_u32(&mem->spi->dev,"zte,readonly-first-block",&first)||device_property_read_u32(&mem->spi->dev,"zte,readonly-blocks",&blocks)||first!=384||blocks!=64)return -EINVAL;
  if(device_property_read_u32(&mem->spi->dev,"zte,package-survey-first-block",&package_first)||
     device_property_read_u32(&mem->spi->dev,"zte,package-survey-blocks",&package_count)||
     package_first!=456||package_count!=64||!device_property_read_bool(&mem->spi->dev,"zte,allow-package-runtime"))return -EINVAL;
#endif
 }else{
  (void)first;(void)blocks;(void)package_first;(void)package_count;
 }
 c=devm_kzalloc(&mem->spi->dev,sizeof(*c),GFP_KERNEL);if(!c)return -ENOMEM;
 c->universal=universal?1:0;
 c->cache=devm_kmalloc(&mem->spi->dev,2112,GFP_KERNEL);c->reply=devm_kmalloc(&mem->spi->dev,4,GFP_KERNEL);if(!c->cache||!c->reply)return -ENOMEM;
 if(c->universal){
  c->factory_tag=devm_kzalloc(&mem->spi->dev,sizeof(*c->factory_tag),GFP_KERNEL);
  c->factory_wifi=devm_kzalloc(&mem->spi->dev,sizeof(*c->factory_wifi),GFP_KERNEL);
  if(!c->factory_tag||!c->factory_wifi)return -ENOMEM;
 }else{
#if !Z5_UNIVERSAL_LAYOUT
  c->package=devm_kzalloc(&mem->spi->dev,sizeof(*c->package),GFP_KERNEL);if(!c->package)return -ENOMEM;
  c->package->tx=devm_kmalloc(&mem->spi->dev,2048,GFP_KERNEL);if(!c->package->tx)return -ENOMEM;
  c->package->operation.chip=c;
#endif
 }
 c->data=devm_kzalloc(&mem->spi->dev,sizeof(*c->data),GFP_KERNEL);if(!c->data)return -ENOMEM;
 c->data->tx=devm_kmalloc(&mem->spi->dev,2048,GFP_KERNEL);if(!c->data->tx)return -ENOMEM;
 if(Z5_SLOT2_UPDATE_ALLOW){
  c->slot2=devm_kzalloc(&mem->spi->dev,sizeof(*c->slot2),GFP_KERNEL);
  if(!c->slot2)return -ENOMEM;
 }
 c->mem=mem;mutex_init(&c->lock);spi_mem_set_drvdata(mem,c);return 0;
}
static const struct of_device_id matches[]={{.compatible="zte,z500-c9a1-ro-spimem"},{}};
MODULE_DEVICE_TABLE(of,matches);
static const struct spi_device_id ids[]={{"z500-c9a1-ro-spimem",0},{}};
MODULE_DEVICE_TABLE(spi,ids);
static struct spi_mem_driver z5_spimem_reader_driver={.spidrv={.driver={.name="z500-spimem-readonly",.of_match_table=matches,.dev_groups=groups,.suppress_bind_attrs=true},.id_table=ids},.probe=probe};
module_spi_mem_driver(z5_spimem_reader_driver);
MODULE_LICENSE("GPL");
