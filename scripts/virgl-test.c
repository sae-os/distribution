/* The render node of a VirtIO GPU, without Mesa. Also runs on Linux. */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <drm.h>
#include <virtgpu_drm.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "virgl-test: line %d: %s: %s\n", \
    __LINE__, #x, strerror(errno)); _exit(1); } } while (0)
#define REFUSED(error, x) REQUIRE((errno = 0, (x) == -1) && errno == (error))

/* From Linux's sync_file.h and dma-buf.h. */
struct sync_merge_data { char name[32]; int32_t fd2, fence; uint32_t flags, pad; };
struct sync_fence_info {
    char obj_name[32], driver_name[32];
    int32_t status;
    uint32_t flags;
    uint64_t timestamp_ns;
};
struct sync_file_info {
    char name[32];
    int32_t status;
    uint32_t flags, num_fences, pad;
    uint64_t sync_fence_info;
};
struct dma_buf_sync_file { uint32_t flags; int32_t fd; };
#define SYNC_IOC_MERGE _IOWR('>', 3, struct sync_merge_data)
#define SYNC_IOC_FILE_INFO _IOWR('>', 4, struct sync_file_info)
#define DMA_BUF_IOCTL_EXPORT_SYNC_FILE _IOWR('b', 2, struct dma_buf_sync_file)
#define DMA_BUF_IOCTL_IMPORT_SYNC_FILE _IOW('b', 3, struct dma_buf_sync_file)
enum { DMA_BUF_SYNC_WRITE = 2, DMA_BUF_SYNC_RW = 3 };

/* From virglrenderer's virgl_hw.h and virgl_protocol.h. */
enum {
    BUFFER = 0, TEXTURE_2D = 2, B8G8R8A8 = 1, R8 = 64,
    BIND_RENDER_TARGET = 1 << 1, BIND_VERTEX_BUFFER = 1 << 4,
    CREATE_OBJECT = 1, SET_FRAMEBUFFER = 5, CLEAR = 7, SURFACE = 8,
};
#define HEADER(command, object, words) ((command) | (object) << 8 | (words) << 16)
enum { SIDE = 64, BYTES = SIDE * SIDE * 4 };

static int open_node(void) {
    int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    REQUIRE(fd >= 0);
    return fd;
}

struct buffer {
    uint32_t handle, resource, size;
    uint8_t *map;
};

static int create(int fd, struct buffer *buffer, uint32_t target, uint32_t format, uint32_t bind,
                  uint32_t width, uint32_t height, uint32_t size) {
    struct drm_virtgpu_resource_create request = {
        .target = target, .format = format, .bind = bind, .width = width, .height = height,
        .depth = 1, .array_size = 1, .size = size,
    };
    if (ioctl(fd, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE, &request)) return -1;
    *buffer = (struct buffer){request.bo_handle, request.res_handle, size, NULL};
    return 0;
}

static void map(int fd, struct buffer *buffer) {
    struct drm_virtgpu_map request = {.handle = buffer->handle};
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_MAP, &request));
    buffer->map = mmap(NULL, buffer->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, request.offset);
    REQUIRE(buffer->map != MAP_FAILED);
}

static int execute(int fd, const uint32_t *words, uint32_t size, uint32_t *handles, uint32_t count) {
    struct drm_virtgpu_execbuffer request = {
        .size = size, .command = (uintptr_t)words, .bo_handles = (uintptr_t)handles,
        .num_bo_handles = count, .fence_fd = -1,
    };
    return ioctl(fd, DRM_IOCTL_VIRTGPU_EXECBUFFER, &request);
}

static int transfer(int fd, struct buffer *buffer, int to_host, uint32_t width, uint32_t height) {
    struct drm_virtgpu_3d_transfer_to_host request = {
        .bo_handle = buffer->handle, .box = {.w = width, .h = height, .d = 1},
    };
    return ioctl(fd, to_host ? DRM_IOCTL_VIRTGPU_TRANSFER_TO_HOST
                             : DRM_IOCTL_VIRTGPU_TRANSFER_FROM_HOST, &request);
}

static int wait_for(int fd, struct buffer *buffer, uint32_t flags) {
    struct drm_virtgpu_3d_wait request = {.handle = buffer->handle, .flags = flags};
    int result;
    do result = ioctl(fd, DRM_IOCTL_VIRTGPU_WAIT, &request);
    while (result && errno == EINTR);
    return result;
}

