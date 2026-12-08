/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef Z5_SPI_MEM_READONLY_SHAPE_H
#define Z5_SPI_MEM_READONLY_SHAPE_H
/* dir:0=none,1=in,2=out. The fixed boot clock is at most 50MHz;
 * arbitrary frequency/mode programming is deliberately not implemented. */
#ifndef Z5_BOOT_WRITE_TRANSPORT_ALLOW
#define Z5_BOOT_WRITE_TRANSPORT_ALLOW 0
#endif
#ifndef Z5_SLOT2_UPDATE_ALLOW
#define Z5_SLOT2_UPDATE_ALLOW 0
#endif
#ifndef Z5_UNIVERSAL_LAYOUT
#define Z5_UNIVERSAL_LAYOUT 0
#endif
#ifndef Z5_DATA_FIRST_ROW
#define Z5_DATA_FIRST_ROW (520U * 64U)
#define Z5_DATA_END_ROW (1000U * 64U)
#endif
#include "plan.h"
static inline int z5_boot_write_row(unsigned long long row)
{
#if Z5_UNIVERSAL_LAYOUT
	(void)row;
	return 0;
#else
	return (row >= Z5_PACKAGE_FIRST_ROW && row < Z5_PACKAGE_END_ROW) || row == 450U*64 || row == 451U*64;
#endif
}
static inline int z5_boot_program_row(unsigned long long row)
{
#if Z5_UNIVERSAL_LAYOUT
	(void)row;
	return 0;
#else
	return z5_boot_write_row(row) || (row > 450U*64 && row <= 450U*64+2) || (row > 451U*64 && row <= 451U*64+2);
#endif
}
static inline int z5_slot2_erase_row(unsigned long long row)
{return (row >= 256U*64 && row < 284U*64 && !(row % 64)) || row == 383U*64;}
static inline int z5_slot2_program_row(unsigned long long row)
{return (row >= 256U*64 && row < 284U*64) || row == 383U*64;}
static inline int z5_data_erase_row(unsigned long long row)
{return Z5_BOOT_WRITE_TRANSPORT_ALLOW && row >= Z5_DATA_FIRST_ROW && row < Z5_DATA_END_ROW && !(row % 64U);}
static inline int z5_data_program_row(unsigned long long row)
{return Z5_BOOT_WRITE_TRANSPORT_ALLOW && row >= Z5_DATA_FIRST_ROW && row < Z5_DATA_END_ROW;}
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
 case 0xd8:return s->addr_bytes==3&&!(s->address%64)&&!s->dummy_bytes&&!s->data_bytes&&
                  (z5_boot_write_row(s->address)||(Z5_SLOT2_UPDATE_ALLOW&&z5_slot2_erase_row(s->address))||z5_data_erase_row(s->address));
 case 0x10:return s->addr_bytes==3&&!s->dummy_bytes&&!s->data_bytes&&
                  (z5_boot_program_row(s->address)||(Z5_SLOT2_UPDATE_ALLOW&&z5_slot2_program_row(s->address))||z5_data_program_row(s->address));
 case 0x02:return s->addr_bytes==2&&!s->address&&!s->dummy_bytes&&s->data_bytes==2048&&s->dir==2;
#endif
 default:return 0;
 }
}
#endif
