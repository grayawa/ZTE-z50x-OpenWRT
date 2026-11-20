/* SPDX-License-Identifier: MIT */
extern int z5_config_stage(void);
/* PID1 root restored from read-only retained UBIFS plus initramfs, volatile tmpfs upper. No NAND write backend. */
static long call(long nr,long a,long b,long c,long d,long e)
{register long r0 __asm__("r0")=a,r1 __asm__("r1")=b,r2 __asm__("r2")=c,r3 __asm__("r3")=d,r4 __asm__("r4")=e,r7 __asm__("r7")=nr;
 __asm__ volatile("svc 0":"+r"(r0):"r"(r1),"r"(r2),"r"(r3),"r"(r4),"r"(r7):"memory","cc");return r0;}
#define C(n,a,b,c) call(n,(long)(a),(long)(b),(long)(c),0,0)
#define M(a,b,c,d,e) call(21,(long)(a),(long)(b),(long)(c),(long)(d),(long)(e))
static unsigned stage;
static char scratch[32768];
static const char copy[]="Z500 ROOT COPY!\n",hide[]="Z500 ROOT HIDE!\n";
_Static_assert(sizeof(copy)==17&&sizeof(hide)==17,"fixture size");
static unsigned length(const char *s){unsigned n=0;while(s[n])n++;return n;}
static int same(const void *a,const void *b,unsigned n)
{const unsigned char *x=a,*y=b;for(unsigned i=0;i<n;i++)if(x[i]!=y[i])return 0;return 1;}
static int eq(const char *a,const char *b){return length(a)==length(b)&&same(a,b,length(a));}
static long all(long fd,const char *s,unsigned n)
{while(n){long z=C(4,fd,s,n);if(z<=0||(unsigned long)z>n)return z<0?z:-74;s+=z;n-=(unsigned)z;}return 0;}
static void text(const char *s){all(1,s,length(s));}
static void number(long n)
{static const unsigned powers[]={1000000000U,100000000U,10000000U,1000000U,100000U,10000U,1000U,100U,10U,1U};unsigned long v;int started=0;if(n<0){text("-");v=(unsigned long)(-n);}else v=(unsigned long)n;for(unsigned i=0;i<10;i++){char digit='0';while(v>=powers[i]){v-=powers[i];digit++;}if(digit!='0'||started||i==9){all(1,&digit,1);started=1;}}}
static int bad(long n)
{text("Z500_RETAINED_ROOT_FAILURE stage=");number(stage);text(" raw=");number(n);text("\n");return 3;}
static int expect(long n){return n?bad(n):0;}
static int directory(const char *p){long n=C(39,p,0700,0);return n&&n!=-17?bad(n):0;}
static long load(const char *p,char *b,unsigned cap)
{long f=C(5,p,0,0),n=0,total=0;if(f<0)return f;while((unsigned long)total<cap){n=C(3,f,b+total,cap-(unsigned)total);if(n<=0)break;total+=n;}long z=C(6,f,0,0);return z?z:n<0?n:total;}
static int content(const char *p,const char *s,unsigned len)
{char b[256];long n=load(p,b,sizeof b);return n==(long)len&&same(b,s,len)?0:bad(n<0?n:-74);}
static int writefile(const char *p,const char *data,unsigned n,unsigned flags)
{long f=C(5,p,flags,0600);if(f<0)return bad(f);long a=all(f,data,n),b=C(118,f,0,0),c=C(6,f,0,0);return expect(a?a:b?b:c);}
static int magic(const char *p,unsigned wanted)
{unsigned v[32];long n=C(99,p,v,0);return n?bad(n):v[0]==wanted?0:bad(-74);}
static int denied(const char *p)
{long f=C(5,p,1|64|128,0600);if(f>=0){C(6,f,0,0);C(10,p,0,0);}return f==-30?0:bad(f<0?f:-74);}
static int move(const char *from,const char *to){return expect(M(from,to,0,8192,0));}

void *memset(void *target,int value,unsigned count){unsigned char *p=target;for(unsigned i=0;i<count;i++)p[i]=(unsigned char)value;return target;}
void *memcpy(void *target,const void *source,unsigned count){unsigned char *p=target;const unsigned char *q=source;for(unsigned i=0;i<count;i++)p[i]=q[i];return target;}
struct info {unsigned char type,pad[3];unsigned flags,size,erase,write,oob;unsigned long long unused;};
struct attach {int ubi_num,mtd_num,vid;short beb;signed char disable_fm,resv,pad[8];};
_Static_assert(sizeof(struct info)==32&&sizeof(struct attach)==24,"MTD UBI ABI");
static int syswrite(const char *p,const char *s)
{long f=C(5,p,1,0);if(f<0)return bad(f);long a=all(f,s,length(s)),b=C(6,f,0,0);return expect(a?a:b);}

