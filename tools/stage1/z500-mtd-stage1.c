/* SPDX-License-Identifier: MIT */
/*
 * Freestanding ARM Stage-1 SPI-NAND flasher & verifier for ZTE ZXHN Z500.
 * Zero libc dependency for stock Linux 4.1.25 (/dev/mtd0); compile with
 * -DZ5_MOCK_MTD on Linux hosts for offline unit/regression tests.
 */
#include <stddef.h>
#include <stdint.h>

#ifdef Z5_MOCK_MTD
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#else
static long syscall5(long number, long a, long b, long c, long d, long e)
{
	register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
	register long r3 __asm__("r3") = d, r4 __asm__("r4") = e, r7 __asm__("r7") = number;
	__asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r7) : "memory", "cc");
	return r0;
}

#define SYS_EXIT 1
#define SYS_READ 3
#define SYS_WRITE 4
#define SYS_OPEN 5
#define SYS_CLOSE 6
#define SYS_UNLINK 10
#define SYS_LSEEK 19
#define SYS_IOCTL 54
#define SYS_FSYNC 118

void *memset(void *dst, int val, size_t n)
{
	unsigned char *p = dst;
	for (size_t i = 0; i < n; ++i) p[i] = (unsigned char)val;
	return dst;
}

void *memcpy(void *dst, const void *src, size_t n)
{
	unsigned char *p = dst;
	const unsigned char *q = src;
	for (size_t i = 0; i < n; ++i) p[i] = q[i];
	return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
	const unsigned char *x = a, *y = b;
	for (size_t i = 0; i < n; ++i) {
		if (x[i] != y[i])
			return (int)x[i] - (int)y[i];
	}
	return 0;
}
#endif

#include "../kernel/spi-mem-universal/z500_slot2_layout.h"

#define Z5_NAND_TOTAL_BYTES 134217728U
#define Z5_NAND_TOTAL_BLOCKS 1024U
#define Z5_MTD_MEMGETINFO 0x80204d01U
#define Z5_MTD_MEMERASE 0x40084d02U
#define Z5_MTD_MEMGETBADBLOCK 0x40084d0bU

struct z5_mtd_info_user {
	uint8_t type;
	uint8_t pad[3];
	uint32_t flags;
	uint32_t size;
	uint32_t erasesize;
	uint32_t writesize;
	uint32_t oobsize;
	uint64_t padding;
};

struct z5_erase_info_user {
	uint32_t start;
	uint32_t length;
};

static size_t slen(const char *s)
{
	size_t n = 0;
	while (s[n]) ++n;
	return n;
}

static int cstr_eq(const char *a, const char *b)
{
	size_t la = slen(a), lb = slen(b);
	return la == lb && memcmp(a, b, la) == 0;
}

static long low_open(const char *path, int flags, int mode)
{
#ifdef Z5_MOCK_MTD
	int fd = open(path, flags, mode);
	return fd < 0 ? -errno : fd;
#else
	return syscall5(SYS_OPEN, (long)path, flags, mode, 0, 0);
#endif
}

static long low_close(long fd)
{
#ifdef Z5_MOCK_MTD
	return close((int)fd) < 0 ? -errno : 0;
#else
	return syscall5(SYS_CLOSE, fd, 0, 0, 0, 0);
#endif
}

static long low_read(long fd, void *buf, size_t n)
{
#ifdef Z5_MOCK_MTD
	ssize_t r = read((int)fd, buf, n);
	return r < 0 ? -errno : r;
#else
	return syscall5(SYS_READ, fd, (long)buf, (long)n, 0, 0);
#endif
}

static long low_write(long fd, const void *buf, size_t n)
{
#ifdef Z5_MOCK_MTD
	ssize_t w = write((int)fd, buf, n);
	return w < 0 ? -errno : w;
#else
	return syscall5(SYS_WRITE, fd, (long)buf, (long)n, 0, 0);
#endif
}

static long low_lseek(long fd, uint32_t ofs)
{
#ifdef Z5_MOCK_MTD
	off_t r = lseek((int)fd, (off_t)ofs, SEEK_SET);
	return r < 0 ? -errno : (long)r;
#else
	return syscall5(SYS_LSEEK, fd, (long)ofs, 0, 0, 0);
#endif
}

static long low_fsync(long fd)
{
#ifdef Z5_MOCK_MTD
	return fsync((int)fd) < 0 ? -errno : 0;
#else
	return syscall5(SYS_FSYNC, fd, 0, 0, 0, 0);
#endif
}

static void low_unlink(const char *path)
{
#ifdef Z5_MOCK_MTD
	unlink(path);
#else
	syscall5(SYS_UNLINK, (long)path, 0, 0, 0, 0);
#endif
}

