/* Work on several queues of the host's GPU through its own driver, RADV. */
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#define REQUIRE(x) do { if (!(x)) { fprintf(stderr, "queue-test: line %d: %s: %s\n", \
    __LINE__, #x, strerror(errno)); _exit(1); } } while (0)
#define VK(x) do { VkResult r_ = (x); if (r_) { fprintf(stderr, "queue-test: line %d: %s: %d\n", \
    __LINE__, #x, r_); _exit(1); } } while (0)

enum { MIB = 1 << 20, LARGE = 64 * MIB, COPIES = 12 };
static const uint64_t LIMIT = 10000000000ull;

struct buffer {
    VkBuffer buffer;
    VkDeviceMemory memory;
    uint32_t *map;
};

struct program {
    VkDevice device;
    VkPhysicalDeviceMemoryProperties memory;
    uint32_t families[2];
    VkQueue queues[2];
    VkCommandPool pools[2];
    PFN_vkGetSemaphoreFdKHR get_semaphore;
    PFN_vkImportSemaphoreFdKHR import_semaphore;
    PFN_vkGetMemoryFdKHR get_memory;
};
enum { GRAPHICS, COMPUTE };

static uint64_t now_us(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec * 1000000ull + now.tv_nsec / 1000;
}

static uint32_t family_with(VkPhysicalDevice gpu, VkQueueFlags has, VkQueueFlags lacks) {
    VkQueueFamilyProperties families[16];
    uint32_t count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, families);
    for (uint32_t i = 0; i < count; ++i)
        if (families[i].queueFlags & has && !(families[i].queueFlags & lacks)) return i;
    REQUIRE(!"queue family");
    return 0;
}

static struct program start(void) {
    struct program p = {0};
    VkInstance instance;
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .apiVersion = VK_API_VERSION_1_3};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app};
    VK(vkCreateInstance(&ici, NULL, &instance));
    VkPhysicalDevice gpus[8], gpu = VK_NULL_HANDLE;
    uint32_t count = 8;
    VK(vkEnumeratePhysicalDevices(instance, &count, gpus));
    for (uint32_t i = 0; i < count && !gpu; ++i) {
        VkPhysicalDeviceDriverProperties driver = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                             .pNext = &driver};
        vkGetPhysicalDeviceProperties2(gpus[i], &props);
        if (driver.driverID == VK_DRIVER_ID_MESA_RADV) gpu = gpus[i];
    }
    REQUIRE(gpu);
    vkGetPhysicalDeviceMemoryProperties(gpu, &p.memory);
    p.families[GRAPHICS] = family_with(gpu, VK_QUEUE_GRAPHICS_BIT, 0);
    p.families[COMPUTE] = family_with(gpu, VK_QUEUE_COMPUTE_BIT, VK_QUEUE_GRAPHICS_BIT);
    float priority = 1;
    VkDeviceQueueCreateInfo queues[2];
    for (int i = 0; i < 2; ++i)
        queues[i] = (VkDeviceQueueCreateInfo){.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
            .queueFamilyIndex = p.families[i], .queueCount = 1, .pQueuePriorities = &priority};
    const char *extensions[] = {"VK_KHR_external_semaphore_fd", "VK_KHR_external_memory_fd",
                                "VK_EXT_external_memory_dma_buf"};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                              .queueCreateInfoCount = 2, .pQueueCreateInfos = queues,
                              .enabledExtensionCount = 3, .ppEnabledExtensionNames = extensions};
    VK(vkCreateDevice(gpu, &dci, NULL, &p.device));
    for (int i = 0; i < 2; ++i) {
        vkGetDeviceQueue(p.device, p.families[i], 0, &p.queues[i]);
        VkCommandPoolCreateInfo pool = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
            .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = p.families[i]};
        VK(vkCreateCommandPool(p.device, &pool, NULL, &p.pools[i]));
    }
    p.get_semaphore = (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(p.device, "vkGetSemaphoreFdKHR");
    p.import_semaphore = (PFN_vkImportSemaphoreFdKHR)vkGetDeviceProcAddr(p.device, "vkImportSemaphoreFdKHR");
    p.get_memory = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(p.device, "vkGetMemoryFdKHR");
    REQUIRE(p.get_semaphore && p.import_semaphore && p.get_memory);
    return p;
}

static uint32_t memory_type(struct program *p, uint32_t allowed, VkMemoryPropertyFlags flags) {
    for (uint32_t i = 0; i < p->memory.memoryTypeCount; ++i)
        if (allowed & 1u << i && (p->memory.memoryTypes[i].propertyFlags & flags) == flags) return i;
    REQUIRE(!"memory type");
    return 0;
}

