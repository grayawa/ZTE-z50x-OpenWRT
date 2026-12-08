/* SPDX-License-Identifier: GPL-2.0-only */
/* Pure freestanding Z500 slot-1 verification and slot-2 update layout helpers. */
#ifndef Z500_SLOT2_LAYOUT_H
#define Z500_SLOT2_LAYOUT_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/string.h>
#else
#include <stddef.h>
#include <stdint.h>
#include <string.h>
typedef uint8_t u8;
typedef uint32_t u32;
#endif

#define Z5_SLOT2_ERASE_BYTES 131072U
#define Z5_SLOT2_PAGE_BYTES 2048U
#define Z5_SLOT2_SPARE_VIEW_BYTES 2112U
#define Z5_SLOT2_BLOCKS 28U
#define Z5_SLOT2_KERNEL_BYTES (Z5_SLOT2_BLOCKS * Z5_SLOT2_ERASE_BYTES)
#define Z5_SLOT2_PREFIX_BYTES 32U
#define Z5_SLOT2_MAX_IMAGE_BYTES (Z5_SLOT2_KERNEL_BYTES - Z5_SLOT2_PREFIX_BYTES)
#define Z5_SLOT1_KERNEL_FIRST_BLOCK 56U
#define Z5_SLOT1_VERSION_BLOCK 183U
#define Z5_SLOT2_KERNEL_FIRST_BLOCK 256U
#define Z5_SLOT2_VERSION_BLOCK 383U

static inline u32 z5_slot2_be32(const u8 *p)
{
	return ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | (u32)p[3];
}

