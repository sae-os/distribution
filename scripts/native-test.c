/* The host's own kernel driver through a VirtIO GPU, without Mesa. Needs QEMU
   with blob=on,hostmem=...,drm_native_context=on and an AMD GPU. */
#define TEST "native-test"
#include "virtgpu-test.h"
#include <poll.h>
#include <saeos/display.h>
#include <sys/eventfd.h>

/* From virglrenderer's drm_hw.h and amdgpu_virtio_proto.h. */
struct request { uint32_t cmd, len, seqno, rsp_off; };
struct shared {
    uint32_t seqno, rsp_mem_offset, async_error, pad;
    struct { uint64_t size, used, max; } gtt, vram, visible_vram;
};
struct query_info {
    struct request hdr;
    uint64_t return_pointer;
    uint32_t return_size, query;
    uint64_t more[2];
};
struct gem_new {
    struct request hdr;
    uint64_t blob_id, size, alignment;
    uint32_t heap, pad;
    uint64_t flags;
};
enum { QUERY_INFO = 1, GEM_NEW = 2 };
enum { AMD = 2, GTT = 2 };
/* The host has a ring for each queue of the GPU. The first one is the CPU. */
enum { RINGS = 64, CPU_RING = 0, GPU_RING = 1, SHARED_SIZE = 4 * PAGE };

/* From a newer virtgpu_drm.h. */
struct sync { uint32_t handle, flags; uint64_t point; };
struct execbuffer {
    uint32_t flags, size;
    uint64_t command, bo_handles;
    uint32_t num_bo_handles;
    int32_t fence_fd;
    uint32_t ring_idx, syncobj_stride, num_in, num_out;
    uint64_t in, out;
};
enum { FENCE_IN = 1, FENCE_OUT = 2, ON_RING = 4, RESET = 1 };
#define EXECBUFFER DRM_IOWR(DRM_COMMAND_BASE + DRM_VIRTGPU_EXECBUFFER, struct execbuffer)

struct client {
    int fd;
    struct blob blob;
    uint32_t seqno, blobs;
};

static volatile struct shared *shared(struct client *c) {
    return (volatile struct shared *)c->blob.map;
}

static struct client start(void) {
    struct client c = {.fd = open_node()};
    REQUIRE(!init(c.fd, NATIVE, RINGS, 0));
    REQUIRE(!create(c.fd, &c.blob, SHARED_SIZE, MAP, 0));
    map(c.fd, &c.blob);
    REQUIRE(shared(&c)->rsp_mem_offset >= sizeof(struct shared));
    return c;
}

static void stop(struct client *c) {
    REQUIRE(!munmap(c->blob.map, c->blob.size) && !close(c->fd));
}

static int ready(int fd, int milliseconds) {
    struct pollfd event = {.fd = fd, .events = POLLIN};
    return poll(&event, 1, milliseconds) == 1 && event.revents & POLLIN;
}

/* Ask the kernel of the host something, and wait for the answer. */
static uint32_t query(struct client *c, uint32_t number) {
    struct query_info ask = {
        .hdr = {QUERY_INFO, sizeof ask, ++c->seqno, 0}, .return_size = 4, .query = number,
    };
    struct execbuffer request = {.flags = ON_RING | FENCE_OUT, .size = sizeof ask,
                                 .command = (uintptr_t)&ask, .ring_idx = CPU_RING};
    volatile uint32_t *answer = (volatile uint32_t *)(c->blob.map + shared(c)->rsp_mem_offset);
    /* How much room there is. */
    answer[0] = 12;
    REQUIRE(!ioctl(c->fd, EXECBUFFER, &request));
    REQUIRE(ready(request.fence_fd, 5000) && !close(request.fence_fd));
    REQUIRE(shared(c)->seqno == c->seqno);
    REQUIRE(answer[0] == 12 && answer[1] == 0);
    return answer[2];
}