#define NODE "/sys/bus/spi/devices/spi0.0/"
static int retained_lower(void)
{
 struct info info;struct attach req={0,0,0,0,1,0,{0}};long f,n;unsigned major=0,minor=0,pos=0;
 stage=101;if(syswrite(NODE "run","1\n"))return 3;
 if(content("/sys/class/mtd/mtd0/name","z500-c9a1-spimem-ro\n",sizeof("z500-c9a1-spimem-ro\n")-1)||content("/sys/class/mtd/mtd0/dev","90:0\n",5))return 3;
 if(expect(C(14,"/tmp/z5root-mtd",0020600,90U<<8)))return 3;
 f=C(5,"/tmp/z5root-mtd",0|0x8000,0);if(f<0)return bad(f);
 n=C(54,f,0x80204d01U,&info);if(n||info.type!=4||info.flags||info.size!=8126464||info.erase!=131072||info.write!=2048||info.oob)return bad(n?n:-74);
 if(expect(C(6,f,0,0))||expect(C(10,"/tmp/z5root-mtd",0,0)))return 3;
 stage=104;
 n=load("/sys/class/misc/ubi_ctrl/dev",scratch,32);if(n<7||n>11)return bad(n<0?n:-74);
 while(pos<(unsigned)n&&scratch[pos]>='0'&&scratch[pos]<='9')major=major*10+(unsigned)(scratch[pos++]-'0');
 if(pos>=(unsigned)n||scratch[pos++]!=':')return bad(-74);
 while(pos<(unsigned)n&&scratch[pos]>='0'&&scratch[pos]<='9')minor=minor*10+(unsigned)(scratch[pos++]-'0');
 if(pos+1!=(unsigned)n||scratch[pos]!='\n'||major!=10||minor<256||minor>1048575)return bad(-74);
 if(expect(C(14,"/tmp/z5root-ctrl",0020600,(minor&255)|(major<<8)|((minor&~255U)<<12))))return 3;
 f=C(5,"/tmp/z5root-ctrl",2,0);if(f<0)return bad(f);
 stage=105;n=C(54,f,0x40186f40U,&req);if(n||req.ubi_num)return bad(n?n:-74);
 if(expect(C(6,f,0,0))||expect(C(10,"/tmp/z5root-ctrl",0,0)))return 3;
 stage=106;if(content("/sys/class/ubi/ubi0/ro_mode","1\n",2)||expect(M("ubi0:z500-offline","/.z5-boot/persist","ubifs",1|1024,0)))return 3;
 const char marker[]="Z500 offline UBIFS fixture only. No device or physical NAND allocation.\n";
 if(content("/.z5-boot/persist/z500-offline-test.txt",marker,sizeof marker-1))return 3;
 return 0;
}

