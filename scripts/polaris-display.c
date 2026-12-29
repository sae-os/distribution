/* Native display smoke test for the opt-in Polaris lab image. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <saeos/display.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

int main(void) {
    assert(getuid() != 0);
    int seat = ioctl(0, SAEOS_VT_ACQUIRE, 0);
    assert(seat >= 0);
    int fd = ioctl(seat, SAEOS_VT_OPEN_GPU, 0);
    assert(fd >= 0);
    struct saeos_gpu_info info = {0};
    assert(ioctl(fd, SAEOS_GPU_INFO, &info) == 0);
    printf("GPU %x %.*s\n", info.pci, (int)info.name_len, info.name);
    assert(info.output_count == 1 && (info.capabilities & SAEOS_CAP_ASYNC));
    assert(info.name_len == 12 && !memcmp(info.name, "Polaris HDMI", 12));
    struct saeos_gpu_topology topo = {0};
    assert(ioctl(fd, SAEOS_GPU_TOPOLOGY, &topo) == 0);
    assert(topo.entries[0].flags & SAEOS_OUTPUT_CONNECTED);
    unsigned mask = 1;
    assert(ioctl(fd, SAEOS_GPU_CLAIM, &mask) == 0);
    unsigned handles[2];
    for (unsigned b = 0; b < 2; b++) {
        struct saeos_gpu_allocate alloc = {0};
        int handle = ioctl(fd, SAEOS_GPU_ALLOCATE, &alloc);
        assert(handle > 0);
        handles[b] = handle;
        struct saeos_gpu_buffer req = {.output_id = handle};
        assert(ioctl(fd, SAEOS_GPU_BUFFER, &req) == 0);
        assert(req.buf.format == SAEOS_FORMAT_BGRX8888 && req.buf.stride == 5120);
        assert(req.buf.width == 1280 && req.buf.height == 720 && req.buf.size == 3686400);
        unsigned *p = mmap(NULL, req.buf.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, req.buf.offset);
        assert(p != MAP_FAILED);
        for (unsigned y = 0; y < 720; y++)
            for (unsigned x = 0; x < 1280; x++)
                p[y*1280+x] = x < 6 || x >= 1274 || y < 6 || y >= 714 ? 0xffffff :
                    x < 426 ? 0xff0000 : x < 853 ? 0x00ff00 : b ? 0x0000ff : 0x000080;
        assert(munmap(p, req.buf.size) == 0);
    }
    uint64_t first = 0;
    for (unsigned i = 0; i < 120; i++) {
        struct saeos_gpu_submit sub = {.count=1, .cookie=i+1, .generation=topo.generation};
        sub.entries[0].handle = handles[i%2];
        assert(ioctl(fd, SAEOS_GPU_SUBMIT, &sub) == 0);
        struct saeos_gpu_result result;
        for (int n = 0; ioctl(fd, SAEOS_GPU_RESULT, &result) < 0; n++) {
            assert(errno == EAGAIN && n < 5000);
            usleep(1000);
        }
        assert(!result.status && result.cookie == i+1 && result.count == 1);
        assert(result.entries[0].submitted == handles[i%2]);
        if (!i) first = result.completion_ns;
        if (i == 119) printf("PASS 120 flips elapsed_ms=%lu\n",
            (unsigned long)((result.completion_ns-first)/1000000));
    }
    assert(ioctl(fd, SAEOS_DISPLAY_RELEASE, 0) == 0);
    close(fd);
}
