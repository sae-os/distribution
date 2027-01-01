/* Host memory and contexts for Vulkan on a VirtIO GPU, without Mesa. Needs QEMU
   with blob=on,hostmem=...,venus=on. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <drm.h>
#include <virtgpu_drm.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "venus-test: line %d: %s: %s\n", \
    __LINE__, #x, strerror(errno)); _exit(1); } } while (0)
#define REFUSED(error, x) REQUIRE((errno = 0, (x) == -1) && errno == (error))

/* From Linux's virtgpu_drm.h. The one of libdrm is older. */
struct drm_virtgpu_resource_create_blob {
    uint32_t blob_mem, blob_flags, bo_handle, res_handle;
    uint64_t size;
    uint32_t pad, cmd_size;
    uint64_t cmd, blob_id;
};
struct drm_virtgpu_context_set_param { uint64_t param, value; };
struct drm_virtgpu_context_init { uint32_t num_params, pad; uint64_t ctx_set_params; };
#define DRM_IOCTL_VIRTGPU_RESOURCE_CREATE_BLOB \
    DRM_IOWR(DRM_COMMAND_BASE + 0x0a, struct drm_virtgpu_resource_create_blob)
#define DRM_IOCTL_VIRTGPU_CONTEXT_INIT DRM_IOWR(DRM_COMMAND_BASE + 0x0b, struct drm_virtgpu_context_init)
enum { PARAM_RESOURCE_BLOB = 3, PARAM_HOST_VISIBLE, PARAM_CROSS_DEVICE, PARAM_CONTEXT_INIT, PARAM_CAPSETS };
enum { CONTEXT_CAPSET_ID = 1, CONTEXT_NUM_RINGS, CONTEXT_POLL_RINGS_MASK };
enum { BLOB_GUEST = 1, BLOB_HOST3D = 2 };
enum { MAP = 1, SHARE = 2, CROSS_DEVICE = 4 };

enum { VIRGL2 = 2, VENUS = 4, PAGE = 4096, MIB = 1 << 20 };

static uint64_t now_us(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000000ull + now.tv_nsec / 1000;
}

static int open_node(void) {
    int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    REQUIRE(fd >= 0);
    return fd;
}

static int init(int fd, uint64_t kind, uint64_t rings, uint64_t poll) {
    struct drm_virtgpu_context_set_param params[] = {
        {CONTEXT_CAPSET_ID, kind},
        {CONTEXT_NUM_RINGS, rings},
        {CONTEXT_POLL_RINGS_MASK, poll},
    };
    struct drm_virtgpu_context_init request = {.num_params = 3, .ctx_set_params = (uintptr_t)params};
    return ioctl(fd, DRM_IOCTL_VIRTGPU_CONTEXT_INIT, &request);
}

static int open_venus(void) {
    int fd = open_node();
    REQUIRE(!init(fd, VENUS, 64, 0));
    return fd;
}

struct blob {
    uint32_t handle, resource;
    uint64_t size;
    uint8_t *map;
};

/* With ID zero, the host makes new shared memory. */
static int create(int fd, struct blob *blob, uint64_t size, uint32_t flags, uint64_t id) {
    struct drm_virtgpu_resource_create_blob request = {
        .blob_mem = BLOB_HOST3D, .blob_flags = flags, .size = size, .blob_id = id,
    };
    if (ioctl(fd, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE_BLOB, &request)) return -1;
    *blob = (struct blob){request.bo_handle, request.res_handle, size, NULL};
    return 0;
}

static uint64_t offset_of(int fd, struct blob *blob) {
    struct drm_virtgpu_map request = {.handle = blob->handle};
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_MAP, &request));
    return request.offset;
}

static void *map_part(int fd, struct blob *blob, uint64_t from, uint64_t size) {
    return mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, offset_of(fd, blob) + from);
}

static void map(int fd, struct blob *blob) {
    blob->map = map_part(fd, blob, 0, blob->size);
    REQUIRE(blob->map != MAP_FAILED);
}

