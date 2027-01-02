/* Work of several Vulkan programs on a VirtIO GPU that finishes out of order. */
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
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <drm.h>
#include <virtgpu_drm.h>
#include <vulkan/vulkan.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "fence-test: line %d: %s: %s\n", \
    __LINE__, #x, strerror(errno)); _exit(1); } } while (0)
#define VK(x) do { VkResult r_ = (x); if (r_) { fprintf(stderr, "fence-test: line %d: %s: %d\n", \
    __LINE__, #x, r_); _exit(1); } } while (0)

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

/* From a newer virtgpu_drm.h. */
struct ring_execbuffer {
    uint32_t flags, size;
    uint64_t command, bo_handles;
    uint32_t num_bo_handles;
    int32_t fence_fd;
    uint32_t ring_idx, syncobj_stride, num_in_syncobjs, num_out_syncobjs;
    uint64_t in_syncobjs, out_syncobjs;
};
#define RING_IDX 4
#define DRM_IOCTL_VIRTGPU_RING_EXECBUFFER \
    DRM_IOWR(DRM_COMMAND_BASE + DRM_VIRTGPU_EXECBUFFER, struct ring_execbuffer)

struct program {
    VkInstance instance;
    VkDevice device;
    VkQueue queue;
    VkSemaphore timeline;
    PFN_vkGetSemaphoreFdKHR get_fd;
    uint64_t value;
    int card;
};

static uint64_t now_ms(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000ull + now.tv_nsec / 1000000;
}

/* Each one is a client of its own for the kernel. */
static struct program start(void) {
    struct program p = {0};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VK(vkCreateInstance(&ici, NULL, &p.instance));
    VkPhysicalDevice gpus[8], gpu = VK_NULL_HANDLE;
    uint32_t count = 8;
    VK(vkEnumeratePhysicalDevices(p.instance, &count, gpus));
    for (uint32_t i = 0; i < count && !gpu; ++i) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(gpus[i], &props);
        if (props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) gpu = gpus[i];
    }
    REQUIRE(gpu);
    float priority = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                   .queueCount = 1, .pQueuePriorities = &priority};
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, .timelineSemaphore = 1};
    const char *extensions[] = {"VK_KHR_external_semaphore_fd"};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .pNext = &timeline,
                              .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
                              .enabledExtensionCount = 1, .ppEnabledExtensionNames = extensions};
    VK(vkCreateDevice(gpu, &dci, NULL, &p.device));
    vkGetDeviceQueue(p.device, 0, 0, &p.queue);
    VkSemaphoreTypeCreateInfo type = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                      .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
    VkSemaphoreCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &type};
    VK(vkCreateSemaphore(p.device, &sci, NULL, &p.timeline));
    p.get_fd = (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(p.device, "vkGetSemaphoreFdKHR");
    REQUIRE(p.get_fd);
    /* The newest card that is open belongs to the driver. */
    for (p.card = 63; p.card >= 0; --p.card) {
        struct drm_version version = {0};
        if (!ioctl(p.card, DRM_IOCTL_VERSION, &version)) break;
    }
    REQUIRE(p.card >= 0);
    return p;
}

/* Returns a fence of the queue. What was submitted before it ends first. */
static int queue_fence(struct program *p) {
    /* The host answers this once it has seen the work. */
    uint64_t value;
    VK(vkGetSemaphoreCounterValue(p->device, p->timeline, &value));
    REQUIRE(value == p->value);
    struct ring_execbuffer request = {.flags = RING_IDX | VIRTGPU_EXECBUF_FENCE_FD_OUT, .ring_idx = 1};
    REQUIRE(!ioctl(p->card, DRM_IOCTL_VIRTGPU_RING_EXECBUFFER, &request) && request.fence_fd >= 0);
    return request.fence_fd;
}

/* Returns the fence of work that ends soon. */
static int submit(struct program *p) {
    VkExportSemaphoreCreateInfo export = {.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
                                          .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
    VkSemaphoreCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &export};
    VkSemaphore done;
    VK(vkCreateSemaphore(p->device, &sci, NULL, &done));
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                           .signalSemaphoreCount = 1, .pSignalSemaphores = &done};
    VK(vkQueueSubmit(p->queue, 1, &submit, VK_NULL_HANDLE));
    VkSemaphoreGetFdInfoKHR get = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR, .semaphore = done,
                                   .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
    int fd = -1;
    VK(p->get_fd(p->device, &get, &fd));
    REQUIRE(fd >= 0);
    return fd;
}

/* Returns the fence of work that ends with the next finish(). The GPU of the
   host stays free meanwhile, and Vulkan would not export a fence yet. */
