/* SPDX-License-Identifier: MIT */
/* Dynamically locate z500-data MTD, verify/skip bad blocks, format ubi0:z500-data, and mount /tmp/z5data. */
static long syscall5(long number, long a, long b, long c, long d, long e)
{
	register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
	register long r3 __asm__("r3") = d, r4 __asm__("r4") = e, r7 __asm__("r7") = number;
	__asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory", "cc");
	return r0;
}

#define SYSCALL(number, a, b, c) syscall5((number), (long)(a), (long)(b), (long)(c), 0, 0)
#define MOUNT(s, t, fs, fl, d) syscall5(21, (long)(s), (long)(t), (long)(fs), (long)(fl), (long)(d))

typedef unsigned long long u64;
typedef long long s64;
typedef int s32;
typedef unsigned int u32;
typedef short s16;
typedef signed char s8;
typedef unsigned char u8;

struct ubi_attach_req {
	s32 ubi_num, mtd_num, vid_hdr_offset;
	s16 max_beb_per1024;
	s8 disable_fm, need_resv_pool, padding[8];
};

struct ubi_mkvol_req {
	s32 vol_id, alignment;
	s64 bytes;
	s8 vol_type;
	u8 flags;
	s16 name_len;
	s8 padding2[4];
	char name[128];
} __attribute__((packed));

struct erase_info_user {
	u32 start, length;
};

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

static int cstr_eq(const char *a, const char *b)
{
	return eq(a, (long)slen(a), b);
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

static void fmt_mtd_path(int idx, const char *suffix, char *out)
{
	const char *pfx = "/sys/class/mtd/mtd";
	char *p = out;
	for (unsigned i = 0; pfx[i]; ++i) *p++ = pfx[i];
	if (idx >= 10) { *p++ = '1'; *p++ = '0' + (idx - 10); }
	else *p++ = '0' + idx;
	for (unsigned i = 0; suffix[i]; ++i) *p++ = suffix[i];
	*p = 0;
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

static int run_format(int force_erase)
{
	char b[64], p[64];
	int data_mtd = -1;
	for (int idx = 0; idx < 16; ++idx) {
		fmt_mtd_path(idx, "/name", p);
		long n = read_text(p, b, sizeof(b));
		if (eq(b, n, "z500-data\n")) {
			data_mtd = idx;
			break;
		}
	}
	if (data_mtd < 0) return 2;

	fmt_mtd_path(data_mtd, "/size", p);
	long n = read_text(p, b, sizeof(b));
	if (!eq(b, n, "62914560\n")) return 3;

	fmt_mtd_path(data_mtd, "/flags", p);
	n = read_text(p, b, sizeof(b));
	if (!eq(b, n, "0x400\n")) return 4;

	fmt_mtd_path(data_mtd, "/dev", p);
	long mfd = open_char_from_sysfs(p, "/tmp/.z5fmt-data");
	if (mfd < 0) return 5;

	unsigned bad_count = 0, erased_count = 0;
	for (unsigned blk = 0; blk < 480U; ++blk) {
		long long ofs = (long long)blk * 131072LL;
		long isbad = SYSCALL(54, mfd, 0x40084d0bU, &ofs);
		if (isbad < 0) { SYSCALL(6, mfd, 0, 0); return 6; }
		if (isbad > 0) {
			if (++bad_count > 16U) { SYSCALL(6, mfd, 0, 0); return 16; }
			continue;
		}
		if (SYSCALL(19, mfd, (long)(blk * 131072U), 0) < 0) { SYSCALL(6, mfd, 0, 0); return 7; }
		unsigned tot = 0;
		while (tot < 131072U) {
			long got = SYSCALL(3, mfd, blk_buf + tot, 131072U - tot);
			if (got <= 0) { SYSCALL(6, mfd, 0, 0); return 7; }
			tot += (unsigned)got;
		}
		int dirty = 0;
		for (unsigned i = 0; i < 131072U; ++i) {
			if (blk_buf[i] != 0xff) { dirty = 1; break; }
		}
		if (dirty) {
			if (!force_erase) { SYSCALL(6, mfd, 0, 0); return 8; }
			struct erase_info_user eu = { blk * 131072U, 131072U };
			if (SYSCALL(54, mfd, 0x40084d02U, &eu) != 0) { SYSCALL(6, mfd, 0, 0); return 17; }
			erased_count++;
		}
	}
	SYSCALL(6, mfd, 0, 0);
	msg("Z500_DATA_SCAN_OK bad=");
	number((long)bad_count);
	msg(" erased=");
	number((long)erased_count);
	msg("\n");

	long ctrl = open_char_from_sysfs("/sys/class/misc/ubi_ctrl/dev", "/tmp/.z5fmt-ctrl");
	if (ctrl < 0) return 9;
	struct ubi_attach_req att = {0, data_mtd, 2048, 20, 1, 0, {0}};
	long rc = SYSCALL(54, ctrl, 0x40186f40U, &att);
	SYSCALL(6, ctrl, 0, 0);
	if (rc != 0) return 10;

	unsigned long avail = 0, leb = 0;
	n = read_text("/sys/class/ubi/ubi0/avail_eraseblocks", b, sizeof(b));
	if (parse_uint(b, n, &avail) || !avail) return 11;
	n = read_text("/sys/class/ubi/ubi0/eraseblock_size", b, sizeof(b));
	if (parse_uint(b, n, &leb) || !leb) return 12;

	long ufd = open_char_from_sysfs("/sys/class/ubi/ubi0/dev", "/tmp/.z5fmt-ubi0");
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

	long mk = SYSCALL(39, "/tmp/z5data", 0755, 0);
	if (mk && mk != -17) return 15;
	if (MOUNT("ubi0:z500-data", "/tmp/z5data", "ubifs", 1024, 0) != 0) return 18;
	SYSCALL(39, "/tmp/z5data/rootfs_data", 0755, 0);
	SYSCALL(39, "/tmp/z5data/rootfs_data/upper", 0755, 0);
	SYSCALL(39, "/tmp/z5data/rootfs_data/work", 0755, 0);

	msg("Z500_DATA_FORMATTED mtd=");
	number((long)data_mtd);
	msg(" bad=");
	number((long)bad_count);
	msg(" avail_ebs=");
	number((long)avail);
	msg(" leb=");
	number((long)leb);
	msg(" bytes=");
	number((long)(avail * leb));
	msg("\n");
	return 0;
}

int z5_main(int argc, char **argv, char **env)
{
	(void)env;
	int force = (argc == 2 && cstr_eq(argv[1], "--force-erase"));
	if (argc > 2 || (argc == 2 && !force)) {
		msg("Usage: z500-data-format-universal [--force-erase]\n");
		return 2;
	}
	int rc = run_format(force);
	if (rc) {
		msg("Z500_DATA_FORMAT_ERR rc=");
		number(rc);
		msg("\n");
	}
	return rc;
}
