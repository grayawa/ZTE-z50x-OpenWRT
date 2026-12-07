/* SPDX-License-Identifier: MIT */
/* Remount root + z500-data read-only and quiesce SPI-NAND mtd3 for clean shutdown / slot2_commit. */
static long syscall5(long number, long a, long b, long c, long d, long e)
{
	register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
	register long r3 __asm__("r3") = d, r4 __asm__("r4") = e, r7 __asm__("r7") = number;
	__asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory", "cc");
	return r0;
}

#define SYSCALL(number, a, b, c) syscall5(number, (long)(a), (long)(b), (long)(c), 0, 0)
#define REMOUNT(source, target, kind) syscall5(21, (long)(source), (long)(target), (long)(kind), 1057, 0)

static unsigned length(const char *s)
{
	unsigned n = 0;
	while (s[n])
		++n;
	return n;
}

static int prefix(const char *b, const char *w, unsigned n)
{
	for (unsigned i = 0; i < n; ++i)
		if (b[i] != w[i])
			return 0;
	return 1;
}

static int contains(const char *b, unsigned n, const char *w)
{
	unsigned width = length(w);
	for (unsigned i = 0; i + width <= n; ++i)
		if (prefix(b + i, w, width))
			return 1;
	return 0;
}

static long read_file(const char *name, char *data, unsigned cap)
{
	long fd = SYSCALL(5, name, 0, 0), got = 0;
	unsigned total = 0;
	if (fd < 0)
		return fd;
	while (total < cap) {
		got = SYSCALL(3, fd, data + total, cap - total);
		if (got <= 0)
			break;
		total += got;
	}
	long closed = SYSCALL(6, fd, 0, 0);
	return got < 0 ? got : closed ? closed : (long)total;
}

static int write_exact(const char *p, const char *data, unsigned n)
{
	long fd = SYSCALL(5, p, 1, 0);
	if (fd < 0)
		return 1;
	long sent = SYSCALL(4, fd, data, n);
	long cl = SYSCALL(6, fd, 0, 0);
	return sent != (long)n || cl;
}

static void msg(const char *s)
{
	SYSCALL(4, 1, s, length(s));
}

static const char state_path[] = "/sys/bus/spi/devices/spi0.0/data_state";
static const char quiesce_path[] = "/sys/bus/spi/devices/spi0.0/data_quiesce";

static int quiesce_data(void)
{
	char state[512];
	long n = read_file(state_path, state, sizeof(state));
	if (n <= 0 || (unsigned long)n == sizeof(state))
		return 2;
	if (contains(state, n, "\"active\":0,"))
		return 0;
	if (!contains(state, n, "\"writable\":1,") || !contains(state, n, "\"active\":1,"))
		return 3;
	SYSCALL(36, 0, 0, 0);
	if (REMOUNT("overlay", "/", "overlay"))
		return 5;
	if (REMOUNT("ubi1:z500-data", "/.z5-packages", "ubifs"))
		return 6;
	if (write_exact(quiesce_path, "quiesce\n", 8))
		return 7;
	n = read_file(state_path, state, sizeof(state));
	if (n <= 0 || (unsigned long)n == sizeof(state) ||
	    !contains(state, n, "\"active\":0,") || !contains(state, n, "\"quiesced\":1,") ||
	    !contains(state, n, "\"error\":0"))
		return 8;
	return 0;
}

void _start(void) __attribute__((noreturn));
void _start(void)
{
	int rc = quiesce_data();
	if (!rc)
		msg("Z500_DATA_QUIESCED\n");
	SYSCALL(1, rc, 0, 0);
	for (;;) {}
}