static int close_handle(int fd, uint32_t handle) {
    struct drm_gem_close request = {.handle = handle};
    return ioctl(fd, DRM_IOCTL_GEM_CLOSE, &request);
}

static void discover(void) {
    int fd = open_node();
    char name[32] = "";
    struct drm_version version = {.name = name, .name_len = sizeof name - 1};
    REQUIRE(!ioctl(fd, DRM_IOCTL_VERSION, &version) && !strcmp(name, "virtio_gpu"));
    int value = 0;
    struct drm_virtgpu_getparam param = {VIRTGPU_PARAM_3D_FEATURES, (uintptr_t)&value};
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_GETPARAM, &param) && value == 1);
    param.param = 99;
    REFUSED(EINVAL, ioctl(fd, DRM_IOCTL_VIRTGPU_GETPARAM, &param));
    param = (struct drm_virtgpu_getparam){VIRTGPU_PARAM_3D_FEATURES, 8};
    REFUSED(EFAULT, ioctl(fd, DRM_IOCTL_VIRTGPU_GETPARAM, &param));

    uint32_t caps[512] = {0};
    struct drm_virtgpu_get_caps request = {2, 1, (uintptr_t)caps, sizeof caps, 0};
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_GET_CAPS, &request) && caps[0]);
    request.cap_set_id = 6;
    REFUSED(EINVAL, ioctl(fd, DRM_IOCTL_VIRTGPU_GET_CAPS, &request));
    REQUIRE(version.version_major == 0 && version.version_minor == 1);
    printf("virgl-test: DRM %d.%d, capability version %u\n",
           version.version_major, version.version_minor, caps[0]);
    close(fd);
}

/* Bytes go to the host and come back. */
static void round_trip(void) {
    int fd = open_node();
    struct buffer buffer;
    enum { SIZE = 300000 };
    REQUIRE(!create(fd, &buffer, BUFFER, R8, BIND_VERTEX_BUFFER, SIZE, 1, SIZE));
    map(fd, &buffer);
    for (int i = 0; i < SIZE; ++i) REQUIRE(buffer.map[i] == 0);
    for (int i = 0; i < SIZE; ++i) buffer.map[i] = i * 7 + (i >> 8);
    REQUIRE(!transfer(fd, &buffer, 1, SIZE, 1));
    REQUIRE(!wait_for(fd, &buffer, 0));
    memset(buffer.map, 0xa5, SIZE);
    REQUIRE(!transfer(fd, &buffer, 0, SIZE, 1));
    REQUIRE(!wait_for(fd, &buffer, 0));
    for (int i = 0; i < SIZE; ++i) REQUIRE(buffer.map[i] == (uint8_t)(i * 7 + (i >> 8)));
    close(fd);
    /* A mapping stays after the file is gone. */
    REQUIRE(buffer.map[1] == 7);
    munmap(buffer.map, SIZE);
}

/* With a fence to wait for (or -1), it returns the fence of the work. */
static int clear_fenced(int fd, struct buffer *target, uint32_t surface, float red, int after) {
    uint32_t words[] = {
        HEADER(CREATE_OBJECT, SURFACE, 5), surface, target->resource, B8G8R8A8, 0, 0,
        HEADER(SET_FRAMEBUFFER, 0, 3), 1, 0, surface,
        HEADER(CLEAR, 0, 8), 1 << 2, 0, 0, 0, 0, 0, 0, 0,
    };
    float color[4] = {red, 0, 0, 1};
    memcpy(&words[12], color, sizeof color);
    struct drm_virtgpu_execbuffer request = {
        .flags = VIRTGPU_EXECBUF_FENCE_FD_OUT | (after < 0 ? 0 : VIRTGPU_EXECBUF_FENCE_FD_IN),
        .size = sizeof words, .command = (uintptr_t)words,
        .bo_handles = (uintptr_t)&target->handle, .num_bo_handles = 1, .fence_fd = after,
    };
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_EXECBUFFER, &request) && request.fence_fd >= 0);
    return request.fence_fd;
}

static void clear(int fd, struct buffer *target, uint32_t surface, float red) {
    close(clear_fenced(fd, target, surface, red, -1));
}

static void expect_red(int fd, struct buffer *buffer, uint8_t red) {
    memset(buffer->map, 0xa5, BYTES);
    REQUIRE(!transfer(fd, buffer, 0, SIDE, SIDE));
    REQUIRE(!wait_for(fd, buffer, 0));
    for (int i = 0; i < BYTES; i += 4) {
        const uint8_t pixel[4] = {0, 0, red, 255};
        REQUIRE(!memcmp(buffer->map + i, pixel, 4));
    }
}

