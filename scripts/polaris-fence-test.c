/*
 * Explicit synchronization between clients: sync files, shared and timeline
 * sync objects, eventfds, and fences on DMA-BUFs.
 *
 * Most checks use a GFX job that waits for a word in memory. It stays
 * unfinished until the CPU writes that word, so no check depends on timing.
 *
 * Usage: polaris-fence-test [hang]
 * "hang" submits a job that never ends. Its waiters must get an error, and the
 * GPU stays unusable until the next boot.
 */
#include <errno.h>
#include <fcntl.h>
#include <libdrm/amdgpu_drm.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            printf("fence: line %d: %s: %s\n", __LINE__, #condition,           \
                   strerror(errno));                                           \
            exit(2);                                                           \
        }                                                                      \
    } while (0)

/* <linux/sync_file.h> and <linux/dma-buf.h> */
struct sync_merge_data {
    char name[32];
    int32_t fd2, fence;
    uint32_t flags, pad;
};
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
struct dma_buf_sync_file {
    uint32_t flags;
    int32_t fd;
};
#define SYNC_IOC_MERGE 0xc0303e03UL
#define SYNC_IOC_FILE_INFO 0xc0383e04UL
#define DMA_BUF_IOCTL_EXPORT_SYNC_FILE 0xc0086202UL
#define DMA_BUF_IOCTL_IMPORT_SYNC_FILE 0x40086203UL

enum { PAGE = 4096, SHARED_BYTES = 1 << 20 };
#define SUBMIT DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT
#define AVAILABLE DRM_SYNCOBJ_WAIT_FLAGS_WAIT_AVAILABLE

struct bo {
    uint32_t handle;
    uint64_t va;
    uint32_t *map;
};

struct client {
    int fd;
    uint32_t context;
    unsigned bo_count, slot;
    /* One page of commands per job, then the words that hold jobs. */
    struct bo commands, words;
};

struct point {
    uint32_t handle;
    uint64_t point;
};

static int64_t now(void)
{
    struct timespec ts;
    CHECK(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static struct bo use(struct client *c, uint32_t handle, uint64_t size, bool map)
{
    struct bo bo = { .handle = handle, .va = 0x100000000ULL + 0x4000000ULL * c->bo_count++ };
    struct drm_amdgpu_gem_va va = {
        .handle = handle, .operation = AMDGPU_VA_OP_MAP, .va_address = bo.va, .map_size = size,
        .flags = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE | AMDGPU_VM_PAGE_EXECUTABLE };
    CHECK(!drmCommandWrite(c->fd, DRM_AMDGPU_GEM_VA, &va, sizeof va));
    if (map) {
        union drm_amdgpu_gem_mmap request = { .in.handle = handle };
        CHECK(!drmCommandWriteRead(c->fd, DRM_AMDGPU_GEM_MMAP, &request, sizeof request));
        bo.map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, c->fd,
                      (off_t)request.out.addr_ptr);
        CHECK(bo.map != MAP_FAILED);
    }
    return bo;
}

static struct bo create(struct client *c, uint64_t size, uint64_t domain, uint64_t flags, bool map)
{
    union drm_amdgpu_gem_create request = { .in = {
        .bo_size = size, .alignment = PAGE, .domains = domain, .domain_flags = flags } };
    CHECK(!drmCommandWriteRead(c->fd, DRM_AMDGPU_GEM_CREATE, &request, sizeof request));
    return use(c, request.out.handle, size, map);
}

static struct client open_client(void)
{
    struct client c = { .fd = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC) };
    union drm_amdgpu_ctx context = { .in.op = AMDGPU_CTX_OP_ALLOC_CTX };
    CHECK(c.fd >= 0);
    CHECK(!drmCommandWriteRead(c.fd, DRM_AMDGPU_CTX, &context, sizeof context));
    c.context = context.out.alloc.ctx_id;
    c.commands = create(&c, 64 * PAGE, AMDGPU_GEM_DOMAIN_GTT, 0, true);
    c.words = create(&c, PAGE, AMDGPU_GEM_DOMAIN_GTT, 0, true);
    return c;
}

/* End the job that waits for this word. */
static void release(struct client *c, unsigned word)
{
    __atomic_store_n(&c->words.map[word], 1, __ATOMIC_SEQ_CST);
}

/*
 * Submit a job that waits for a word, if it is not zero, and then writes a value
 * to a buffer, if there is one. Returns 0 or a negative errno.
 */