/* `fd` is memory of another program, or -1. */
static struct buffer buffer(struct program *p, VkDeviceSize size, int visible, int fd) {
    struct buffer b = {0};
    VkExternalMemoryBufferCreateInfo shared = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &shared, .size = size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_CONCURRENT, .queueFamilyIndexCount = 2,
        .pQueueFamilyIndices = p->families};
    VK(vkCreateBuffer(p->device, &bci, NULL, &b.buffer));
    VkMemoryRequirements needs;
    vkGetBufferMemoryRequirements(p->device, b.buffer, &needs);
    VkMemoryDedicatedAllocateInfo dedicated = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .buffer = b.buffer};
    VkExportMemoryAllocateInfo export = {.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO,
        .pNext = &dedicated, .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
    VkImportMemoryFdInfoKHR import = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
        .pNext = &dedicated, .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = fd};
    VkMemoryPropertyFlags flags = visible
        ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
        : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    VkMemoryAllocateInfo allocate = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = fd < 0 ? (void *)&export : (void *)&import, .allocationSize = needs.size,
        .memoryTypeIndex = memory_type(p, needs.memoryTypeBits, flags)};
    VK(vkAllocateMemory(p->device, &allocate, NULL, &b.memory));
    VK(vkBindBufferMemory(p->device, b.buffer, b.memory, 0));
    if (visible) VK(vkMapMemory(p->device, b.memory, 0, VK_WHOLE_SIZE, 0, (void **)&b.map));
    return b;
}

static VkSemaphore semaphore(struct program *p) {
    VkExportSemaphoreCreateInfo export = {.sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
                                          .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
    VkSemaphoreCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &export};
    VkSemaphore made;
    VK(vkCreateSemaphore(p->device, &sci, NULL, &made));
    return made;
}

static VkFence fence(struct program *p) {
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VkFence made;
    VK(vkCreateFence(p->device, &fci, NULL, &made));
    return made;
}

static VkCommandBuffer commands(struct program *p, int queue) {
    VkCommandBufferAllocateInfo allocate = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                            .commandPool = p->pools[queue], .commandBufferCount = 1};
    VkCommandBuffer made;
    VK(vkAllocateCommandBuffers(p->device, &allocate, &made));
    return made;
}

static void begin(VkCommandBuffer cb) {
    VkCommandBufferBeginInfo info = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK(vkBeginCommandBuffer(cb, &info));
}

static void barrier(VkCommandBuffer cb) {
    VkMemoryBarrier all = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
        .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT,
        .dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 1, &all, 0, NULL, 0, NULL);
}

/* Write a value to the end of `to` after a while. */
static void slow_write(VkCommandBuffer cb, struct buffer *from, struct buffer *to, uint32_t value) {
    begin(cb);
    VkBufferCopy all = {.size = LARGE};
    vkCmdFillBuffer(cb, from->buffer, 0, LARGE, value);
    for (int i = 0; i < COPIES; ++i) {
        barrier(cb);
        vkCmdCopyBuffer(cb, i % 2 ? to->buffer : from->buffer, i % 2 ? from->buffer : to->buffer, 1, &all);
    }
    barrier(cb);
    vkCmdCopyBuffer(cb, from->buffer, to->buffer, 1, &all);
    barrier(cb);
    VK(vkEndCommandBuffer(cb));
}

static void read_end(VkCommandBuffer cb, struct buffer *from, struct buffer *to) {
    begin(cb);
    barrier(cb);
    VkBufferCopy end = {.srcOffset = LARGE - 4096, .size = 4096};
    vkCmdCopyBuffer(cb, from->buffer, to->buffer, 1, &end);
    barrier(cb);
    VK(vkEndCommandBuffer(cb));
}

static void submit(struct program *p, int queue, VkCommandBuffer cb, VkSemaphore before,
                   VkSemaphore after, VkFence done) {
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo info = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .waitSemaphoreCount = !!before, .pWaitSemaphores = &before, .pWaitDstStageMask = &stage,
        .commandBufferCount = 1, .pCommandBuffers = &cb,
        .signalSemaphoreCount = !!after, .pSignalSemaphores = &after};
    VK(vkQueueSubmit(p->queues[queue], 1, &info, done));
}

/* One queue writes slowly, and the other one reads the result. */
static void queues(void) {
    struct program p = start();
    struct buffer a = buffer(&p, LARGE, 0, -1), b = buffer(&p, LARGE, 0, -1), seen = buffer(&p, 4096, 1, -1);
    VkSemaphore written = semaphore(&p);
    VkFence done = fence(&p), slow = fence(&p);
    VkCommandBuffer write = commands(&p, COMPUTE), read = commands(&p, GRAPHICS);
    unsigned early = 0;
    enum { ROUNDS = 40 };
    for (uint32_t round = 1; round <= ROUNDS; ++round) {
        slow_write(write, &a, &b, round);
        read_end(read, &b, &seen);
        submit(&p, COMPUTE, write, VK_NULL_HANDLE, written, slow);
        early += vkGetFenceStatus(p.device, slow) == VK_NOT_READY;
        submit(&p, GRAPHICS, read, written, VK_NULL_HANDLE, done);
        VK(vkWaitForFences(p.device, 1, &done, VK_TRUE, LIMIT));
        for (int i = 0; i < 1024; ++i) REQUIRE(seen.map[i] == round);
        VK(vkWaitForFences(p.device, 1, &slow, VK_TRUE, LIMIT));
        VK(vkResetFences(p.device, 2, (VkFence[]){done, slow}));
    }
    printf("queue-test: %u of %u submissions returned before the GPU was done\n", early, ROUNDS);
    REQUIRE(early >= ROUNDS / 2);
}