/* One client draws and another one sees it. */
static void share(void) {
    int one = open_node(), two = open_node();
    struct buffer drawn, seen;
    REQUIRE(!create(one, &drawn, TEXTURE_2D, B8G8R8A8, BIND_RENDER_TARGET, SIDE, SIDE, BYTES));
    map(one, &drawn);
    clear(one, &drawn, 1, 1);
    expect_red(one, &drawn, 255);

    struct drm_prime_handle prime = {.handle = drawn.handle, .flags = DRM_CLOEXEC | DRM_RDWR};
    REQUIRE(!ioctl(one, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime));
    struct drm_prime_handle back = {.fd = prime.fd};
    REQUIRE(!ioctl(one, DRM_IOCTL_PRIME_FD_TO_HANDLE, &back) && back.handle == drawn.handle);
    REQUIRE(!ioctl(two, DRM_IOCTL_PRIME_FD_TO_HANDLE, &back));
    seen = (struct buffer){.handle = back.handle, .size = BYTES};
    struct drm_virtgpu_resource_info info = {.bo_handle = seen.handle};
    REQUIRE(!ioctl(two, DRM_IOCTL_VIRTGPU_RESOURCE_INFO, &info));
    REQUIRE(info.res_handle == drawn.resource && info.size == BYTES);
    map(two, &seen);
    clear(one, &drawn, 2, 0);
    expect_red(two, &seen, 0);

    struct pollfd idle = {.fd = prime.fd, .events = POLLIN | POLLOUT};
    REQUIRE(poll(&idle, 1, 5000) == 1 && idle.revents == (POLLIN | POLLOUT));
    uint8_t *file = mmap(NULL, BYTES, PROT_READ, MAP_SHARED, prime.fd, 0);
    REQUIRE(file != MAP_FAILED && !memcmp(file, seen.map, BYTES));

    /* It lives on with its other owners. */
    REQUIRE(!close_handle(one, drawn.handle));
    close(one);
    expect_red(two, &seen, 0);
    close(prime.fd);
    close(two);

    int other = open("/dev/null", O_RDWR);
    int three = open_node();
    back.fd = other;
    REFUSED(EINVAL, ioctl(three, DRM_IOCTL_PRIME_FD_TO_HANDLE, &back));
    back.fd = 999;
    REFUSED(EBADF, ioctl(three, DRM_IOCTL_PRIME_FD_TO_HANDLE, &back));
    close(other);
    close(three);
}

static int ready(int fd, int milliseconds) {
    struct pollfd event = {.fd = fd, .events = POLLIN};
    return poll(&event, 1, milliseconds) == 1 && event.revents == POLLIN;
}

/* 1 if the work behind a fence is done, 0 if it is not. */
static int status(int fence) {
    struct sync_fence_info one;
    struct sync_file_info info = {.num_fences = 1, .sync_fence_info = (uintptr_t)&one};
    REQUIRE(!ioctl(fence, SYNC_IOC_FILE_INFO, &info) && info.num_fences == 1);
    REQUIRE(!strcmp(one.driver_name, "virtio_gpu") && (info.status == 1) == (one.timestamp_ns != 0));
    return info.status;
}