static int submit_stuck(struct program *p) {
    uint64_t value = p->value + 1;
    VkTimelineSemaphoreSubmitInfo values = {.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                            .waitSemaphoreValueCount = 1, .pWaitSemaphoreValues = &value};
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .pNext = &values,
                           .waitSemaphoreCount = 1, .pWaitSemaphores = &p->timeline,
                           .pWaitDstStageMask = &stage};
    VK(vkQueueSubmit(p->queue, 1, &submit, VK_NULL_HANDLE));
    return queue_fence(p);
}

static void finish(struct program *p) {
    VkSemaphoreSignalInfo signal = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO,
                                    .semaphore = p->timeline, .value = ++p->value};
    VK(vkSignalSemaphore(p->device, &signal));
}

static int ready(int fd, int milliseconds) {
    struct pollfd event = {.fd = fd, .events = POLLIN};
    return poll(&event, 1, milliseconds) == 1 && event.revents & POLLIN;
}

static int merge(int one, int two) {
    struct sync_merge_data data = {.name = "both", .fd2 = two};
    REQUIRE(!ioctl(one, SYNC_IOC_MERGE, &data));
    return data.fence;
}

/* Returns the status, and how many fences are in the file. */
static int status(int fd, uint32_t *count) {
    struct sync_fence_info fences[8];
    struct sync_file_info info = {.num_fences = 8, .sync_fence_info = (uintptr_t)fences};
    REQUIRE(!ioctl(fd, SYNC_IOC_FILE_INFO, &info) && info.num_fences >= 1);
    REQUIRE(!strcmp(fences[info.num_fences - 1].driver_name, "virtio_gpu"));
    if (count) *count = info.num_fences;
    return info.status;
}

static int open_virgl(void) {
    int fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    REQUIRE(fd >= 0);
    return fd;
}

/* Empty work on the line of all OpenGL programs. */
static int virgl_work(int fd, int after) {
    struct drm_virtgpu_execbuffer request = {
        .flags = VIRTGPU_EXECBUF_FENCE_FD_OUT | (after < 0 ? 0 : VIRTGPU_EXECBUF_FENCE_FD_IN),
        .fence_fd = after,
    };
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_EXECBUFFER, &request) && request.fence_fd >= 0);
    return request.fence_fd;
}

static void out_of_order(struct program *a, struct program *b) {
    int gl = open_virgl();
    for (int round = 0; round < 20; ++round) {
        int first = submit_stuck(a), second = submit_stuck(b);
        int both = merge(first, second);
        uint32_t count;
        REQUIRE(status(both, &count) == 0 && count == 2);
        /* Neither stops OpenGL. */
        int drawn = virgl_work(gl, -1);
        REQUIRE(ready(drawn, 5000) && status(drawn, NULL) == 1);
        REQUIRE(!ready(first, 0) && !ready(second, 0) && !ready(both, 0));
        finish(b);
        REQUIRE(ready(second, 5000) && status(second, &count) == 1 && count == 1);
        REQUIRE(!ready(first, 20) && !ready(both, 0) && status(both, NULL) == 0);
        /* Work that is done leaves the list. */
        int all = merge(both, drawn);
        REQUIRE(status(all, &count) == 0 && count == 1);
        finish(a);
        REQUIRE(ready(all, 5000) && ready(both, 5000) && ready(first, 0) && status(both, NULL) == 1);
        close(all); close(drawn); close(both); close(second); close(first);
    }
    close(gl);
}

/* More work than a ring may have under way, while another one is stuck. */
static void many(struct program *a, struct program *b) {
    int stuck = submit_stuck(a), fences[200];
    for (int i = 0; i < 200; ++i) fences[i] = submit(b);
    for (int i = 199; i >= 0; --i) {
        REQUIRE(ready(fences[i], 5000) && status(fences[i], NULL) == 1);
        close(fences[i]);
    }
    REQUIRE(!ready(stuck, 0));
    finish(a);
    REQUIRE(ready(stuck, 5000));
    close(stuck);
}