static inline u32 z5_slot2_le32(const u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static inline void z5_slot2_put_le32(u8 *p, u32 v)
{
	p[0] = (u8)(v & 0xffU);
	p[1] = (u8)((v >> 8) & 0xffU);
	p[2] = (u8)((v >> 16) & 0xffU);
	p[3] = (u8)((v >> 24) & 0xffU);
}

static inline u32 z5_slot2_crc32(const u8 *data, size_t len)
{
	static const u32 table[16] = {
		0x00000000U, 0x1db71064U, 0x3b6e20c8U, 0x26d930acU,
		0x76dc4190U, 0x6b6b51f4U, 0x4db26158U, 0x5005713cU,
		0xedb88320U, 0xf00f9344U, 0xd6d6a3e8U, 0xcb61b38cU,
		0x9b64c2b0U, 0x86d3d2d4U, 0xa00ae278U, 0xbdbdf21cU,
	};
	u32 crc = 0xffffffffU;

	for (size_t i = 0; i < len; ++i) {
		crc ^= data[i];
		crc = (crc >> 4) ^ table[crc & 0x0fU];
		crc = (crc >> 4) ^ table[crc & 0x0fU];
	}
	return crc ^ 0xffffffffU;
}

static inline int z5_slot2_name_allowed(const u8 *name32)
{
	static const char universal[32] = "Z500 OPENWRT UNIVERSAL";
	static const char quiesce[32] = "Z500 V11 UBI QUIESCE";
	static const char native_v11[32] = "Z500 NATIVE V11";

	return !memcmp(name32, universal, 32) ||
	       !memcmp(name32, quiesce, 32) ||
	       !memcmp(name32, native_v11, 32);
}

static inline int z5_verify_uimage_common(const u8 *img, size_t len, int check_z500_entry,
					  int check_name, u32 *out_data_crc)
{
	u8 hdr[64];
	u32 magic, hcrc, payload, load, entry, dcrc;

	if (!img || len < 64 || len > Z5_SLOT2_MAX_IMAGE_BYTES)
		return -22;
	memcpy(hdr, img, 64);
	magic = z5_slot2_be32(hdr);
	hcrc = z5_slot2_be32(hdr + 4);
	payload = z5_slot2_be32(hdr + 12);
	load = z5_slot2_be32(hdr + 16);
	entry = z5_slot2_be32(hdr + 20);
	dcrc = z5_slot2_be32(hdr + 24);
	if (magic != 0x27051956U || payload > (u32)(len - 64))
		return -22;
	if (check_z500_entry) {
		if (payload != (u32)(len - 64))
			return -22;
		if (load != 0x42000000U || entry != 0x00050042U)
			return -22;
		if (hdr[28] != 5 || hdr[29] != 2 || hdr[30] != 1 || hdr[31] != 0)
			return -22;
	} else {
		if (hdr[28] != 5 || hdr[29] != 2 || hdr[30] != 2 || hdr[31] != 0)
			return -22;
	}
	if (check_name && !z5_slot2_name_allowed(hdr + 32))
		return -22;
	memset(hdr + 4, 0, 4);
	if (z5_slot2_crc32(hdr, 64) != hcrc)
		return -74;
	if (z5_slot2_crc32(img + 64, payload) != dcrc)
		return -74;
	if (out_data_crc)
		*out_data_crc = dcrc;
	return 0;
}

static inline int z5_slot2_verify_uimage(const u8 *img, size_t len, int check_name, u32 *out_data_crc)
{
	return z5_verify_uimage_common(img, len, 1, check_name, out_data_crc);
}

static inline int z5_slot2_version_valid(const u8 *hdr)
{
	static const u8 magic[16] = {
		0x33, 0x33, 0x33, 0x33, 0x66, 0x66, 0x66, 0x66,
		0x99, 0x99, 0x99, 0x99, 0xcc, 0xcc, 0xcc, 0xcc,
	};

	if (!hdr)
		return 0;
	if (z5_slot2_le32(hdr + 4) != 0)
		return 0;
	if (memcmp(hdr + 0xf4, magic, 16) != 0)
		return 0;
	if (z5_slot2_crc32(hdr, 164) != z5_slot2_le32(hdr + 0xa4))
		return 0;
	if (z5_slot2_crc32(hdr, 508) != z5_slot2_le32(hdr + 0x1fc))
		return 0;
	return 1;
}

/*
 * Stock Slot 1 version header only checks the 164-byte CRC (its 508-byte CRC
 * differs by factory convention) and covers uImage + trailing vendor block.
 */
static inline int z5_slot1_verify(const u8 *slot1, const u8 *ver1, u32 *out_seq1)
{
	static const u8 vmagic[16] = {
		0x33, 0x33, 0x33, 0x33, 0x66, 0x66, 0x66, 0x66,
		0x99, 0x99, 0x99, 0x99, 0xcc, 0xcc, 0xcc, 0xcc,
	};
	static const u8 kernel_magic[16] = {
		0x33, 0x33, 0x33, 0x33, 0xcc, 0xcc, 0xcc, 0xcc,
		0x88, 0x88, 0x88, 0x88, 0xdd, 0xdd, 0xdd, 0xdd,
	};
	u32 seq1, ksize, kcrc;

	if (!slot1 || !ver1)
		return -22;
	if (z5_slot2_le32(ver1 + 4) != 0 || memcmp(ver1 + 0xf4, vmagic, 16) != 0)
		return -74;
	if (z5_slot2_crc32(ver1, 164) != z5_slot2_le32(ver1 + 0xa4))
		return -74;
	seq1 = z5_slot2_le32(ver1 + 0x1f4);
	if (seq1 == 0 || seq1 >= 0xfffffffeU)
		return -74;
	ksize = z5_slot2_le32(ver1 + 0x34);
	if (ksize < 64 || ksize > Z5_SLOT2_MAX_IMAGE_BYTES)
		return -74;
	if (memcmp(slot1, kernel_magic, 16) != 0)
		return -74;
	kcrc = z5_slot2_le32(ver1 + 0x3c);
	if (z5_slot2_crc32(slot1 + Z5_SLOT2_PREFIX_BYTES, ksize) != kcrc)
		return -74;
	if (z5_verify_uimage_common(slot1 + Z5_SLOT2_PREFIX_BYTES, ksize, 0, 0, NULL))
		return -74;
	if (out_seq1)
		*out_seq1 = seq1;
	return 0;
}

static inline int z5_slot2_prepare_update(
	const u8 *old_slot,
	const u8 *old_ver,
	const u8 *img,
	size_t img_len,
	u8 *new_slot,
	u8 *new_ver_page,
	unsigned *out_pages,
	u32 *out_old_seq,
	u32 *out_new_seq)
{
	static const u8 kernel_magic[16] = {
		0x33, 0x33, 0x33, 0x33, 0xcc, 0xcc, 0xcc, 0xcc,
		0x88, 0x88, 0x88, 0x88, 0xdd, 0xdd, 0xdd, 0xdd,
	};
	u32 old_seq, old_size, old_crc, new_crc;
	size_t total_stream;
	int ret;

	if (!old_slot || !old_ver || !img || !new_slot || !new_ver_page || !out_pages)
		return -22;
	if (!z5_slot2_version_valid(old_ver))
		return -74;
	for (size_t i = 512; i < Z5_SLOT2_ERASE_BYTES; ++i) {
		if (old_ver[i] != 0xff)
			return -74;
	}
	old_seq = z5_slot2_le32(old_ver + 0x1f4);
	if (old_seq == 0 || old_seq >= 0xfffffffeU)
		return -22;
	old_size = z5_slot2_le32(old_ver + 0x34);
	if (old_size < 64 || old_size > Z5_SLOT2_MAX_IMAGE_BYTES)
		return -74;
	if (memcmp(old_slot, kernel_magic, 16) != 0)
		return -74;
	old_crc = z5_slot2_le32(old_ver + 0x3c);
	if (z5_slot2_crc32(old_slot + Z5_SLOT2_PREFIX_BYTES, old_size) != old_crc)
		return -74;
	ret = z5_slot2_verify_uimage(old_slot + Z5_SLOT2_PREFIX_BYTES, old_size, 0, NULL);
	if (ret)
		return ret;
	ret = z5_slot2_verify_uimage(img, img_len, 1, NULL);
	if (ret)
		return ret;

	memset(new_slot, 0xff, Z5_SLOT2_KERNEL_BYTES);
	memcpy(new_slot, old_slot, Z5_SLOT2_PREFIX_BYTES);
	memcpy(new_slot + Z5_SLOT2_PREFIX_BYTES, img, img_len);

	new_crc = z5_slot2_crc32(img, img_len);
	memset(new_ver_page, 0xff, Z5_SLOT2_PAGE_BYTES);
	memcpy(new_ver_page, old_ver, 512);
	z5_slot2_put_le32(new_ver_page + 0x34, (u32)img_len);
	z5_slot2_put_le32(new_ver_page + 0x3c, new_crc);
	z5_slot2_put_le32(new_ver_page + 0x40, 0);
	z5_slot2_put_le32(new_ver_page + 0x1f4, old_seq + 1U);
	z5_slot2_put_le32(new_ver_page + 0xa4, z5_slot2_crc32(new_ver_page, 164));
	z5_slot2_put_le32(new_ver_page + 0x1fc, z5_slot2_crc32(new_ver_page, 508));

	if (!z5_slot2_version_valid(new_ver_page))
		return -5;

	total_stream = Z5_SLOT2_PREFIX_BYTES + img_len;
	*out_pages = (unsigned)((total_stream + Z5_SLOT2_PAGE_BYTES - 1U) / Z5_SLOT2_PAGE_BYTES);
	if (out_old_seq)
		*out_old_seq = old_seq;
	if (out_new_seq)
		*out_new_seq = old_seq + 1U;
	return 0;
}

#endif
