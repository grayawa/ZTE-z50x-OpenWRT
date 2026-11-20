/* SPDX-License-Identifier: MIT */
/* Stage a validated static-volume record in the existing boot tmpfs. */
#include "record.h"

#if defined(Z5_CONFIG_TEST_FILE_MTD) && !defined(Z5_CONFIG_FS)
#error Test-only MTD emulation requires an isolated filesystem prefix
#endif

#ifndef Z5_CONFIG_FS
#define Z5_CONFIG_FS ""
#endif
#define SYS Z5_CONFIG_FS "/sys/class/ubi/"
#define RAM Z5_CONFIG_FS "/.z5-boot/ram/config"
#define ARM_IO(n, a, b, c) arm_io(n, (long)(a), (long)(b), (long)(c))

static long arm_io(long nr, long first, long second, long third)
{
    register long r0 __asm__("r0") = first;
    register long r1 __asm__("r1") = second;
    register long r2 __asm__("r2") = third;
    register long r7 __asm__("r7") = nr;
    __asm__ volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory", "cc");
    return r0;
}

#ifndef Z5_CONFIG_RAW_BANKS
struct volume {
    const char *name_path, *name, *type, *reservation, *marker, *corruption, *size, *node;
};

#define VOLUME(n, bank) { \
    SYS "ubi0_" n "/name", "z500-config-" bank "\n", SYS "ubi0_" n "/type", \
    SYS "ubi0_" n "/reserved_ebs", SYS "ubi0_" n "/upd_marker", \
    SYS "ubi0_" n "/corrupted", SYS "ubi0_" n "/data_bytes", Z5_CONFIG_FS "/dev/ubi0_" n \
}
#endif

static uint8_t a[Z5_CONFIG_MAX_RECORD + 1], b[Z5_CONFIG_MAX_RECORD + 1];

static long read_fd(long fd, uint8_t *bytes, size_t capacity)
{
    size_t length = 0;
    long status = 0;
    while (length < capacity) {
        status = ARM_IO(3, fd, bytes + length, capacity - length);
        if (status <= 0)
            break;
        length += (size_t)status;
    }
    return status < 0 ? status : (long)length;
}

static long read_file(const char *path, uint8_t *bytes, size_t capacity)
{
    long fd = ARM_IO(5, path, 0, 0);
    if (fd < 0)
        return fd;
    const long status = read_fd(fd, bytes, capacity);
    const long closed = ARM_IO(6, fd, 0, 0);
    if (status < 0)
        return status;
    return closed ? closed : status;
}

static int exact(const uint8_t *left, const uint8_t *right, size_t length)
{
    for (size_t index = 0; index < length; ++index) {
        if (left[index] != right[index])
            return 0;
    }
    return 1;
}

static int field(const char *path, const char *expected)
{
    uint8_t data[36];
    size_t length = 0;
    while (expected[length])
        ++length;
    return read_file(path, data, sizeof(data)) == (long)length &&
           exact(data, (const uint8_t *)expected, length);
}

#ifndef Z5_CONFIG_RAW_BANKS
static size_t read_volume(const struct volume *vol, uint8_t *buffer)
{
    if (!field(vol->name_path, vol->name) || !field(vol->type, "static\n") ||
        !field(vol->reservation, "1\n") || !field(vol->marker, "0\n") ||
        !field(vol->corruption, "0\n"))
        return 0;

    uint8_t size[10];
    const long length = read_file(vol->size, size, sizeof(size));
    if (length < 2 || length > 6 || size[length - 1] != '\n')
        return 0;
    uint32_t expected = 0;
    for (long i = 0; i < length - 1; ++i) {
        if (size[i] < '0' || size[i] > '9')
            return 0;
        expected = 10 * expected + (uint32_t)(size[i] - '0');
    }
    if (expected < 64 || expected > Z5_CONFIG_MAX_RECORD)
        return 0;
    return read_file(vol->node, buffer, expected + 1) == (long)expected ? expected : 0;
}
#else
enum { RAW_PAGE = 2048, RAW_ERASE = 131072 };

