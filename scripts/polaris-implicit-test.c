/*
 * Two processes share buffers without passing fences. One writes numbered
 * frames and the other copies them, on every pair of engines. The kernel must
 * order the jobs, or a copy holds another frame.
 *
 * Each job starts with a long fill of private memory, so jobs that do not wait
 * for each other are certain to run in the wrong order. The last run checks
 * this with buffers that opt out of ordering.
 *
 * A program may also free a buffer while its own job still reads it, as Mesa
 * does with the buffers of a closed window. The kernel must keep the pages
 * until the job is done, or the GPU faults and the client is lost.
 *
 * Usage: polaris-implicit-test [FRAMES]
 */
#include <errno.h>
#include <fcntl.h>
#include <libdrm/amdgpu_drm.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            printf("implicit: line %d: %s: %s\n", __LINE__, #condition,        \
                   strerror(errno));                                           \
            exit(2);                                                           \
        }                                                                      \
    } while (0)

enum { FRAME_BYTES = 2 << 20, DELAY_BYTES = 1 << 20, JOBS = 4, IB_BYTES = 4096 };
#define VA_BASE 0x100000000ULL
#define VA_STEP 0x4000000ULL

struct bo {
    uint32_t handle;
    uint64_t va;
    uint32_t *map;
};

struct engine {
    int fd;
    uint32_t context, ip;
    unsigned bo_count, jobs;
    struct bo commands, delay;
    uint64_t sequence[JOBS];
};

static uint32_t create(int fd, uint64_t size, uint64_t domain, uint64_t flags)
{
    union drm_amdgpu_gem_create request = { .in = {
        .bo_size = size, .alignment = 4096, .domains = domain, .domain_flags = flags } };
    CHECK(!drmCommandWriteRead(fd, DRM_AMDGPU_GEM_CREATE, &request, sizeof request));
    return request.out.handle;
}

static struct bo use(struct engine *e, uint32_t handle, uint64_t size, bool map)
{
    struct bo bo = { .handle = handle, .va = VA_BASE + VA_STEP * e->bo_count++ };
    struct drm_amdgpu_gem_va va = {
        .handle = handle, .operation = AMDGPU_VA_OP_MAP, .va_address = bo.va, .map_size = size,
        .flags = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE | AMDGPU_VM_PAGE_EXECUTABLE };
    CHECK(!drmCommandWrite(e->fd, DRM_AMDGPU_GEM_VA, &va, sizeof va));
    if (map) {
        union drm_amdgpu_gem_mmap request = { .in.handle = handle };
        CHECK(!drmCommandWriteRead(e->fd, DRM_AMDGPU_GEM_MMAP, &request, sizeof request));
        bo.map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, e->fd,
                      (off_t)request.out.addr_ptr);
        CHECK(bo.map != MAP_FAILED);
    }
    return bo;
}

static struct engine open_engine(uint32_t ip)
{
    struct engine e = { .fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC), .ip = ip };
    union drm_amdgpu_ctx context = { .in.op = AMDGPU_CTX_OP_ALLOC_CTX };
    CHECK(e.fd >= 0);
    CHECK(!drmCommandWriteRead(e.fd, DRM_AMDGPU_CTX, &context, sizeof context));
    e.context = context.out.alloc.ctx_id;
    e.commands = use(&e, create(e.fd, IB_BYTES * JOBS, AMDGPU_GEM_DOMAIN_GTT, 0),
                     IB_BYTES * JOBS, true);
    e.delay = use(&e, create(e.fd, DELAY_BYTES, AMDGPU_GEM_DOMAIN_VRAM, 0), DELAY_BYTES, false);
    return e;
}

/* Fill dst with value, or copy src if it is not zero. */
static uint32_t *transfer(uint32_t *p, uint32_t ip, uint64_t dst, uint64_t src, uint32_t value,
                          uint32_t bytes)
{
    while (bytes) {
        uint32_t part = bytes < 1 << 20 ? bytes : 1 << 20;
        if (ip == AMDGPU_HW_IP_GFX) {
            *p++ = 3U << 30 | 5 << 16 | 0x50 << 8; /* DMA_DATA */
            *p++ = 1U << 31 | (src ? 0 : 2U << 29);
            *p++ = src ? (uint32_t)src : value;
            *p++ = (uint32_t)(src >> 32);
            *p++ = (uint32_t)dst;
            *p++ = (uint32_t)(dst >> 32);
            *p++ = part;
        } else if (src) {
            *p++ = 1; /* COPY_LINEAR */
            *p++ = part;
            *p++ = 0;
            *p++ = (uint32_t)src;
            *p++ = (uint32_t)(src >> 32);
            *p++ = (uint32_t)dst;
            *p++ = (uint32_t)(dst >> 32);
        } else {
            *p++ = 11 | 2U << 30; /* CONSTANT_FILL of words */
            *p++ = (uint32_t)dst;
            *p++ = (uint32_t)(dst >> 32);
            *p++ = value;
            *p++ = part;
        }
        dst += part;
        src += src ? part : 0;
        bytes -= part;
    }
    return p;
}

