/* SPDX-License-Identifier: MIT */
/* Quiesce SPI-NAND z500-data either from live mounted overlay root or Stage 2 /tmp/z5data. */
static long syscall5(long number, long a, long b, long c, long d, long e)
{
	register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
	register long r3 __asm__("r3") = d, r4 __asm__("r4") = e, r7 __asm__("r7") = number;
	__asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory", "cc");
	return r0;
}

#define SYSCALL(number, a, b, c) syscall5((number), (long)(a), (long)(b), (long)(c), 0, 0)
#define REMOUNT(source, target, kind) syscall5(21, (long)(source), (long)(target), (long)(kind), 1057, 0)

static unsigned length(const char *s)
{
	unsigned n = 0;
	while (s[n]) ++n;
	return n;
}

static int prefix(const char *b, const char *w, unsigned n)
{
	for (unsigned i = 0; i < n; ++i)
		if (b[i] != w[i]) return 0;
	return 1;
}

static int cstr_eq(const char *a, const char *b)
{
	unsigned la = length(a), lb = length(b);
	return la == lb && prefix(a, b, la);
}

static int contains(const char *b, unsigned n, const char *w)
{
	unsigned width = length(w);
	for (unsigned i = 0; i + width <= n; ++i)
		if (prefix(b + i, w, width)) return 1;
	return 0;
}

static long read_file(const char *name, char *data, unsigned cap)
{
	long fd = SYSCALL(5, name, 0, 0), got = 0;
	unsigned total = 0;
	if (fd < 0) return fd;
	while (total < cap) {
		got = SYSCALL(3, fd, data + total, cap - total);
		if (got <= 0) break;
		total += (unsigned)got;
	}
	long closed = SYSCALL(6, fd, 0, 0);
	return got < 0 ? got : closed ? closed : (long)total;
}

static int write_exact(const char *p, const char *data, unsigned n)
{
	long fd = SYSCALL(5, p, 1, 0);
	if (fd < 0) return 1;
	long sent = SYSCALL(4, fd, data, n);
	long cl = SYSCALL(6, fd, 0, 0);
	return sent != (long)n || cl;
}

static void msg(const char *s) { SYSCALL(4, 1, s, length(s)); }

static long open_char_from_sysfs(const char *sys_dev, const char *node_path)
{
	char buf[32];
	long n = read_file(sys_dev, buf, sizeof(buf));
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

static const char state_path[] = "/sys/bus/spi/devices/spi0.0/data_state";
static const char quiesce_path[] = "/sys/bus/spi/devices/spi0.0/data_quiesce";

static int quiesce_live(void)
{
	char state[512];
	long n = read_file(state_path, state, sizeof(state));
	if (n <= 0 || (unsigned long)n == sizeof(state)) return 2;
	if (contains(state, (unsigned)n, "\"active\":0,")) return 0;
	if (!contains(state, (unsigned)n, "\"writable\":1,") || !contains(state, (unsigned)n, "\"active\":1,"))
		return 3;
	SYSCALL(36, 0, 0, 0);
	if (REMOUNT("overlay", "/", "overlay")) return 5;
	if (REMOUNT("ubi0:z500-data", "/.z5-packages", "ubifs") &&
	    REMOUNT("ubi1:z500-data", "/.z5-packages", "ubifs"))
		return 6;
	if (write_exact(quiesce_path, "quiesce\n", 8)) return 7;
	n = read_file(state_path, state, sizeof(state));
	if (n <= 0 || (unsigned long)n == sizeof(state) ||
	    !contains(state, (unsigned)n, "\"active\":0,") || !contains(state, (unsigned)n, "\"quiesced\":1,") ||
	    !contains(state, (unsigned)n, "\"error\":0"))
		return 8;
	return 0;
}

static int quiesce_stage2(void)
{
	char state[512];
	SYSCALL(36, 0, 0, 0);
	if (SYSCALL(52, "/tmp/z5data", 0, 0)) return 11;
	long ctrl = open_char_from_sysfs("/sys/class/misc/ubi_ctrl/dev", "/tmp/.z5q-ctrl");
	if (ctrl < 0) return 12;
	int index = 0;
	long rc = SYSCALL(54, ctrl, 0x40046f41U, &index);
	SYSCALL(6, ctrl, 0, 0);
	if (rc != 0) return 13;
	if (write_exact(quiesce_path, "quiesce\n", 8)) return 7;
	long n = read_file(state_path, state, sizeof(state));
	if (n <= 0 || (unsigned long)n == sizeof(state) ||
	    !contains(state, (unsigned)n, "\"active\":0,") || !contains(state, (unsigned)n, "\"quiesced\":1,") ||
	    !contains(state, (unsigned)n, "\"error\":0"))
		return 8;
	return 0;
}

int z5_main(int argc, char **argv, char **env)
{
	(void)env;
	int rc;
	if (argc == 1)
		rc = quiesce_live();
	else if (argc == 2 && cstr_eq(argv[1], "--stage2"))
		rc = quiesce_stage2();
	else
		return 2;
	if (!rc)
		msg("Z500_DATA_QUIESCED\n");
	return rc;
}