static int submit(struct client *c, uint32_t ip, unsigned word, const struct bo *dst,
                  uint32_t value, struct point wait, struct point signal, uint64_t *job)
{
    unsigned slot = c->slot++ % 64;
    uint32_t *start = c->commands.map + slot * PAGE / 4, *p = start;
    if (word) {
        uint64_t va = c->words.va + word * 4;
        CHECK(ip == AMDGPU_HW_IP_GFX);
        *p++ = 3U << 30 | 5 << 16 | 0x3c << 8; /* WAIT_REG_MEM */
        *p++ = 3 | 1 << 4;                     /* until memory is equal */
        *p++ = (uint32_t)va;
        *p++ = (uint32_t)(va >> 32);
        *p++ = 1;
        *p++ = ~0U;
        *p++ = 4;
    }
    if (dst && ip == AMDGPU_HW_IP_GFX) {
        *p++ = 3U << 30 | 5 << 16 | 0x50 << 8; /* DMA_DATA */
        *p++ = 1U << 31 | 2U << 29;
        *p++ = value;
        *p++ = 0;
        *p++ = (uint32_t)dst->va;
        *p++ = (uint32_t)(dst->va >> 32);
        *p++ = PAGE;
    } else if (dst) {
        *p++ = 11 | 2U << 30; /* CONSTANT_FILL of words */
        *p++ = (uint32_t)dst->va;
        *p++ = (uint32_t)(dst->va >> 32);
        *p++ = value;
        *p++ = PAGE;
    }
    do
        *p++ = ip == AMDGPU_HW_IP_GFX ? 0xffff1000 : 0;
    while ((p - start) % 8);

    struct drm_amdgpu_bo_list_entry list[] = {
        { c->commands.handle, 0 }, { c->words.handle, 0 }, { dst ? dst->handle : 0, 0 } };
    struct drm_amdgpu_bo_list_in handles = { .operation = ~0U, .list_handle = ~0U,
        .bo_number = dst ? 3 : 2, .bo_info_size = sizeof list[0],
        .bo_info_ptr = (uintptr_t)list };
    struct drm_amdgpu_cs_chunk_ib ib = { .va_start = c->commands.va + slot * PAGE,
        .ib_bytes = (uint32_t)(p - start) * 4, .ip_type = ip };
    struct drm_amdgpu_cs_chunk_syncobj in = { wait.handle, 0, wait.point };
    struct drm_amdgpu_cs_chunk_syncobj out = { signal.handle, 0, signal.point };
    struct drm_amdgpu_cs_chunk chunks[4] = {
        { AMDGPU_CHUNK_ID_BO_HANDLES, sizeof handles / 4, (uintptr_t)&handles },
        { AMDGPU_CHUNK_ID_IB, sizeof ib / 4, (uintptr_t)&ib } };
    uint32_t count = 2;
    if (wait.handle)
        chunks[count++] = wait.point
            ? (struct drm_amdgpu_cs_chunk){ AMDGPU_CHUNK_ID_SYNCOBJ_TIMELINE_WAIT, 4, (uintptr_t)&in }
            : (struct drm_amdgpu_cs_chunk){ AMDGPU_CHUNK_ID_SYNCOBJ_IN, 1, (uintptr_t)&in };
    if (signal.handle)
        chunks[count++] = signal.point
            ? (struct drm_amdgpu_cs_chunk){ AMDGPU_CHUNK_ID_SYNCOBJ_TIMELINE_SIGNAL, 4, (uintptr_t)&out }
            : (struct drm_amdgpu_cs_chunk){ AMDGPU_CHUNK_ID_SYNCOBJ_OUT, 1, (uintptr_t)&out };
    uint64_t pointers[4];
    for (uint32_t i = 0; i < count; i++)
        pointers[i] = (uintptr_t)&chunks[i];
    union drm_amdgpu_cs cs = { .in = { .ctx_id = c->context, .num_chunks = count,
        .chunks = (uintptr_t)pointers } };
    int result = drmCommandWriteRead(c->fd, DRM_AMDGPU_CS, &cs, sizeof cs);
    if (job)
        *job = cs.out.handle;
    return result;
}

static const struct point NONE;
#define GFX AMDGPU_HW_IP_GFX
#define SDMA AMDGPU_HW_IP_DMA

static bool ready(int fd, int timeout_ms)
{
    struct pollfd p = { .fd = fd, .events = POLLIN };
    int count = poll(&p, 1, timeout_ms);
    CHECK(count >= 0 && !(p.revents & ~POLLIN));
    return count;
}