/* Memory that the GPU can use. */
static int allocate_as(struct client *c, struct blob *blob, uint64_t size, uint32_t flags, uint64_t real) {
    struct gem_new new = {
        .hdr = {GEM_NEW, sizeof new, ++c->seqno, 0}, .blob_id = ++c->blobs,
        .size = real, .alignment = PAGE, .heap = GTT,
    };
    return create_with(c->fd, blob, size, flags, new.blob_id, &new, sizeof new);
}

static int allocate(struct client *c, struct blob *blob, uint64_t size, uint32_t flags) {
    return allocate_as(c, blob, size, flags, size);
}

static void discover(int others) {
    int fd = open_node();
    int mask = 1 << 1 | 1 << VIRGL2 | 1 << NATIVE;
    REQUIRE(param(fd, PARAM_CAPSETS) == (others ? mask | 1 << VENUS : mask));
    uint32_t caps[148] = {0};
    struct drm_virtgpu_get_caps request = {NATIVE, 0, (uintptr_t)caps, sizeof caps, 0};
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_GET_CAPS, &request));
    REQUIRE(caps[1] == 3 && caps[4] == AMD);
    printf("native-test: amdgpu %u.%u, %.128s\n", caps[1], caps[2], (char *)caps + sizeof caps - 128);
    REFUSED(EINVAL, init(fd, NATIVE, RINGS + 1, 0));
    REQUIRE(!init(fd, NATIVE, RINGS, 0));
    close(fd);
    struct client c = start();
    for (int i = 0; i < 1000; ++i) REQUIRE(query(&c, 0) == 1);
    stop(&c);
}

static uint32_t syncobj(struct client *c) {
    struct drm_syncobj_create create = {0};
    REQUIRE(!ioctl(c->fd, DRM_IOCTL_SYNCOBJ_CREATE, &create));
    return create.handle;
}

static int wait_for(struct client *c, uint32_t handle, int64_t deadline) {
    struct drm_syncobj_wait wait = {.handles = (uintptr_t)&handle, .count_handles = 1,
                                    .timeout_nsec = deadline};
    return ioctl(c->fd, DRM_IOCTL_SYNCOBJ_WAIT, &wait);
}

static int submit(struct client *c, uint32_t ring, struct sync *in, uint32_t num_in,
                  struct sync *out, uint32_t num_out) {
    struct execbuffer request = {
        .flags = ON_RING, .ring_idx = ring, .syncobj_stride = sizeof(struct sync),
        .num_in = num_in, .num_out = num_out, .in = (uintptr_t)in, .out = (uintptr_t)out,
    };
    return ioctl(c->fd, EXECBUFFER, &request);
}