static const char previous[]="dc875ff18170f4f5";
static const char receipt[]="{\"schema\":1,\"role\":\"spimem-readonly-root\",\"pid\":1,\"root_overlay\":true,\"upper\":\"tmpfs\",\"upper_limit_bytes\":16777216,\"persistent_lower\":\"physical-UBIFS-readonly\",\"previous_nonce\":\"dc875ff18170f4f5\",\"restored_files\":true,\"restored_whiteout\":true,\"restored_xattr\":true,\"dev_proc_sys_tmp_moved\":true,\"physical_write_backend\":false,\"phase\":\"before-procd\"}\n";
static int boot(char **env)
{
 stage=1;if(C(20,0,0,0)!=1)return bad(-1);
 if(expect(M("devtmpfs","/dev","devtmpfs",0,0)))return 3;
 long console=C(5,"/dev/console",2,0);if(console<0)return bad(console);
 for(long fd=0;fd<3;fd++)if(C(63,console,fd,0)<0)return bad(-9);
 if(console>2&&expect(C(6,console,0,0)))return 3;
 if(expect(M("proc","/proc","proc",0,0))||expect(M("sysfs","/sys","sysfs",0,0))||expect(M("tmpfs","/tmp","tmpfs",0,"mode=1777")))return 3;
 if(directory("/tmp/run")||directory("/tmp/shm")||directory("/tmp/lock")||directory("/tmp/uci")||directory("/root"))return 3;

 if(expect(M(0,"/",0,16384|262144,0)))return 3;
 stage=2;if(directory("/.z5-boot")||directory("/.z5-boot/lower")||directory("/.z5-boot/ram")||directory("/.z5-boot/persist")||directory("/.z5-boot/merged"))return 3;
 if(retained_lower())return 3;
 if(expect(M("tmpfs","/.z5-boot/ram","tmpfs",2|4,"size=16777216,mode=0700")))return 3;
 if(directory("/.z5-boot/ram/upper")||directory("/.z5-boot/ram/work"))return 3;
 stage=3;if(expect(M("/","/.z5-boot/lower",0,4096,0)))return 3;
 if(expect(M(0,"/.z5-boot/lower",0,4096|32|1,0)))return 3;
 if(denied("/.z5-boot/lower/etc/.z5-deny"))return 3;
 const int config_bank = z5_config_stage();
 text(config_bank == 1 ? "Z500_CONFIG_BANK_A\n" : config_bank == 2 ? "Z500_CONFIG_BANK_B\n" : "Z500_CONFIG_DEFAULTS\n");
 const char *overlay_config = config_bank ? "lowerdir=/.z5-boot/ram/config:/.z5-boot/persist/upper:/.z5-boot/lower,upperdir=/.z5-boot/ram/upper,workdir=/.z5-boot/ram/work,index=off,redirect_dir=off" : "lowerdir=/.z5-boot/persist/upper:/.z5-boot/lower,upperdir=/.z5-boot/ram/upper,workdir=/.z5-boot/ram/work,index=off,redirect_dir=off";
 stage=4;if(expect(M("overlay","/.z5-boot/merged","overlay",1024,overlay_config)))return 3;
 if(magic("/.z5-boot/merged",0x794c7630U)||directory("/.z5-boot/merged/.z5-base")||directory("/.z5-boot/merged/.z5-persist")||directory("/.z5-boot/merged/.z5-upper"))return 3;
 stage=5;if(move("/.z5-boot/lower","/.z5-boot/merged/.z5-base")||move("/.z5-boot/persist","/.z5-boot/merged/.z5-persist")||move("/.z5-boot/ram","/.z5-boot/merged/.z5-upper"))return 3;
 stage=6;if(move("/dev","/.z5-boot/merged/dev")||move("/proc","/.z5-boot/merged/proc")||move("/sys","/.z5-boot/merged/sys")||move("/tmp","/.z5-boot/merged/tmp"))return 3;
 stage=7;if(expect(C(12,"/.z5-boot/merged",0,0))||expect(M(".","/",0,8192,0))||expect(C(61,".",0,0))||expect(C(12,"/",0,0)))return 3;
 stage=8;if(magic("/",0x794c7630U)||magic("/.z5-upper",0x01021994U)||magic("/.z5-persist",0x24051905U)||denied("/.z5-base/etc/.z5-deny")||denied("/.z5-persist/upper/etc/.z5-deny"))return 3;
 if(content("/etc/z5-root-copy",previous,16)||content("/etc/z5-root-new",previous,16)||content("/etc/z5-resumed-extra",previous,16)||content("/etc/z5-resumed-second",previous,16)||content("/etc/z5-journal-extra",previous,16)||content("/etc/z5-cold-rw-extra",previous,16)||content("/.z5-base/etc/z5-root-copy",copy,16)||content("/.z5-base/etc/z5-root-hide",hide,16))return 3;
 long n=C(5,"/etc/z5-root-hide",0,0);if(n>=0)C(6,n,0,0);if(n!=-2)return bad(n<0?n:-74);
 n=call(229,(long)"/etc/z5-root-new",(long)"user.z5root",(long)scratch,256,0);if(n!=16||!same(scratch,previous,16))return bad(n<0?n:-74);
 if(writefile("/tmp/z5-root-handoff.json",receipt,sizeof receipt-1,1|64|128))return 3;
 text("Z500_RETAINED_ROOT_READY upper=tmpfs lower=readonly-UBIFS-and-initramfs\nZ500_RAM_A2_EXEC_PROCD\n");
 char *argv[]={"/sbin/procd","-S","-d","2",0};char *nextenv[]={"PATH=/sbin:/bin:/usr/sbin:/usr/bin","HOME=/root","TERM=vt100","PS1=/ # ","INITRAMFS=1",0};(void)env;stage=9;return bad(C(11,argv[0],argv,nextenv));
}
static int emitfile(const char *tag,const char *p,const char *nonce)
{long n=load(p,scratch,sizeof scratch);if(n<=0||n>=(long)sizeof scratch)return bad(n<0?n:-27);text(tag);text("_BEGIN ");text(nonce);text("\n");if(all(1,scratch,(unsigned)n))return 4;text("\n");text(tag);text("_END ");text(nonce);text("\n");return 0;}
static int check(const char *mode,const char *nonce)
{
 stage=20;if(length(nonce)!=16)return bad(-22);for(unsigned i=0;i<16;i++)if(!((nonce[i]>='0'&&nonce[i]<='9')||(nonce[i]>='a'&&nonce[i]<='f')))return bad(-22);
 if(magic("/",0x794c7630U)||magic("/proc/1/root",0x794c7630U)||magic("/.z5-upper",0x01021994U)||magic("/.z5-persist",0x24051905U))return 3;
 long n=C(85,"/proc/1/exe",scratch,256);if(n!=11||!same(scratch,"/sbin/procd",11))return bad(n<0?n:-74);
 if(denied("/.z5-base/etc/.z5-deny")||denied("/.z5-persist/upper/etc/.z5-deny")||content("/sys/class/ubi/ubi0/ro_mode","1\n",2))return 3;
 stage=21;if(eq(mode,"--probe")){
  if(content("/etc/z5-root-copy",previous,16)||content("/etc/z5-root-new",previous,16))return 3;
  if(writefile("/etc/z5-root-copy",nonce,16,1|512)||writefile("/etc/z5-resume-volatile",nonce,16,1|64|128)||expect(C(10,"/etc/z5-root-new",0,0)))return 3;
  if(expect(call(226,(long)"/etc/z5-resume-volatile",(long)"user.z5resume",(long)nonce,16,0)))return 3;
 }else if(!eq(mode,"--verify"))return bad(-22);
 if(content("/.z5-persist/upper/etc/z5-resumed-extra",previous,16)||content("/.z5-persist/upper/etc/z5-resumed-second",previous,16)||content("/.z5-persist/upper/etc/z5-journal-extra",previous,16)||content("/.z5-persist/upper/etc/z5-cold-rw-extra",previous,16))return 3;
 stage=22;if(content("/etc/z5-root-copy",nonce,16)||content("/etc/z5-resume-volatile",nonce,16)||content("/.z5-upper/upper/etc/z5-root-copy",nonce,16)||content("/.z5-upper/upper/etc/z5-resume-volatile",nonce,16)||content("/.z5-persist/upper/etc/z5-root-copy",previous,16)||content("/.z5-persist/upper/etc/z5-root-new",previous,16)||content("/.z5-base/etc/z5-root-copy",copy,16)||content("/.z5-base/etc/z5-root-hide",hide,16))return 3;
 const char *absent[]={"/etc/z5-root-hide","/etc/z5-root-new"};for(unsigned i=0;i<2;i++){n=C(5,absent[i],0,0);if(n>=0)C(6,n,0,0);if(n!=-2)return bad(n<0?n:-74);}
 n=call(229,(long)"/.z5-persist/upper/etc/z5-root-new",(long)"user.z5root",(long)scratch,256,0);if(n!=16||!same(scratch,previous,16))return bad(n<0?n:-74);
 n=call(229,(long)"/etc/z5-resume-volatile",(long)"user.z5resume",(long)scratch,256,0);if(n!=16||!same(scratch,nonce,16))return bad(n<0?n:-74);
 text("{\"schema\":1,\"role\":\"spimem-readonly-root-check\",\"nonce\":\"");text(nonce);text("\",\"previous_nonce\":\"");text(previous);text("\",\"mode\":\"");text(mode);text("\",\"pid1_procd\":true,\"pid1_root_overlay\":true,\"persistent_readonly\":true,\"restored_whiteout\":true,\"persistent_files_unchanged\":true,\"persistent_xattr\":true,\"volatile_copy_up\":true,\"volatile_new_file\":true,\"volatile_whiteout\":true,\"volatile_xattr\":true,\"base_unchanged\":true,\"flash\":false}\n");
 if(emitfile("MOUNTS","/proc/1/mountinfo",nonce)||emitfile("BOOT","/tmp/z5-root-handoff.json",nonce)||emitfile("READER",NODE "read_state",nonce)||emitfile("CONTROLLER","/sys/bus/platform/devices/94406000.spi-mem-ro/transport_state",nonce))return 4;
 return 0;
}
int z5_main(int argc,char **argv,char **env)
{
 if(argc==3)return check(argv[1],argv[2]);
 if(argc!=1||C(20,0,0,0)!=1)return bad(-1);
 boot(env);struct {long sec,nsec;} delay={1,0};
 for(;;){C(162,&delay,0,0);}
}
