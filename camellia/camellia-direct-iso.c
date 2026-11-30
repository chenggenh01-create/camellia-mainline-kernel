#define _GNU_SOURCE
#include <arpa/inet.h>
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fs.h>
#include <linux/nbd.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#define UFS_SECTOR 4096U
#define ISO_SECTOR 2048U
#define MAX_REQUEST (1024U * 1024U)

static unsigned char data[MAX_REQUEST + UFS_SECTOR] __attribute__((aligned(UFS_SECTOR)));

struct extent {
    uint64_t offset;
    uint64_t size;
};

static uint32_t iso_u32(const unsigned char *field)
{
    uint32_t value;
    memcpy(&value, field, sizeof(value));
    return le32toh(value);
}

/* ISO9660 uses 2 KiB sectors, while the backing partition requires 4 KiB I/O. */
static unsigned char *read_aligned(int media, uint64_t offset, size_t length)
{
    size_t skip = offset % UFS_SECTOR;
    size_t bytes = (skip + length + UFS_SECTOR - 1) & ~(size_t)(UFS_SECTOR - 1);
    ssize_t count;
    do {
        count = pread(media, data, bytes, offset - skip);
    } while (count < 0 && errno == EINTR);
    return count == (ssize_t)bytes ? data + skip : NULL;
}

static struct extent iso_extent(const unsigned char *record)
{
    return (struct extent) {
        .offset = (uint64_t)iso_u32(record + 2) * ISO_SECTOR,
        .size = iso_u32(record + 10),
    };
}

static int valid_extent(struct extent file, uint64_t size)
{
    return file.size && file.offset < size && file.size <= size - file.offset;
}

static struct extent find_entry(int media, struct extent directory, uint64_t image_size,
                                const char *name, unsigned char flags)
{
    size_t name_length = strlen(name);
    if (!valid_extent(directory, image_size))
        return (struct extent) {0};

    for (uint64_t offset = 0; offset < directory.size; offset += ISO_SECTOR) {
        size_t length = directory.size - offset < ISO_SECTOR ?
                        directory.size - offset : ISO_SECTOR;
        const unsigned char *sector = read_aligned(media, directory.offset + offset, length);
        if (!sector)
            break;

        for (size_t pos = 0; pos < length && sector[pos]; pos += sector[pos]) {
            const unsigned char *record = sector + pos;
            size_t record_length = record[0];
            if (record_length < 34 || record_length > length - pos)
                break;
            if (record[32] == name_length && record_length >= 33 + name_length &&
                !record[1] && record[25] == flags && !record[26] && !record[27] &&
                memcmp(record + 33, name, name_length) == 0)
                return iso_extent(record);
        }
    }
    return (struct extent) {0};
}

static int transfer(int fd, void *buffer, size_t length, int sending)
{
    unsigned char *cursor = buffer;
    while (length) {
        ssize_t count = sending ? write(fd, cursor, length) : read(fd, cursor, length);
        if (count < 0 && errno == EINTR)
            continue;
        if (count <= 0)
            return -1;
        cursor += count;
        length -= count;
    }
    return 0;
}

static int serve(int sock, int media, struct extent file)
{
    struct nbd_request request;
    while (transfer(sock, &request, sizeof(request), 0) == 0) {
        uint32_t type = ntohl(request.type);
        if (ntohl(request.magic) != NBD_REQUEST_MAGIC)
            return 1;
        if (type == NBD_CMD_DISC)
            return 0;

        uint64_t offset = be64toh(request.from);
        uint32_t length = ntohl(request.len);
        struct nbd_reply reply = { .magic = htonl(NBD_REPLY_MAGIC) };
        memcpy(reply.handle, request.handle, sizeof(reply.handle));
        if (type != NBD_CMD_READ)
            return 1;

        unsigned char *payload = NULL;
        if (length && length <= MAX_REQUEST && offset <= file.size && length <= file.size - offset)
            payload = read_aligned(media, file.offset + offset, length);
        if (!payload)
            reply.error = htonl(EIO);
        if (transfer(sock, &reply, sizeof(reply), 1) < 0)
            return 1;
        if (payload && transfer(sock, payload, length, 1) < 0)
            return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3 && argc != 4)
        return 1;
    int media = open(argv[1], O_RDONLY | O_DIRECT | O_CLOEXEC);
    uint64_t storage;
    unsigned int sector;
    if (media < 0 || ioctl(media, BLKGETSIZE64, &storage) < 0 ||
        ioctl(media, BLKSSZGET, &sector) < 0 || sector != UFS_SECTOR ||
        !read_aligned(media, 16 * ISO_SECTOR, ISO_SECTOR) ||
        memcmp(data, "\1CD001\1", 7) != 0) {
        fputs("Cannot read the ISO volume descriptor through direct I/O\n", stderr);
        return 1;
    }
    uint64_t image_size = (uint64_t)iso_u32(data + 80) * ISO_SECTOR;
    if (image_size < 17 * ISO_SECTOR ||
        ((image_size + UFS_SECTOR - 1) & ~(uint64_t)(UFS_SECTOR - 1)) > storage)
        return 1;

    struct extent file = { .size = image_size };
    if (argc == 4) {
        struct extent root = iso_extent(data + 156);
        struct extent live = find_entry(media, root, image_size, "LIVE", 2);
        file = find_entry(media, live, image_size, argv[3], 0);
        if (!valid_extent(file, image_size) || file.size % ISO_SECTOR) {
            fprintf(stderr, "Cannot expose ISO file %s as a block device\n", argv[3]);
            return 1;
        }
    }

    int sock[2];
    int block = open(argv[2], O_RDWR | O_CLOEXEC);
    if (block < 0 || socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sock) < 0 ||
        ioctl(block, NBD_SET_SOCK, sock[0]) < 0 ||
        ioctl(block, NBD_SET_BLKSIZE, ISO_SECTOR) < 0 ||
        ioctl(block, NBD_SET_SIZE_BLOCKS, (unsigned long)(file.size / ISO_SECTOR)) < 0 ||
        ioctl(block, NBD_SET_FLAGS, NBD_FLAG_READ_ONLY) < 0) {
        perror("Configure the ISO block device");
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);
    pid_t reader = fork();
    if (reader < 0) {
        perror("Start the ISO reader");
        return 1;
    }
    if (reader == 0) {
        close(block);
        close(sock[0]);
        _exit(serve(sock[1], media, file));
    }
    close(media);
    close(sock[0]);
    close(sock[1]);
    int status = ioctl(block, NBD_DO_IT);
    if (status < 0 && errno != EPIPE)
        perror("Serve the ISO block device");
    ioctl(block, NBD_CLEAR_SOCK);
    close(block);
    kill(reader, SIGTERM);
    waitpid(reader, NULL, 0);
    return status < 0;
}
