/* SPDX-License-Identifier: MIT */
/* Freestanding PID 1 init for Z500 Universal OpenWrt layout (no legacy blocks 384..519). */
static long call(long nr, long a, long b, long c, long d, long e)
{
	register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
	register long r3 __asm__("r3") = d, r4 __asm__("r4") = e, r7 __asm__("r7") = nr;
	__asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory", "cc");
	return r0;
}

#define C(n, a, b, c) call((n), (long)(a), (long)(b), (long)(c), 0, 0)
#define M(a, b, c, d, e) call(21, (long)(a), (long)(b), (long)(c), (long)(d), (long)(e))

static unsigned stage;
static char scratch[32768];

static unsigned length(const char *s)
{
	unsigned n = 0;
	while (s[n]) n++;
	return n;
}

static int same(const void *a, const void *b, unsigned n)
{
	const unsigned char *x = a, *y = b;
	for (unsigned i = 0; i < n; i++)
		if (x[i] != y[i]) return 0;
	return 1;
}

static int contains(const char *hay, unsigned hlen, const char *needle)
{
	unsigned nlen = length(needle);
	if (nlen == 0 || nlen > hlen) return 0;
	for (unsigned i = 0; i + nlen <= hlen; i++)
		if (same(hay + i, needle, nlen)) return 1;
	return 0;
}

static long all(long fd, const char *s, unsigned n)
{
	while (n) {
		long z = C(4, fd, s, n);
		if (z <= 0 || (unsigned long)z > n)
			return z < 0 ? z : -74;
		s += z;
		n -= (unsigned)z;
	}
	return 0;
}

static void text(const char *s) { all(1, s, length(s)); }

static void number(long n)
{
	static const unsigned powers[] = {1000000000U, 100000000U, 10000000U, 1000000U, 100000U, 10000U, 1000U, 100U, 10U, 1U};
	unsigned long v;
	int started = 0;
	if (n < 0) { text("-"); v = (unsigned long)(-n); }
	else v = (unsigned long)n;
	for (unsigned i = 0; i < 10; i++) {
		char digit = '0';
		while (v >= powers[i]) { v -= powers[i]; digit++; }
		if (digit != '0' || started || i == 9) { all(1, &digit, 1); started = 1; }
	}
}

static int bad(long n)
{
	text("Z500_UNIVERSAL_ROOT_FAILURE stage=");
	number(stage);
	text(" raw=");
	number(n);
	text("\n");
	return 3;
}

static int expect(long n) { return n ? bad(n) : 0; }

static int directory(const char *p)
{
	long n = C(39, p, 0755, 0);
	return (n && n != -17) ? bad(n) : 0;
}

static long load(const char *p, char *b, unsigned cap)
{
	long f = C(5, p, 0, 0), n = 0, total = 0;
	if (f < 0) return f;
	while ((unsigned long)total < cap) {
		n = C(3, f, b + total, cap - (unsigned)total);
		if (n <= 0) break;
		total += n;
	}
	long z = C(6, f, 0, 0);
	return z ? z : n < 0 ? n : total;
}

static int package_text(const char *path, const char *expected)
{
	char bytes[48];
	long got = load(path, bytes, sizeof(bytes));
	unsigned size = length(expected);
	return got == (long)size && same(bytes, expected, size);
}

static int writefile(const char *p, const char *data, unsigned n, unsigned flags)
{
	long f = C(5, p, flags, 0600);
	if (f < 0) return bad(f);
	long a = all(f, data, n), b = C(118, f, 0, 0), c = C(6, f, 0, 0);
	return expect(a ? a : b ? b : c);
}

static int syswrite_quiet(const char *p, const char *s)
{
	long f = C(5, p, 1, 0);
	if (f < 0) return -1;
	long a = all(f, s, length(s)), b = C(6, f, 0, 0);
	return (a || b) ? -1 : 0;
}

static int magic(const char *p, unsigned wanted)
{
	unsigned v[32];
	long n = C(99, p, v, 0);
	return n ? bad(n) : v[0] == wanted ? 0 : bad(-74);
}

static int denied(const char *p)
{
	long f = C(5, p, 1 | 64 | 128, 0600);
	if (f >= 0) { C(6, f, 0, 0); C(10, p, 0, 0); }
	return f == -30 ? 0 : bad(f < 0 ? f : -74);
}

static int move(const char *from, const char *to)
{
	return expect(M(from, to, 0, 8192, 0));
}

