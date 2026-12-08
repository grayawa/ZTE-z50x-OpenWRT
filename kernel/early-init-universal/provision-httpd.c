/* SPDX-License-Identifier: MIT */
/* Freestanding ARM HTTP/1.1 Stage 2 provisioning server on port 8855 for Z500 Universal OpenWrt. */
#include <stddef.h>
#include <stdint.h>

static long syscall6(long number, long a, long b, long c, long d, long e, long f)
{
	register long r0 __asm__("r0") = a, r1 __asm__("r1") = b, r2 __asm__("r2") = c;
	register long r3 __asm__("r3") = d, r4 __asm__("r4") = e, r5 __asm__("r5") = f;
	register long r7 __asm__("r7") = number;
	__asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r3), "r"(r4), "r"(r5), "r"(r7) : "memory", "cc");
	return r0;
}

#define SYS0(n) syscall6((n), 0, 0, 0, 0, 0, 0)
#define SYS1(n, a) syscall6((n), (long)(a), 0, 0, 0, 0, 0)
#define SYS2(n, a, b) syscall6((n), (long)(a), (long)(b), 0, 0, 0, 0)
#define SYS3(n, a, b, c) syscall6((n), (long)(a), (long)(b), (long)(c), 0, 0, 0)
#define SYS4(n, a, b, c, d) syscall6((n), (long)(a), (long)(b), (long)(c), (long)(d), 0, 0)
#define SYS5(n, a, b, c, d, e) syscall6((n), (long)(a), (long)(b), (long)(c), (long)(d), (long)(e), 0)

#define NR_READ 3
#define NR_WRITE 4
#define NR_OPEN 5
#define NR_CLOSE 6
#define NR_UNLINK 10
#define NR_EXECVE 11
#define NR_MKNOD 14
#define NR_LSEEK 19
#define NR_WAIT4 114
#define NR_NANOSLEEP 162
#define NR_VFORK 190
#define NR_SOCKET 281
#define NR_BIND 282
#define NR_LISTEN 284
#define NR_ACCEPT 285
#define NR_SETSOCKOPT 294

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

static size_t slen(const char *s)
{
	size_t n = 0;
	while (s[n]) ++n;
	return n;
}

static int eq_n(const char *a, const char *b, size_t n)
{
	for (size_t i = 0; i < n; ++i)
		if (a[i] != b[i]) return 0;
	return 1;
}

static int eq_ci_n(const char *a, const char *b, size_t n)
{
	for (size_t i = 0; i < n; ++i) {
		char x = a[i], y = b[i];
		if (x >= 'A' && x <= 'Z') x += 32;
		if (y >= 'A' && y <= 'Z') y += 32;
		if (x != y) return 0;
	}
	return 1;
}

static int cstr_eq(const char *a, const char *b)
{
	size_t la = slen(a), lb = slen(b);
	return la == lb && eq_n(a, b, la);
}

static long write_all(int fd, const void *buf, size_t len)
{
	const unsigned char *p = buf;
	size_t off = 0;
	while (off < len) {
		long w = SYS3(NR_WRITE, fd, p + off, len - off);
		if (w <= 0) return w < 0 ? w : -5;
		off += (size_t)w;
	}
	return 0;
}

static void logmsg(const char *s) { write_all(1, s, slen(s)); }

/* Minimal SHA-256 */
struct sha256_state {
	uint32_t s[8];
	uint64_t total;
	unsigned char buf[64];
	size_t idx;
};

static inline uint32_t ror32(uint32_t v, unsigned k) { return (v >> k) | (v << (32U - k)); }

