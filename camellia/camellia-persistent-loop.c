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

static int matches_ext4_uuid(int fd, const char *expected)
{
    unsigned char superblock[1024];
    char uuid[37];
    const unsigned char *id = superblock + 0x68;

    if (pread(fd, superblock, sizeof(superblock), STATE_OFFSET + 1024) !=
            sizeof(superblock) ||
        superblock[0x38] != 0x53 || superblock[0x39] != 0xef)
        return 0;

    snprintf(uuid, sizeof(uuid),
             "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
             id[0], id[1], id[2], id[3], id[4], id[5], id[6], id[7],
             id[8], id[9], id[10], id[11], id[12], id[13], id[14], id[15]);
    return strcmp(uuid, expected) == 0;
}

int main(int argc, char **argv)
{
    if (argc != 4)
        return 1;

    char *end;
    errno = 0;
    uint64_t iso_sectors = strtoull(argv[2], &end, 10);
    if (errno || end == argv[2] || *end || !iso_sectors ||
        iso_sectors > STATE_OFFSET / 512)
        return 1;

    int backing = open(argv[1], O_RDWR | O_CLOEXEC);
    uint64_t capacity;
    if (backing < 0 || ioctl(backing, BLKGETSIZE64, &capacity) < 0 ||
        capacity < STATE_OFFSET + STATE_SIZE ||
        !matches_ext4_uuid(backing, argv[3])) {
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
            .lo_offset = STATE_OFFSET,
            .lo_sizelimit = STATE_SIZE,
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