static void finish(struct engine *e, uint64_t sequence)
{
    union drm_amdgpu_wait_cs wait = { .in = { .handle = sequence, .timeout = INT64_MAX,
        .ip_type = e->ip, .ctx_id = e->context } };
    CHECK(!drmCommandWriteRead(e->fd, DRM_AMDGPU_WAIT_CS, &wait, sizeof wait));
    CHECK(wait.out.status == 0);
}

static uint64_t submit(struct engine *e, const struct bo *dst, const struct bo *src,
                       uint32_t value)
{
    unsigned slot = e->jobs++ % JOBS;
    if (e->jobs > JOBS)
        finish(e, e->sequence[slot]);
    uint32_t *start = e->commands.map + slot * IB_BYTES / 4;
    uint32_t *p = transfer(start, e->ip, e->delay.va, 0, value, DELAY_BYTES);
    p = transfer(p, e->ip, dst->va, src ? src->va : 0, value, FRAME_BYTES);
    while ((p - start) % 8)
        *p++ = e->ip == AMDGPU_HW_IP_GFX ? 0xffff1000 : 0;

    struct drm_amdgpu_bo_list_entry list[] = {
        { e->commands.handle, 0 }, { e->delay.handle, 0 }, { dst->handle, 0 },
        { src ? src->handle : 0, 0 } };
    struct drm_amdgpu_bo_list_in handles = { .operation = ~0U, .list_handle = ~0U,
        .bo_number = src ? 4 : 3, .bo_info_size = sizeof list[0], .bo_info_ptr = (uintptr_t)list };
    struct drm_amdgpu_cs_chunk_ib ib = { .va_start = e->commands.va + slot * IB_BYTES,
        .ib_bytes = (uint32_t)(p - start) * 4, .ip_type = e->ip };
    struct drm_amdgpu_cs_chunk chunks[] = {
        { AMDGPU_CHUNK_ID_BO_HANDLES, sizeof handles / 4, (uintptr_t)&handles },
        { AMDGPU_CHUNK_ID_IB, sizeof ib / 4, (uintptr_t)&ib } };
    uint64_t pointers[] = { (uintptr_t)&chunks[0], (uintptr_t)&chunks[1] };
    union drm_amdgpu_cs cs = { .in = { .ctx_id = e->context, .num_chunks = 2,
        .chunks = (uintptr_t)pointers } };
    CHECK(!drmCommandWriteRead(e->fd, DRM_AMDGPU_CS, &cs, sizeof cs));
    return e->sequence[slot] = cs.out.handle;
}

static void write_frames(uint32_t ip, const int *shared, int slots, uint32_t frames, int ready,
                         int released)
{
    struct engine e = open_engine(ip);
    struct bo target[2];
    char token;
    for (int i = 0; i < slots; i++) {
        uint32_t handle;
        CHECK(!drmPrimeFDToHandle(e.fd, shared[i], &handle));
        target[i] = use(&e, handle, FRAME_BYTES, false);
    }
    for (uint32_t frame = 1; frame <= frames; frame++) {
        CHECK(read(released, &token, 1) == 1);
        submit(&e, &target[frame % slots], NULL, frame);
        CHECK(write(ready, &token, 1) == 1);
    }
    for (int i = 0; i < JOBS; i++)
        finish(&e, e.sequence[i]);
}

