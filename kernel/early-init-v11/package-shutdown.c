/* SPDX-License-Identifier: MIT */
/* Unified shutdown hook: cleanly closes z500-packages journal or quiesces z500-data. */
static long syscall5(long number, long a, long b, long c, long d, long e)
{
	register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
	register long r3 __asm__("r3") = d, r4 __asm__("r4") = e, r7 __asm__("r7") = number;
	__asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory", "cc");
	return r0;
}

#define SYSCALL(number, a, b, c) syscall5(number, (long)(a), (long)(b), (long)(c), 0, 0)
#define REMOUNT(source, target, kind) syscall5(21, (long)(source), (long)(target), (long)(kind), 1057, 0)

static const char state_path[] = "/sys/bus/spi/devices/spi0.0/package_state";
static const char token_path[] = "/sys/bus/spi/devices/spi0.0/of_node/zte,package-rw-boot-token";
static const char close_path[] = "/sys/bus/spi/devices/spi0.0/package_close";
static const char dstate_path[] = "/sys/bus/spi/devices/spi0.0/data_state";
static const char dquiesce_path[] = "/sys/bus/spi/devices/spi0.0/data_quiesce";
static const char dm_mtd_path[] = "/sys/class/ubi/ubi1/mtd_num";

static unsigned length(const char *text)
{
	unsigned n = 0;
	while (text[n])
		++n;
	return n;
}

static int prefix(const char *bytes, const char *wanted, unsigned n)
{
	for (unsigned i = 0; i < n; ++i)
		if (bytes[i] != wanted[i])
			return 0;
	return 1;
}

static int contains(const char *bytes, unsigned n, const char *wanted)
{
	unsigned width = length(wanted);
	for (unsigned i = 0; i + width <= n; ++i)
		if (prefix(bytes + i, wanted, width))
			return 1;
	return 0;
}

static long read_file(const char *name, char *data, unsigned capacity)
{
	long fd = SYSCALL(5, name, 0, 0), got = 0;
	unsigned total = 0;
	if (fd < 0)
		return fd;
	while (total < capacity) {
		got = SYSCALL(3, fd, data + total, capacity - total);
		if (got <= 0)
			break;
		total += got;
	}
	long closed = SYSCALL(6, fd, 0, 0);
	return got < 0 ? got : closed ? closed : (long)total;
}

static int token_ok(char *token, long size)
{
	if (size != 33 || token[32])
		return 0;
	for (unsigned i = 0; i < 32; ++i)
		if (!((token[i] >= '0' && token[i] <= '9') || (token[i] >= 'a' && token[i] <= 'f')))
			return 0;
	token[32] = '\n';
	return 1;
}

static void msg(const char *text)
{
	SYSCALL(4, 1, text, length(text));
}

static int quiesce_data_if_active(void)
{
	char state[512], mtdnum[16];
	long m = read_file(dm_mtd_path, mtdnum, sizeof(mtdnum));
	if (m != 2 || !prefix(mtdnum, "3\n", 2))
		return -1;
	long n = read_file(dstate_path, state, sizeof(state));
	if (n <= 0 || (unsigned long)n == sizeof(state))
		return 11;
	if (contains(state, n, "\"active\":0,")) {
		msg("Z500_DATA_QUIESCED\n");
		return 0;
	}
	SYSCALL(36, 0, 0, 0);
	if (REMOUNT("overlay", "/", "overlay"))
		return 12;
	if (REMOUNT("ubi1:z500-data", "/.z5-packages", "ubifs"))
		return 13;
	long fd = SYSCALL(5, dquiesce_path, 1, 0);
	if (fd < 0)
		return 14;
	long sent = SYSCALL(4, fd, "quiesce\n", 8);
	if (SYSCALL(6, fd, 0, 0) || sent != 8)
		return 15;
	n = read_file(dstate_path, state, sizeof(state));
	if (n <= 0 || !contains(state, n, "\"active\":0,") || !contains(state, n, "\"quiesced\":1,"))
		return 16;
	msg("Z500_DATA_QUIESCED\n");
	return 0;
}

static int seal(void)
{
	int d = quiesce_data_if_active();
	if (d >= 0)
		return d;
	static const char active[] = "{\"opened\":1,\"active\":1,\"closed\":0,\"users\":1,";
	static const char closed[] = "{\"opened\":1,\"active\":0,\"closed\":1,";
	char state[512], token[34];
	long n = read_file(state_path, state, sizeof(state));
	if (n == -2)
		return 0;
	if (n <= 0 || (unsigned long)n == sizeof(state))
		return 2;
	if (contains(state, n, "\"active\":0,"))
		return 0;
	if ((unsigned long)n < sizeof(active) - 1 || !prefix(state, active, sizeof(active) - 1))
		return 3;
	if (!token_ok(token, read_file(token_path, token, sizeof(token))))
		return 4;
	SYSCALL(36, 0, 0, 0);
	if (REMOUNT("overlay", "/", "overlay"))
		return 5;
	if (REMOUNT("ubi1:z500-packages", "/.z5-packages", "ubifs"))
		return 6;
	long fd = SYSCALL(5, close_path, 1, 0);
	if (fd < 0)
		return 7;
	long sent = SYSCALL(4, fd, token, 33);
	if (SYSCALL(6, fd, 0, 0) || sent != 33)
		return 8;
	n = read_file(state_path, state, sizeof(state));
	if (n < (long)sizeof(closed) || (unsigned long)n == sizeof(state) || !prefix(state, closed, sizeof(closed) - 1) ||
	    !contains(state, n, "\"journal_sealed\":1,") || !contains(state, n, "\"error\":0,"))
		return 9;
	msg("Z500_PACKAGE_SHUTDOWN_SEALED\n");
	return 0;
}

void _start(void) __attribute__((noreturn));
void _start(void)
{
	int rc = seal();
	SYSCALL(1, rc, 0, 0);
	for (;;) {}
}