static long write_all(long fd, const void *buf, size_t len)
{
	const uint8_t *p = buf;
	size_t off = 0;
	while (off < len) {
		long w = low_write(fd, p + off, len - off);
		if (w <= 0) return w < 0 ? w : -5;
		off += (size_t)w;
	}
	return 0;
}

static long read_exact_at(long fd, uint32_t ofs, void *buf, size_t len)
{
	if (low_lseek(fd, ofs) < 0) return -5;
	uint8_t *p = buf;
	size_t off = 0;
	while (off < len) {
		long r = low_read(fd, p + off, len - off);
		if (r <= 0) return r < 0 ? r : -5;
		off += (size_t)r;
	}
	return 0;
}

static void out_str(const char *s) { write_all(1, s, slen(s)); }
static void err_str(const char *s) { write_all(2, s, slen(s)); }

static void out_uint(uint32_t v)
{
	static const uint32_t p10[] = {1000000000U, 100000000U, 10000000U, 1000000U, 100000U, 10000U, 1000U, 100U, 10U, 1U};
	int started = 0;
	for (unsigned i = 0; i < 10; ++i) {
		char d = '0';
		while (v >= p10[i]) { v -= p10[i]; d++; }
		if (d != '0' || started || i == 9) { write_all(1, &d, 1); started = 1; }
	}
}

/* Mock or real MTD operations */
#ifdef Z5_MOCK_MTD
static int mock_is_bad(uint32_t blk)
{
	const char *env = getenv("Z5_MOCK_BAD_BLOCKS");
	if (!env) return 0;
	const char *p = env;
	while (*p) {
		while (*p == ',' || *p == ' ') p++;
		if (!*p) break;
		unsigned long v = strtoul(p, (char **)&p, 10);
		if (v == blk) return 1;
	}
	return 0;
}

static int mock_fail_erase_blk(uint32_t blk)
{
	const char *env = getenv("Z5_MOCK_FAIL_ERASE_BLOCK");
	return env && *env && (uint32_t)strtoul(env, NULL, 10) == blk;
}

static const char *default_mtd_path(void)
{
	const char *p = getenv("Z5_MOCK_MTD_FILE");
	return (p && *p) ? p : "/dev/mtd0";
}

static long mtd_ioctl(long fd, unsigned cmd, void *arg)
{
	if (cmd == Z5_MTD_MEMGETINFO) {
		struct z5_mtd_info_user *info = arg;
		off_t end = lseek((int)fd, 0, SEEK_END);
		memset(info, 0, sizeof(*info));
		info->type = 4;
		info->flags = 0x400U;
		info->size = (uint32_t)end;
		info->erasesize = Z5_SLOT2_ERASE_BYTES;
		info->writesize = Z5_SLOT2_PAGE_BYTES;
		info->oobsize = 64U;
		return 0;
	}
	if (cmd == Z5_MTD_MEMGETBADBLOCK) {
		int64_t ofs = *(int64_t *)arg;
		if (ofs < 0 || ofs >= (int64_t)Z5_NAND_TOTAL_BYTES) return -EINVAL;
		return mock_is_bad((uint32_t)((uint64_t)ofs >> 17));
	}
	if (cmd == Z5_MTD_MEMERASE) {
		struct z5_erase_info_user *eu = arg;
		uint32_t blk = eu->start >> 17;
		if (eu->length != Z5_SLOT2_ERASE_BYTES || (eu->start & (Z5_SLOT2_ERASE_BYTES - 1U)))
			return -EINVAL;
		if (mock_fail_erase_blk(blk)) return -EIO;
		uint8_t ff[4096];
		memset(ff, 0xff, sizeof(ff));
		if (lseek((int)fd, (off_t)eu->start, SEEK_SET) < 0) return -EIO;
		for (uint32_t done = 0; done < eu->length; done += sizeof(ff)) {
			if (write_all(fd, ff, sizeof(ff)) != 0) return -EIO;
		}
		return 0;
	}
	return -ENOTTY;
}
#else
static const char *default_mtd_path(void) { return "/dev/mtd0"; }
static long mtd_ioctl(long fd, unsigned cmd, void *arg)
{
	return syscall5(SYS_IOCTL, fd, (long)cmd, (long)arg, 0, 0);
}
#endif

/* Pure-C SHA-256 */
struct sha256_ctx {
	uint32_t s[8];
	uint64_t total;
	uint8_t buf[64];
	size_t idx;
};

static inline uint32_t ror32(uint32_t v, unsigned k) { return (v >> k) | (v << (32U - k)); }