static size_t read_raw(long fd, long offset, uint8_t *buffer)
{
    uint8_t commit[RAW_PAGE];
    int64_t bad_block = offset;
    long commit_offset = offset + 27 * RAW_PAGE;
    const long bad = ARM_IO(54, fd, 0x40084d0b, &bad_block);
#ifdef Z5_CONFIG_TEST_FILE_MTD
    if (bad != 0 && bad != -25)
#else
    if (bad)
#endif
        return 0;
    if (ARM_IO(19, fd, commit_offset, 0) != commit_offset ||
        read_fd(fd, commit, RAW_PAGE) != RAW_PAGE)
        return 0;
    const size_t size = z5_config_raw_size(commit);
    const long data_offset = offset + 2 * RAW_PAGE;
    if (!size || ARM_IO(19, fd, data_offset, 0) != data_offset ||
        read_fd(fd, buffer, size) != (long)size)
        return 0;
    return z5_config_raw_committed(buffer, size, commit) ? size : 0;
}
#endif

static int stage_file(const char *path, const uint8_t *bytes, size_t length, uint8_t *verify)
{
    long fd = ARM_IO(5, path, 1 | 64 | 128, 0644);
    if (fd < 0)
        return 0;
    size_t offset = 0;
    while (offset < length) {
        const long status = ARM_IO(4, fd, bytes + offset, length - offset);
        if (status <= 0)
            break;
        offset += (size_t)status;
    }
    return !ARM_IO(6, fd, 0, 0) && offset == length &&
           read_file(path, verify, length + 1) == (long)length && exact(bytes, verify, length);
}

/* The caller only includes the staged lower directory when this returns 1 or 2. */
int z5_config_stage(void)
{
    static const char *const output[Z5_CONFIG_FILE_COUNT] = {
        RAM "/etc/z5netifd-config/network", RAM "/etc/z5dnsmasq.conf", RAM "/etc/z5nat.nft",
    };
    if (!field(SYS "ubi0/ro_mode", "1\n"))
        return 0;
#ifndef Z5_CONFIG_RAW_BANKS
    static const struct volume left = VOLUME("1", "a"), right = VOLUME("2", "b");
    const size_t a_length = read_volume(&left, a), b_length = read_volume(&right, b);
#else
    if (!field(SYS "ubi0/mtd_num", "0\n") ||
        !field(Z5_CONFIG_FS "/sys/class/mtd/mtd0/size", "8126464\n") ||
        !field(Z5_CONFIG_FS "/sys/class/mtd/mtd1/name", "z500-c9a1-config-ro\n") ||
        !field(Z5_CONFIG_FS "/sys/class/mtd/mtd1/flags", "0x0\n") ||
        !field(Z5_CONFIG_FS "/sys/class/mtd/mtd1/size", "262144\n") ||
        !field(Z5_CONFIG_FS "/sys/class/mtd/mtd1/dev", "90:2\n"))
        return 0;
    const long fd = ARM_IO(5, Z5_CONFIG_FS "/dev/mtd1", 0, 0);
    if (fd < 0)
        return 0;
    const size_t a_length = read_raw(fd, 0, a), b_length = read_raw(fd, RAW_ERASE, b);
    if (ARM_IO(6, fd, 0, 0))
        return 0;
#endif
    struct z5_config_record chosen;
    const int selection = z5_config_choose(a, a_length, b, b_length, &chosen);
    if (!selection)
        return 0;
    if (ARM_IO(39, RAM, 0755, 0) || ARM_IO(39, RAM "/etc", 0755, 0) ||
        ARM_IO(39, RAM "/etc/z5netifd-config", 0755, 0))
        return 0;
    uint8_t *verify = selection == 1 ? b : a;
    for (unsigned index = 0; index < Z5_CONFIG_FILE_COUNT; ++index) {
        if (!stage_file(output[index], chosen.files[index], chosen.lengths[index], verify))
            return 0;
    }
    return selection;
}