/* What a display server does with the fences of its clients. */
static void display_server(struct program *a, struct program *b) {
    int fd = open_virgl();
    int first = submit_stuck(a), second = submit_stuck(b), both = merge(first, second);
    struct drm_syncobj_create binary = {0}, timeline = {0};
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &binary));
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &timeline));
    struct drm_syncobj_handle take = {
        .handle = binary.handle, .flags = DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE, .fd = both,
    };
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &take));
    struct drm_syncobj_transfer transfer = {
        .src_handle = binary.handle, .dst_handle = timeline.handle, .dst_point = 5,
    };
    int event = eventfd(0, EFD_CLOEXEC);
    struct drm_syncobj_eventfd notify = {.handle = timeline.handle, .point = 5, .fd = event};
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_EVENTFD, &notify));
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_TRANSFER, &transfer));
    uint64_t point = 5, value = 9;
    struct drm_syncobj_timeline_array query = {
        .handles = (uintptr_t)&timeline.handle, .points = (uintptr_t)&value, .count_handles = 1,
    };
    struct drm_syncobj_timeline_wait wait = {
        .handles = (uintptr_t)&timeline.handle, .points = (uintptr_t)&point, .count_handles = 1,
    };

    struct drm_virtgpu_resource_create create = {
        .target = 2, .format = 1, .bind = 1 << 1, .width = 16, .height = 16, .depth = 1,
        .array_size = 1, .size = 1024,
    };
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_RESOURCE_CREATE, &create));
    struct drm_prime_handle prime = {.handle = create.bo_handle, .flags = DRM_CLOEXEC | DRM_RDWR};
    REQUIRE(!ioctl(fd, DRM_IOCTL_PRIME_HANDLE_TO_FD, &prime));
    REQUIRE(ready(prime.fd, 5000));
    struct dma_buf_sync_file import = {.flags = 3, .fd = both};
    REQUIRE(!ioctl(prime.fd, DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &import));
    struct dma_buf_sync_file export = {.flags = 3};
    REQUIRE(!ioctl(prime.fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &export));
    struct drm_virtgpu_3d_wait busy = {.handle = create.bo_handle, .flags = VIRTGPU_WAIT_NOWAIT};

    finish(b);
    REQUIRE(ready(second, 5000));
    REQUIRE(!ready(event, 20) && !ready(prime.fd, 0) && !ready(export.fd, 0));
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_QUERY, &query) && value == 0);
    REQUIRE(ioctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &wait) == -1 && errno == ETIME);
    REQUIRE(ioctl(fd, DRM_IOCTL_VIRTGPU_WAIT, &busy) == -1 && errno == EBUSY);

    /* OpenGL work after that of Vulkan starts once it is done. */
    pid_t child = fork();
    REQUIRE(child >= 0);
    if (!child) {
        int gl = open_virgl();
        uint64_t from = now_ms();
        int drawn = virgl_work(gl, both);
        _exit(!(now_ms() - from >= 200 && ready(first, 0) && ready(drawn, 5000)));
    }
    usleep(300000);
    REQUIRE(!waitpid(child, NULL, WNOHANG));
    finish(a);
    REQUIRE(ready(event, 5000) && ready(prime.fd, 5000) && ready(export.fd, 5000));
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_QUERY, &query) && value == 5);
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &wait));
    REQUIRE(!ioctl(fd, DRM_IOCTL_VIRTGPU_WAIT, &busy));
    int result;
    REQUIRE(waitpid(child, &result, 0) == child && result == 0);
    close(export.fd); close(prime.fd); close(event); close(both); close(second); close(first); close(fd);
}

/* struct drm_virtgpu_execbuffer_syncobj */
struct ring_syncobj { uint32_t handle, flags; uint64_t point; };
#define SYNCOBJ_RESET 1

static uint32_t create_syncobj(int fd) {
    struct drm_syncobj_create create = {0};
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &create));
    return create.handle;
}

static void import_fence(int fd, uint32_t handle, int fence) {
    struct drm_syncobj_handle take = {
        .handle = handle, .flags = DRM_SYNCOBJ_FD_TO_HANDLE_FLAGS_IMPORT_SYNC_FILE, .fd = fence,
    };
    REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_FD_TO_HANDLE, &take));
}

static int wait_syncobj(int fd, uint32_t handle, uint64_t point, int milliseconds) {
    struct drm_syncobj_timeline_wait wait = {
        .handles = (uintptr_t)&handle, .points = (uintptr_t)&point, .count_handles = 1,
        .timeout_nsec = milliseconds ? (int64_t)(now_ms() + milliseconds) * 1000000 : 0,
    };
    return ioctl(fd, DRM_IOCTL_SYNCOBJ_TIMELINE_WAIT, &wait) ? errno : 0;
}

/* Empty work after one sync object, which it takes the fence of, and before two. */
static int work_between(int fd, uint32_t flags, uint32_t in, uint32_t binary, uint32_t timeline) {
    struct ring_syncobj before = {.handle = in, .flags = SYNCOBJ_RESET};
    struct ring_syncobj after[] = {{.handle = binary}, {.handle = timeline, .point = 7}};
    struct ring_execbuffer request = {
        .flags = flags, .ring_idx = flags & RING_IDX ? 1 : 0, .syncobj_stride = sizeof before,
        .num_in_syncobjs = 1, .num_out_syncobjs = 2,
        .in_syncobjs = (uintptr_t)&before, .out_syncobjs = (uintptr_t)after,
    };
    return ioctl(fd, DRM_IOCTL_VIRTGPU_RING_EXECBUFFER, &request) ? errno : 0;
}