static void sha256_blk(uint32_t s[8], const uint8_t b[64])
{
	static const uint32_t K[64] = {
		0x428a2f98U,0x71374491U,0xb5c0fbcfU,0xe9b5dba5U,0x3956c25bU,0x59f111f1U,0x923f82a4U,0xab1c5ed5U,
		0xd807aa98U,0x12835b01U,0x243185beU,0x550c7dc3U,0x72be5d74U,0x80deb1feU,0x9bdc06a7U,0xc19bf174U,
		0xe49b69c1U,0xefbe4786U,0x0fc19dc6U,0x240ca1ccU,0x2de92c6fU,0x4a7484aaU,0x5cb0a9dcU,0x76f988daU,
		0x983e5152U,0xa831c66dU,0xb00327c8U,0xbf597fc7U,0xc6e00bf3U,0xd5a79147U,0x06ca6351U,0x14292967U,
		0x27b70a85U,0x2e1b2138U,0x4d2c6dfcU,0x53380d13U,0x650a7354U,0x766a0abbU,0x81c2c92eU,0x92722c85U,
		0xa2bfe8a1U,0xa81a664bU,0xc24b8b70U,0xc76c51a3U,0xd192e819U,0xd6990624U,0xf40e3585U,0x106aa070U,
		0x19a4c116U,0x1e376c08U,0x2748774cU,0x34b0bcb5U,0x391c0cb3U,0x4ed8aa4aU,0x5b9cca4fU,0x682e6ff3U,
		0x748f82eeU,0x78a5636fU,0x84c87814U,0x8cc70208U,0x90befffaU,0xa4506cebU,0xbef9a3f7U,0xc67178f2U
	};
	uint32_t w[64];
	for (unsigned i = 0; i < 16; ++i)
		w[i] = ((uint32_t)b[i * 4] << 24) | ((uint32_t)b[i * 4 + 1] << 16) |
		       ((uint32_t)b[i * 4 + 2] << 8) | (uint32_t)b[i * 4 + 3];
	for (unsigned i = 16; i < 64; ++i) {
		uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
		uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	uint32_t a=s[0], b0=s[1], c=s[2], d=s[3], e=s[4], f=s[5], g=s[6], h=s[7];
	for (unsigned i = 0; i < 64; ++i) {
		uint32_t S1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
		uint32_t ch = (e & f) ^ ((~e) & g);
		uint32_t t1 = h + S1 + ch + K[i] + w[i];
		uint32_t S0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
		uint32_t maj = (a & b0) ^ (a & c) ^ (b0 & c);
		uint32_t t2 = S0 + maj;
		h = g; g = f; f = e; e = d + t1;
		d = c; c = b0; b0 = a; a = t1 + t2;
	}
	s[0]+=a; s[1]+=b0; s[2]+=c; s[3]+=d; s[4]+=e; s[5]+=f; s[6]+=g; s[7]+=h;
}

static void sha_init(struct sha256_ctx *st)
{
	static const uint32_t iv[8] = {
		0x6a09e667U,0xbb67ae85U,0x3c6ef372U,0xa54ff53aU,
		0x510e527fU,0x9b05688cU,0x1f83d9abU,0x5be0cd19U
	};
	for (unsigned i = 0; i < 8; ++i) st->s[i] = iv[i];
	st->total = 0; st->idx = 0;
}

static void sha_upd(struct sha256_ctx *st, const uint8_t *data, size_t len)
{
	st->total += len;
	size_t off = 0;
	if (st->idx > 0) {
		size_t take = 64 - st->idx;
		if (take > len) take = len;
		memcpy(st->buf + st->idx, data, take);
		st->idx += take; off += take;
		if (st->idx == 64) { sha256_blk(st->s, st->buf); st->idx = 0; }
	}
	while (off + 64 <= len) { sha256_blk(st->s, data + off); off += 64; }
	if (off < len) { memcpy(st->buf, data + off, len - off); st->idx = len - off; }
}

static void sha_hex(struct sha256_ctx *st, char out[65])
{
	uint64_t bits = st->total * 8ULL;
	st->buf[st->idx++] = 0x80;
	if (st->idx > 56) {
		while (st->idx < 64) st->buf[st->idx++] = 0;
		sha256_blk(st->s, st->buf);
		st->idx = 0;
	}
	while (st->idx < 56) st->buf[st->idx++] = 0;
	for (int i = 7; i >= 0; --i) st->buf[st->idx++] = (uint8_t)((bits >> (i * 8)) & 0xffU);
	sha256_blk(st->s, st->buf);
	static const char hx[] = "0123456789abcdef";
	for (unsigned i = 0; i < 8; ++i) {
		for (int b = 3; b >= 0; --b) {
			uint8_t v = (uint8_t)((st->s[i] >> (b * 8)) & 0xffU);
			out[i * 8 + (3 - b) * 2] = hx[(v >> 4) & 0xf];
			out[i * 8 + (3 - b) * 2 + 1] = hx[v & 0xf];
		}
	}
	out[64] = 0;
}

static void sha256_bytes(const uint8_t *data, size_t len, char out[65])
{
	struct sha256_ctx st;
	sha_init(&st);
	sha_upd(&st, data, len);
	sha_hex(&st, out);
}

/* Shared BSS buffers (< 4.1 MiB) */
static uint8_t slot_buf[Z5_SLOT2_KERNEL_BYTES];
static uint8_t ver1_buf[Z5_SLOT2_ERASE_BYTES];
static uint8_t ver2_buf[Z5_SLOT2_ERASE_BYTES];
static uint8_t blk_buf[Z5_SLOT2_ERASE_BYTES];

static int is_all_ff(const uint8_t *buf, size_t len)
{
	for (size_t i = 0; i < len; ++i)
		if (buf[i] != 0xff) return 0;
	return 1;
}

static int parse_hex_u32(const char *s, uint32_t *out)
{
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) s += 2;
	if (!*s) return -1;
	uint32_t v = 0;
	for (unsigned i = 0; s[i]; ++i) {
		char c = s[i];
		uint32_t d;
		if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
		else if (c >= 'a' && c <= 'f') d = (uint32_t)(c - 'a' + 10);
		else if (c >= 'A' && c <= 'F') d = (uint32_t)(c - 'A' + 10);
		else return -1;
		if (v > (0xffffffffU >> 4)) return -1;
		v = (v << 4) | d;
	}
	*out = v;
	return 0;
}