static int status(int fence)
{
    struct sync_fence_info entry = { 0 };
    struct sync_file_info info = { .num_fences = 1, .sync_fence_info = (uintptr_t)&entry };
    CHECK(!ioctl(fence, SYNC_IOC_FILE_INFO, &info));
    CHECK(info.num_fences == 1 && info.status == entry.status);
    CHECK((entry.timestamp_ns != 0) == (info.status != 0));
    return info.status;
}

static int merge(int a, int b)
{
    struct sync_merge_data data = { .name = "merged", .fd2 = b, .fence = -1 };
    CHECK(!ioctl(a, SYNC_IOC_MERGE, &data));
    return data.fence;
}

static uint32_t object(struct client *c, uint32_t flags)
{
    uint32_t handle;
    CHECK(!drmSyncobjCreate(c->fd, flags, &handle) && handle);
    return handle;
}

static uint64_t query(struct client *c, uint32_t handle, uint32_t flags)
{
    uint64_t point = ~0ULL;
    CHECK(!drmSyncobjQuery2(c->fd, &handle, &point, 1, flags));
    return point;
}

static int wait_point(struct client *c, uint32_t handle, uint64_t point, int64_t ns, uint32_t flags)
{
    return drmSyncobjTimelineWait(c->fd, &handle, &point, 1, ns ? now() + ns : 0, flags, NULL);
}

static void sync_files(void)
{
    struct client c = open_client();
    uint32_t pending = object(&c, 0), done = object(&c, DRM_SYNCOBJ_CREATE_SIGNALED);
    int fd = -1, done_fd, copy;
    /* An object without work has no fence. */
    CHECK(drmSyncobjExportSyncFile(c.fd, pending, &fd) == -1 && errno == EINVAL);
    CHECK(!drmSyncobjExportSyncFile(c.fd, done, &done_fd) && ready(done_fd, 0));
    CHECK(status(done_fd) == 1);

    CHECK(!submit(&c, GFX, 1, NULL, 0, NONE, (struct point){ pending, 0 }, NULL));
    CHECK(!drmSyncobjExportSyncFile(c.fd, pending, &fd));
    /* The file keeps its fence when the object changes or goes away. */
    CHECK(!drmSyncobjReset(c.fd, &pending, 1) && !drmSyncobjDestroy(c.fd, pending));
    int both = merge(done_fd, fd);
    CHECK(!ready(fd, 20) && !ready(both, 0) && status(fd) == 0 && status(both) == 0);
    CHECK((copy = dup(fd)) >= 0);

    uint32_t imported = object(&c, 0);
    CHECK(!drmSyncobjImportSyncFile(c.fd, imported, both));
    CHECK(drmSyncobjWait(c.fd, &imported, 1, now() + 5000000, 0, NULL) == -ETIME);
    int64_t start = now();
    release(&c, 1);
    CHECK(ready(both, 1000) && now() - start < 50000000);
    CHECK(ready(copy, 0) && status(fd) == 1 && status(both) == 1);
    CHECK(!drmSyncobjWait(c.fd, &imported, 1, 0, 0, NULL));
    CHECK(drmSyncobjImportSyncFile(c.fd, imported, c.fd) == -1 && errno == EINVAL);
    close(copy), close(both), close(fd), close(done_fd), close(c.fd);
    puts("fence: sync files PASS");
}