static void sha256_block(uint32_t s[8], const unsigned char blk[64])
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
	for (unsigned i = 0; i < 16; ++i) {
		w[i] = ((uint32_t)blk[i * 4] << 24) | ((uint32_t)blk[i * 4 + 1] << 16) |
		       ((uint32_t)blk[i * 4 + 2] << 8) | (uint32_t)blk[i * 4 + 3];
	}
	for (unsigned i = 16; i < 64; ++i) {
		uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
		uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	uint32_t a=s[0], b=s[1], c=s[2], d=s[3], e=s[4], f=s[5], g=s[6], h=s[7];
	for (unsigned i = 0; i < 64; ++i) {
		uint32_t S1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
		uint32_t ch = (e & f) ^ ((~e) & g);
		uint32_t t1 = h + S1 + ch + K[i] + w[i];
		uint32_t S0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
		uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
		uint32_t t2 = S0 + maj;
		h = g; g = f; f = e; e = d + t1;
		d = c; c = b; b = a; a = t1 + t2;
	}
	s[0]+=a; s[1]+=b; s[2]+=c; s[3]+=d; s[4]+=e; s[5]+=f; s[6]+=g; s[7]+=h;
}

static void sha256_init(struct sha256_state *st)
{
	static const uint32_t iv[8] = {
		0x6a09e667U,0xbb67ae85U,0x3c6ef372U,0xa54ff53aU,
		0x510e527fU,0x9b05688cU,0x1f83d9abU,0x5be0cd19U
	};
	for (unsigned i = 0; i < 8; ++i) st->s[i] = iv[i];
	st->total = 0;
	st->idx = 0;
}

static void sha256_update(struct sha256_state *st, const unsigned char *data, size_t len)
{
	st->total += len;
	size_t off = 0;
	if (st->idx > 0) {
		size_t take = 64 - st->idx;
		if (take > len) take = len;
		memcpy(st->buf + st->idx, data, take);
		st->idx += take;
		off += take;
		if (st->idx == 64) {
			sha256_block(st->s, st->buf);
			st->idx = 0;
		}
	}
	while (off + 64 <= len) {
		sha256_block(st->s, data + off);
		off += 64;
	}
	if (off < len) {
		memcpy(st->buf, data + off, len - off);
		st->idx = len - off;
	}
}

static void sha256_final_hex(struct sha256_state *st, char out[65])
{
	uint64_t bits = st->total * 8ULL;
	st->buf[st->idx++] = 0x80;
	if (st->idx > 56) {
		while (st->idx < 64) st->buf[st->idx++] = 0;
		sha256_block(st->s, st->buf);
		st->idx = 0;
	}
	while (st->idx < 56) st->buf[st->idx++] = 0;
	for (int i = 7; i >= 0; --i)
		st->buf[st->idx++] = (unsigned char)((bits >> (i * 8)) & 0xffU);
	sha256_block(st->s, st->buf);
	static const char hex[] = "0123456789abcdef";
	for (unsigned i = 0; i < 8; ++i) {
		for (int b = 3; b >= 0; --b) {
			unsigned char v = (unsigned char)((st->s[i] >> (b * 8)) & 0xffU);
			out[i * 8 + (3 - b) * 2] = hex[(v >> 4) & 0xf];
			out[i * 8 + (3 - b) * 2 + 1] = hex[v & 0xf];
		}
	}
	out[64] = 0;
}