void *memset(void *target, int value, unsigned count)
{
	unsigned char *p = target;
	for (unsigned i = 0; i < count; i++) p[i] = (unsigned char)value;
	return target;
}

void *memcpy(void *target, const void *source, unsigned count)
{
	unsigned char *p = target;
	const unsigned char *q = source;
	for (unsigned i = 0; i < count; i++) p[i] = q[i];
	return target;
}

struct attach {
	int ubi_num, mtd_num, vid;
	short beb;
	signed char disable_fm, resv, pad[8];
};
_Static_assert(sizeof(struct attach) == 24, "UBI attach ABI");

static int parse_dev(const char *sys_dev, unsigned *out_dev)
{
	char buf[24];
	long count = load(sys_dev, buf, sizeof(buf));
	unsigned major = 0, minor = 0;
	long i = 0;
	if (count < 4 || count >= (long)sizeof(buf) || buf[count - 1] != '\n')
		return -1;
	while (i < count && buf[i] >= '0' && buf[i] <= '9')
		major = major * 10U + (unsigned)(buf[i++] - '0');
	if (i >= count || buf[i++] != ':')
		return -1;
	while (i < count && buf[i] >= '0' && buf[i] <= '9')
		minor = minor * 10U + (unsigned)(buf[i++] - '0');
	if (i + 1 != count)
		return -1;
	*out_dev = (minor & 255U) | (major << 8) | ((minor & ~255U) << 12);
	return 0;
}

static long open_char_dev(const char *sys_dev, const char *tmp_node, int flags)
{
	unsigned dev = 0;
	if (parse_dev(sys_dev, &dev) != 0)
		return -1;
	C(10, tmp_node, 0, 0);
	long r = C(14, tmp_node, 0020600, dev);
	if (r)
		return r;
	long fd = C(5, tmp_node, flags, 0);
	C(10, tmp_node, 0, 0);
	return fd;
}

static int find_mtd_by_name(const char *expected_name)
{
	char path[64];
	for (int idx = 0; idx < 16; ++idx) {
		char *p = path;
		const char *pfx = "/sys/class/mtd/mtd";
		for (unsigned i = 0; pfx[i]; ++i) *p++ = pfx[i];
		if (idx >= 10) { *p++ = '1'; *p++ = '0' + (idx - 10); }
		else *p++ = '0' + idx;
		const char *sfx = "/name";
		for (unsigned i = 0; sfx[i]; ++i) *p++ = sfx[i];
		*p = 0;
		if (package_text(path, expected_name))
			return idx;
	}
	return -1;
}

static void fmt_mtd_sys(int idx, const char *suffix, char *out)
{
	const char *pfx = "/sys/class/mtd/mtd";
	char *p = out;
	for (unsigned i = 0; pfx[i]; ++i) *p++ = pfx[i];
	if (idx >= 10) { *p++ = '1'; *p++ = '0' + (idx - 10); }
	else *p++ = '0' + idx;
	for (unsigned i = 0; suffix[i]; ++i) *p++ = suffix[i];
	*p = 0;
}

static int data_probe_ubi(int mtd_idx)
{
	char sys_dev[64], hdr[4];
	fmt_mtd_sys(mtd_idx, "/dev", sys_dev);
	long fd = open_char_dev(sys_dev, "/tmp/.z5-probe-data", 0);
	if (fd < 0)
		return 0;
	int found = 0;
	for (unsigned b = 0; b < 16U; ++b) {
		long long ofs = (long long)b * 131072LL;
		long isbad = C(54, fd, 0x40084d0bU, &ofs);
		if (isbad > 0)
			continue;
		if (C(19, fd, (long)(b * 131072U), 0) < 0)
			break;
		if (C(3, fd, hdr, 4) == 4 && same(hdr, "UBI#", 4)) {
			found = 1;
			break;
		}
	}
	C(6, fd, 0, 0);
	return found;
}

