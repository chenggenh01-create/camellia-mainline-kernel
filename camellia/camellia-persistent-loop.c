// SPDX-License-Identifier: GPL-2.0-only
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/fs.h>
#include <linux/loop.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define GIB (UINT64_C(1024) * 1024 * 1024)
#define STATE_OFFSET (48 * GIB)
#define STATE_SIZE (4 * GIB)

static int matches_ext4_uuid(int fd, uint64_t offset, const char *expected)
{
    unsigned char superblock[1024];
    char uuid[37];
    const unsigned char *id = superblock + 0x68;

    if (pread(fd, superblock, sizeof(superblock), offset + 1024) !=
            sizeof(superblock) ||
        superblock[0x38] != 0x53 || superblock[0x39] != 0xef)
        return 0;

    snprintf(uuid, sizeof(uuid),
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7],
             id[8], id[9], id[10], id[11], id[12], id[13], id[14], id[15]);
    return strcmp(uuid, expected) == 0;
}

static uint64_t parse_positive(const char *value)
{
    char *end;
    errno = 0;
    uint64_t result = strtoull(value, &end, 10);
    if (value[0] < '0' || value[0] > '9' || errno || *end)
        return 0;
    return result;
}

int main(int argc, char **argv)
{
    if (argc != 4 && argc != 6)
        return 1;

    uint64_t offset_gib = argc == 6 ? parse_positive(argv[4]) : STATE_OFFSET / GIB;
    uint64_t size_gib = argc == 6 ? parse_positive(argv[5]) : STATE_SIZE / GIB;
    if (!offset_gib || !size_gib || offset_gib > INT64_MAX / GIB ||
        size_gib > (INT64_MAX / GIB) - offset_gib)
        return 1;
    uint64_t offset = offset_gib * GIB;
    uint64_t size = size_gib * GIB;
    uint64_t iso_sectors = parse_positive(argv[2]);
    if (!iso_sectors || iso_sectors > offset / 512)
        return 1;

    int backing = open(argv[1], O_RDWR | O_CLOEXEC);
    uint64_t capacity;
    if (backing < 0 || ioctl(backing, BLKGETSIZE64, &capacity) < 0 ||
        capacity < offset + size ||
        !matches_ext4_uuid(backing, offset, argv[3])) {
        fputs("Deepin persistence volume did not match the configured range and UUID\n",
              stderr);
        return 1;
    }

    int control = open("/dev/loop-control", O_RDWR | O_CLOEXEC);
    int index = control < 0 ? -1 : ioctl(control, LOOP_CTL_GET_FREE);
    if (index < 0) {
        perror("Allocate persistence loop device");
        return 1;
    }
    char device[32];
    snprintf(device, sizeof(device), "/dev/loop%d", index);

    int fd = open(device, O_RDWR | O_CLOEXEC);
    struct loop_config config = {
        .fd = backing,
        .block_size = 4096,
        .info = {
            .lo_offset = offset,
            .lo_sizelimit = size,
            .lo_flags = LO_FLAGS_DIRECT_IO,
        },
    };
    if (fd < 0 || ioctl(fd, LOOP_CONFIGURE, &config) < 0) {
        perror("Configure persistence loop device");
        return 1;
    }
    puts(device);
    return 0;
}