static int check_mtd0_geom(long fd, struct z5_mtd_info_user *info, int need_rw)
{
	if (mtd_ioctl(fd, Z5_MTD_MEMGETINFO, info) != 0)
		return -1;
	if (info->type != 4 || info->size != Z5_NAND_TOTAL_BYTES ||
	    info->erasesize != Z5_SLOT2_ERASE_BYTES || info->writesize != Z5_SLOT2_PAGE_BYTES ||
	    (info->oobsize != 64U && info->oobsize != 0U))
		return -2;
	if (need_rw && (info->flags & 0x400U) != 0x400U)
		return -3;
	return 0;
}

struct bb_summary {
	uint32_t total_bad;
	uint32_t crit_bad;   /* blocks 0..23: bootloader/tag/wifi */
	uint32_t slot1_bad;  /* blocks 56..83, 183 */
	uint32_t slot2_bad;  /* blocks 256..283, 383 */
	uint32_t data_bad;   /* blocks 520..999 */
};

static int scan_bad_blocks(long fd, struct bb_summary *s)
{
	memset(s, 0, sizeof(*s));
	for (uint32_t blk = 0; blk < Z5_NAND_TOTAL_BLOCKS; ++blk) {
		int64_t ofs = (int64_t)((uint64_t)blk << 17);
		long bad = mtd_ioctl(fd, Z5_MTD_MEMGETBADBLOCK, &ofs);
		if (bad < 0) return -1;
		if (bad > 0) {
			s->total_bad++;
			if (blk < 24U) s->crit_bad++;
			if ((blk >= 56U && blk < 84U) || blk == 183U) s->slot1_bad++;
			if ((blk >= 256U && blk < 284U) || blk == 383U) s->slot2_bad++;
			if (blk >= 520U && blk < 1000U) s->data_bad++;
		}
	}
	return 0;
}

static int check_data_blank(long fd)
{
	for (uint32_t blk = 520U; blk < 1000U; ++blk) {
		int64_t ofs = (int64_t)((uint64_t)blk << 17);
		if (mtd_ioctl(fd, Z5_MTD_MEMGETBADBLOCK, &ofs) > 0)
			continue;
		if (read_exact_at(fd, blk << 17, blk_buf, Z5_SLOT2_ERASE_BYTES) != 0)
			return -1;
		if (!is_all_ff(blk_buf, Z5_SLOT2_ERASE_BYTES))
			return 0;
	}
	return 1;
}

static int erase_block_and_verify(long fd, uint32_t blk)
{
	struct z5_erase_info_user eu = { blk << 17, Z5_SLOT2_ERASE_BYTES };
	if (mtd_ioctl(fd, Z5_MTD_MEMERASE, &eu) != 0)
		return -1;
	if (read_exact_at(fd, blk << 17, blk_buf, Z5_SLOT2_ERASE_BYTES) != 0)
		return -2;
	if (!is_all_ff(blk_buf, Z5_SLOT2_ERASE_BYTES))
		return -3;
	return 0;
}