static int close_handle(int fd, uint32_t handle) {
    struct drm_gem_close request = {.handle = handle};
    return ioctl(fd, DRM_IOCTL_GEM_CLOSE, &request);
}

static int param(int fd, uint64_t name) {
    int value = -1;
    struct drm_virtgpu_getparam request = {name, (uintptr_t)&value};
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_GETPARAM, &request));
    return value;
}

static void discover(void) {
    int fd = open_node();
    REQUIRE(param(fd, PARAM_RESOURCE_BLOB) == 1);
    REQUIRE(param(fd, PARAM_HOST_VISIBLE) == 1);
    REQUIRE(param(fd, PARAM_CROSS_DEVICE) == 0);
    REQUIRE(param(fd, PARAM_CONTEXT_INIT) == 1);
    REQUIRE(param(fd, PARAM_CAPSETS) == (1 << 1 | 1 << VIRGL2 | 1 << VENUS));
    uint32_t caps[64] = {0};
    struct drm_virtgpu_get_caps request = {VENUS, 0, (uintptr_t)caps, sizeof caps, 0};
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_GET_CAPS, &request));
    REQUIRE(caps[0]);
    printf("venus-test: wire format %u\n", caps[0]);

    REFUSED(EINVAL, init(fd, 5, 1, 0));
    REFUSED(EINVAL, init(fd, 1ull << 32 | VENUS, 1, 0));
    REFUSED(EINVAL, init(fd, VENUS, 65, 0));
    REFUSED(EINVAL, init(fd, VENUS, 1, 1));
    struct drm_virtgpu_context_set_param twice[] = {
        {CONTEXT_CAPSET_ID, VENUS}, {CONTEXT_CAPSET_ID, VENUS},
        {99, 0}, {0, 0},
    };
    struct drm_virtgpu_context_init raw = {.num_params = 2, .ctx_set_params = (uintptr_t)twice};
    REFUSED(EINVAL, ioctl(fd, DRM_IOCTL_VIRTGPU_CONTEXT_INIT, &raw));
    raw.num_params = 4;
    REFUSED(EINVAL, ioctl(fd, DRM_IOCTL_VIRTGPU_CONTEXT_INIT, &raw));
    raw = (struct drm_virtgpu_context_init){.num_params = 1, .ctx_set_params = (uintptr_t)&twice[2]};
    REFUSED(EINVAL, ioctl(fd, DRM_IOCTL_VIRTGPU_CONTEXT_INIT, &raw));
    raw.ctx_set_params = 8;
    REFUSED(EFAULT, ioctl(fd, DRM_IOCTL_VIRTGPU_CONTEXT_INIT, &raw));
    REQUIRE(!init(fd, VENUS, 64, 0));
    REFUSED(EEXIST, init(fd, VENUS, 64, 0));
    close(fd);
    fd = open_node();
    REQUIRE(!init(fd, VIRGL2, 0, 0));
    close(fd);
}

/* Large ones only in part, to save the memory of the host. */
static uint64_t words_of(struct blob *blob) {
    return (blob->size > 32 * MIB ? MIB : blob->size) / 8;
}

static void fill(struct blob *blob, uint64_t seed) {
    uint64_t *words = (uint64_t *)blob->map;
    for (uint64_t i = 0; i < words_of(blob); i += 8) words[i] = seed + i;
}

static void expect(struct blob *blob, uint64_t seed) {
    uint64_t *words = (uint64_t *)blob->map;
    for (uint64_t i = 0; i < words_of(blob); i += 8) REQUIRE(words[i] == seed + i);
}