static void sync_objects(void) {
    struct client c = start();
    uint32_t a = syncobj(&c), b = syncobj(&c), line = syncobj(&c);
    const int64_t forever = INT64_MAX;
    /* Nothing would ever end these. */
    REFUSED(EINVAL, wait_for(&c, a, forever));
    REFUSED(EINVAL, submit(&c, CPU_RING, &(struct sync){a}, 1, &(struct sync){b}, 1));
    REFUSED(EINVAL, wait_for(&c, b, forever));

    int event = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    uint64_t count, point = 0;
    for (uint32_t i = 0; i < 300; ++i) {
        /* From ring to ring, as the host cannot wait for another one by itself. */
        uint32_t ring = i % 4, next = i % 3;
        struct drm_syncobj_eventfd notify = {.handle = line, .point = ++point, .fd = event};
        REQUIRE(!ioctl(c.fd, DRM_IOCTL_SYNCOBJ_EVENTFD, &notify));
        struct sync first[] = {{a}, {line, 0, point}};
        REQUIRE(!submit(&c, ring, NULL, 0, first, 2));
        REQUIRE(!submit(&c, next, (struct sync[]){{a, RESET}, {line, 0, point}}, 2, &(struct sync){b}, 1));
        REFUSED(EINVAL, wait_for(&c, a, forever));
        REQUIRE(!wait_for(&c, b, forever));
        REQUIRE(ready(event, 5000) && read(event, &count, 8) == 8 && count == 1);
    }
    /* The same one before and after. */
    REQUIRE(!submit(&c, GPU_RING, &(struct sync){b, RESET}, 1, &(struct sync){b}, 1));
    REQUIRE(!wait_for(&c, b, forever));
    /* A list without work, and a longer stride. */
    REQUIRE(!submit(&c, GPU_RING, &(struct sync){b}, 1, NULL, 0));
    struct { struct sync sync; uint64_t more[3]; } wide[2] = {{{b}, {0}}, {{line, 0, 1}, {0}}};
    struct execbuffer request = {.flags = ON_RING | FENCE_OUT, .ring_idx = GPU_RING,
                                 .syncobj_stride = sizeof wide[0], .num_in = 2, .in = (uintptr_t)wide};
    REQUIRE(!ioctl(c.fd, EXECBUFFER, &request) && ready(request.fence_fd, 5000));
    /* A fence and sync objects at once. */
    request.flags |= FENCE_IN;
    int old = request.fence_fd;
    REQUIRE(!ioctl(c.fd, EXECBUFFER, &request) && ready(request.fence_fd, 5000));
    close(old);
    close(request.fence_fd);

    /* Bad requests change nothing. */
    struct sync good = {b}, bad[] = {{b, RESET}, {999}};
    REFUSED(ENOENT, submit(&c, GPU_RING, bad, 2, NULL, 0));
    REFUSED(ENOENT, submit(&c, GPU_RING, NULL, 0, bad + 1, 1));
    REFUSED(EINVAL, submit(&c, GPU_RING, &(struct sync){b, 2}, 1, NULL, 0));
    REFUSED(EINVAL, submit(&c, GPU_RING, NULL, 0, &(struct sync){b, RESET}, 1));
    REFUSED(EFAULT, submit(&c, GPU_RING, (struct sync *)8, 1, NULL, 0));
    REFUSED(EFAULT, submit(&c, GPU_RING, (struct sync *)-16, 3, NULL, 0));
    REFUSED(EINVAL, submit(&c, GPU_RING, &good, -1, NULL, 0));
    REFUSED(EINVAL, submit(&c, RINGS, &good, 1, NULL, 0));
    request = (struct execbuffer){.flags = ON_RING, .ring_idx = GPU_RING, .syncobj_stride = 8,
                                  .num_in = 1, .in = (uintptr_t)&good};
    REFUSED(EINVAL, ioctl(c.fd, EXECBUFFER, &request));
    request.syncobj_stride = 0;
    REFUSED(EINVAL, ioctl(c.fd, EXECBUFFER, &request));
    REQUIRE(!wait_for(&c, b, forever));
    close(event);
    stop(&c);
}

