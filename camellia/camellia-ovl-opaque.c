/* Change blending only for the bootloader layer scanning out the Camellia fb. */
#include <asm/unistd.h>
#include <linux/fcntl.h>
#include <linux/mman.h>
#include <stdint.h>

static long call(long nr, long a, long b, long c, long d, long e, long f)
{
    register long x0 asm("x0") = a;
    register long x1 asm("x1") = b;
    register long x2 asm("x2") = c;
    register long x3 asm("x3") = d;
    register long x4 asm("x4") = e;
    register long x5 asm("x5") = f;
    register long x8 asm("x8") = nr;
    asm volatile("svc 0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x4),
                 "r"(x5), "r"(x8) : "memory");
    return x0;
}

static void show(uint32_t word)
{
    const char hex[] = "0123456789abcdef";
    char line[9];
    for (unsigned int byte = 0; byte < 8; byte++)
        line[byte] = hex[(word >> (28 - 4 * byte)) & 15];
    line[8] = '\n';
    call(__NR_write, 1, (long)line, sizeof(line), 0, 0, 0);
}

static int probe(int change)
{
    int fd = call(__NR_openat, AT_FDCWD, (long)"/dev/mem",
                  change ? O_RDWR | O_SYNC : O_RDONLY | O_SYNC, 0, 0, 0);
    if (fd < 0)
        return 1;
    unsigned int matched = 0;
    for (uint32_t addr = 0x14005000; addr <= 0x14006000; addr += 0x1000) {
        long map = call(__NR_mmap, 0, 4096, PROT_READ | (change ? PROT_WRITE : 0),
                        MAP_SHARED, fd, addr);
        if (map < 0)
            return 2;
        volatile uint32_t *reg = (void *) map;
        uint32_t enabled = reg[0x2c / 4] & 15;
        show(addr);
        show(enabled);
        for (unsigned int i = 0; i < 4; i++) {
            if (!(enabled & (1U << i)))
                continue;
            unsigned int step = 0x20 * i;
            uint32_t source = reg[(0xf40 + step) / 4];
            uint32_t size = reg[(0x38 + step) / 4];
            uint32_t config = reg[(0x30 + step) / 4];
            uint32_t pitch = reg[(0x44 + step) / 4];
            show(source);
            show(size);
            show(config);
            show(pitch);
            if (source != 0x7ba10000 || size != ((2400U << 16) | 1080) ||
                (pitch & 0xffff) != 4352)
                continue;
            matched++;
            if (change) {
                reg[(0x44 + step) / 4] = pitch | (1U << 28);
                show(reg[(0x44 + step) / 4]);
            }
        }
        call(__NR_munmap, map, 4096, 0, 0, 0, 0);
    }
    return matched == 1 ? 0 : 3;
}

__attribute__((used)) void run(long argc)
{
    call(__NR_exit, probe(argc == 2), 0, 0, 0, 0, 0);
    for (;;)
        asm volatile("wfe");
}

asm(".global _start\n_start:\nldr x0, [sp]\nb run\n");
