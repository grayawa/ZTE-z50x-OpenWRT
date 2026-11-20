/* SPDX-License-Identifier: GPL-2.0-only */
/* Fixed 24-block second-kernel update, version page0 committed last.
 * No hardware backend. Callers bind exact source/target bytes before entry. */
#ifndef Z5_BOOT_UPDATE_POLICY_H
#define Z5_BOOT_UPDATE_POLICY_H
#ifndef Z5_BOOT_UPDATE_ALLOW
#define Z5_BOOT_UPDATE_ALLOW 0
#endif
struct z5_boot_update_io {
 int (*verify_before)(void *);
 int (*erase)(void *,unsigned);
 int (*verify_erased)(void *,unsigned);
 int (*program)(void *,unsigned,const unsigned char *);
 int (*verify_kernel)(void *);
 int (*verify_protected)(void *);
 int (*verify_version)(void *);
 void *arg;
 const unsigned char *kernel,*version;
};
struct z5_boot_update_state {
 unsigned attempted,complete,gate_closed,stage,block,page;
 unsigned erase_attempts,erases_completed,program_attempts,programs_completed;
 unsigned erased_kernel_bitmap,next_page[24];
 unsigned long long programmed[24];
 unsigned version_erased,version_programmed;
 int error,last_raw_result;
};
static int z5_boot_update(struct z5_boot_update_io *io,struct z5_boot_update_state *s)
{
 unsigned b,p,n;int ret;
 if(!Z5_BOOT_UPDATE_ALLOW)return -1;
 if(!io||!s||!io->verify_before||!io->erase||!io->verify_erased||!io->program||!io->verify_kernel||!io->verify_protected||!io->verify_version||!io->kernel||!io->version)return -22;
 if(s->attempted||s->complete||s->erase_attempts||s->program_attempts)return -114;
 s->attempted=1;s->gate_closed=0;s->stage=1;
 ret=io->verify_before(io->arg);if(ret)goto fail;
 s->stage=2;s->block=383;s->erase_attempts++;
 ret=io->erase(io->arg,383);if(ret)goto fail;s->erases_completed++;
 ret=io->verify_erased(io->arg,383);if(ret)goto fail;s->version_erased=1;
 s->stage=3;
 for(b=0;b<24;b++){
  s->block=256+b;s->page=0;s->erase_attempts++;
  ret=io->erase(io->arg,256+b);if(ret)goto fail;s->erases_completed++;
  ret=io->verify_erased(io->arg,256+b);if(ret)goto fail;
  s->erased_kernel_bitmap|=1U<<b;
  n=b==23?31:64;
  for(p=0;p<n;p++){
   s->page=p;s->program_attempts++;
   ret=io->program(io->arg,(256+b)*64+p,io->kernel+(b*64+p)*2048);if(ret)goto fail;
   s->programs_completed++;s->programmed[b]|=1ULL<<p;s->next_page[b]=p+1;
  }
 }
 s->stage=4;ret=io->verify_kernel(io->arg);if(ret)goto fail;
 s->stage=5;ret=io->verify_protected(io->arg);if(ret)goto fail;
 /* No other version page is programmed: the verified tail must be all FF.
  * The single page0 program is both ascending and the final NAND operation. */
 s->stage=6;s->block=383;s->page=0;s->program_attempts++;
 ret=io->program(io->arg,383*64,io->version);if(ret)goto fail;
 s->programs_completed++;s->version_programmed=1;
 s->stage=7;ret=io->verify_version(io->arg);if(ret)goto fail;
 s->stage=8;ret=io->verify_kernel(io->arg);if(ret)goto fail;
 s->stage=9;ret=io->verify_protected(io->arg);if(ret)goto fail;
 s->complete=1;s->gate_closed=1;s->stage=10;return 0;
fail:s->last_raw_result=ret;s->error=ret<0?ret:-5;s->gate_closed=1;return s->error;
}
#endif
