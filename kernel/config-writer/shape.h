/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef Z5_SPI_MEM_READONLY_SHAPE_H
#define Z5_SPI_MEM_READONLY_SHAPE_H
#include "range.h"
/* dir:0=none,1=in,2=out. The fixed boot clock is at most50MHz;
 * arbitrary frequency/mode programming is deliberately not implemented. */
#ifndef Z5_BOOT_WRITE_TRANSPORT_ALLOW
#define Z5_BOOT_WRITE_TRANSPORT_ALLOW 0
#endif
static inline int z5_boot_write_row(unsigned long long row)
{return row==Z5_CONFIG_FIRST_ROW;}
static inline int z5_boot_program_row(unsigned long long row)
{return row==Z5_CONFIG_DATA_ROW||row==Z5_CONFIG_COMMIT_ROW;}
struct z5_mem_shape {
 unsigned opcode,cmd_bytes,cmd_bus,addr_bytes,addr_bus,dummy_bytes,dummy_bus;
 unsigned data_bytes,data_bus,dir,has_buffer,flags,max_freq;
 unsigned long long address;
};
static inline int z5_mem_shape_allowed(const struct z5_mem_shape *s)
{
 if(!s||s->cmd_bytes!=1||s->cmd_bus!=1||s->flags||(s->max_freq&&s->max_freq<50000000U))return 0;
 if((s->addr_bytes?s->addr_bus!=1:s->addr_bus||s->address)||(s->dummy_bytes?s->dummy_bus!=1:s->dummy_bus))return 0;
 if(s->data_bytes?((s->dir!=1&&!(Z5_BOOT_WRITE_TRANSPORT_ALLOW&&s->opcode==0x02&&s->dir==2))||s->data_bus!=1||!s->has_buffer):(s->dir||s->data_bus||s->has_buffer))return 0;
 switch(s->opcode){
 case 0x9f:return !s->addr_bytes&&s->dummy_bytes==1&&s->data_bytes==3;
 case 0x0f:return s->addr_bytes==1&&(s->address==0xa0||s->address==0xb0||s->address==0xc0)&&!s->dummy_bytes&&s->data_bytes==1;
 case 0x13:return s->addr_bytes==3&&s->address<65536&&!s->dummy_bytes&&!s->data_bytes;
 case 0x03:return s->addr_bytes==2&&!s->address&&s->dummy_bytes==1&&s->data_bytes==2112;
#if Z5_BOOT_WRITE_TRANSPORT_ALLOW
 case 0x06:case 0x04:return !s->addr_bytes&&!s->dummy_bytes&&!s->data_bytes;
 case 0xd8:return s->addr_bytes==3&&z5_boot_write_row(s->address)&&!(s->address%64)&&!s->dummy_bytes&&!s->data_bytes;
 case 0x10:return s->addr_bytes==3&&z5_boot_program_row(s->address)&&!s->dummy_bytes&&!s->data_bytes;
 case 0x02:return s->addr_bytes==2&&!s->address&&!s->dummy_bytes&&s->data_bytes==2048&&s->dir==2;
#endif
 default:return 0;
 }
}
#endif