static void share(void) {
    int one = open_venus(), two = open_venus();
    struct blob blob, seen;
    REQUIRE(!create(one, &blob, 8 * MIB, MAP, 0));
    struct drm_virtgpu_resource_info info = {.bo_handle = blob.handle};
    REQUIRE(!ioctl(one, DRM_IOCTL_VIRTGPU_RESOURCE_INFO, &info));
    REQUIRE(info.size == 8 * MIB && info.res_handle == blob.resource);
    /* Newer headers call this blob_mem. */
    REQUIRE(info.stride == BLOB_HOST3D);
    map(one, &blob);
    for (uint64_t i = 0; i < blob.size; i += PAGE) REQUIRE(blob.map[i] == 0);
    fill(&blob, 7);

    struct drm_prime_handle prime = {.handle = blob.handle, .flags = DRM_CLOEXEC | DRM_RDWR};
    REQUIRE(!ioctl(one, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime));
    struct drm_prime_handle back = {.fd = prime.fd};
    REQUIRE(!ioctl(two, DRM_IOCTL_PRIME_FD_TO_HANDLE, &back));
    seen = (struct blob){back.handle, blob.resource, blob.size, NULL};
    map(two, &seen);
    expect(&seen, 7);
    seen.map[5 * PAGE] = 99;
    REQUIRE(blob.map[5 * PAGE] == 99);
    uint8_t *part = map_part(two, &seen, 5 * PAGE, PAGE);
    REQUIRE(part != MAP_FAILED && part[0] == 99);
    munmap(part, PAGE);

    /* A hole in the middle leaves the rest, which lives on without its files. */
    REQUIRE(!munmap(seen.map + PAGE, 4 * PAGE));
    REQUIRE(!close_handle(one, blob.handle));
    close(one);
    close(two);
    close(prime.fd);
    REQUIRE(!munmap(blob.map, blob.size));
    REQUIRE(seen.map[5 * PAGE] == 99);

    /* A child does not get it. */
    pid_t child = fork();
    if (!child) _exit(seen.map[5 * PAGE]);
    int status;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
    REQUIRE(seen.map[5 * PAGE] == 99);
    REQUIRE(!munmap(seen.map, seen.size));
}

static void bad_requests(void) {
    int fd = open_venus();
    struct blob blob;
    REFUSED(EINVAL, create(fd, &blob, 0, MAP, 0));
    REFUSED(EINVAL, create(fd, &blob, PAGE + 1, MAP, 0));
    REFUSED(EINVAL, create(fd, &blob, PAGE, MAP | CROSS_DEVICE, 0));
    REFUSED(EINVAL, create(fd, &blob, PAGE, 1 << 9, 0));
    REFUSED(ENOMEM, create(fd, &blob, 1ull << 40, MAP, 0));
    REFUSED(ENOMEM, create(fd, &blob, -4096ull, 0, 0));
    /* The host knows no memory with this name. */
    REFUSED(EINVAL, create(fd, &blob, PAGE, MAP, 12345));
    struct drm_virtgpu_resource_create_blob request = {
        .blob_mem = BLOB_GUEST, .blob_flags = MAP, .size = PAGE,
    };
    REFUSED(EINVAL, ioctl(fd, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE_BLOB, &request));
    request.blob_mem = BLOB_HOST3D;
    request.cmd_size = 6;
    REFUSED(EINVAL, ioctl(fd, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE_BLOB, &request));
    request.cmd_size = 8;
    request.cmd = 8;
    REFUSED(EFAULT, ioctl(fd, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE_BLOB, &request));

    REQUIRE(!create(fd, &blob, 4 * PAGE, MAP, 0));
    REFUSED(EINVAL, map_part(fd, &blob, 0, 5 * PAGE) == MAP_FAILED ? -1 : 0);
    REFUSED(EINVAL, map_part(fd, &blob, 4 * PAGE, PAGE) == MAP_FAILED ? -1 : 0);
    uint64_t at = offset_of(fd, &blob);
    REFUSED(EINVAL, mmap(NULL, PAGE, PROT_READ | PROT_EXEC, MAP_SHARED, fd, at) == MAP_FAILED ? -1 : 0);
    map(fd, &blob);
    REFUSED(EACCES, mprotect(blob.map, PAGE, PROT_READ | PROT_EXEC));
    REQUIRE(!mprotect(blob.map, PAGE, PROT_READ) && blob.map[0] == 0);
    REQUIRE(!munmap(blob.map, blob.size));
    close(fd);
}