static int cmd_info(void)
{
	long fd = low_open(default_mtd_path(), 0 /* O_RDONLY */, 0);
	if (fd < 0) { err_str("ERR: open mtd0\n"); return 1; }
	struct z5_mtd_info_user info;
	if (check_mtd0_geom(fd, &info, 0) != 0) {
		low_close(fd);
		err_str("ERR: unexpected NAND geometry\n");
		return 2;
	}
	struct bb_summary bb;
	if (scan_bad_blocks(fd, &bb) != 0) {
		low_close(fd);
		err_str("ERR: bad block scan failed\n");
		return 3;
	}
	int s1_ok = 0; uint32_t s1_seq = 0;
	if (!bb.slot1_bad &&
	    read_exact_at(fd, 56U << 17, slot_buf, Z5_SLOT2_KERNEL_BYTES) == 0 &&
	    read_exact_at(fd, 183U << 17, ver1_buf, Z5_SLOT2_ERASE_BYTES) == 0 &&
	    z5_slot1_verify(slot_buf, ver1_buf, &s1_seq) == 0) {
		s1_ok = 1;
	}
	int s2_valid = 0, s2_blank = 0; uint32_t s2_seq = 0;
	if (!bb.slot2_bad && read_exact_at(fd, 383U << 17, ver2_buf, Z5_SLOT2_ERASE_BYTES) == 0) {
		s2_blank = is_all_ff(ver2_buf, Z5_SLOT2_ERASE_BYTES);
		if (!s2_blank && z5_slot2_version_valid(ver2_buf)) {
			s2_valid = 1;
			s2_seq = z5_slot2_le32(ver2_buf + 0x1f4);
		}
	}
	int dblank = check_data_blank(fd);
	low_close(fd);
	if (dblank < 0) { err_str("ERR: data scan read failed\n"); return 4; }

	out_str("{\"geometry\":{\"size\":"); out_uint(info.size);
	out_str(",\"erasesize\":"); out_uint(info.erasesize);
	out_str(",\"writesize\":"); out_uint(info.writesize);
	out_str(",\"oobsize\":"); out_uint(info.oobsize);
	out_str("},\"total_bad\":"); out_uint(bb.total_bad);
	out_str(",\"crit_bad\":"); out_uint(bb.crit_bad);
	out_str(",\"slot1_bad\":"); out_uint(bb.slot1_bad);
	out_str(",\"slot2_bad\":"); out_uint(bb.slot2_bad);
	out_str(",\"data_bad\":"); out_uint(bb.data_bad);
	out_str(",\"slot1\":{\"valid\":"); out_str(s1_ok ? "true" : "false");
	out_str(",\"seq\":"); out_uint(s1_seq);
	out_str("},\"slot2\":{\"valid\":"); out_str(s2_valid ? "true" : "false");
	out_str(",\"blank\":"); out_str(s2_blank ? "true" : "false");
	out_str(",\"seq\":"); out_uint(s2_seq);
	out_str("},\"data_blank\":"); out_str(dblank ? "true" : "false");
	out_str("}\n");
	return 0;
}

static int cmd_dump(const char *dev_path, const char *ofs_hex, const char *len_hex, const char *out_path)
{
	uint32_t ofs = 0, len = 0;
	if (parse_hex_u32(ofs_hex, &ofs) != 0 || parse_hex_u32(len_hex, &len) != 0 ||
	    len == 0 || ofs > Z5_NAND_TOTAL_BYTES || len > Z5_NAND_TOTAL_BYTES - ofs) {
		err_str("ERR: invalid dump range\n");
		return 2;
	}
	long rfd = low_open(dev_path, 0 /* O_RDONLY */, 0);
	if (rfd < 0) { err_str("ERR: open mtd source\n"); return 1; }
	if (low_lseek(rfd, ofs) < 0) { low_close(rfd); err_str("ERR: seek\n"); return 2; }
	low_unlink(out_path);
	long wfd = low_open(out_path, 1 | 64 | 512 /* O_WRONLY|O_CREAT|O_TRUNC */, 0600);
	if (wfd < 0) { low_close(rfd); err_str("ERR: open dump out\n"); return 3; }

	struct sha256_ctx st;
	sha_init(&st);
	uint32_t rem = len;
	while (rem > 0) {
		size_t want = rem < sizeof(blk_buf) ? rem : sizeof(blk_buf);
		long r = low_read(rfd, blk_buf, want);
		if (r <= 0) {
			low_close(rfd); low_close(wfd); low_unlink(out_path);
			err_str("ERR: read dump failed\n");
			return 4;
		}
		if (write_all(wfd, blk_buf, (size_t)r) != 0) {
			low_close(rfd); low_close(wfd); low_unlink(out_path);
			err_str("ERR: write dump failed\n");
			return 5;
		}
		sha_upd(&st, blk_buf, (size_t)r);
		rem -= (uint32_t)r;
	}
	low_fsync(wfd);
	low_close(wfd);
	low_close(rfd);
	char hx[65];
	sha_hex(&st, hx);
	out_str("{\"ok\":true,\"bytes\":"); out_uint(len);
	out_str(",\"sha256\":\""); out_str(hx); out_str("\"}\n");
	return 0;
}