/* Return the number of wrong frames. */
static uint32_t run(uint32_t writer, uint32_t reader, int slots, uint32_t frames, uint64_t flags)
{
    static const char *const names[] = { "GFX", "", "SDMA" };
    struct engine e = open_engine(reader);
    struct bo source[2];
    struct bo copy = use(&e, create(e.fd, FRAME_BYTES, AMDGPU_GEM_DOMAIN_GTT, 0), FRAME_BYTES, true);
    int shared[2], ready[2], released[2], status;
    struct timespec start, end;
    uint32_t wrong = 0;
    for (int i = 0; i < slots; i++) {
        source[i] = use(&e, create(e.fd, FRAME_BYTES, AMDGPU_GEM_DOMAIN_VRAM, flags),
                        FRAME_BYTES, false);
        CHECK(!drmPrimeHandleToFD(e.fd, source[i].handle, DRM_CLOEXEC | DRM_RDWR, &shared[i]));
    }
    CHECK(!pipe(ready) && !pipe(released));
    CHECK(write(released[1], "..", (size_t)slots) == slots);
    fflush(stdout);
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        write_frames(writer, shared, slots, frames, ready[1], released[0]);
        _exit(0);
    }
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (uint32_t frame = 1; frame <= frames; frame++) {
        char token;
        CHECK(read(ready[0], &token, 1) == 1);
        uint64_t job = submit(&e, &copy, &source[frame % slots], 0);
        /* Let the writer reuse the buffer while the copy may still run. */
        CHECK(frame + (uint32_t)slots > frames || write(released[1], &token, 1) == 1);
        finish(&e, job);
        bool same = copy.map[FRAME_BYTES / 4 - 1] == frame;
        for (unsigned i = 0; i < FRAME_BYTES / 4; i += 1024)
            same &= copy.map[i] == frame;
        wrong += !same;
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    CHECK(waitpid(child, &status, 0) == child && status == 0);
    double ms = (double)(end.tv_sec - start.tv_sec) * 1e3 +
                (double)(end.tv_nsec - start.tv_nsec) / 1e6;
    printf("implicit: %s to %s, %d buffers%s: %u of %u frames wrong, %.2f ms each\n",
           names[writer], names[reader], slots, flags ? ", no ordering" : "", wrong, frames,
           ms / frames);
    for (int i = 0; i < 2; i++) {
        close(ready[i]);
        close(released[i]);
        if (i < slots)
            close(shared[i]);
    }
    CHECK(!munmap(copy.map, FRAME_BYTES) && !munmap(e.commands.map, IB_BYTES * JOBS));
    close(e.fd);
    return wrong;
}

/* Return the number of wrong copies from buffers that were freed during the copy. */
static uint32_t free_early(uint32_t ip, uint32_t frames)
{
    static const char *const ways[] = { "unmap", "clear", "close" };
    struct engine e = open_engine(ip);
    struct bo copy = use(&e, create(e.fd, FRAME_BYTES, AMDGPU_GEM_DOMAIN_GTT, 0), FRAME_BYTES, true);
    uint32_t wrong = 0;
    for (uint32_t frame = 1; frame <= frames; frame++) {
        unsigned way = frame % 3;
        struct bo source = use(&e, create(e.fd, FRAME_BYTES, AMDGPU_GEM_DOMAIN_VRAM, 0),
                               FRAME_BYTES, false);
        submit(&e, &source, NULL, frame);
        uint64_t job = submit(&e, &copy, &source, 0);
        if (way < 2) {
            struct drm_amdgpu_gem_va va = {
                .handle = way ? 0 : source.handle,
                .operation = way ? AMDGPU_VA_OP_CLEAR : AMDGPU_VA_OP_UNMAP,
                .va_address = source.va, .map_size = FRAME_BYTES };
            CHECK(!drmCommandWrite(e.fd, DRM_AMDGPU_GEM_VA, &va, sizeof va));
        }
        CHECK(!drmCloseBufferHandle(e.fd, source.handle));
        e.bo_count--; /* The next buffer gets the same address. */
        finish(&e, job);
        bool same = copy.map[FRAME_BYTES / 4 - 1] == frame;
        for (unsigned i = 0; i < FRAME_BYTES / 4; i += 1024)
            same &= copy.map[i] == frame;
        if (!same && !wrong++)
            printf("implicit: first wrong copy after %s\n", ways[way]);
    }
    printf("implicit: %s, freed early: %u of %u copies wrong\n",
           ip == AMDGPU_HW_IP_GFX ? "GFX" : "SDMA", wrong, frames);
    CHECK(!munmap(copy.map, FRAME_BYTES) && !munmap(e.commands.map, IB_BYTES * JOBS));
    close(e.fd);
    return wrong;
}

int main(int argc, char **argv)
{
    static const uint32_t engines[] = { AMDGPU_HW_IP_GFX, AMDGPU_HW_IP_DMA };
    uint32_t frames = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 10) : 10000;
    uint32_t wrong = 0;
    CHECK(frames >= 100);
    wrong += free_early(AMDGPU_HW_IP_GFX, 300);
    wrong += free_early(AMDGPU_HW_IP_DMA, 300);
    for (int pair = 0; pair < 4; pair++)
        for (int slots = 1; slots <= 2; slots++)
            wrong += run(engines[pair / 2], engines[pair % 2], slots, frames, 0);
    bool detects = true;
    for (int pair = 1; pair <= 2; pair++)
        detects &= run(engines[pair / 2], engines[pair % 2], 1, 100,
                       AMDGPU_GEM_CREATE_EXPLICIT_SYNC) != 0;
    if (!detects)
        puts("implicit: the test did not notice missing ordering");
    puts(wrong || !detects ? "implicit sync FAIL" : "implicit sync PASS");
    return wrong || !detects;
}