static void memory(uint64_t window) {
    struct client one = start(), two = start();
    struct blob blob;
    REQUIRE(!allocate(&one, &blob, 8 * MIB, MAP | SHARE));
    map(one.fd, &blob);
    for (uint64_t i = 0; i < blob.size; i += PAGE) REQUIRE(blob.map[i] == 0);
    blob.map[5 * PAGE] = 42;
    struct drm_prime_handle prime = {.handle = blob.handle, .flags = DRM_CLOEXEC | DRM_RDWR};
    REQUIRE(!ioctl(one.fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime));
    struct drm_prime_handle back = {.fd = prime.fd};
    REQUIRE(!ioctl(two.fd, DRM_IOCTL_PRIME_FD_TO_HANDLE, &back));
    close(prime.fd);
    REQUIRE(!munmap(blob.map, blob.size) && !close_handle(one.fd, blob.handle));
    struct blob seen = {back.handle, blob.resource, blob.size, NULL};
    map(two.fd, &seen);
    REQUIRE(seen.map[5 * PAGE] == 42);
    REQUIRE(!munmap(seen.map, seen.size));

    /* More than the window holds, for the GPU only. */
    struct blob hidden;
    REQUIRE(!allocate(&one, &hidden, window < 1024 * (uint64_t)MIB ? 2 * window : 1024 * (uint64_t)MIB, 0));
    REFUSED(EINVAL, map_part(one.fd, &hidden, 0, PAGE) == MAP_FAILED ? -1 : 0);
    REQUIRE(!close_handle(one.fd, hidden.handle));
    /* The kernel counts what is asked for before the host gets to make it. */
    REFUSED(ENOMEM, allocate_as(&one, &hidden, 1ull << 40, 0, PAGE));
    REFUSED(ENOMEM, allocate_as(&one, &hidden, window, MAP, PAGE));
    /* The host makes nothing, or something else than what was asked for. */
    for (int i = 0; i < 100; ++i) {
        struct client c = start();
        REFUSED(EINVAL, allocate_as(&c, &hidden, window / 4, MAP, 0));
        REFUSED(EINVAL, create(c.fd, &hidden, window / 4, MAP, 77));
        stop(&c);
    }
    REQUIRE(query(&one, 0) == 1 && query(&two, 0) == 1);
    stop(&one);
    stop(&two);
}

/* The host refuses work on a ring that the GPU does not have. */
static void no_ring(void) {
    struct client c = start(), other = start();
    struct execbuffer request = {.flags = ON_RING | FENCE_OUT, .ring_idx = RINGS - 1};
    REQUIRE(!ioctl(c.fd, EXECBUFFER, &request));
    for (int i = 0; i < 300; ++i) REQUIRE(query(&other, 0) == 1);
    stop(&c);
    REQUIRE(query(&other, 0) == 1);
    /* This ends with the program at the latest. */
    REQUIRE(ready(request.fence_fd, 15000) && !close(request.fence_fd));
    stop(&other);
}

/* All of the window comes back. */
static void churn(uint64_t window) {
    struct client c = start();
    struct blob blobs[64];
    for (int round = 0; round < 20; ++round) {
        unsigned count = 0;
        while (count < 64 && !allocate(&c, &blobs[count], window / 32, MAP)) {
            map(c.fd, &blobs[count]);
            *(uint64_t *)blobs[count].map = count;
            ++count;
        }
        REQUIRE(errno == ENOMEM && count >= 16 && count < 32);
        for (unsigned i = 0; i < count; ++i) {
            REQUIRE(*(uint64_t *)blobs[i].map == i);
            REQUIRE(!munmap(blobs[i].map, blobs[i].size) && !close_handle(c.fd, blobs[i].handle));
        }
    }
    stop(&c);
}

/* As many buffers as one client can have. */
static void buffers(void) {
    struct client c = start();
    struct blob blob;
    unsigned count = 0;
    while (!allocate(&c, &blob, PAGE, 0)) REQUIRE(++count < 65536);
    REQUIRE(errno == ENOMEM && count == 65535);
    REQUIRE(!close_handle(c.fd, blob.handle));
    REQUIRE(!allocate(&c, &blob, PAGE, 0));
    stop(&c);
}

/* What a compositor does with a buffer. Returns whether it got to the display. */
static int show(int gpu, struct saeos_gpu_topology *now, struct saeos_gpu_import_dmabuf import) {
    static uint64_t cookie;
    static uint32_t shown;
    if (ioctl(gpu, SAEOS_GPU_IMPORT_DMABUF, &import) < 0) {
        REQUIRE(errno == EINVAL);
        return 0;
    }
    struct saeos_gpu_submit submit = {.count = 1, .cookie = ++cookie, .generation = now->generation};
    submit.entries[0].handle = import.handle;
    submit.entries[0].mode_id = import.mode_id;
    struct saeos_gpu_result result;
    REQUIRE(!ioctl(gpu, SAEOS_GPU_SUBMIT, &submit));
    for (int i = 0; ioctl(gpu, SAEOS_GPU_RESULT, &result); ++i) {
        REQUIRE(errno == EAGAIN && i < 5000);
        usleep(1000);
    }
    REQUIRE(result.cookie == cookie);
    /* One of them is not on the display, now or anymore. */
    uint32_t unused = result.status ? import.handle : shown;
    REQUIRE(!unused || !ioctl(gpu, SAEOS_DISPLAY_DESTROY, &unused));
    if (!result.status) shown = import.handle;
    return !result.status;
}