/* Submissions that wait for sync objects and signal others. */
static void sync_objects(struct program *a) {
    for (int same_ring = 0; same_ring < 2; ++same_ring) {
        int fd = same_ring ? a->card : open_virgl();
        uint32_t flags = same_ring ? RING_IDX : 0;
        uint32_t in = create_syncobj(fd), binary = create_syncobj(fd), timeline = create_syncobj(fd);
        REQUIRE(work_between(fd, flags, in, binary, timeline) == EINVAL);
        int first = submit_stuck(a);
        import_fence(fd, in, first);
        pid_t child = fork();
        REQUIRE(child >= 0);
        if (!child) {
            uint64_t from = now_ms();
            REQUIRE(!work_between(fd, flags, in, binary, timeline));
            /* The host keeps the order of a ring. Otherwise the kernel waits. */
            int waited = now_ms() - from >= 200;
            _exit(waited == same_ring);
        }
        usleep(300000);
        int result;
        if (same_ring) {
            REQUIRE(waitpid(child, &result, 0) == child && result == 0);
            REQUIRE(wait_syncobj(fd, in, 0, 0) == EINVAL);
            REQUIRE(wait_syncobj(fd, binary, 0, 20) == ETIME && wait_syncobj(fd, timeline, 7, 20) == ETIME);
        } else {
            REQUIRE(!waitpid(child, NULL, WNOHANG));
            REQUIRE(wait_syncobj(fd, in, 0, 0) == ETIME && wait_syncobj(fd, binary, 0, 0) == EINVAL);
        }
        REQUIRE(!ready(first, 0));
        finish(a);
        if (!same_ring) REQUIRE(waitpid(child, &result, 0) == child && result == 0);
        REQUIRE(!wait_syncobj(fd, binary, 0, 5000) && !wait_syncobj(fd, timeline, 7, 5000));
        REQUIRE(ready(first, 0) && wait_syncobj(fd, in, 0, 0) == EINVAL);
        for (int i = 0; i < 3; ++i) {
            struct drm_syncobj_destroy destroy = {.handle = (uint32_t[]){in, binary, timeline}[i]};
            REQUIRE(!ioctl(fd, DRM_IOCTL_SYNCOBJ_DESTROY, &destroy));
        }
        close(first);
        if (!same_ring) close(fd);
    }
}

static int receive(int socket) {
    char byte, space[CMSG_SPACE(sizeof(int))];
    struct iovec part = {&byte, 1};
    struct msghdr message = {.msg_iov = &part, .msg_iovlen = 1, .msg_control = space,
                             .msg_controllen = sizeof space};
    REQUIRE(recvmsg(socket, &message, 0) == 1 && CMSG_FIRSTHDR(&message));
    int fd;
    memcpy(&fd, CMSG_DATA(CMSG_FIRSTHDR(&message)), sizeof fd);
    return fd;
}

static void send_fd(int socket, int fd) {
    char byte = 0, space[CMSG_SPACE(sizeof(int))] = {0};
    struct iovec part = {&byte, 1};
    struct msghdr message = {.msg_iov = &part, .msg_iovlen = 1, .msg_control = space,
                             .msg_controllen = sizeof space};
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof fd);
    memcpy(CMSG_DATA(header), &fd, sizeof fd);
    REQUIRE(sendmsg(socket, &message, 0) == 1);
}

/* A program dies with work under way. Without `stuck`, the work still ends. */
static void killed(int stuck) {
    int sockets[2];
    REQUIRE(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
    pid_t child = fork();
    REQUIRE(child >= 0);
    if (!child) {
        struct program p = start();
        for (int i = 0; i < 5; ++i) send_fd(sockets[0], stuck ? submit_stuck(&p) : submit(&p));
        for (;;) sleep(1000);
    }
    int fences[5];
    for (int i = 0; i < 5; ++i) fences[i] = receive(sockets[1]);
    REQUIRE(!kill(child, SIGKILL) && waitpid(child, NULL, 0) == child);
    if (stuck) REQUIRE(!ready(fences[0], 1000));
    for (int i = 0; i < 5; ++i) {
        REQUIRE(ready(fences[i], 15000));
        REQUIRE(status(fences[i], NULL) == 1);
        close(fences[i]);
    }
    close(sockets[0]);
    close(sockets[1]);
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    /* Ask the host for the value of a semaphore. */
    REQUIRE(!setenv("VN_PERF", "no_semaphore_feedback", 1));
    uint64_t start_ms = now_ms();
#define RUN(call) do { call; uint64_t end = now_ms(); \
    printf("fence-test: %s ok, %lu ms\n", #call, (unsigned long)(end - start_ms)); start_ms = end; } while (0)
    /* A child must not have threads of the Vulkan driver, so this goes first. */
    RUN(killed(0));
    RUN(killed(1));
    struct program a = start(), b = start();
    RUN(out_of_order(&a, &b));
    RUN(many(&a, &b));
    RUN(display_server(&a, &b));
    RUN(sync_objects(&a));
    puts("fence-test: PASS");
    return 0;
}