static void timelines(void)
{
    struct client c = open_client();
    uint32_t line = object(&c, 0), other = object(&c, 0);
    CHECK(query(&c, line, 0) == 0);
    CHECK(wait_point(&c, line, 1, 0, 0) == -EINVAL);
    CHECK(wait_point(&c, line, 1, 5000000, SUBMIT) == -ETIME);
    CHECK(wait_point(&c, line, 1, 5000000, AVAILABLE) == -ETIME);

    CHECK(!submit(&c, GFX, 1, NULL, 0, NONE, (struct point){ line, 5 }, NULL));
    CHECK(!submit(&c, GFX, 2, NULL, 0, NONE, (struct point){ line, 9 }, NULL));
    uint64_t ten = 10;
    CHECK(!drmSyncobjTimelineSignal(c.fd, &line, &ten, 1));
    CHECK(query(&c, line, 0) == 0 && query(&c, line, DRM_SYNCOBJ_QUERY_FLAGS_LAST_SUBMITTED) == 10);
    CHECK(!wait_point(&c, line, 7, 0, AVAILABLE));
    CHECK(wait_point(&c, line, 1, 5000000, 0) == -ETIME);
    CHECK(wait_point(&c, line, 11, 5000000, 0) == -EINVAL);

    /* Copy a point to another object, as compositors do. */
    CHECK(!drmSyncobjTransfer(c.fd, other, 3, line, 5, 0));
    CHECK(drmSyncobjTransfer(c.fd, other, 4, line, 11, 0) && errno == EINVAL);
    release(&c, 1);
    CHECK(!wait_point(&c, line, 5, 1000000000, 0) && !wait_point(&c, other, 3, 0, 0));
    CHECK(query(&c, line, 0) == 5 && query(&c, other, 0) == 3);
    CHECK(wait_point(&c, line, 6, 5000000, 0) == -ETIME);
    release(&c, 2);
    CHECK(!wait_point(&c, line, 10, 1000000000, 0) && query(&c, line, 0) == 10);
    close(c.fd);
    puts("fence: timelines PASS");
}

/* Ends a held job later, and checks that nobody wrote the buffer before. */
struct holder {
    struct client *client;
    unsigned word;
    uint32_t *value, expected;
};

static void *release_later(void *argument)
{
    struct holder *h = argument;
    usleep(10000);
    CHECK(__atomic_load_n(h->value, __ATOMIC_SEQ_CST) == h->expected);
    release(h->client, h->word);
    return NULL;
}

/* The writer waits on the GPU or in the kernel until the held job is done. */
static void jobs(void)
{
    static const uint32_t engines[] = { GFX, SDMA };
    for (int round = 0; round < 40; round++) {
        struct client a = open_client(), b = open_client();
        struct bo shared = create(&a, SHARED_BYTES, AMDGPU_GEM_DOMAIN_GTT,
                                  AMDGPU_GEM_CREATE_EXPLICIT_SYNC, true);
        uint32_t engine = engines[round % 2], line = object(&a, 0), handle, line_b;
        uint64_t point = round % 4 < 2 ? 0 : 7, job;
        int fd, object_fd;
        CHECK(!drmPrimeHandleToFD(a.fd, shared.handle, DRM_CLOEXEC | DRM_RDWR, &fd));
        CHECK(!drmPrimeFDToHandle(b.fd, fd, &handle));
        struct bo target = use(&b, handle, SHARED_BYTES, false);
        CHECK(!drmSyncobjHandleToFD(a.fd, line, &object_fd));
        CHECK(!drmSyncobjFDToHandle(b.fd, object_fd, &line_b));

        shared.map[0] = 0;
        CHECK(submit(&b, engine, 0, &target, 2, (struct point){ line_b, point }, NONE, NULL) ==
              -EINVAL);
        CHECK(!submit(&a, GFX, 1, &shared, 1, NONE, (struct point){ line, point }, NULL));
        struct holder holder = { &a, 1, shared.map, 0 };
        pthread_t thread;
        CHECK(!pthread_create(&thread, NULL, release_later, &holder));
        CHECK(!submit(&b, engine, 0, &target, 2, (struct point){ line_b, point }, NONE, &job));
        union drm_amdgpu_wait_cs wait = { .in = { .handle = job, .timeout = INT64_MAX,
            .ip_type = engine, .ctx_id = b.context } };
        CHECK(!drmCommandWriteRead(b.fd, DRM_AMDGPU_WAIT_CS, &wait, sizeof wait));
        CHECK(!wait.out.status && __atomic_load_n(&shared.map[0], __ATOMIC_SEQ_CST) == 2);
        CHECK(!pthread_join(thread, NULL));
        close(fd), close(object_fd), close(a.fd), close(b.fd);
        munmap(shared.map, SHARED_BYTES);
        munmap(a.commands.map, 64 * PAGE), munmap(a.words.map, PAGE);
        munmap(b.commands.map, 64 * PAGE), munmap(b.words.map, PAGE);
    }
    puts("fence: jobs of two clients PASS");
}

static bool fired(int event, int timeout_ms)
{
    uint64_t count = 0;
    if (!ready(event, timeout_ms))
        return false;
    CHECK(read(event, &count, sizeof count) == sizeof count && count == 1);
    return true;
}

