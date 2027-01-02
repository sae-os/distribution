/* What the tests of the VirtIO GPU without Mesa share. TEST is their name. */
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

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, TEST ": line %d: %s: %s\n", \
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

enum { VIRGL2 = 2, VENUS = 4, NATIVE = 6, PAGE = 4096, MIB = 1 << 20 };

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

struct blob {
    uint32_t handle, resource;
    uint64_t size;
    uint8_t *map;
};

/* With ID zero, the host makes new shared memory. */
static int create_with(int fd, struct blob *blob, uint64_t size, uint32_t flags, uint64_t id,
                       const void *command, uint32_t length) {
    struct drm_virtgpu_resource_create_blob request = {
        .blob_mem = BLOB_HOST3D, .blob_flags = flags, .size = size, .blob_id = id,
        .cmd = (uintptr_t)command, .cmd_size = length,
    };
    if (ioctl(fd, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE_BLOB, &request)) return -1;
    *blob = (struct blob){request.bo_handle, request.res_handle, size, NULL};
    return 0;
}

static int create(int fd, struct blob *blob, uint64_t size, uint32_t flags, uint64_t id) {
    return create_with(fd, blob, size, flags, id, NULL, 0);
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