/* Explicit sync: fences as files, in sync objects and on shared buffers. */
static void fences(void) {
    int fd = open_node(), display = open_node();
    for (unsigned i = 0; i < 2; ++i) {
        struct drm_get_cap cap = {i ? DRM_CAP_SYNCOBJ_TIMELINE : DRM_CAP_SYNCOBJ, 0};
        REQUIRE(!ioctl(fd, DRM_IOCTL_GET_CAP, &cap) && cap.value == 1);
    }
    struct buffer buffer;
    REQUIRE(!create(fd, &buffer, TEXTURE_2D, B8G8R8A8, BIND_RENDER_TARGET, SIDE, SIDE, BYTES));
    map(fd, &buffer);
    int fence = -1;
    for (uint32_t n = 1; n <= 200; ++n) {
        int next = clear_fenced(fd, &buffer, n, n % 2, fence);
        if (fence >= 0) close(fence);
        fence = next;
    }
    REQUIRE(ready(fence, 5000) && status(fence) == 1);
    expect_red(fd, &buffer, 0);

    int last = clear_fenced(fd, &buffer, 300, 1, -1);
    struct sync_merge_data merge = {.name = "both", .fd2 = last};
    REQUIRE(!ioctl(fence, SYNC_IOC_MERGE, &merge));
    REQUIRE(ready(merge.fence, 5000) && status(last) == 1);
    close(merge.fence);
    close(fence);

    /* The fence of a shared buffer covers the work on it. */
    struct drm_prime_handle prime = {.handle = buffer.handle, .flags = DRM_CLOEXEC | DRM_RDWR};
    REQUIRE(!ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime));
    fence = clear_fenced(fd, &buffer, 301, 0, last);
    struct dma_buf_sync_file exported = {.flags = DMA_BUF_SYNC_RW};
    REQUIRE(!ioctl(prime.fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &exported));
    REQUIRE(ready(exported.fd, 5000) && status(fence) == 1);
    struct dma_buf_sync_file imported = {.flags = DMA_BUF_SYNC_WRITE, .fd = exported.fd};
    REQUIRE(!ioctl(prime.fd, DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &imported));
    close(exported.fd);

    /* A client sends its fence as a point of a timeline to the display server. */
    struct drm_syncobj_create binary = {0}, timeline = {0};
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &binary));
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &timeline));
    struct drm_syncobj_handle file = {.handle = timeline.handle};
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_HANDLE_TO_FD, &file));
    REQUIRE(!ioctl(display, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &file));
    close(file.fd);
    int event = eventfd(0, EFD_CLOEXEC);
    for (uint64_t point = 1; point <= 50; ++point) {
        struct drm_syncobj_eventfd notify = {.handle = file.handle, .point = point, .fd = event};
        REQUIRE(!ioctl(display, DRM_IOCTL_SYNCOBJ_EVENTFD, &notify));
        REQUIRE(!ready(event, 0));
        int drawn = clear_fenced(fd, &buffer, 400 + point, point % 2, -1);
        struct drm_syncobj_handle take = {
            .handle = binary.handle, .flags = DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE,
            .fd = drawn,
        };
        REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &take));
        struct drm_syncobj_transfer transfer = {
            .src_handle = binary.handle, .dst_handle = timeline.handle, .dst_point = point,
        };
        REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_TRANSFER, &transfer));
        uint64_t count, value = 0;
        REQUIRE(ready(event, 5000) && read(event, &count, 8) == 8 && count == 1);
        REQUIRE(status(drawn) == 1);
        close(drawn);
        struct drm_syncobj_timeline_wait wait = {
            .handles = (uintptr_t)&file.handle, .points = (uintptr_t)&point,
            .timeout_nsec = INT64_MAX, .count_handles = 1,
        };
        REQUIRE(!ioctl(display, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &wait));
        struct drm_syncobj_timeline_array query = {
            .handles = (uintptr_t)&file.handle, .points = (uintptr_t)&value, .count_handles = 1,
        };
        REQUIRE(!ioctl(display, DRM_IOCTL_SYNCOBJ_QUERY, &query) && value == point);
    }
    close(event);

    uint32_t words[1] = {0};
    struct drm_virtgpu_execbuffer request = {
        .flags = VIRTGPU_EXECBUF_FENCE_FD_IN, .size = 4, .command = (uintptr_t)words,
        .fence_fd = prime.fd,
    };
    REFUSED(EINVAL, ioctl(fd, DRM_IOCTL_VIRTGPU_EXECBUFFER, &request));
    request.fence_fd = 999;
    REFUSED(EINVAL, ioctl(fd, DRM_IOCTL_VIRTGPU_EXECBUFFER, &request));
    request.flags = 1 << 7;
    REFUSED(EINVAL, ioctl(fd, DRM_IOCTL_VIRTGPU_EXECBUFFER, &request));
    close(last);
    close(fence);
    close(prime.fd);
    close(display);
    close(fd);
}