static void eventfds(void)
{
    struct client c = open_client();
    uint32_t line = object(&c, 0);
    int available = eventfd(0, EFD_CLOEXEC), done = eventfd(0, EFD_CLOEXEC);
    int late = eventfd(0, EFD_CLOEXEC);
    CHECK(available >= 0 && done >= 0 && late >= 0);
    CHECK(drmSyncobjEventfd(c.fd, line, 4, c.fd, 0) && errno == EINVAL);
    /* The point does not exist yet. */
    CHECK(!drmSyncobjEventfd(c.fd, line, 4, available, AVAILABLE));
    CHECK(!drmSyncobjEventfd(c.fd, line, 4, done, 0));
    CHECK(!drmSyncobjEventfd(c.fd, line, 5, late, 0));
    CHECK(!ready(available, 20) && !ready(done, 0));
    CHECK(!submit(&c, GFX, 1, NULL, 0, NONE, (struct point){ line, 4 }, NULL));
    CHECK(fired(available, 1000) && !ready(done, 20));
    int64_t start = now();
    release(&c, 1);
    CHECK(fired(done, 1000) && now() - start < 50000000);
    CHECK(!drmSyncobjEventfd(c.fd, line, 4, done, 0) && fired(done, 1000));
    CHECK(!ready(late, 0));

    /* What a compositor pays for an eventfd, compared with a plain wait. */
    double average[2];
    for (int plain = 0; plain < 2; plain++) {
        int64_t total = 0;
        for (uint64_t point = 100 + 1000 * plain, end = point + 1000; point < end; point++) {
            c.words.map[2] = 0;
            CHECK(plain || !drmSyncobjEventfd(c.fd, line, point, done, 0));
            CHECK(!submit(&c, GFX, 2, NULL, 0, NONE, (struct point){ line, point }, NULL));
            start = now();
            release(&c, 2);
            CHECK(plain ? !wait_point(&c, line, point, 1000000000, 0) : fired(done, 1000));
            total += now() - start;
        }
        average[plain] = (double)total / 1e6;
    }
    CHECK(fired(late, 0));
    printf("fence: eventfds PASS, %.0f us after a job, %.0f us for a plain wait\n", average[0],
           average[1]);
    close(available), close(done), close(late), close(c.fd);
}

static void buffers(void)
{
    struct client a = open_client(), b = open_client();
    struct bo shared = create(&a, SHARED_BYTES, AMDGPU_GEM_DOMAIN_GTT, 0, true);
    uint32_t held = object(&a, 0), handle;
    int fd, fence;
    CHECK(!drmPrimeHandleToFD(a.fd, shared.handle, DRM_CLOEXEC | DRM_RDWR, &fd));
    CHECK(!drmPrimeFDToHandle(b.fd, fd, &handle));
    struct bo target = use(&b, handle, SHARED_BYTES, false);
    CHECK(ready(fd, 0));

    /* A job that uses the buffer shows up in its fence. */
    CHECK(!submit(&a, GFX, 1, &shared, 1, NONE, NONE, NULL));
    struct dma_buf_sync_file request = { .flags = 1, .fd = -1 };
    CHECK(!ioctl(fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &request));
    fence = request.fd;
    CHECK(!ready(fence, 20) && !ready(fd, 0));
    release(&a, 1);
    CHECK(ready(fence, 1000) && ready(fd, 1000) && shared.map[0] == 1);
    close(fence);

    /* A job that does not use the buffer, but whose fence was put on it. */
    CHECK(!submit(&a, GFX, 2, NULL, 0, NONE, (struct point){ held, 0 }, NULL));
    CHECK(!drmSyncobjExportSyncFile(a.fd, held, &fence));
    request = (struct dma_buf_sync_file){ .flags = 2, .fd = fence };
    CHECK(!ioctl(fd, DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &request));
    CHECK(!ready(fd, 20));
    struct holder holder = { &a, 2, shared.map, 1 };
    pthread_t thread;
    CHECK(!pthread_create(&thread, NULL, release_later, &holder));
    CHECK(!submit(&b, SDMA, 0, &target, 3, NONE, NONE, NULL));
    CHECK(!pthread_join(thread, NULL) && ready(fd, 1000));
    CHECK(shared.map[0] == 3);
    close(fence), close(fd), close(a.fd), close(b.fd);
    puts("fence: buffers PASS");
}

static void send_fd(int socket, int fd)
{
    char byte = 0, control[CMSG_SPACE(sizeof fd)] = { 0 };
    struct iovec iov = { &byte, 1 };
    struct msghdr message = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = control,
                              .msg_controllen = sizeof control };
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof fd);
    memcpy(CMSG_DATA(header), &fd, sizeof fd);
    CHECK(sendmsg(socket, &message, 0) == 1);
}