/* All of the window comes back, whoever had it. */
static void churn(uint64_t window) {
    int fd = open_venus();
    struct blob blobs[64];
    for (int round = 0; round < 4; ++round) {
        unsigned count = 0;
        uint64_t total = 0;
        while (count < 64 && !create(fd, &blobs[count], window / 16, MAP, 0)) {
            map(fd, &blobs[count]);
            fill(&blobs[count], count * 1000);
            total += blobs[count++].size;
        }
        /* One client gets most of it, but never all. */
        REQUIRE(errno == ENOMEM && total >= window / 2 && total < window);
        for (unsigned i = 0; i < count; ++i) {
            expect(&blobs[i], i * 1000);
            REQUIRE(!munmap(blobs[i].map, blobs[i].size) && !close_handle(fd, blobs[i].handle));
        }
    }
    for (int round = 0; round < 300; ++round) {
        struct blob blob;
        REQUIRE(!create(fd, &blob, window > 2048ull * MIB ? 2048ull * MIB : window / 2, MAP, 0));
        blob.map = map_part(fd, &blob, 0, PAGE);
        REQUIRE(blob.map != MAP_FAILED && blob.map[0] == 0);
        blob.map[0] = 1;
        REQUIRE(!munmap(blob.map, PAGE) && !close_handle(fd, blob.handle));
    }
    close(fd);
}

/* Programs die with memory in use, and no other one may see its place change. */
static void killed(int seconds) {
    enum { CHILDREN = 8 };
    pid_t children[CHILDREN] = {0};
    uint64_t end = now_us() + seconds * 1000000ull;
    unsigned kills = 0;
    srand(1);
    while (now_us() < end) {
        int i = rand() % CHILDREN;
        if (children[i]) {
            int status = 0;
            REQUIRE(!kill(children[i], SIGKILL));
            REQUIRE(waitpid(children[i], &status, 0) == children[i]);
            /* Anything else means that the child saw a wrong value. */
            REQUIRE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
            ++kills;
        }
        children[i] = fork();
        REQUIRE(children[i] >= 0);
        if (!children[i]) {
            srand(getpid());
            int fd = open_venus();
            struct blob blobs[6] = {0};
            uint64_t seeds[6];
            for (;;) {
                int n = rand() % 6;
                if (blobs[n].map) {
                    expect(&blobs[n], seeds[n]);
                    REQUIRE(!munmap(blobs[n].map, blobs[n].size));
                    REQUIRE(!close_handle(fd, blobs[n].handle));
                    blobs[n].map = NULL;
                } else if (!create(fd, &blobs[n], (rand() % 2048 + 1) * (uint64_t)PAGE, MAP, 0)) {
                    map(fd, &blobs[n]);
                    for (uint64_t at = 0; at < blobs[n].size; at += PAGE)
                        REQUIRE(blobs[n].map[at] == 0);
                    seeds[n] = (uint64_t)getpid() << 32 | (unsigned)rand();
                    fill(&blobs[n], seeds[n]);
                } else {
                    REQUIRE(errno == ENOMEM);
                }
            }
        }
        usleep(rand() % 20000);
    }
    for (int i = 0; i < CHILDREN; ++i) {
        int status;
        if (!children[i]) continue;
        kill(children[i], SIGKILL);
        REQUIRE(waitpid(children[i], &status, 0) == children[i] && WIFSIGNALED(status));
        REQUIRE(WTERMSIG(status) == SIGKILL);
    }
    printf("venus-test: killed %u programs\n", kills);
}