static void bad_requests(void) {
    int fd = open_node();
    struct buffer buffer, none = {.handle = 77};
    uint32_t words[4] = {0}, unknown = 77;
    REQUIRE(!create(fd, &buffer, BUFFER, R8, BIND_VERTEX_BUFFER, 4096, 1, 4096));
    REFUSED(ENOENT, execute(fd, words, 16, &unknown, 1));
    REFUSED(EFAULT, execute(fd, (void *)8, 16, NULL, 0));
    REFUSED(EFAULT, execute(fd, words, 16, (void *)8, 1));
    REFUSED(EINVAL, execute(fd, words, 1 << 30, NULL, 0));
    REFUSED(EINVAL, execute(fd, words, 16, NULL, 1 << 30));
    REFUSED(ENOENT, wait_for(fd, &none, 0));
    REFUSED(ENOENT, transfer(fd, &none, 1, 1, 1));
    REFUSED(EINVAL, close_handle(fd, 77));
    REFUSED(EINVAL, close_handle(fd, 0));
    REFUSED(ENOMEM, create(fd, &none, BUFFER, R8, 0, 1, 1, 0xffffffff));
    REFUSED(EFAULT, ioctl(fd, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE, (void *)8));
    REFUSED(ENOTTY, ioctl(fd, _IO('d', 0x7f), NULL));
    struct drm_virtgpu_map at = {.handle = buffer.handle};
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_MAP, &at));
    REFUSED(EINVAL, mmap(NULL, 8192, PROT_READ, MAP_SHARED, fd, at.offset) == MAP_FAILED ? -1 : 0);
    REFUSED(EINVAL, mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, at.offset + (1LL << 40)) == MAP_FAILED ? -1 : 0);
    REQUIRE(!close_handle(fd, buffer.handle));
    REFUSED(ENOENT, wait_for(fd, &buffer, 0));

    /* The host turns nonsense down, which may only hurt who sent it. */
    srand(1);
    uint32_t noise[256];
    for (int round = 0; round < 50; ++round) {
        int guest = open_node();
        for (int i = 0; i < 256; ++i) noise[i] = (uint32_t)rand();
        execute(guest, noise, sizeof noise, NULL, 0);
        struct buffer odd;
        create(guest, &odd, noise[0] % 12, noise[1] % 400, noise[2], noise[3] % 5000, noise[4] % 5000, 4096);
        close(guest);
    }
    close(fd);
    share();
}

/* All memory of closed files must come back. */
static void churn(void) {
    enum { LARGE = 64 << 20 };
    for (int round = 0; round < 10; ++round) {
        int fd = open_node();
        struct buffer buffer;
        for (int i = 0; i < 6; ++i)
            REQUIRE(!create(fd, &buffer, BUFFER, R8, BIND_VERTEX_BUFFER, LARGE, 1, LARGE));
        close(fd);
    }
    int fd = open_node();
    for (int i = 0; i < 5000; ++i) {
        struct buffer buffer;
        REQUIRE(!create(fd, &buffer, BUFFER, R8, BIND_VERTEX_BUFFER, 8, 1, 8));
        if (i % 64 == 0) REQUIRE(!wait_for(fd, &buffer, 0));
        REQUIRE(!close_handle(fd, buffer.handle));
    }
    close(fd);
}

/* Clients can die at any time while others work. */
static void killed(void) {
    for (int round = 0; round < 10; ++round) {
        pid_t children[4];
        for (int i = 0; i < 4; ++i) {
            children[i] = fork();
            REQUIRE(children[i] >= 0);
            if (children[i]) continue;
            int fd = open_node();
            struct buffer buffer;
            REQUIRE(!create(fd, &buffer, TEXTURE_2D, B8G8R8A8, BIND_RENDER_TARGET, SIDE, SIDE, BYTES));
            map(fd, &buffer);
            for (uint32_t n = 1;; ++n) {
                clear(fd, &buffer, n, 1);
                expect_red(fd, &buffer, 255);
            }
        }
        usleep(50000 + round * 3000);
        for (int i = 0; i < 4; ++i) {
            int status;
            REQUIRE(!kill(children[i], SIGKILL));
            REQUIRE(waitpid(children[i], &status, 0) == children[i]);
            REQUIRE(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
        }
    }
    share();
}

int main(void) {
    const struct { const char *name; void (*run)(void); } tests[] = {
        {"discover", discover}, {"round trip", round_trip}, {"share", share},
        {"fences", fences},
        {"bad requests", bad_requests}, {"churn", churn}, {"killed", killed},
    };
    setvbuf(stdout, NULL, _IONBF, 0);
    for (unsigned i = 0; i < sizeof tests / sizeof *tests; ++i) {
        struct timespec from, to;
        clock_gettime(CLOCK_MONOTONIC, &from);
        tests[i].run();
        clock_gettime(CLOCK_MONOTONIC, &to);
        printf("virgl-test: %s ok, %ld ms\n", tests[i].name,
               (to.tv_sec - from.tv_sec) * 1000 + (to.tv_nsec - from.tv_nsec) / 1000000);
    }
    puts("virgl-test: PASS");
    return 0;
}
