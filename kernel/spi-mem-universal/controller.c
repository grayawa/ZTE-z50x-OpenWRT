// SPDX-License-Identifier: GPL-2.0-only
/* Fixed boot-clock SPI-MEM transport for readonly, package-journal, z500-data, and sealed-only slot-2 update. */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/slab.h>
#include <linux/spi/spi-mem.h>
#include "shape.h"
#include "wire_cmd.h"
#include "boot_gate.h"
#include "plan.h"
#ifndef Z5_SPI_MEM_RO_ALLOW
#define Z5_SPI_MEM_RO_ALLOW 0
#endif
struct z5_controller {
 void __iomem *base;struct clk *pclk,*wclk;struct mutex lock;
 unsigned *scratch,attempts,completed,restores,clocks_held,safe;int error;
 struct z5_wire_report wire;unsigned boot_write_possible,data_write_possible,data_write_enabled;
 struct z5_journal_gate journal;
};
static unsigned mmread(void *arg,unsigned off){struct z5_controller *c=arg;return readl(c->base+off);}
static void mmwrite(void *arg,unsigned off,unsigned value){struct z5_controller *c=arg;writel(value,c->base+off);}
static void mmdelay(void *arg){(void)arg;udelay(1);}
static int setup(struct spi_device *spi)
{return spi->mode||spi_get_chipselect(spi,0)||spi->bits_per_word!=8||spi->max_speed_hz!=50000000U?-EOPNOTSUPP:0;}
static bool supports(struct spi_mem *mem,const struct spi_mem_op *op)
{
 struct z5_mem_shape s={.opcode=op->cmd.opcode,.cmd_bytes=op->cmd.nbytes,.cmd_bus=op->cmd.buswidth,
 .addr_bytes=op->addr.nbytes,.addr_bus=op->addr.buswidth,.address=op->addr.val,
 .dummy_bytes=op->dummy.nbytes,.dummy_bus=op->dummy.buswidth,.data_bytes=op->data.nbytes,.data_bus=op->data.buswidth,
 .dir=op->data.dir==SPI_MEM_NO_DATA?0:op->data.dir==SPI_MEM_DATA_IN?1:2,
 .has_buffer=op->data.nbytes&&op->data.buf.in!=NULL,
 .flags=op->cmd.dtr||op->addr.dtr||op->dummy.dtr||op->data.dtr||op->data.ecc||op->data.swap16,.max_freq=op->max_freq};
 return !setup(mem->spi)&&z5_mem_shape_allowed(&s)&&spi_mem_default_supports_op(mem,op);
}
static int execute(struct spi_mem *mem,const struct spi_mem_op *op)
{
 static const unsigned offsets[5]={0x0c,0x10,0x14,0x18,0x1c};
 struct z5_controller *c=spi_controller_get_devdata(mem->spi->controller);
 struct z5_wire_io io={mmread,mmwrite,mmdelay,c,c->scratch};unsigned saved[5],words,i;int ret;
 unsigned is_data_op=0;
 if(!supports(mem,op))return -EOPNOTSUPP;
 mutex_lock(&c->lock);if(c->error){ret=-EIO;goto unlock;}
 if(op->cmd.opcode==0x06||op->cmd.opcode==0x04||op->cmd.opcode==0xd8||op->cmd.opcode==0x10||op->cmd.opcode==0x02){
  unsigned row=(unsigned)op->addr.val;
  int slot2_active=(Z5_SLOT2_UPDATE_ALLOW&&c->journal.phase==Z5_JOURNAL_SLOT2);
  if((op->cmd.opcode==0xd8&&z5_data_erase_row(row))||(op->cmd.opcode==0x10&&z5_data_program_row(row))){
   if(!c->data_write_enabled||c->journal.phase>=Z5_JOURNAL_SLOT2){ret=-EPERM;goto unlock;}
   is_data_op=1;
  } else if((op->cmd.opcode==0x06||op->cmd.opcode==0x04||op->cmd.opcode==0x02)&&
            c->data_write_enabled&&c->journal.phase<Z5_JOURNAL_SLOT2&&
            (!c->boot_write_possible||c->journal.phase==Z5_JOURNAL_IDLE||c->journal.phase==Z5_JOURNAL_DISABLED)){
   if(op->addr.val){ret=-EPERM;goto unlock;}
   is_data_op=1;
  } else if((!c->boot_write_possible&&!slot2_active)||!z5_journal_allow(&c->journal,op->cmd.opcode,op->addr.val)){
   ret=-EPERM;goto unlock;
  }
 }
 c->attempts++;c->safe=1;
 ret=clk_prepare_enable(c->pclk);if(ret)goto poison;
 ret=clk_prepare_enable(c->wclk);if(ret){clk_disable_unprepare(c->pclk);goto poison;}
 c->clocks_held=1;
 if(!clk_get_rate(c->pclk)||!clk_get_rate(c->wclk)||clk_get_rate(c->wclk)>50000000U){ret=-ERANGE;goto release;}
 if(mmread(c,0)!=0x01040000){ret=-ENODEV;goto release;}
 if((mmread(c,8)&3)!=3||mmread(c,0x28)||(mmread(c,4)&1)){ret=-EBUSY;goto release;}
 for(i=0;i<5;i++)saved[i]=mmread(c,offsets[i]);
 if(saved[0]&0xc030){ret=-EBUSY;goto release;}
 words=op->cmd.opcode==0x03?528:op->cmd.opcode==0x02?512:op->data.nbytes?1:0;c->safe=0;
 if(op->data.dir==SPI_MEM_DATA_OUT)memcpy(c->scratch,op->data.buf.out,op->data.nbytes);
 if(!is_data_op)z5_journal_attempt(&c->journal,op->cmd.opcode);
 ret=z5_wire_cmd(&io,&c->wire,saved[0],op->cmd.opcode,(unsigned)op->addr.val,words,words?c->scratch:NULL);
 if(ret)goto poison; /* Unsafe completion keeps clocks held until known recovery. */
 for(i=0;i<5;i++)mmwrite(c,offsets[i],saved[i]);
 for(i=0;i<5;i++)if(mmread(c,offsets[i])!=saved[i]){ret=-EIO;goto poison;}
 c->safe=1;c->restores++;
 if(op->data.nbytes&&op->data.dir==SPI_MEM_DATA_IN)memcpy(op->data.buf.in,c->scratch,op->data.nbytes);
 c->completed++;
release:
 clk_disable_unprepare(c->wclk);clk_disable_unprepare(c->pclk);c->clocks_held=0;
poison:
 if(ret)c->error=ret;
unlock:
 mutex_unlock(&c->lock);return ret;
}
int z5_spimem_journal_mode(struct spi_mem *mem,enum z5_journal_phase mode,unsigned bank)
{
 struct z5_controller *c=spi_controller_get_devdata(mem->spi->controller);
 int ret=0;
 mutex_lock(&c->lock);
 if(mode==Z5_JOURNAL_SLOT2&&!Z5_SLOT2_UPDATE_ALLOW)ret=-EPERM;
 else if(mode!=Z5_JOURNAL_DISABLED&&mode!=Z5_JOURNAL_SLOT2_DONE&&mode!=Z5_JOURNAL_SLOT2&&
         (!Z5_BOOT_WRITE_TRANSPORT_ALLOW||!c->boot_write_possible||c->error||!c->safe||c->clocks_held))ret=-EPERM;
 else if(mode==Z5_JOURNAL_SLOT2&&(c->error||!c->safe||c->clocks_held||!Z5_BOOT_WRITE_TRANSPORT_ALLOW))ret=-EPERM;
 else if(mode==Z5_JOURNAL_SLOT2&&c->data_write_enabled)ret=-EBUSY;
 else if(!z5_journal_enter(&c->journal,mode,bank))ret=-EPERM;
 mutex_unlock(&c->lock);
 return ret;
}
int z5_spimem_data_quiesce(struct spi_mem *mem)
{
 struct z5_controller *c=spi_controller_get_devdata(mem->spi->controller);
 mutex_lock(&c->lock);
 c->data_write_enabled=0;
 if(c->journal.phase==Z5_JOURNAL_IDLE)c->journal.phase=Z5_JOURNAL_DISABLED;
 mutex_unlock(&c->lock);
 return 0;
}
static const struct spi_controller_mem_ops mem_ops={.supports_op=supports,.exec_op=execute};
static ssize_t transport_state_show(struct device *dev,struct device_attribute *attr,char *buf)
{
 struct z5_controller *c=dev_get_drvdata(dev);ssize_t n;(void)attr;mutex_lock(&c->lock);
 n=sysfs_emit(buf,"{\"schema\":1,\"role\":\"Z500_PACKAGE_RUNTIME_SPI_MEM_TRANSPORT\",\"attempts\":%u,\"completed\":%u,\"restores\":%u,\"safe\":%u,\"clocks_held\":%u,\"error\":%d,\"wire_started\":%u,\"wire_done\":%u,\"wire_transport_failed\":%u,\"MMIO_reads\":%llu,\"MMIO_writes\":%llu,\"NAND_programs\":%u,\"NAND_erases\":%u,\"fixed_write_gate\":%u,\"fixed_write_possible\":%u,\"data_write_enabled\":%u,\"slot2_used\":%u,\"slot2_erases\":%u,\"slot2_programs\":%u}\n",c->attempts,c->completed,c->restores,c->safe,c->clocks_held,c->error,c->wire.started,c->wire.done,c->wire.transport_failed,c->wire.reads,c->wire.writes,c->wire.program_attempts,c->wire.erase_attempts,(c->journal.phase>=Z5_JOURNAL_OPEN&&c->journal.phase<=Z5_JOURNAL_SEAL)||c->journal.phase==Z5_JOURNAL_SLOT2,c->boot_write_possible,c->data_write_enabled,c->journal.slot2_used,c->journal.slot2_erases,c->journal.slot2_programs);
 mutex_unlock(&c->lock);return n;
}
static DEVICE_ATTR_RO(transport_state);
static struct attribute *attrs[]={&dev_attr_transport_state.attr,NULL};
static const struct attribute_group group={.attrs=attrs};
static const struct attribute_group *groups[]={&group,NULL};
static int probe(struct platform_device *pdev)
{
 struct spi_controller *host;struct z5_controller *c;struct resource *r=platform_get_resource(pdev,IORESOURCE_MEM,0);
 if(!Z5_SPI_MEM_RO_ALLOW||!of_machine_is_compatible("zte,zxhn-z500")||!of_machine_is_compatible("zte,zx279128s")||!of_property_read_bool(pdev->dev.of_node,"zte,allow-readonly-spimem"))return -ENODEV;
 if(!r||r->start!=0x94406000||resource_size(r)!=0x1000)return -EINVAL;
 host=devm_spi_alloc_host(&pdev->dev,sizeof(*c));if(!host)return -ENOMEM;
 c=spi_controller_get_devdata(host);mutex_init(&c->lock);c->safe=1;
 c->base=devm_ioremap_resource(&pdev->dev,r);if(IS_ERR(c->base))return PTR_ERR(c->base);
 c->pclk=devm_clk_get(&pdev->dev,"pclk");if(IS_ERR(c->pclk))return PTR_ERR(c->pclk);
 c->wclk=devm_clk_get(&pdev->dev,"wclk");if(IS_ERR(c->wclk))return PTR_ERR(c->wclk);
 c->scratch=devm_kmalloc(&pdev->dev,2112,GFP_KERNEL);if(!c->scratch)return -ENOMEM;
 host->dev.of_node=pdev->dev.of_node;host->bus_num=0;host->num_chipselect=1;
 host->mode_bits=0;host->bits_per_word_mask=SPI_BPW_MASK(8);host->flags=SPI_CONTROLLER_HALF_DUPLEX;
 host->min_speed_hz=host->max_speed_hz=50000000U;host->setup=setup;host->mem_ops=&mem_ops;
#if !Z5_UNIVERSAL_LAYOUT
 if(Z5_BOOT_WRITE_TRANSPORT_ALLOW&&of_property_read_bool(pdev->dev.of_node,"zte,allow-package-journal")){
  u32 first,blocks;
  if(of_property_read_u32(pdev->dev.of_node,"zte,package-write-first-block",&first)||of_property_read_u32(pdev->dev.of_node,"zte,package-write-blocks",&blocks)||first!=Z5_PACKAGE_FIRST||blocks!=Z5_PACKAGE_BLOCKS)return -EINVAL;
  c->boot_write_possible=1;
 }
#endif
 if(Z5_BOOT_WRITE_TRANSPORT_ALLOW&&of_property_read_bool(pdev->dev.of_node,"zte,allow-data-partition")){
  c->data_write_possible=1;
  c->data_write_enabled=1;
 }
 platform_set_drvdata(pdev,c);return devm_spi_register_controller(&pdev->dev,host);
}
static const struct of_device_id matches[]={{.compatible="zte,zx279128s-spimem-package-runtime"},{}};
MODULE_DEVICE_TABLE(of,matches);
static struct platform_driver z5_spimem_controller_driver={.probe=probe,.driver={.name="z500-spimem-readonly",.of_match_table=matches,.dev_groups=groups,.suppress_bind_attrs=true}};
module_platform_driver(z5_spimem_controller_driver);
MODULE_LICENSE("GPL");