static long read_text(const char *p, char *b, unsigned cap)
{
	long fd = SYS3(NR_OPEN, p, 0, 0), got = 0;
	unsigned tot = 0;
	if (fd < 0) return fd;
	while (tot < cap) {
		got = SYS3(NR_READ, fd, b + tot, cap - tot);
		if (got <= 0) break;
		tot += (unsigned)got;
	}
	SYS1(NR_CLOSE, fd);
	return got < 0 ? got : (long)tot;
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

static int find_mtd_by_name(const char *expected)
{
	char p[64], b[64];
	size_t elen = slen(expected);
	for (int i = 0; i < 16; ++i) {
		fmt_mtd_path(i, "/name", p);
		long n = read_text(p, b, sizeof(b));
		if (n == (long)elen && eq_n(b, expected, elen))
			return i;
	}
	return -1;
}

static long open_mtd_ro(int idx, const char *node_path)
{
	char p[64], b[32];
	fmt_mtd_path(idx, "/dev", p);
	long n = read_text(p, b, sizeof(b));
	unsigned major = 0, minor = 0;
	long i = 0;
	if (n < 4 || b[n - 1] != '\n') return -1;
	while (i < n && b[i] >= '0' && b[i] <= '9') major = major * 10U + (unsigned)(b[i++] - '0');
	if (i >= n || b[i++] != ':') return -1;
	while (i < n && b[i] >= '0' && b[i] <= '9') minor = minor * 10U + (unsigned)(b[i++] - '0');
	if (i + 1 != n) return -1;
	unsigned dev = (minor & 255U) | (major << 8) | ((minor & ~255U) << 12);
	SYS1(NR_UNLINK, node_path);
	if (SYS3(NR_MKNOD, node_path, 0020600, dev) != 0) return -1;
	long fd = SYS3(NR_OPEN, node_path, 0, 0);
	SYS1(NR_UNLINK, node_path);
	return fd;
}

static char *append_str(char *dst, const char *s)
{
	while (*s) *dst++ = *s++;
	return dst;
}

static char *append_int(char *dst, long v)
{
	static const unsigned p10[] = {1000000000U, 100000000U, 10000000U, 1000000U, 100000U, 10000U, 1000U, 100U, 10U, 1U};
	int started = 0;
	if (v < 0) { *dst++ = '-'; v = -v; }
	for (unsigned i = 0; i < 10; ++i) {
		char d = '0';
		while ((unsigned long)v >= p10[i]) { v -= p10[i]; d++; }
		if (d != '0' || started || i == 9) { *dst++ = d; started = 1; }
	}
	return dst;
}

static char *append_hex16(char *dst, unsigned v)
{
	static const char hex[] = "0123456789abcdef";
	dst = append_str(dst, "0x");
	for (int s = 12; s >= 0; s -= 4)
		*dst++ = hex[(v >> s) & 0xf];
	return dst;
}

static int valid_unicast_mac(const unsigned char m[6])
{
	if (m[0] & 1U) return 0;
	int z = 1, f = 1;
	for (int i = 0; i < 6; ++i) {
		if (m[i] != 0x00) z = 0;
		if (m[i] != 0xff) f = 0;
	}
	return !z && !f;
}

static void send_http(int cfd, int code, const char *status, const char *body)
{
	char hdr[256];
	char *p = hdr;
	size_t blen = slen(body);
	p = append_str(p, "HTTP/1.1 ");
	p = append_int(p, code);
	*p++ = ' ';
	p = append_str(p, status);
	p = append_str(p, "\r\nContent-Type: application/json\r\nConnection: close\r\nContent-Length: ");
	p = append_int(p, (long)blen);
	p = append_str(p, "\r\n\r\n");
	write_all(cfd, hdr, (size_t)(p - hdr));
	write_all(cfd, body, blen);
}

static int run_prog(const char *path, char *const argv[], char *const envp[])
{
	long pid = SYS0(NR_VFORK);
	if (pid == 0) {
		SYS3(NR_EXECVE, path, argv, envp);
		SYS1(1, 127);
	}
	if (pid < 0) return -1;
	int st = 0;
	if (SYS4(NR_WAIT4, pid, &st, 0, 0) < 0) return -1;
	if (st & 0x7f) return -2;
	return (st >> 8) & 0xff;
}

static unsigned char io_buf[32768];
static char hdr_buf[8192];

static int stream_body_and_verify(int cfd, const char *dst_path, const char *pre_data, size_t pre_len,
				  unsigned long content_len, const char want_sha[65])
{
	if (pre_len > content_len || content_len == 0 || content_len > 16777216UL)
		return -22;
	SYS1(NR_UNLINK, dst_path);
	long wfd = SYS3(NR_OPEN, dst_path, 1 | 64 | 512, 0600);
	if (wfd < 0) return -5;
	struct sha256_state st;
	sha256_init(&st);
	unsigned long rem = content_len;
	if (pre_len > 0) {
		if (write_all((int)wfd, pre_data, pre_len) != 0) {
			SYS1(NR_CLOSE, wfd); SYS1(NR_UNLINK, dst_path); return -5;
		}
		sha256_update(&st, (const unsigned char *)pre_data, pre_len);
		rem -= pre_len;
	}
	while (rem > 0) {
		size_t want = rem < sizeof(io_buf) ? rem : sizeof(io_buf);
		long r = SYS3(NR_READ, cfd, io_buf, want);
		if (r <= 0) {
			SYS1(NR_CLOSE, wfd); SYS1(NR_UNLINK, dst_path); return -5;
		}
		if (write_all((int)wfd, io_buf, (size_t)r) != 0) {
			SYS1(NR_CLOSE, wfd); SYS1(NR_UNLINK, dst_path); return -5;
		}
		sha256_update(&st, io_buf, (size_t)r);
		rem -= (unsigned long)r;
	}
	SYS1(NR_CLOSE, wfd);
	char got_sha[65];
	sha256_final_hex(&st, got_sha);
	if (!cstr_eq(got_sha, want_sha)) {
		SYS1(NR_UNLINK, dst_path);
		return -74;
	}
	return 0;
}

static int handle_status(int cfd)
{
	int tag_mtd = find_mtd_by_name("z500-tag-ro\n");
	int wifi_mtd = find_mtd_by_name("z500-wifi-ro\n");
	int data_mtd = find_mtd_by_name("z500-data\n");
	unsigned chip2 = 0, chip5 = 0;
	int mac2_ok = 0, mac5_ok = 0;
	if (wifi_mtd >= 0) {
		long wfd = open_mtd_ro(wifi_mtd, "/tmp/.z5st-wifi");
		if (wfd >= 0) {
			unsigned char rec[16];
			if (SYS3(NR_READ, wfd, rec, 16) == 16) {
				chip2 = (unsigned)rec[0] | ((unsigned)rec[1] << 8);
				mac2_ok = valid_unicast_mac(rec + 4);
			}
			if (SYS3(NR_LSEEK, wfd, 0x20000L, 0) == 0x20000L &&
			    SYS3(NR_READ, wfd, rec, 16) == 16) {
				chip5 = (unsigned)rec[0] | ((unsigned)rec[1] << 8);
				mac5_ok = valid_unicast_mac(rec + 4);
			}
			SYS1(NR_CLOSE, wfd);
		}
	}
	char body[512];
	char *p = body;
	p = append_str(p, "{\"ready\":true,\"tag_mtd\":");
	p = append_int(p, tag_mtd);
	p = append_str(p, ",\"wifi_mtd\":");
	p = append_int(p, wifi_mtd);
	p = append_str(p, ",\"data_mtd\":");
	p = append_int(p, data_mtd);
	p = append_str(p, ",\"wifi_2g_chip\":\"");
	p = append_hex16(p, chip2);
	p = append_str(p, "\",\"wifi_2g_mac_valid\":");
	p = append_str(p, mac2_ok ? "true" : "false");
	p = append_str(p, ",\"wifi_5g_chip\":\"");
	p = append_hex16(p, chip5);
	p = append_str(p, "\",\"wifi_5g_mac_valid\":");
	p = append_str(p, mac5_ok ? "true" : "false");
	p = append_str(p, "}\n");
	*p = 0;
	send_http(cfd, 200, "OK", body);
	return 0;
}

static int parse_u64(const char *s, size_t n, unsigned long *out)
{
	unsigned long v = 0;
	if (!n) return -1;
	for (size_t i = 0; i < n; ++i) {
		if (s[i] < '0' || s[i] > '9') return -1;
		if (v > (16777216UL / 10UL + 10UL)) return -1;
		v = v * 10UL + (unsigned long)(s[i] - '0');
	}
	*out = v;
	return 0;
}

static int parse_sha64(const char *s, size_t n, char out[65])
{
	if (n != 64) return -1;
	for (size_t i = 0; i < 64; ++i) {
		char c = s[i];
		if (c >= 'A' && c <= 'F') c += 32;
		if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return -1;
		out[i] = c;
	}
	out[64] = 0;
	return 0;
}

static int handle_client(int cfd, char *const envp[])
{
	size_t hlen = 0;
	int hdr_end = -1;
	while (hlen < sizeof(hdr_buf) - 1) {
		long r = SYS3(NR_READ, cfd, hdr_buf + hlen, sizeof(hdr_buf) - 1 - hlen);
		if (r <= 0) break;
		hlen += (size_t)r;
		for (size_t i = 0; i + 4 <= hlen; ++i) {
			if (eq_n(hdr_buf + i, "\r\n\r\n", 4)) {
				hdr_end = (int)(i + 4);
				break;
			}
		}
		if (hdr_end >= 0) break;
	}
	if (hdr_end < 0) {
		send_http(cfd, 400, "Bad Request", "{\"error\":\"bad_headers\"}\n");
		return 0;
	}
	/* Parse request line */
	size_t line_end = 0;
	while (line_end < (size_t)hdr_end && !(hdr_buf[line_end] == '\r' && hdr_buf[line_end + 1] == '\n'))
		line_end++;
	size_t sp1 = 0;
	while (sp1 < line_end && hdr_buf[sp1] != ' ') sp1++;
	size_t sp2 = sp1 + 1;
	while (sp2 < line_end && hdr_buf[sp2] != ' ') sp2++;
	if (sp1 == 0 || sp2 <= sp1 + 1 || sp2 >= line_end) {
		send_http(cfd, 400, "Bad Request", "{\"error\":\"bad_request_line\"}\n");
		return 0;
	}
	const char *method = hdr_buf;
	size_t mlen = sp1;
	const char *uri = hdr_buf + sp1 + 1;
	size_t ulen = sp2 - (sp1 + 1);

	unsigned long content_len = 0;
	int has_clen = 0, force_erase = 0, has_sha = 0;
	char want_sha[65] = {0};

	size_t pos = line_end + 2;
	while (pos + 2 < (size_t)hdr_end) {
		size_t nl = pos;
		while (nl < (size_t)hdr_end && !(hdr_buf[nl] == '\r' && hdr_buf[nl + 1] == '\n')) nl++;
		if (nl == pos) break;
		size_t colon = pos;
		while (colon < nl && hdr_buf[colon] != ':') colon++;
		if (colon < nl) {
			size_t klen = colon - pos;
			size_t vpos = colon + 1;
			while (vpos < nl && (hdr_buf[vpos] == ' ' || hdr_buf[vpos] == '\t')) vpos++;
			size_t vlen = nl - vpos;
			if (klen == 14 && eq_ci_n(hdr_buf + pos, "content-length", 14)) {
				if (parse_u64(hdr_buf + vpos, vlen, &content_len) == 0) has_clen = 1;
			} else if (klen == 8 && eq_ci_n(hdr_buf + pos, "x-sha256", 8)) {
				if (parse_sha64(hdr_buf + vpos, vlen, want_sha) == 0) has_sha = 1;
			} else if (klen == 13 && eq_ci_n(hdr_buf + pos, "x-force-erase", 13)) {
				if (vlen == 1 && hdr_buf[vpos] == '1') force_erase = 1;
			}
		}
		pos = nl + 2;
	}

	if (mlen == 3 && eq_n(method, "GET", 3) && ulen == 7 && eq_n(uri, "/status", 7))
		return handle_status(cfd);

	if (mlen == 4 && eq_n(method, "POST", 4) && ulen == 8 && eq_n(uri, "/mt76-fw", 8)) {
		if (!has_clen || !has_sha) {
			send_http(cfd, 400, "Bad Request", "{\"error\":\"missing_length_or_sha256\"}\n");
			return 0;
		}
		int rc = stream_body_and_verify(cfd, "/tmp/mt76-fw.tar.gz",
						hdr_buf + hdr_end, hlen - (size_t)hdr_end,
						content_len, want_sha);
		if (rc) {
			send_http(cfd, 400, "Bad Request", "{\"ok\":false,\"error\":\"sha256_or_io\"}\n");
			return 0;
		}
		char body[96];
		char *p = append_str(body, "{\"ok\":true,\"bytes\":");
		p = append_int(p, (long)content_len);
		p = append_str(p, "}\n");
		*p = 0;
		send_http(cfd, 200, "OK", body);
		return 0;
	}

	if (mlen == 4 && eq_n(method, "POST", 4) && ulen == 10 && eq_n(uri, "/provision", 10)) {
		if (!has_clen || !has_sha) {
			send_http(cfd, 400, "Bad Request", "{\"error\":\"missing_length_or_sha256\"}\n");
			return 0;
		}
		int rc = stream_body_and_verify(cfd, "/tmp/bundle.tar.gz",
						hdr_buf + hdr_end, hlen - (size_t)hdr_end,
						content_len, want_sha);
		if (rc) {
			send_http(cfd, 400, "Bad Request", "{\"ok\":false,\"error\":\"sha256_or_io\"}\n");
			return 0;
		}
		SYS1(NR_UNLINK, "/tmp/z500-force-erase");
		if (force_erase) {
			long f = SYS3(NR_OPEN, "/tmp/z500-force-erase", 1 | 64 | 512, 0600);
			if (f >= 0) SYS1(NR_CLOSE, f);
		}
		char *argv[] = {"/bin/sh", "/usr/libexec/z500/apply-provision", 0};
		int ap_rc = run_prog("/bin/sh", argv, envp);
		if (ap_rc != 0) {
			char body[96];
			char *p = append_str(body, "{\"ok\":false,\"apply_rc\":");
			p = append_int(p, ap_rc);
			p = append_str(p, "}\n");
			*p = 0;
			send_http(cfd, 500, "Internal Server Error", body);
			return 0;
		}
		send_http(cfd, 200, "OK", "{\"ok\":true,\"rebooting\":true}\n");
		return 1;
	}

	send_http(cfd, 404, "Not Found", "{\"error\":\"not_found\"}\n");
	return 0;
}

int z5_main(int argc, char **argv, char **envp)
{
	(void)argc;
	(void)argv;
	int sfd = (int)SYS3(NR_SOCKET, 2 /* AF_INET */, 1 /* SOCK_STREAM */, 0);
	if (sfd < 0) return 1;
	int one = 1;
	SYS5(NR_SETSOCKOPT, sfd, 1 /* SOL_SOCKET */, 2 /* SO_REUSEADDR */, &one, sizeof(one));
	struct {
		uint16_t sin_family;
		uint16_t sin_port;
		uint32_t sin_addr;
		unsigned char sin_zero[8];
	} addr = { 2, (uint16_t)((8855 >> 8) | ((8855 & 0xff) << 8)), 0, {0} };
	if (SYS3(NR_BIND, sfd, &addr, sizeof(addr)) != 0) {
		SYS1(NR_CLOSE, sfd);
		return 2;
	}
	if (SYS2(NR_LISTEN, sfd, 4) != 0) {
		SYS1(NR_CLOSE, sfd);
		return 3;
	}
	logmsg("Z500_PROVISION_HTTPD_READY port=8855\n");
	for (;;) {
		int cfd = (int)SYS3(NR_ACCEPT, sfd, 0, 0);
		if (cfd < 0) continue;
		int do_reboot = handle_client(cfd, envp);
		SYS1(NR_CLOSE, cfd);
		if (do_reboot) {
			SYS1(NR_CLOSE, sfd);
			struct { long sec, nsec; } ts = {1, 500000000L};
			SYS2(NR_NANOSLEEP, &ts, 0);
			char *rb_argv[] = {"/usr/libexec/z500/reboot-now", 0};
			SYS3(NR_EXECVE, "/usr/libexec/z500/reboot-now", rb_argv, envp);
			return 0;
		}
	}
}