static int export(int fd, struct blob *blob) {
    struct drm_prime_handle prime = {.handle = blob->handle, .flags = DRM_CLOEXEC | DRM_RDWR};
    return ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime) ? -1 : prime.fd;
}

static void on_terminal(void) {
    int tty = open("/dev/tty1", O_RDWR | O_CLOEXEC);
    REQUIRE(setsid() > 0 && tty >= 0 && !ioctl(tty, TIOCSCTTY, 0) && !tcsetpgrp(tty, getpid()));
    int seat = ioctl(tty, SAEOS_VT_ACQUIRE, 0), gpu = -1;
    REQUIRE(seat >= 0);
    struct saeos_gpu_info info = {0};
    for (int i = 0; i < 4 && !(info.capabilities & SAEOS_CAP_DMABUF); ++i) {
        if (gpu >= 0) close(gpu);
        gpu = ioctl(seat, SAEOS_VT_OPEN_GPU, (void *)(uintptr_t)i);
        REQUIRE(gpu >= 0 && !ioctl(gpu, SAEOS_GPU_INFO, &info));
    }
    REQUIRE(info.capabilities & SAEOS_CAP_DMABUF);
    struct saeos_gpu_topology now = {0};
    uint32_t outputs = 1;
    /* The seat is ours a moment after it was asked for. */
    for (int i = 0; ioctl(gpu, SAEOS_GPU_CLAIM, &outputs); ++i) {
        REQUIRE(errno == EACCES && i < 1000);
        usleep(1000);
    }
    REQUIRE(!ioctl(gpu, SAEOS_GPU_TOPOLOGY, &now));

    struct client c = start();
    struct saeos_gpu_output output = {0};
    REQUIRE(!ioctl(gpu, SAEOS_GPU_OUTPUT, &output));
    struct saeos_gpu_mode mode = {.mode = {.id = output.info.current_mode}};
    REQUIRE(!ioctl(gpu, SAEOS_GPU_MODE, &mode));
    uint32_t width = mode.mode.width, height = mode.mode.height;
    uint32_t stride = (width * 4 + 255) / 256 * 256;
    uint64_t size = ((uint64_t)stride * height + 2 * PAGE - 1) / PAGE * PAGE;
    struct blob good, hidden;
    REQUIRE(!allocate(&c, &good, size, MAP | SHARE) && !allocate(&c, &hidden, size, MAP));
    struct saeos_gpu_import_dmabuf import = {
        .mode_id = mode.mode.id, .width = width, .height = height, .stride = stride,
        .format = 0x34325258, /* XRGB8888 */
    };
    int good_fd = export(c.fd, &good), hidden_fd = export(c.fd, &hidden);
    REQUIRE(good_fd >= 0);
    for (int i = 0; i < 20; ++i) {
        import.dmabuf_fd = good_fd;
        import.offset = i % 2 * PAGE;
        REQUIRE(show(gpu, &now, import));
        struct saeos_gpu_import_dmabuf bad = import;
        bad.offset = 2;
        REQUIRE(!show(gpu, &now, bad));
        bad.offset = 2 * PAGE + stride;
        REQUIRE(!show(gpu, &now, bad));
        bad.offset = 0;
        bad.stride = width * 4 - 4;
        REQUIRE(!show(gpu, &now, bad));
        bad.stride = 0xfffffffc;
        REQUIRE(!show(gpu, &now, bad));
        bad = import;
        bad.dmabuf_fd = hidden_fd;
        if (hidden_fd >= 0) REQUIRE(!show(gpu, &now, bad));
    }
    /* The rest of the adapter still works, and a buffer can go while it is shown. */
    import.dmabuf_fd = good_fd;
    REQUIRE(show(gpu, &now, import));
    REQUIRE(!close_handle(c.fd, good.handle) && !close(good_fd));
    REQUIRE(query(&c, 0) == 1);
    stop(&c);
    REQUIRE(!ioctl(gpu, SAEOS_DISPLAY_RELEASE, 0));
}