static long load_and_verify_uimage(const char *path, const char *expected_sha, size_t *out_len)
{
	long fd = low_open(path, 0, 0);
	if (fd < 0) return -1;
	size_t tot = 0;
	while (tot < Z5_SLOT2_MAX_IMAGE_BYTES) {
		long r = low_read(fd, slot_buf + Z5_SLOT2_PREFIX_BYTES + tot, Z5_SLOT2_MAX_IMAGE_BYTES - tot);
		if (r < 0) { low_close(fd); return -2; }
		if (r == 0) break;
		tot += (size_t)r;
	}
	uint8_t extra;
	if (tot == Z5_SLOT2_MAX_IMAGE_BYTES && low_read(fd, &extra, 1) > 0) {
		low_close(fd);
		return -3;
	}
	low_close(fd);
	if (tot < 64) return -4;
	char got_sha[65];
	sha256_bytes(slot_buf + Z5_SLOT2_PREFIX_BYTES, tot, got_sha);
	if (!cstr_eq(got_sha, expected_sha)) return -5;
	if (z5_slot2_verify_uimage(slot_buf + Z5_SLOT2_PREFIX_BYTES, tot, 1, NULL) != 0)
		return -6;
	*out_len = tot;
	return 0;
}

static int cmd_flash_slot2(const char *img_path, const char *expected_sha)
{
	static const uint8_t kernel_magic[16] = {
		0x33, 0x33, 0x33, 0x33, 0xcc, 0xcc, 0xcc, 0xcc,
		0x88, 0x88, 0x88, 0x88, 0xdd, 0xdd, 0xdd, 0xdd,
	};
	if (slen(expected_sha) != 64) { err_str("ERR: invalid sha256 arg\n"); return 2; }
	size_t img_len = 0;
	if (load_and_verify_uimage(img_path, expected_sha, &img_len) != 0) {
		err_str("ERR: uImage failed sha256/header/CRC validation\n");
		return 3;
	}

	long fd = low_open(default_mtd_path(), 2 /* O_RDWR */, 0);
	if (fd < 0) { err_str("ERR: open mtd0 rw\n"); return 4; }
	struct z5_mtd_info_user info;
	if (check_mtd0_geom(fd, &info, 1) != 0) {
		low_close(fd); err_str("ERR: mtd0 geometry/rw check failed\n"); return 5;
	}
	struct bb_summary bb;
	if (scan_bad_blocks(fd, &bb) != 0 || bb.crit_bad || bb.slot1_bad || bb.slot2_bad) {
		low_close(fd); err_str("ERR: critical/slot1/slot2 bad block present\n"); return 6;
	}

	/* Verify Slot 1 fallback integrity before touching anything */
	uint32_t seq1 = 0;
	if (read_exact_at(fd, 56U << 17, slot_buf, Z5_SLOT2_KERNEL_BYTES) != 0 ||
	    read_exact_at(fd, 183U << 17, ver1_buf, Z5_SLOT2_ERASE_BYTES) != 0 ||
	    z5_slot1_verify(slot_buf, ver1_buf, &seq1) != 0) {
		low_close(fd); err_str("ERR: Slot 1 fallback verification failed\n"); return 7;
	}

	uint8_t s1_prefix[32], s2_prefix[32];
	memcpy(s1_prefix, slot_buf, Z5_SLOT2_PREFIX_BYTES);
	if (read_exact_at(fd, 256U << 17, s2_prefix, Z5_SLOT2_PREFIX_BYTES) != 0 ||
	    read_exact_at(fd, 383U << 17, ver2_buf, Z5_SLOT2_ERASE_BYTES) != 0) {
		low_close(fd); err_str("ERR: failed reading Slot 2 headers\n"); return 8;
	}

	uint32_t seq2 = 0;
	uint8_t ver_tmpl[512];
	if (z5_slot2_version_valid(ver2_buf)) {
		seq2 = z5_slot2_le32(ver2_buf + 0x1f4);
		memcpy(ver_tmpl, ver2_buf, 512);
	} else {
		memcpy(ver_tmpl, ver1_buf, 512);
		ver_tmpl[0x1f3] = 0x02; /* Slot 2 index; verified against OEM dump */
	}
	uint32_t base_seq = seq2 > seq1 ? seq2 : seq1;
	if (base_seq >= 0xfffffffeU) { low_close(fd); err_str("ERR: seq overflow\n"); return 9; }
	uint32_t new_seq = base_seq + 1U;

	/* Reload uImage into slot_buf + 32 and double-check digest */
	memset(slot_buf, 0xff, Z5_SLOT2_KERNEL_BYTES);
	memcpy(slot_buf, (memcmp(s2_prefix, kernel_magic, 16) == 0) ? s2_prefix : s1_prefix, Z5_SLOT2_PREFIX_BYTES);
	if (load_and_verify_uimage(img_path, expected_sha, &img_len) != 0) {
		low_close(fd); err_str("ERR: uImage reload mismatch\n"); return 10;
	}

	uint32_t img_crc = z5_slot2_crc32(slot_buf + Z5_SLOT2_PREFIX_BYTES, img_len);
	uint8_t ver_page[Z5_SLOT2_PAGE_BYTES];
	memset(ver_page, 0xff, sizeof(ver_page));
	memcpy(ver_page, ver_tmpl, 512);
	z5_slot2_put_le32(ver_page + 0x34, (uint32_t)img_len);
	z5_slot2_put_le32(ver_page + 0x3c, img_crc);
	z5_slot2_put_le32(ver_page + 0x40, 0);
	ver_page[0x1f3] = 0x02;
	z5_slot2_put_le32(ver_page + 0x1f4, new_seq);
	z5_slot2_put_le32(ver_page + 0xa4, z5_slot2_crc32(ver_page, 164));
	z5_slot2_put_le32(ver_page + 0x1fc, z5_slot2_crc32(ver_page, 508));
	if (!z5_slot2_version_valid(ver_page)) {
		low_close(fd); err_str("ERR: version header self-check failed\n"); return 11;
	}

	size_t total_stream = Z5_SLOT2_PREFIX_BYTES + img_len;
	uint32_t written_pages = (uint32_t)((total_stream + Z5_SLOT2_PAGE_BYTES - 1U) >> 11);
	size_t aligned_bytes = (size_t)written_pages << 11;

	/* Step 1: Invalidate block 383 first so partial write always falls back to Slot 1 */
	if (erase_block_and_verify(fd, 383U) != 0) {
		low_close(fd); err_str("ERR: erase block 383 failed\n"); return 12;
	}

	/* Step 2: Erase and write kernel blocks 256..283 */
	for (uint32_t b = 0; b < Z5_SLOT2_BLOCKS; ++b) {
		uint32_t blk = Z5_SLOT2_KERNEL_FIRST_BLOCK + b;
		if (erase_block_and_verify(fd, blk) != 0) {
			low_close(fd); err_str("ERR: erase kernel block failed\n"); return 13;
		}
		uint32_t start_page = b << 6;
		if (start_page < written_pages) {
			uint32_t pages_this = written_pages - start_page;
			if (pages_this > 64U) pages_this = 64U;
			if (low_lseek(fd, blk << 17) < 0 ||
			    write_all(fd, slot_buf + (start_page << 11), pages_this << 11) != 0) {
				low_close(fd); err_str("ERR: write kernel pages failed\n"); return 14;
			}
		}
	}
	low_fsync(fd);

	/* Step 3: Read back entire written stream & verify byte-for-byte + unused pages FF */
	for (uint32_t b = 0; b < Z5_SLOT2_BLOCKS; ++b) {
		uint32_t blk = Z5_SLOT2_KERNEL_FIRST_BLOCK + b;
		if (read_exact_at(fd, blk << 17, blk_buf, Z5_SLOT2_ERASE_BYTES) != 0) {
			low_close(fd); err_str("ERR: readback verify failed\n"); return 15;
		}
		uint32_t start_page = b << 6;
		size_t blk_off = (size_t)start_page << 11;
		for (size_t i = 0; i < Z5_SLOT2_ERASE_BYTES; ++i) {
			uint8_t exp = (blk_off + i < aligned_bytes) ? slot_buf[blk_off + i] : 0xff;
			if (blk_buf[i] != exp) {
				low_close(fd); err_str("ERR: kernel readback mismatch\n"); return 16;
			}
		}
	}

	/* Step 4: Commit block 383 page 0 LAST (Linux mtdchar has no .fsync -> -EINVAL; readback below verifies commit) */
	if (low_lseek(fd, 383U << 17) < 0 || write_all(fd, ver_page, sizeof(ver_page)) != 0) {
		low_close(fd); err_str("ERR: write version page failed\n"); return 17;
	}
	(void)low_fsync(fd);
	if (read_exact_at(fd, 383U << 17, blk_buf, Z5_SLOT2_ERASE_BYTES) != 0 ||
	    memcmp(blk_buf, ver_page, sizeof(ver_page)) != 0 ||
	    !is_all_ff(blk_buf + sizeof(ver_page), Z5_SLOT2_ERASE_BYTES - sizeof(ver_page))) {
		low_close(fd); err_str("ERR: version readback mismatch\n"); return 18;
	}
	low_close(fd);

	out_str("{\"ok\":true,\"action\":\"flash-slot2\",\"slot1_seq\":"); out_uint(seq1);
	out_str(",\"old_slot2_seq\":"); out_uint(seq2);
	out_str(",\"new_seq\":"); out_uint(new_seq);
	out_str(",\"written_pages\":"); out_uint(written_pages);
	out_str(",\"kernel_bytes\":"); out_uint((uint32_t)img_len);
	out_str(",\"kernel_sha256\":\""); out_str(expected_sha);
	out_str("\"}\n");
	return 0;
}

