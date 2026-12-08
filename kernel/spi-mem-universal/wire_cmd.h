/* SPDX-License-Identifier: GPL-2.0-only */
/* PIO command primitive with strictly bounded boot/package/slot2/data row windows. */
#ifndef Z5_SPI_MEM_READONLY_WIRE_H
#define Z5_SPI_MEM_READONLY_WIRE_H
#ifndef Z5_WRITE_WIRE_ALLOW
#define Z5_WRITE_WIRE_ALLOW 0
#endif
struct z5_wire_io {
 unsigned (*read)(void *,unsigned);void (*write)(void *,unsigned,unsigned);
 void (*delay)(void *);void *arg;unsigned *scratch;
};
struct z5_wire_report {
 unsigned started,done,safe,read_pages,erase_attempts,program_attempts;
 unsigned id,a0,b0,status,busy_polls,transport_failed,latch_failed;unsigned long long reads,writes;
 int error;
};
static unsigned z5_wr(struct z5_wire_io *io,struct z5_wire_report *r,unsigned off)
{r->reads++;return io->read(io->arg,off);}
static void z5_ww(struct z5_wire_io *io,struct z5_wire_report *r,unsigned off,unsigned v)
{r->writes++;io->write(io->arg,off,v);}
static int z5_wire_cmd(struct z5_wire_io *io,struct z5_wire_report *r,
 unsigned saved_control,unsigned opcode,unsigned address,unsigned words,unsigned *data)
{
 unsigned c1=0,c2=0x40,tx=0,rx=0,i,j,count,v,at=0;
 switch(opcode){
 case 0x0f:if((address!=0xa0&&address!=0xb0&&address!=0xc0)||words!=1||!data)return -22;c1=0x12;c2=0;rx=1;break;
 case 0x9f:if(address||words!=1||!data)return -22;c1=0x12;c2=0;rx=1;break;
 case 0x13:if(address>=65536||words||data)return -22;c1=0x10;break;
 case 0x03:if(address||words!=528||!data)return -22;c1=0x16;c2=0x1020;rx=words;break;
 case 0x06:case 0x04:
  if(!Z5_BOOT_WRITE_TRANSPORT_ALLOW)return -1;
  if(address||words||data)return -22;
  tx=1;break;
 case 0xd8:
  if(!Z5_BOOT_WRITE_TRANSPORT_ALLOW)return -1;
  if(!(z5_boot_write_row(address)||(Z5_SLOT2_UPDATE_ALLOW&&z5_slot2_erase_row(address))||z5_data_erase_row(address))||address%64||words||data)return -22;
  c1=0x10;tx=1;break;
 case 0x10:
  if(!Z5_BOOT_WRITE_TRANSPORT_ALLOW)return -1;
  if(!(z5_boot_program_row(address)||(Z5_SLOT2_UPDATE_ALLOW&&z5_slot2_program_row(address))||z5_data_program_row(address))||words||data)return -22;
  c1=0x10;tx=1;break;
 case 0x02:
  if(!Z5_BOOT_WRITE_TRANSPORT_ALLOW)return -1;
  if(address||words!=512||!data)return -22;
  c1=0x11;c2=0x20;tx=1;break;
 default:return -22;
 }
 z5_ww(io,r,0x0c,(saved_control&~0x30u)|(tx?0x1c440u:0xc440u));
 z5_ww(io,r,0x10,c1);z5_ww(io,r,0x14,c2);z5_ww(io,r,0x30,0xff);
 z5_ww(io,r,0x18,opcode==0x9f?2:words?words*4-1:0);
 if(opcode==0x0f)z5_ww(io,r,0x18,0);
 z5_ww(io,r,0x1c,address);z5_ww(io,r,0x20,opcode);
 if(tx&&words){
  v=z5_wr(io,r,0x34);if(v&2){r->transport_failed=1;return -5;}
  count=(v>>16)&31;if(count>16)count=16;if(count>words)count=words;
  while(at<count){z5_ww(io,r,0x38,data[at]);at++;}
 }
 if(opcode==0xd8)r->erase_attempts++;
 if(opcode==0x10)r->program_attempts++;
 r->started++;z5_ww(io,r,4,1);
 if(tx&&words){
  while(at<words){
   for(i=0;i<1000;i++){v=z5_wr(io,r,0x34);if(v&2){r->transport_failed=1;return -5;}count=(v>>16)&31;if(count)break;io->delay(io->arg);}
   if(i==1000){r->transport_failed=1;return -110;}
   if(count>words-at)count=words-at;
   for(j=0;j<count;j++)z5_ww(io,r,0x38,data[at++]);
  }
 }
 while(rx){
  for(i=0;i<1000;i++){v=z5_wr(io,r,0x34);if(v&2){r->transport_failed=1;return -5;}count=(v>>8)&31;if(count)break;io->delay(io->arg);}
  if(i==1000){r->transport_failed=1;return -110;}
  if(count>rx)count=rx;
  while(count--){*data++=z5_wr(io,r,0x38);rx--;}
 }
 for(i=0;i<1000;i++){v=z5_wr(io,r,0x2c);if(v&0x36){r->transport_failed=1;return -5;}if(v&1)break;io->delay(io->arg);}
 if(i==1000){r->transport_failed=1;return -110;}
 r->done++;return 0;
}

#endif