static void scanout(void) {
    pid_t child = fork();
    REQUIRE(child >= 0);
    if (!child) {
        on_terminal();
        _exit(0);
    }
    int result;
    REQUIRE(waitpid(child, &result, 0) == child && result == 0);
}

static void work_forever(void) {
    srand(getpid());
    struct client c = start();
    struct blob blobs[6] = {0};
    uint64_t seeds[6];
    uint32_t objects[4];
    for (int i = 0; i < 4; ++i) {
        objects[i] = syncobj(&c);
        REQUIRE(!submit(&c, i, NULL, 0, &(struct sync){objects[i]}, 1));
    }
    for (;;) {
        int n = rand() % 6;
        if (blobs[n].map) {
            REQUIRE(*(uint64_t *)blobs[n].map == seeds[n]);
            REQUIRE(!munmap(blobs[n].map, blobs[n].size) && !close_handle(c.fd, blobs[n].handle));
            blobs[n].map = NULL;
        } else if (!allocate(&c, &blobs[n], (rand() % 1024 + 1) * (uint64_t)PAGE, MAP)) {
            map(c.fd, &blobs[n]);
            REQUIRE(*(uint64_t *)blobs[n].map == 0);
            seeds[n] = (uint64_t)getpid() << 32 | (unsigned)rand();
            *(uint64_t *)blobs[n].map = seeds[n];
        } else {
            REQUIRE(errno == ENOMEM);
        }
        struct blob hidden;
        if (!allocate(&c, &hidden, 32 * MIB, 0) && rand() % 2) REQUIRE(!close_handle(c.fd, hidden.handle));
        struct sync in = {objects[rand() % 4]}, out = {objects[rand() % 4]};
        REQUIRE(!submit(&c, rand() % 4, &in, 1, &out, 1));
        REQUIRE(query(&c, 0) == 1);
    }
}

/* Requests with random numbers. The host gets empty command streams only, on
   rings that it has. */
static void garbage_forever(void) {
    static const uint32_t sizes[] = {32, 40, 64, 64, 64, 64, 72};
    srand(getpid());
    struct client c = start();
    uint32_t objects[4];
    for (int i = 0; i < 4; ++i) objects[i] = syncobj(&c);
    for (;;) {
        struct sync list[8];
        for (int i = 0; i < 8; ++i) {
            uint64_t points[] = {0, 0, 1, rand() % 8, -1};
            list[i] = (struct sync){rand() % 20 ? objects[rand() % 4] : (uint32_t)rand(),
                                    rand() % 8 ? 0 : rand() % 4, points[rand() % 5]};
        }
        uint64_t pointers[] = {(uintptr_t)list, (uintptr_t)list, (uintptr_t)list, 0, 8, -16};
        uint32_t strides[] = {16, 16, 16, 16, 24, 8, 0, 1u << 31};
        struct { struct execbuffer request; uint64_t more; } ask = {.request = {
            .flags = rand() % 8 ? ON_RING | (rand() % 2 ? FENCE_OUT : 0) : rand() % 16,
            .fence_fd = rand() % 16,
            .ring_idx = rand() % 4,
            .syncobj_stride = strides[rand() % 8],
            .num_in = rand() % 16 ? rand() % 4 : (uint32_t)rand() * 2,
            .num_out = rand() % 16 ? rand() % 4 : (uint32_t)rand() * 2,
            .in = pointers[rand() % 6], .out = pointers[rand() % 6],
        }};
        uint32_t size = sizes[rand() % 7];
        int done = ioctl(c.fd, _IOC(3, 'd', DRM_COMMAND_BASE + DRM_VIRTGPU_EXECBUFFER, size), &ask);
        if (!done && ask.request.flags & FENCE_OUT && ask.request.fence_fd > 15) close(ask.request.fence_fd);
        if (rand() % 64 == 0) {
            close(c.fd);
            c.fd = open_node();
            init(c.fd, NATIVE, RINGS, 0);
            for (int i = 0; i < 4; ++i) objects[i] = syncobj(&c);
        }
    }
}