static void speed(void) {
    int fd = open_venus();
    struct blob blob;
    REQUIRE(!create(fd, &blob, 64 * MIB, MAP, 0));
    enum { ROUNDS = 8 };
    uint64_t mapped = 0, written = 0, read = 0, unmapped = 0, sum = 0;
    for (int round = 0; round < ROUNDS; ++round) {
        uint64_t start = now_us();
        map(fd, &blob);
        uint64_t after = now_us();
        mapped += after - start;
        memset(blob.map, round, blob.size);
        written += now_us() - after;
        after = now_us();
        for (uint64_t i = 0; i < blob.size / 8; ++i) sum += ((volatile uint64_t *)blob.map)[i];
        read += now_us() - after;
        after = now_us();
        REQUIRE(!munmap(blob.map, blob.size));
        unmapped += now_us() - after;
    }
    REQUIRE(sum);
    printf("venus-test: 64 MiB: map %lu us, write %lu us, read %lu us, unmap %lu us\n",
           (unsigned long)mapped / ROUNDS, (unsigned long)written / ROUNDS,
           (unsigned long)read / ROUNDS, (unsigned long)unmapped / ROUNDS);
    close(fd);
}

/* Requests with random numbers. The host gets empty command streams only. */
static void garbage_forever(void) {
    static const uint8_t cores[] = {0x00, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x2d, 0x2e};
    static uint64_t zeros[512];
    int fds[] = {open_venus(), open_node(), open_node()};
    for (;;) {
        unsigned kind = rand() % 8;
        unsigned number = kind == 0 ? cores[rand() % sizeof cores]
            : kind == 1 ? 0xbf + rand() % 17 : DRM_COMMAND_BASE + 1 + rand() % 11;
        unsigned size = (rand() % 20 + 1) * 4;
        uint32_t request[64];
        for (int i = 0; i < 64; ++i) {
            uint32_t values[] = {0, 0, 0, 1, 2, rand() % 8, rand() % 64, PAGE, MIB, 1u << rand() % 32, rand() * 2u, -1};
            request[i] = values[rand() % 12];
        }
        for (int i = 0; i < 64; i += 2)
            if (rand() % 3 == 0) memcpy(&request[i], &(uint64_t){(uintptr_t)zeros}, 8);
        int fd = fds[rand() % 3];
        ioctl(fd, _IOC(rand() % 8 ? 3 : rand() % 4, 'd', number, size), request);
        if (rand() % 64 == 0) {
            void *map = mmap(NULL, (rand() % 64 + 1) * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
                             (off_t)(rand() % 4096) * PAGE);
            if (map != MAP_FAILED) munmap(map, PAGE);
        }
        memset(zeros, 0, sizeof zeros);
    }
}

static void garbage(int seconds) {
    enum { CHILDREN = 6 };
    for (uint64_t end = now_us() + seconds * 1000000ull; now_us() < end;) {
        pid_t children[CHILDREN];
        for (int i = 0; i < CHILDREN; ++i) {
            children[i] = fork();
            REQUIRE(children[i] >= 0);
            if (!children[i]) {
                srand(getpid());
                garbage_forever();
            }
        }
        usleep(500000);
        for (int i = 0; i < CHILDREN; ++i) {
            kill(children[i], SIGKILL);
            REQUIRE(waitpid(children[i], NULL, 0) == children[i]);
        }
    }
}

/* Arguments: the size of the window in MiB, and how many seconds to kill for. */
int main(int argc, char **argv) {
    uint64_t window = (argc > 1 ? atoi(argv[1]) : 256) * (uint64_t)MIB;
    setvbuf(stdout, NULL, _IONBF, 0);
    uint64_t start = now_us();
#define RUN(name, call) do { call; uint64_t end = now_us(); \
    printf("venus-test: %s ok, %lu ms\n", name, (unsigned long)(end - start) / 1000); \
    start = end; } while (0)
    RUN("discover", discover());
    RUN("share", share());
    RUN("bad requests", bad_requests());
    if (window >= 128 * MIB) RUN("speed", speed());
    RUN("churn", churn(window));
    RUN("killed", killed(argc > 2 ? atoi(argv[2]) : 5));
    RUN("garbage", garbage(argc > 2 ? atoi(argv[2]) : 5));
    RUN("share again", share());
    RUN("churn again", churn(window));
    puts("venus-test: PASS");
    return 0;
}