static int cmd_restore_stock(void)
{
	long fd = low_open(default_mtd_path(), 2, 0);
	if (fd < 0) { err_str("ERR: open mtd0 rw\n"); return 1; }
	struct z5_mtd_info_user info;
	if (check_mtd0_geom(fd, &info, 1) != 0) {
		low_close(fd); err_str("ERR: mtd0 geometry/rw failed\n"); return 2;
	}
	struct bb_summary bb;
	if (scan_bad_blocks(fd, &bb) != 0 || bb.crit_bad || bb.slot1_bad || bb.slot2_bad) {
		low_close(fd); err_str("ERR: critical/slot1/slot2 bad block present\n"); return 3;
	}
	uint32_t seq1 = 0;
	if (read_exact_at(fd, 56U << 17, slot_buf, Z5_SLOT2_KERNEL_BYTES) != 0 ||
	    read_exact_at(fd, 183U << 17, ver1_buf, Z5_SLOT2_ERASE_BYTES) != 0 ||
	    z5_slot1_verify(slot_buf, ver1_buf, &seq1) != 0) {
		low_close(fd); err_str("ERR: Slot 1 fallback verification failed\n"); return 4;
	}
	if (erase_block_and_verify(fd, 383U) != 0) {
		low_close(fd); err_str("ERR: erase block 383 failed\n"); return 5;
	}
	low_fsync(fd);
	low_close(fd);
	out_str("{\"ok\":true,\"action\":\"restore-stock\",\"slot1_seq\":"); out_uint(seq1);
	out_str(",\"erased_block\":383}\n");
	return 0;
}

