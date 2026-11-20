/* SPDX-License-Identifier: GPL-2.0-only */
/* Exact fixed target only. The normal MTD interface remains read-only. */
#ifndef Z5_FIXED_BOOT_UPDATE_BACKEND_H
#define Z5_FIXED_BOOT_UPDATE_BACKEND_H
#include <crypto/sha2.h>
#include <linux/sched.h>
#include "shape.h"
#include "boot_gate.h"
#include "policy.h"
#include "target_private.h"
struct z5_update_context {
 struct mutex staging;struct z5_reader *chip;struct z5_boot_update_state flow;
 unsigned char *payload,*capture;unsigned char preview_sha[32],capture_sha[32];
 unsigned received,payload_verified,preview_attempted,preview_ready,apply_attempted;
 unsigned capture_ready,capture_phase,gate_open,scan_index,read_calls,read_pages;
 unsigned hw_erase_attempts,hw_program_attempts,hw_erases_completed,hw_programs_completed;
 unsigned corrected_target,corrected_primary,corrected_root,busy_polls,last_status;
 int error,preview_error,apply_error,cleanup_error;
};
static int z5_up_token(const char *buf,size_t len)
{return len==sizeof(z5_update_token)&&buf[len-1]=='\n'&&!memcmp(buf,z5_update_token,len-1);}
static void z5_up_release(void *p){vfree(p);}
static int z5_up_allocate(struct device *dev,unsigned char **target,size_t len)
{
 unsigned char *p;int ret;if(*target)return 0;p=vzalloc(len);if(!p)return -ENOMEM;
 ret=devm_add_action_or_reset(dev,z5_up_release,p);if(ret)return ret;*target=p;return 0;
}
static int z5_up_scan_block(struct z5_update_context *u,unsigned index,int after,int erased)
{
 struct z5_reader *c=u->chip;struct sha256_ctx hash;unsigned char digest[32];unsigned p,i;int ret;
 if(index>=Z5_UPDATE_BLOCKS)return -EINVAL;
 u->scan_index=index;sha256_init(&hash);
 for(p=0;p<64;p++){
  u->read_calls++;ret=physical_page(c,z5_update_expected[index].block*64+p);
  if(ret&&ret!=-EUCLEAN)return ret;
  u->read_pages++;
  if(ret){if(index==Z5_UPDATE_INDEX){u->corrected_target++;return -EBADMSG;}else if(index<58)u->corrected_primary++;else u->corrected_root++;}
  if(!p&&c->cache[2048]!=255)return -EBADMSG;
  if(erased)for(i=0;i<2112;i++)if(c->cache[i]!=255)return -EBADMSG;
  memcpy(u->capture+(index*64+p)*2112,c->cache,2112);sha256_update(&hash,c->cache,2048);
 }
 sha256_final(&hash,digest);cond_resched();
 if(after==2) return index==Z5_UPDATE_INDEX&&!memcmp(digest,z5_update_partial_sha,32)?0:-EBADMSG;
 return erased||!memcmp(digest,after?z5_update_expected[index].after:z5_update_expected[index].before,32)?0:-EBADMSG;
}
static int z5_up_scan(struct z5_update_context *u,unsigned first,unsigned last,int after)
{unsigned i;int ret;for(i=first;i<last;i++){ret=z5_up_scan_block(u,i,after,0);if(ret)return ret;}return 0;}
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
 if(!u->gate_open){ret=z5_spimem_set_boot_write(c->mem,true);if(ret)return ret;u->gate_open=1;}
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
static int z5_up_verify_before(void *arg)
{
 struct z5_update_context *u=arg;unsigned char digest[32];int ret;
 ret=z5_up_chip_identity(u);if(ret)return ret;
 ret=z5_up_scan(u,0,Z5_UPDATE_BLOCKS,0);if(ret)return ret;
 sha256(u->capture,Z5_UPDATE_CAPTURE_BYTES,digest);
 return memcmp(digest,u->preview_sha,32)?-EBADMSG:0;
}
static int z5_up_erase(void *arg,unsigned block)
{
 return block==Z5_CONFIG_FIRST_BLOCK?z5_up_nand_operation(arg,1,Z5_CONFIG_FIRST_ROW,NULL):-EPERM;
}
static int z5_up_erased(void *arg,unsigned block)
{
 return block==Z5_CONFIG_FIRST_BLOCK?z5_up_scan_block(arg,Z5_UPDATE_INDEX,0,1):-EPERM;
}
static int z5_up_program(void *arg,unsigned row,const unsigned char *data)
{
 struct z5_update_context *u=arg;
 if ((row==Z5_CONFIG_DATA_ROW&&data==u->payload) ||
     (row==Z5_CONFIG_COMMIT_ROW&&data==u->payload+2048))
  return z5_up_nand_operation(u,0,row,data);
 return -EPERM;
}
static int z5_up_data(void *arg){return z5_up_scan_block(arg,Z5_UPDATE_INDEX,2,0);}
static int z5_up_protected(void *arg)
{
 int ret=z5_up_scan(arg,0,Z5_UPDATE_INDEX,0);
 return ret?ret:z5_up_scan(arg,Z5_UPDATE_INDEX+1,Z5_UPDATE_BLOCKS,0);
}
static int z5_up_finish(void *arg){return z5_up_scan(arg,0,Z5_UPDATE_BLOCKS,1);}
static ssize_t update_payload_write(struct file *file,struct kobject *kobj,const struct bin_attribute *attr,char *buf,loff_t off,size_t count)
{
 struct device *dev=kobj_to_dev(kobj);struct z5_update_context *u=context(dev)->update;int ret;(void)file;(void)attr;
 if(!Z5_BOOT_UPDATE_ALLOW||!u)return -EPERM;
 mutex_lock(&u->staging);
 if(u->payload_verified||u->preview_attempted||u->apply_attempted){ret=-EPERM;goto out;}
 if(off<0||off!=u->received||count>Z5_UPDATE_PAYLOAD_BYTES-u->received){ret=-EINVAL;goto out;}
 ret=z5_up_allocate(dev,&u->payload,Z5_UPDATE_PAYLOAD_BYTES);if(ret)goto out;
 memcpy(u->payload+off,buf,count);u->received+=count;ret=count;
out:mutex_unlock(&u->staging);return ret;
}
static ssize_t update_payload_read(struct file *file,struct kobject *kobj,const struct bin_attribute *attr,char *buf,loff_t off,size_t count)
{
 struct z5_update_context *u=context(kobj_to_dev(kobj))->update;ssize_t ret;(void)file;(void)attr;
 if(!Z5_BOOT_UPDATE_ALLOW||!u)return -EPERM;
 mutex_lock(&u->staging);
 if(off<0){ret=-EINVAL;goto out;}if(off>=u->received){ret=0;goto out;}
 if(count>u->received-off)count=u->received-off;
 memcpy(buf,u->payload+off,count);ret=count;
out:mutex_unlock(&u->staging);return ret;
}
static ssize_t update_capture_read(struct file *file,struct kobject *kobj,const struct bin_attribute *attr,char *buf,loff_t off,size_t count)
{
 struct z5_update_context *u=context(kobj_to_dev(kobj))->update;ssize_t ret;(void)file;(void)attr;
 if(!Z5_BOOT_UPDATE_ALLOW||!u)return -EPERM;
 mutex_lock(&u->staging);
 if(!u->capture_ready){ret=-ENODATA;goto out;}if(off<0){ret=-EINVAL;goto out;}if(off>=Z5_UPDATE_CAPTURE_BYTES){ret=0;goto out;}
 if(count>Z5_UPDATE_CAPTURE_BYTES-off)count=Z5_UPDATE_CAPTURE_BYTES-off;
 memcpy(buf,u->capture+off,count);ret=count;
out:mutex_unlock(&u->staging);return ret;
}
static ssize_t update_preview_store(struct device *dev,struct device_attribute *attr,const char *buf,size_t len)
{
 struct z5_reader *c=context(dev);struct z5_update_context *u=c->update;unsigned char digest[32];int ret;(void)attr;
 if(!Z5_BOOT_UPDATE_ALLOW||!u||!z5_up_token(buf,len))return -EPERM;
 mutex_lock(&u->staging);
 if(u->preview_attempted||u->apply_attempted){ret=-EALREADY;goto out;}
 if(u->received!=Z5_UPDATE_PAYLOAD_BYTES){ret=-EINVAL;goto out;}
 sha256(u->payload,Z5_UPDATE_PAYLOAD_BYTES,digest);if(memcmp(digest,z5_update_payload_sha,32)){ret=-EBADMSG;goto out;}u->payload_verified=1;
 ret=z5_up_allocate(dev,&u->capture,Z5_UPDATE_CAPTURE_BYTES);if(ret)goto out;
 u->preview_attempted=1;u->capture_ready=0;mutex_lock(&c->lock);
 ret=z5_spimem_set_boot_write(c->mem,false);if(!ret)ret=z5_up_chip_identity(u);if(!ret)ret=z5_up_scan(u,0,Z5_UPDATE_BLOCKS,0);
 mutex_unlock(&c->lock);
 if(!ret){sha256(u->capture,Z5_UPDATE_CAPTURE_BYTES,u->preview_sha);memcpy(u->capture_sha,u->preview_sha,32);u->preview_ready=1;u->capture_ready=1;u->capture_phase=1;}
out:u->preview_error=ret;if(ret)u->error=ret;mutex_unlock(&u->staging);return ret?ret:(ssize_t)len;
}
static ssize_t update_apply_store(struct device *dev,struct device_attribute *attr,const char *buf,size_t len)
{
 struct z5_reader *c=context(dev);struct z5_update_context *u=c->update;unsigned char digest[32];int ret,closed;(void)attr;
 struct z5_boot_update_io io;
 if(!Z5_BOOT_UPDATE_ALLOW||!u||!z5_up_token(buf,len))return -EPERM;
 mutex_lock(&u->staging);
 if(u->apply_attempted){ret=-EALREADY;goto out;}
 if(!u->preview_ready||!u->payload_verified||u->error){ret=-EPERM;goto out;}
 sha256(u->payload,Z5_UPDATE_PAYLOAD_BYTES,digest);if(memcmp(digest,z5_update_payload_sha,32)){ret=-EBADMSG;goto out;}
 u->apply_attempted=1;u->capture_ready=0;
 io=(struct z5_boot_update_io){z5_up_verify_before,z5_up_erase,z5_up_erased,z5_up_program,z5_up_data,z5_up_protected,z5_up_finish,u,u->payload,u->payload+2048};
 mutex_lock(&c->lock);ret=z5_boot_update(&io,&u->flow);closed=z5_spimem_set_boot_write(c->mem,false);u->gate_open=0;mutex_unlock(&c->lock);
 if(!ret&&closed)ret=closed;
 if(!ret&&(u->hw_erase_attempts!=1||u->hw_program_attempts!=2||u->hw_erases_completed!=1||u->hw_programs_completed!=2||!u->flow.complete||!u->flow.gate_closed))ret=-EBADMSG;
 if(!ret){sha256(u->capture,Z5_UPDATE_CAPTURE_BYTES,u->capture_sha);u->capture_ready=1;u->capture_phase=2;}
out:u->apply_error=ret;if(ret)u->error=ret;mutex_unlock(&u->staging);return ret?ret:(ssize_t)len;
}
static ssize_t update_state_show(struct device *dev,struct device_attribute *attr,char *buf)
{
 struct z5_update_context *u=context(dev)->update;ssize_t n;(void)attr;if(!u)return -EPERM;
 if(!mutex_trylock(&u->staging))return sysfs_emit(buf,"{\"schema\":1,\"role\":\"CONFIG_FIRST_WRITE_PROGRESS\",\"busy\":true,\"stage\":%u,\"scan_index\":%u,\"block\":%u,\"page\":%u,\"erase_attempts\":%u,\"program_attempts\":%u}\n",READ_ONCE(u->flow.stage),READ_ONCE(u->scan_index),READ_ONCE(u->flow.block),READ_ONCE(u->flow.page),READ_ONCE(u->flow.erase_attempts),READ_ONCE(u->flow.program_attempts));
 n=sysfs_emit(buf,"{\"schema\":1,\"role\":\"CONFIG_FIRST_WRITE\",\"payload_bytes\":%u,\"payload_verified\":%u,\"preview_attempted\":%u,\"preview_ready\":%u,\"apply_attempted\":%u,\"complete\":%u,\"gate_closed\":%u,\"stage\":%u,\"block\":%u,\"page\":%u,\"error\":%d,\"preview_error\":%d,\"apply_error\":%d,\"cleanup_error\":%d,\"erase_attempts\":%u,\"erases_completed\":%u,\"program_attempts\":%u,\"programs_completed\":%u,\"hw_erase_attempts\":%u,\"hw_erases_completed\":%u,\"hw_program_attempts\":%u,\"hw_programs_completed\":%u,\"read_calls\":%u,\"read_pages\":%u,\"corrected_target\":%u,\"corrected_primary\":%u,\"corrected_root_and_metadata\":%u,\"last_status\":%u,\"capture_ready\":%u,\"capture_phase\":%u,\"capture_bytes\":%u,\"capture_sha256\":\"%*phN\",\"root_MTD_flags\":0,\"root_write_backend\":false,\"root_metadata_writes\":0,\"config_block\":446,\"data_page\":2,\"commit_page\":27,\"max_erases\":1,\"max_programs\":2}\n",u->received,u->payload_verified,u->preview_attempted,u->preview_ready,u->apply_attempted,u->flow.complete,u->gate_open?0:1,u->flow.stage,u->flow.block,u->flow.page,u->error,u->preview_error,u->apply_error,u->cleanup_error,u->flow.erase_attempts,u->flow.erases_completed,u->flow.program_attempts,u->flow.programs_completed,u->hw_erase_attempts,u->hw_erases_completed,u->hw_program_attempts,u->hw_programs_completed,u->read_calls,u->read_pages,u->corrected_target,u->corrected_primary,u->corrected_root,u->last_status,u->capture_ready,u->capture_phase,Z5_UPDATE_CAPTURE_BYTES,32,u->capture_sha);
 mutex_unlock(&u->staging);return n;
}
static int z5_update_prepare(struct device *dev,struct z5_reader *c)
{
 struct z5_update_context *u;u32 first,blocks,version;
 if(!Z5_BOOT_UPDATE_ALLOW)return 0;
 if(!Z5_BOOT_WRITE_TRANSPORT_ALLOW||!device_property_read_bool(dev,"zte,allow-config-first-write"))return -EPERM;
 if(device_property_read_u32(dev,"zte,config-write-block",&first)||device_property_read_u32(dev,"zte,config-write-erase-limit",&blocks)||device_property_read_u32(dev,"zte,config-write-program-limit",&version)||first!=Z5_CONFIG_FIRST_BLOCK||blocks!=1||version!=2)return -EINVAL;
 u=devm_kzalloc(dev,sizeof(*u),GFP_KERNEL);if(!u)return -ENOMEM;mutex_init(&u->staging);u->chip=c;c->update=u;return 0;
}
static struct bin_attribute update_payload=__BIN_ATTR(update_payload,0600,update_payload_read,update_payload_write,Z5_UPDATE_PAYLOAD_BYTES);
static struct bin_attribute update_capture=__BIN_ATTR(update_capture,0400,update_capture_read,NULL,Z5_UPDATE_CAPTURE_BYTES);
static DEVICE_ATTR_RO(update_state);static DEVICE_ATTR_WO(update_preview);static DEVICE_ATTR_WO(update_apply);
#endif
