/* SPDX-License-Identifier: MIT */
/* Verify mtd3 (blocks 520..999) is 100% 0xFF with 0 bad blocks, format ubi2:z500-data, and mount /tmp/z5data. */
static long syscall5(long number, long a, long b, long c, long d, long e)
{
	register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
	register long r3 __asm__("r3") = d, r4 __asm__("r4") = e, r7 __asm__("r7") = number;
	__asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory", "cc");
	return r0;
}

#define SYSCALL(number, a, b, c) syscall5(number, (long)(a), (long)(b), (long)(c), 0, 0)
#define MOUNT(s, t, fs, fl, d) syscall5(21, (long)(s), (long)(t), (long)(fs), (long)(fl), (long)(d))

typedef unsigned long long u64;
typedef long long s64;
typedef int s32;
typedef short s16;
typedef signed char s8;
typedef unsigned char u8;

struct ubi_attach_req {
	s32 ubi_num;
	s32 mtd_num;
	s32 vid_hdr_offset;
	s16 max_beb_per1024;
	s8 disable_fm;
	s8 need_resv_pool;
	s8 padding[8];
};

struct ubi_mkvol_req {
	s32 vol_id;
	s32 alignment;
	s64 bytes;
	s8 vol_type;
	u8 flags;
	s16 name_len;
	s8 padding2[4];
	char name[128];
} __attribute__((packed));

_Static_assert(sizeof(struct ubi_attach_req) == 24, "ubi_attach_req");
_Static_assert(sizeof(struct ubi_mkvol_req) == 152, "ubi_mkvol_req");

static unsigned char blk_buf[131072];

static unsigned slen(const char *s)
{
	unsigned n = 0;
	while (s[n]) ++n;
	return n;
}

static void msg(const char *s) { SYSCALL(4, 1, s, slen(s)); }

static void number(long v)
{
	static const unsigned p10[] = {1000000000U, 100000000U, 10000000U, 1000000U, 100000U, 10000U, 1000U, 100U, 10U, 1U};
	int started = 0;
	if (v < 0) { msg("-"); v = -v; }
	for (unsigned i = 0; i < 10; ++i) {
		char d = '0';
		while ((unsigned long)v >= p10[i]) { v -= p10[i]; d++; }
		if (d != '0' || started || i == 9) { SYSCALL(4, 1, &d, 1); started = 1; }
	}
}

static long read_text(const char *p, char *b, unsigned cap)
{
	long fd = SYSCALL(5, p, 0, 0), got = 0;
	unsigned tot = 0;
	if (fd < 0) return fd;
	while (tot < cap) {
		got = SYSCALL(3, fd, b + tot, cap - tot);
		if (got <= 0) break;
		tot += (unsigned)got;
	}
	SYSCALL(6, fd, 0, 0);
	return got < 0 ? got : (long)tot;
}

static int eq(const char *a, long an, const char *b)
{
	unsigned bn = slen(b);
	if (an != (long)bn) return 0;
	for (unsigned i = 0; i < bn; ++i)
		if (a[i] != b[i]) return 0;
	return 1;
}

static long parse_uint(const char *s, long n, unsigned long *out)
{
	unsigned long v = 0;
	if (n < 2 || s[n - 1] != '\n') return -1;
	for (long i = 0; i < n - 1; ++i) {
		if (s[i] < '0' || s[i] > '9') return -1;
		v = v * 10 + (unsigned)(s[i] - '0');
	}
	*out = v;
	return 0;
}

static long open_char_from_sysfs(const char *sys_dev, const char *node_path)
{
	char buf[32];
	long n = read_text(sys_dev, buf, sizeof(buf));
	unsigned long major = 0, minor = 0;
	long i = 0;
	if (n < 4) return -1;
	while (i < n && buf[i] >= '0' && buf[i] <= '9') major = major * 10 + (unsigned)(buf[i++] - '0');
	if (i >= n || buf[i++] != ':') return -1;
	while (i < n && buf[i] >= '0' && buf[i] <= '9') minor = minor * 10 + (unsigned)(buf[i++] - '0');
	if (i + 1 != n || buf[i] != '\n') return -1;
	unsigned dev = (unsigned)((minor & 255U) | (major << 8) | ((minor & ~255U) << 12));
	SYSCALL(10, node_path, 0, 0);
	long r = SYSCALL(14, node_path, 0020600, dev);
	if (r) return r;
	long fd = SYSCALL(5, node_path, 2, 0);
	SYSCALL(10, node_path, 0, 0);
	return fd;
}