static int receive_fd(int socket)
{
    int fd;
    char byte, control[CMSG_SPACE(sizeof fd)];
    struct iovec iov = { &byte, 1 };
    struct msghdr message = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = control,
                              .msg_controllen = sizeof control };
    CHECK(recvmsg(socket, &message, 0) == 1 && CMSG_FIRSTHDR(&message));
    memcpy(&fd, CMSG_DATA(CMSG_FIRSTHDR(&message)), sizeof fd);
    return fd;
}

/* A client is killed while its job runs. Whoever waits for the job goes on. */
static void crashes(void)
{
    for (int round = 0; round < 100; round++) {
        int sockets[2];
        CHECK(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
        pid_t child = fork();
        CHECK(child >= 0);
        if (!child) {
            struct client c = open_client();
            uint32_t line = object(&c, 0);
            int fence, shared;
            CHECK(!submit(&c, GFX, 1, NULL, 0, NONE, (struct point){ line, 1 }, NULL));
            uint32_t binary = object(&c, 0);
            CHECK(!drmSyncobjTransfer(c.fd, binary, 0, line, 1, 0));
            CHECK(!drmSyncobjExportSyncFile(c.fd, binary, &fence));
            CHECK(!drmSyncobjHandleToFD(c.fd, line, &shared));
            send_fd(sockets[1], fence);
            send_fd(sockets[1], shared);
            usleep(round % 10 * 100);
            release(&c, 1);
            kill(getpid(), SIGKILL);
        }
        struct client c = open_client();
        int fence = receive_fd(sockets[0]), shared = receive_fd(sockets[0]), result;
        int event = eventfd(0, EFD_CLOEXEC);
        uint32_t line;
        CHECK(!drmSyncobjFDToHandle(c.fd, shared, &line));
        CHECK(!drmSyncobjEventfd(c.fd, line, 1, event, 0));
        CHECK(ready(fence, 3000) && status(fence) == 1 && fired(event, 3000));
        CHECK(!wait_point(&c, line, 1, 0, 0));
        CHECK(waitpid(child, &result, 0) == child && WIFSIGNALED(result));
        /* The dead client never submits this one. */
        CHECK(wait_point(&c, line, 2, 1000000, SUBMIT) == -ETIME);
        CHECK(!submit(&c, GFX, 0, NULL, 0, NONE, (struct point){ line, 2 }, NULL));
        CHECK(!wait_point(&c, line, 2, 1000000000, 0));
        close(sockets[0]), close(sockets[1]), close(fence), close(shared), close(event);
        munmap(c.commands.map, 64 * PAGE), munmap(c.words.map, PAGE);
        close(c.fd);
    }
    puts("fence: killed clients PASS");
}

static int hang(void)
{
    struct client c = open_client(), other = open_client();
    uint32_t line = object(&c, 0), imported;
    int event = eventfd(0, EFD_CLOEXEC), shared, fence;
    uint32_t binary = object(&c, 0);
    CHECK(!submit(&c, GFX, 1, NULL, 0, NONE, (struct point){ line, 1 }, NULL));
    CHECK(!drmSyncobjTransfer(c.fd, binary, 0, line, 1, 0));
    CHECK(!drmSyncobjExportSyncFile(c.fd, binary, &fence));
    CHECK(!drmSyncobjHandleToFD(c.fd, line, &shared));
    CHECK(!drmSyncobjFDToHandle(other.fd, shared, &imported));
    CHECK(!drmSyncobjEventfd(other.fd, imported, 1, event, 0));
    int64_t start = now();
    CHECK(wait_point(&other, imported, 1, 60000000000, 0) == -EIO);
    double seconds = (double)(now() - start) / 1e9;
    CHECK(seconds < 15);
    CHECK(ready(fence, 1000) && status(fence) == -EIO && fired(event, 1000));
    CHECK(submit(&other, GFX, 0, NULL, 0, NONE, NONE, NULL) == -EIO);
    printf("fence: hang PASS, reported after %.1f s\n", seconds);
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc > 1 && !strcmp(argv[1], "hang"))
        return hang();
    sync_files();
    timelines();
    jobs();
    eventfds();
    buffers();
    crashes();
    puts("explicit sync PASS");
    return 0;
}