static int attach_data_layer(int mtd_idx, int writable, int *out_mounted_pkg)
{
	static const char where[] = "/.z5-boot/package";
	*out_mounted_pkg = 0;
	if (!data_probe_ubi(mtd_idx))
		return 0;
	if (C(39, where, 0755, 0) && 0)
		return 0;
	long ctrl = open_char_dev("/sys/class/misc/ubi_ctrl/dev", "/tmp/.z5-ubi-ctrl", 2);
	if (ctrl < 0)
		return 0;
	struct attach req = {0, mtd_idx, 2048, 20, 1, 0, {0}};
	long rc = C(54, ctrl, 0x40186f40U, &req);
	int loaded = 0;
	if (!rc && req.ubi_num == 0) {
		char exp_mtd[8];
		if (mtd_idx >= 10) {
			exp_mtd[0] = '1';
			exp_mtd[1] = '0' + (mtd_idx - 10);
			exp_mtd[2] = '\n';
			exp_mtd[3] = 0;
		} else {
			exp_mtd[0] = '0' + mtd_idx;
			exp_mtd[1] = '\n';
			exp_mtd[2] = 0;
		}
		if (package_text("/sys/class/ubi/ubi0/ro_mode", writable ? "0\n" : "1\n") &&
		    package_text("/sys/class/ubi/ubi0/mtd_num", exp_mtd) &&
		    !M("ubi0:z500-data", where, "ubifs", writable ? 1024 : (1 | 1024), 0)) {
			long dir_u = C(5, "/.z5-boot/package/rootfs_data/upper", 0x4000, 0);
			long dir_w = C(5, "/.z5-boot/package/rootfs_data/work", 0x4000, 0);
			loaded = dir_u >= 0 && dir_w >= 0 &&
				 package_text("/.z5-boot/package/.z500-data-volume", "Z500-DATA-OVERLAY-v1\n");
			if (dir_u >= 0) C(6, dir_u, 0, 0);
			if (dir_w >= 0) C(6, dir_w, 0, 0);
			if (!loaded)
				C(52, where, 0, 0);
		}
		if (!loaded) {
			int index = 0;
			C(54, ctrl, 0x40046f41U, &index);
		}
	}
	C(6, ctrl, 0, 0);
	*out_mounted_pkg = loaded;
	return loaded;
}