static int run_format(void)
{
	char b[64];
	long n = read_text("/sys/class/mtd/mtd3/name", b, sizeof(b));
	if (!eq(b, n, "z500-data\n")) return 2;
	n = read_text("/sys/class/mtd/mtd3/size", b, sizeof(b));
	if (!eq(b, n, "62914560\n")) return 3;
	n = read_text("/sys/class/mtd/mtd3/flags", b, sizeof(b));
	if (!eq(b, n, "0x400\n")) return 4;

	long mfd = open_char_from_sysfs("/sys/class/mtd/mtd3/dev", "/tmp/.z5fmt-mtd3");
	if (mfd < 0) return 5;
	for (unsigned blk = 0; blk < 480U; ++blk) {
		long long ofs = (long long)blk * 131072LL;
		if (SYSCALL(54, mfd, 0x40084d0bU, &ofs) != 0) { SYSCALL(6, mfd, 0, 0); return 6; }
		unsigned tot = 0;
		while (tot < 131072U) {
			long got = SYSCALL(3, mfd, blk_buf + tot, 131072U - tot);
			if (got <= 0) { SYSCALL(6, mfd, 0, 0); return 7; }
			tot += (unsigned)got;
		}
		for (unsigned i = 0; i < 131072U; ++i) {
			if (blk_buf[i] != 0xff) { SYSCALL(6, mfd, 0, 0); return 8; }
		}
	}
	SYSCALL(6, mfd, 0, 0);
	msg("Z500_MTD3_SCAN_OK 480x128KiB_FF\n");

	long ctrl = open_char_from_sysfs("/sys/class/misc/ubi_ctrl/dev", "/tmp/.z5fmt-ctrl");
	if (ctrl < 0) return 9;
	struct ubi_attach_req att = {2, 3, 2048, 20, 1, 0, {0}};
	long rc = SYSCALL(54, ctrl, 0x40186f40U, &att);
	SYSCALL(6, ctrl, 0, 0);
	if (rc != 0) return 10;

	unsigned long avail = 0, leb = 0;
	n = read_text("/sys/class/ubi/ubi2/avail_eraseblocks", b, sizeof(b));
	if (parse_uint(b, n, &avail) || !avail) return 11;
	n = read_text("/sys/class/ubi/ubi2/eraseblock_size", b, sizeof(b));
	if (parse_uint(b, n, &leb) || !leb) return 12;

	long ufd = open_char_from_sysfs("/sys/class/ubi/ubi2/dev", "/tmp/.z5fmt-ubi2");
	if (ufd < 0) return 13;
	struct ubi_mkvol_req mv;
	for (unsigned i = 0; i < sizeof(mv); ++i) ((unsigned char *)&mv)[i] = 0;
	mv.vol_id = 0;
	mv.alignment = 1;
	mv.bytes = (s64)avail * (s64)leb;
	mv.vol_type = 3;
	mv.name_len = 9;
	const char vname[] = "z500-data";
	for (unsigned i = 0; i < 9; ++i) mv.name[i] = vname[i];
	rc = SYSCALL(54, ufd, 0x40986f00U, &mv);
	SYSCALL(6, ufd, 0, 0);
	if (rc != 0) return 14;

	long mk = SYSCALL(39, "/tmp/z5data", 0700, 0);
	if (mk && mk != -17) return 15;
	if (MOUNT("ubi2:z500-data", "/tmp/z5data", "ubifs", 1024, 0) != 0) return 16;

	msg("Z500_DATA_FORMATTED avail_ebs=");
	number((long)avail);
	msg(" leb=");
	number((long)leb);
	msg(" bytes=");
	number((long)(avail * leb));
	msg("\n");
	return 0;
}

void _start(void) __attribute__((noreturn));
void _start(void)
{
	int rc = run_format();
	if (rc) { msg("Z500_DATA_FORMAT_ERR rc="); number(rc); msg("\n"); }
	SYSCALL(1, rc, 0, 0);
	for (;;) {}
}