static int cmd_wipe_data_hdr(void)
{
	long fd = low_open(default_mtd_path(), 2 /* O_RDWR */, 0);
	if (fd < 0) { err_str("ERR: open mtd0 rw\n"); return 1; }
	struct z5_mtd_info_user info;
	if (check_mtd0_geom(fd, &info, 1) != 0) {
		low_close(fd); err_str("ERR: mtd0 geometry/rw failed\n"); return 2;
	}
	uint32_t erased = 0;
	for (uint32_t blk = 520U; blk < 536U; ++blk) {
		int64_t ofs = (int64_t)((uint64_t)blk << 17);
		long bad = mtd_ioctl(fd, Z5_MTD_MEMGETBADBLOCK, &ofs);
		if (bad < 0) {
			low_close(fd); err_str("ERR: bad-block query failed\n"); return 3;
		}
		if (bad > 0)
			continue;
		if (erase_block_and_verify(fd, blk) != 0) {
			low_close(fd); err_str("ERR: erase data header block failed\n"); return 4;
		}
		erased++;
	}
	(void)low_fsync(fd);
	low_close(fd);
	out_str("{\"ok\":true,\"action\":\"wipe-data-hdr\",\"first_block\":520,\"last_block\":535,\"erased\":");
	out_uint(erased);
	out_str("}\n");
	return 0;
}

#ifdef Z5_MOCK_MTD
int main(int argc, char **argv)
#else
int z5_main(int argc, char **argv, char **envp)
#endif
{
#ifndef Z5_MOCK_MTD
	(void)envp;
#endif
	if (argc == 2 && cstr_eq(argv[1], "info"))
		return cmd_info();
	if (argc == 6 && cstr_eq(argv[1], "dump"))
		return cmd_dump(argv[2], argv[3], argv[4], argv[5]);
	if (argc == 4 && cstr_eq(argv[1], "flash-slot2"))
		return cmd_flash_slot2(argv[2], argv[3]);
	if (argc == 2 && cstr_eq(argv[1], "restore-stock"))
		return cmd_restore_stock();
	if (argc == 2 && cstr_eq(argv[1], "wipe-data-hdr"))
		return cmd_wipe_data_hdr();

	err_str("Usage:\n"
		"  z500-mtd-stage1 info\n"
		"  z500-mtd-stage1 dump <mtd_dev> <offset_hex> <len_hex> <out_path>\n"
		"  z500-mtd-stage1 flash-slot2 <uimage_path> <expected_sha256>\n"
		"  z500-mtd-stage1 restore-stock\n"
		"  z500-mtd-stage1 wipe-data-hdr\n");
	return 2;
}