static uint64_t host_memory(void) {
    struct client c = start();
    uint64_t used = shared(&c)->gtt.used;
    stop(&c);
    return used;
}

/* Programs die with memory in use and work under way. */
static void killed(void (*forever)(void), int seconds) {
    enum { CHILDREN = 8 };
    pid_t children[CHILDREN] = {0};
    uint64_t end = now_us() + seconds * 1000000ull;
    unsigned kills = 0;
    for (int last = 0; !last;) {
        last = now_us() >= end;
        for (int i = 0; i < CHILDREN; ++i) {
            if (!last && rand() % CHILDREN) continue;
            if (children[i]) {
                int status = 0;
                kill(children[i], SIGKILL);
                REQUIRE(waitpid(children[i], &status, 0) == children[i]);
                /* Anything else means that the child saw a wrong value. */
                REQUIRE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
                ++kills;
                children[i] = 0;
            }
            if (last) continue;
            children[i] = fork();
            REQUIRE(children[i] >= 0);
            if (!children[i]) forever();
        }
        usleep(rand() % 40000);
    }
    printf("native-test: killed %u programs\n", kills);
}

/* The desktop of the host uses some memory too, but not this much. */
static void leaks(uint64_t before) {
    uint64_t after = 0;
    for (int i = 0; i < 50; ++i) {
        after = host_memory();
        if (after < before + 256 * MIB) break;
        usleep(300000);
    }
    printf("native-test: host memory %lu MiB before, %lu MiB after\n",
           (unsigned long)before / MIB, (unsigned long)after / MIB);
    REQUIRE(after < before + 256 * MIB);
}

/* Arguments: the size of the window in MiB, how many seconds to kill for, and
   whether QEMU offers Venus too. */
int main(int argc, char **argv) {
    uint64_t window = (argc > 1 ? atoi(argv[1]) : 256) * (uint64_t)MIB;
    int seconds = argc > 2 ? atoi(argv[2]) : 5;
    setvbuf(stdout, NULL, _IONBF, 0);
    srand(1);
    uint64_t start_us = now_us();
#define RUN(name, call) do { call; uint64_t end = now_us(); \
    printf("native-test: %s ok, %lu ms\n", name, (unsigned long)(end - start_us) / 1000); \
    start_us = end; } while (0)
    RUN("discover", discover(argc > 3));
    uint64_t before = host_memory();
    RUN("sync objects", sync_objects());
    RUN("memory", memory(window));
    RUN("no ring", no_ring());
    RUN("scanout", scanout());
    if (window < 2048ull * MIB) RUN("churn", churn(window));
    /* This is slow on the host. */
    if (window == 256 * MIB) RUN("buffers", buffers());
    RUN("killed", killed(work_forever, seconds));
    RUN("garbage", killed(garbage_forever, seconds));
    RUN("leaks", leaks(before));
    RUN("sync objects again", sync_objects());
    RUN("memory again", memory(window));
    puts("native-test: PASS");
    return 0;
}