static void send_fds(int socket, int *fds, int count) {
    char byte = 0, space[CMSG_SPACE(2 * sizeof(int))] = {0};
    struct iovec part = {&byte, 1};
    struct msghdr message = {.msg_iov = &part, .msg_iovlen = 1, .msg_control = space,
                             .msg_controllen = CMSG_SPACE(count * sizeof(int))};
    struct cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(count * sizeof(int));
    memcpy(CMSG_DATA(header), fds, count * sizeof(int));
    REQUIRE(sendmsg(socket, &message, 0) == 1);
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

/* One program writes, and another one reads, with a fence between them. With
   `die`, the first one is killed as soon as the other has the fence. */
static void programs(int die) {
    enum { ROUNDS = 20 };
    int sockets[2];
    REQUIRE(!socketpair(AF_UNIX, SOCK_STREAM, 0, sockets));
    pid_t child = fork();
    REQUIRE(child >= 0);
    if (!child) {
        struct program p = start();
        struct buffer a = buffer(&p, LARGE, 0, -1), b = buffer(&p, LARGE, 0, -1);
        VkMemoryGetFdInfoKHR get = {.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR, .memory = b.memory,
                                    .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
        int fd;
        VK(p.get_memory(p.device, &get, &fd));
        send_fds(sockets[0], &fd, 1);
        close(fd);
        VkCommandBuffer write = commands(&p, COMPUTE);
        for (uint32_t round = 1;; ++round) {
            VkSemaphore written = semaphore(&p);
            slow_write(write, &a, &b, round);
            submit(&p, COMPUTE, write, VK_NULL_HANDLE, written, VK_NULL_HANDLE);
            VkSemaphoreGetFdInfoKHR info = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
                .semaphore = written, .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT};
            VK(p.get_semaphore(p.device, &info, &fd));
            send_fds(sockets[0], &fd, 1);
            close(fd);
            char go;
            REQUIRE(read(sockets[0], &go, 1) == 1);
            VK(vkQueueWaitIdle(p.queues[COMPUTE]));
            vkDestroySemaphore(p.device, written, NULL);
        }
    }
    struct program p = start();
    struct buffer b = buffer(&p, LARGE, 0, receive(sockets[1])), seen = buffer(&p, 4096, 1, -1);
    VkFence done = fence(&p);
    VkCommandBuffer read = commands(&p, GRAPHICS);
    for (uint32_t round = 1; round <= (die ? 1 : ROUNDS); ++round) {
        VkSemaphore written = semaphore(&p);
        VkImportSemaphoreFdInfoKHR import = {.sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR,
            .semaphore = written, .flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,
            .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT, .fd = receive(sockets[1])};
        VK(p.import_semaphore(p.device, &import));
        if (die) REQUIRE(!kill(child, SIGKILL) && waitpid(child, NULL, 0) == child);
        read_end(read, &b, &seen);
        submit(&p, GRAPHICS, read, written, VK_NULL_HANDLE, done);
        VK(vkWaitForFences(p.device, 1, &done, VK_TRUE, LIMIT));
        /* The host may stop the work of a program that is gone. */
        for (int i = 0; i < 1024 && !die; ++i) REQUIRE(seen.map[i] == round);
        VK(vkResetFences(p.device, 1, &done));
        vkDestroySemaphore(p.device, written, NULL);
        if (!die) REQUIRE(write(sockets[1], "", 1) == 1);
    }
    if (!die) REQUIRE(!kill(child, SIGKILL) && waitpid(child, NULL, 0) == child);
    _exit(0);
}

/* Much more memory than the window holds, one after the other. */
static void churn(void) {
    struct program p = start();
    for (int round = 0; round < 200; ++round) {
        struct buffer b = buffer(&p, 32 * MIB, 1, -1);
        for (int i = 0; i < 32; ++i) b.map[i * (MIB / 4)] = round;
        vkUnmapMemory(p.device, b.memory);
        vkDestroyBuffer(p.device, b.buffer, NULL);
        vkFreeMemory(p.device, b.memory, NULL);
    }
}

/* A Vulkan driver does not survive a fork, so each test is a program. */
static void run(const char *name, void (*test)(int), int arg) {
    uint64_t from = now_us();
    pid_t child = fork();
    REQUIRE(child >= 0);
    if (!child) {
        test(arg);
        _exit(0);
    }
    int status;
    REQUIRE(waitpid(child, &status, 0) == child);
    REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    printf("queue-test: %s ok, %lu ms\n", name, (unsigned long)(now_us() - from) / 1000);
}

static void run_queues(int arg) { (void)arg; queues(); }
static void run_churn(int arg) { (void)arg; churn(); }

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    run("queues", run_queues, 0);
    run("programs", programs, 0);
    for (int i = 0; i < 10; ++i) run("killed", programs, 1);
    run("churn", run_churn, 0);
    run("queues again", run_queues, 0);
    puts("queue-test: PASS");
    return 0;
}