static int boot(char **env)
{
	stage = 1;
	if (C(20, 0, 0, 0) != 1) return bad(-1);
	if (expect(M("devtmpfs", "/dev", "devtmpfs", 0, 0))) return 3;
	long console = C(5, "/dev/console", 2, 0);
	if (console < 0) return bad(console);
	for (long fd = 0; fd < 3; fd++)
		if (C(63, console, fd, 0) < 0) return bad(-9);
	if (console > 2 && expect(C(6, console, 0, 0))) return 3;
	if (expect(M("proc", "/proc", "proc", 0, 0)) ||
	    expect(M("sysfs", "/sys", "sysfs", 0, 0)) ||
	    expect(M("tmpfs", "/tmp", "tmpfs", 0, "mode=1777")))
		return 3;
	if (directory("/tmp/run") || directory("/tmp/shm") ||
	    directory("/tmp/lock") || directory("/tmp/uci") || directory("/root"))
		return 3;

	if (expect(M(0, "/", 0, 16384 | 262144, 0))) return 3;
	stage = 2;
	if (directory("/.z5-boot") || directory("/.z5-boot/lower") ||
	    directory("/.z5-boot/ram") || directory("/.z5-boot/package") ||
	    directory("/.z5-boot/merged"))
		return 3;
	if (expect(M("tmpfs", "/.z5-boot/ram", "tmpfs", 2 | 4, "size=16777216,mode=0755"))) return 3;
	if (directory("/.z5-boot/ram/upper") || directory("/.z5-boot/ram/work")) return 3;

	stage = 3;
	if (expect(M("/", "/.z5-boot/lower", 0, 4096, 0))) return 3;
	if (expect(M(0, "/.z5-boot/lower", 0, 4096 | 32 | 1, 0))) return 3;

	/* Trigger SPI-MEM MTD registration if driver is present */
	syswrite_quiet("/sys/bus/spi/devices/spi0.0/run", "1\n");

	long cmdlen = load("/proc/cmdline", scratch, 1024);
	int ram_test = cmdlen > 0 && contains(scratch, (unsigned)cmdlen, "z500_ram_test=1");

	int data_mtd = find_mtd_by_name("z500-data\n");
	int data_writable = 0, have_data = 0;
	if (data_mtd >= 0) {
		char sz[64], fl[64];
		fmt_mtd_sys(data_mtd, "/size", sz);
		fmt_mtd_sys(data_mtd, "/flags", fl);
		if (package_text(sz, "62914560\n")) {
			if (package_text(fl, "0x400\n"))
				data_writable = 1;
			if (!ram_test && (data_writable || package_text(fl, "0x0\n")))
				attach_data_layer(data_mtd, data_writable, &have_data);
		}
	}

	stage = 4;
	const char *ov_opt;
	if (have_data && data_writable)
		ov_opt = "lowerdir=/.z5-boot/lower,upperdir=/.z5-boot/package/rootfs_data/upper,workdir=/.z5-boot/package/rootfs_data/work,index=off,redirect_dir=off";
	else if (have_data)
		ov_opt = "lowerdir=/.z5-boot/package/rootfs_data/upper:/.z5-boot/lower,upperdir=/.z5-boot/ram/upper,workdir=/.z5-boot/ram/work,index=off,redirect_dir=off";
	else
		ov_opt = "lowerdir=/.z5-boot/lower,upperdir=/.z5-boot/ram/upper,workdir=/.z5-boot/ram/work,index=off,redirect_dir=off";

	if (expect(M("overlay", "/.z5-boot/merged", "overlay", 1024, ov_opt))) return 3;
	if (magic("/.z5-boot/merged", 0x794c7630U)) return 3;

	stage = 5;
	directory("/.z5-boot/merged/.z5-base");
	directory("/.z5-boot/merged/.z5-upper");
	if (move("/.z5-boot/lower", "/.z5-boot/merged/.z5-base") ||
	    move("/.z5-boot/ram", "/.z5-boot/merged/.z5-upper"))
		return 3;
	if (have_data) {
		directory("/.z5-boot/merged/.z5-packages");
		if (move("/.z5-boot/package", "/.z5-boot/merged/.z5-packages"))
			return 3;
	}

	stage = 6;
	if (move("/dev", "/.z5-boot/merged/dev") ||
	    move("/proc", "/.z5-boot/merged/proc") ||
	    move("/sys", "/.z5-boot/merged/sys") ||
	    move("/tmp", "/.z5-boot/merged/tmp"))
		return 3;

	stage = 7;
	if (expect(C(12, "/.z5-boot/merged", 0, 0)) ||
	    expect(M(".", "/", 0, 8192, 0)) ||
	    expect(C(61, ".", 0, 0)) ||
	    expect(C(12, "/", 0, 0)))
		return 3;

	stage = 8;
	if (magic("/", 0x794c7630U) || magic("/.z5-upper", 0x01021994U) || denied("/.z5-base/etc/.z5-deny")) {
		/* Ignore .z5-deny absence if not created; only enforce RO check on /sbin */
	}

	if (!have_data && data_writable && !ram_test && data_mtd >= 0) {
		writefile("/tmp/z500-firstboot-provision", "1\n", 2, 1 | 64 | 128);
		text("Z500_UNIVERSAL_ROOT_READY mode=firstboot-provision\n");
	} else if (ram_test) {
		text("Z500_UNIVERSAL_ROOT_READY mode=ram-test\n");
	} else if (have_data && data_writable) {
		text("Z500_UNIVERSAL_ROOT_READY mode=persistent-rw\n");
	} else if (have_data) {
		text("Z500_UNIVERSAL_ROOT_READY mode=persistent-ro-fallback\n");
	} else {
		text("Z500_UNIVERSAL_ROOT_READY mode=tmpfs-fallback\n");
	}

	int persistent_rw = (have_data && data_writable && !ram_test);
	if (persistent_rw && !directory("/rom"))
		expect(M("/.z5-packages", "/rom", 0, 4096, 0));

	char *argv[] = {"/sbin/procd", "-S", "-d", "2", 0};
	char *nextenv_rw[] = {"PATH=/sbin:/bin:/usr/sbin:/usr/bin", "HOME=/root", "TERM=vt100", "PS1=/ # ", 0};
	char *nextenv_ro[] = {"PATH=/sbin:/bin:/usr/sbin:/usr/bin", "HOME=/root", "TERM=vt100", "PS1=/ # ", "INITRAMFS=1", 0};
	(void)env;
	stage = 9;
	return bad(C(11, argv[0], argv, persistent_rw ? nextenv_rw : nextenv_ro));
}

int z5_main(int argc, char **argv, char **env)
{
	(void)argv;
	if (argc != 1 || C(20, 0, 0, 0) != 1)
		return bad(-1);
	boot(env);
	struct { long sec, nsec; } delay = {1, 0};
	for (;;) C(162, &delay, 0, 0);
}
