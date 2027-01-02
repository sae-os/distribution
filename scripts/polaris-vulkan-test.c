/* Exercise loader discovery, device creation, DMA, fence and CPU visibility. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#define CHECK(call)                                                                                     \
    do {                                                                                                \
        VkResult result = (call);                                                                       \
        if (result != VK_SUCCESS) {                                                                     \
            fprintf(stderr, "%s failed %d\n", #call, result);                                           \
            return 1;                                                                                   \
        }                                                                                               \
    } while (0)

#include "frag.h"
#include "vert.h"

static int draw(VkDevice device, VkQueue queue, VkCommandPool pool, VkBuffer buffer,
                const uint32_t *pixels, VkPhysicalDeviceMemoryProperties mem) {
    VkFormat fmt = VK_FORMAT_R8G8B8A8_UNORM;
    VkImageCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
                             .imageType = VK_IMAGE_TYPE_2D,
                             .format = fmt,
                             .extent = {32, 32, 1},
                             .mipLevels = 1,
                             .arrayLayers = 1,
                             .samples = VK_SAMPLE_COUNT_1_BIT,
                             .usage =
                                 VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT};
    VkImage image;
    CHECK(vkCreateImage(device, &ici, NULL, &image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(device, image, &req);
    uint32_t type = 0;
    while (type < mem.memoryTypeCount && !(req.memoryTypeBits & (1u << type)))
        type++;
    if (type == mem.memoryTypeCount)
        return 1;
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                               .allocationSize = req.size,
                               .memoryTypeIndex = type};
    VkDeviceMemory allocation;
    CHECK(vkAllocateMemory(device, &ai, NULL, &allocation));
    CHECK(vkBindImageMemory(device, image, allocation, 0));
    VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                                .image = image,
                                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                                .format = fmt,
                                .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    VkImageView view;
    CHECK(vkCreateImageView(device, &vi, NULL, &view));
    VkPipelineLayoutCreateInfo li = {.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkPipelineLayout layout;
    CHECK(vkCreatePipelineLayout(device, &li, NULL, &layout));
    VkPipelineShaderStageCreateInfo stages[2] = {0};
    for (int i = 0; i < 2; i++) {
        VkShaderModuleCreateInfo mi = {.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                       .codeSize = i ? sizeof(frag) : sizeof(vert),
                                       .pCode = i ? frag : vert};
        stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].pName = "main";
        CHECK(vkCreateShaderModule(device, &mi, NULL, &stages[i].module));
    }
    VkPipelineRenderingCreateInfo ri = {.sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
                                        .colorAttachmentCount = 1,
                                        .pColorAttachmentFormats = &fmt};
    VkPipelineVertexInputStateCreateInfo vertex = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
    VkViewport viewport = {0, 0, 32, 32, 0, 1};
    VkRect2D rect = {{0, 0}, {32, 32}};
    VkPipelineViewportStateCreateInfo vp = {.sType =
                                                VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
                                            .viewportCount = 1,
                                            .pViewports = &viewport,
                                            .scissorCount = 1,
                                            .pScissors = &rect};
    VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO, .lineWidth = 1};
    VkPipelineMultisampleStateCreateInfo ms = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
    VkPipelineColorBlendAttachmentState blend = {.colorWriteMask = 15};
    VkPipelineColorBlendStateCreateInfo color = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend};
    VkGraphicsPipelineCreateInfo pi = {.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
                                       .pNext = &ri,
                                       .layout = layout,
                                       .stageCount = 2,
                                       .pStages = stages,
                                       .pVertexInputState = &vertex,
                                       .pInputAssemblyState = &assembly,
                                       .pViewportState = &vp,
                                       .pRasterizationState = &raster,
                                       .pMultisampleState = &ms,
                                       .pColorBlendState = &color};
    VkPipeline pipeline;
    CHECK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &pi, NULL, &pipeline));
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                       .commandPool = pool,
                                       .commandBufferCount = 1};
    VkCommandBuffer cb;
    CHECK(vkAllocateCommandBuffers(device, &cai, &cb));
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(cb, &begin));
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
                              .image = image,
                              .dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
                              .subresourceRange = vi.subresourceRange,
                              .newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                              .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
                              .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkRenderingAttachmentInfo att = {.sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
                                     .imageView = view,
                                     .imageLayout = b.newLayout,
                                     .loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR,
                                     .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
                                     .clearValue.color.float32 = {1, 0, 1, 1}};
    VkRenderingInfo rendering = {.sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
                                 .renderArea = rect,
                                 .layerCount = 1,
                                 .colorAttachmentCount = 1,
                                 .pColorAttachments = &att};
    vkCmdBeginRendering(cb, &rendering);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    b.oldLayout = b.newLayout;
    b.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.srcAccessMask = b.dstAccessMask;
    b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
    VkBufferImageCopy copy = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1},
                              .imageExtent = {32, 32, 1}};
    vkCmdCopyImageToBuffer(cb, image, b.newLayout, buffer, 1, &copy);
    VkMemoryBarrier host = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                            .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                            .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0,
                         NULL, 0, NULL);
    CHECK(vkEndCommandBuffer(cb));
    VkSemaphoreTypeCreateInfo ti = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
                                    .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE};
    VkSemaphoreCreateInfo si = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &ti};
    VkSemaphore done;
    CHECK(vkCreateSemaphore(device, &si, NULL, &done));
    uint64_t value = 7;
    VkTimelineSemaphoreSubmitInfo timeline = {.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO,
                                              .signalSemaphoreValueCount = 1,
                                              .pSignalSemaphoreValues = &value};
    VkSubmitInfo submit = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
                           .pNext = &timeline,
                           .commandBufferCount = 1,
                           .pCommandBuffers = &cb,
                           .signalSemaphoreCount = 1,
                           .pSignalSemaphores = &done};
    CHECK(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    VkSemaphoreWaitInfo wait = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
                                .semaphoreCount = 1,
                                .pSemaphores = &done,
                                .pValues = &value};
    CHECK(vkWaitSemaphores(device, &wait, 5000000000ULL));
    CHECK(vkQueueWaitIdle(queue));
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++) {
            int a = 26 * (2 * y - 7) - 4 * (2 * x - 5);
            int c = -20 * (2 * y - 15) - 19 * (2 * x - 57);
            int d = -6 * (2 * y - 53) + 23 * (2 * x - 17);
            if (!a || !c || !d)
                continue;
            uint32_t expected = a > 0 && c > 0 && d > 0 ? 0xff00ff00 : 0xffff00ff;
            if (pixels[y * 32 + x] != expected) {
                printf("pixel %d,%d got %08x expected %08x\n", x, y, pixels[y * 32 + x], expected);
                return 1;
            }
        }
    vkDestroySemaphore(device, done, NULL);
    vkDestroyPipeline(device, pipeline, NULL);
    for (int i = 0; i < 2; i++)
        vkDestroyShaderModule(device, stages[i].module, NULL);
    vkDestroyPipelineLayout(device, layout, NULL);
    vkDestroyImageView(device, view, NULL);
    vkDestroyImage(device, image, NULL);
    vkFreeMemory(device, allocation, NULL);
    puts("STAGE11 triangle and timeline PASS");
    return 0;
}

/* The GPU to test. With DRIVER, it is the one of the host in QEMU, for which
   there can be other drivers and a renderer on the CPU. */
static VkPhysicalDevice find_gpu(VkInstance instance) {
    VkPhysicalDevice gpus[8];
    uint32_t count = 8;
    if (vkEnumeratePhysicalDevices(instance, &count, gpus) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    for (uint32_t i = 0; i < count; i++) {
        VkPhysicalDeviceDriverProperties driver = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
        VkPhysicalDeviceProperties2 props = {.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                             .pNext = &driver};
        vkGetPhysicalDeviceProperties2(gpus[i], &props);
        printf("STAGE11 device=%s\n", props.properties.deviceName);
#ifdef DRIVER
        if (driver.driverID == DRIVER &&
            props.properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU)
            return gpus[i];
#else
        if (count == 1 && props.properties.vendorID == 0x1002 && props.properties.deviceID == 0x67df &&
            strstr(props.properties.deviceName, "RADV"))
            return gpus[i];
#endif
    }
    return VK_NULL_HANDLE;
}

static int cycle(void) {
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
                             .apiVersion = VK_API_VERSION_1_3};
    VkInstance instance;
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
                                .pApplicationInfo = &app};
    CHECK(vkCreateInstance(&ici, NULL, &instance));
    VkPhysicalDevice gpu = find_gpu(instance);
    if (!gpu)
        return 1;
    VkQueueFamilyProperties queues[16];
    uint32_t count = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(gpu, &count, queues);
    uint32_t family = 0;
    while (family < count && !(queues[family].queueFlags & VK_QUEUE_GRAPHICS_BIT))
        family++;
    if (family == count)
        return 1;
    float priority = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
                                   .queueFamilyIndex = family,
                                   .queueCount = 1,
                                   .pQueuePriorities = &priority};
    VkPhysicalDeviceTimelineSemaphoreFeatures timeline = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES, .timelineSemaphore = 1};
    VkPhysicalDeviceDynamicRenderingFeatures rendering = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES,
        .dynamicRendering = 1,
        .pNext = &timeline};
    VkDeviceCreateInfo dci = {.pNext = &rendering,
                              .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
                              .queueCreateInfoCount = 1,
                              .pQueueCreateInfos = &qci};
    VkDevice device;
    CHECK(vkCreateDevice(gpu, &dci, NULL, &device));
    VkQueue queue;
    vkGetDeviceQueue(device, family, 0, &queue);
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
                              .size = 4096,
                              .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT};
    VkBuffer buffer;
    CHECK(vkCreateBuffer(device, &bci, NULL, &buffer));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, buffer, &req);
    VkPhysicalDeviceMemoryProperties mem;
    vkGetPhysicalDeviceMemoryProperties(gpu, &mem);
    uint32_t flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type;
    for (type = 0; type < mem.memoryTypeCount; type++)
        if ((req.memoryTypeBits & (1u << type)) &&
            (mem.memoryTypes[type].propertyFlags & flags) == flags)
            break;
    if (type == mem.memoryTypeCount)
        return 1;
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                               .allocationSize = req.size,
                               .memoryTypeIndex = type};
    VkDeviceMemory allocation;
    CHECK(vkAllocateMemory(device, &ai, NULL, &allocation));
    CHECK(vkBindBufferMemory(device, buffer, allocation, 0));
    void *ptr;
    CHECK(vkMapMemory(device, allocation, 0, VK_WHOLE_SIZE, 0, &ptr));
    memset(ptr, 0, 4096);
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
                                   .queueFamilyIndex = family};
    VkCommandPool pool;
    CHECK(vkCreateCommandPool(device, &pci, NULL, &pool));
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
                                       .commandPool = pool,
                                       .commandBufferCount = 1};
    VkCommandBuffer cb;
    CHECK(vkAllocateCommandBuffers(device, &cai, &cb));
    VkCommandBufferBeginInfo begin = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    CHECK(vkBeginCommandBuffer(cb, &begin));
    vkCmdFillBuffer(cb, buffer, 0, 4096, 0xffff00ff);
    VkMemoryBarrier barrier = {.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                               .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
                               .dstAccessMask = VK_ACCESS_HOST_READ_BIT};
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier,
                         0, NULL, 0, NULL);
    CHECK(vkEndCommandBuffer(cb));
    VkFence fence;
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK(vkCreateFence(device, &fci, NULL, &fence));
    VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cb};
    CHECK(vkQueueSubmit(queue, 1, &submit, fence));
    CHECK(vkWaitForFences(device, 1, &fence, VK_TRUE, 5000000000ULL));
    for (unsigned i = 0; i < 1024; i++)
        if (((uint32_t *)ptr)[i] != 0xffff00ff)
            return 1;
    if (draw(device, queue, pool, buffer, ptr, mem))
        return 1;
    vkDestroyFence(device, fence, NULL);
    vkDestroyCommandPool(device, pool, NULL);
    vkUnmapMemory(device, allocation);
    vkDestroyBuffer(device, buffer, NULL);
    vkFreeMemory(device, allocation, NULL);
    vkDestroyDevice(device, NULL);
    vkDestroyInstance(instance, NULL);
    puts("STAGE11 transfer 4096 bytes PASS");
    return 0;
}

/* Two users on RADV and one RadeonSI client share the GPU after a common start. */
static int stress(void) {
    char *commands[][5] = {{"/bin/vk-test", "20"}, {"/bin/vk-peer", "20"}, {"/bin/egl-test", "20"}};
    int ready[2], start[2];
    if (pipe(ready) || pipe(start))
        return 1;
    char out[16], in[16];
    snprintf(out, sizeof out, "%d", ready[1]);
    snprintf(in, sizeof in, "%d", start[0]);
    pid_t children[3];
    for (int i = 0; i < 3; i++) {
        commands[i][2] = out;
        commands[i][3] = in;
        children[i] = fork();
        if (children[i] < 0)
            return 1;
        if (!children[i]) {
            close(ready[0]);
            close(start[1]);
            execv(commands[i][0], commands[i]);
            _exit(127);
        }
    }
    close(ready[1]);
    close(start[0]);
    unsigned users[2] = {0};
    int failed = 0;
    for (int i = 0; i < 3; i++) {
        char id = 2;
        if (read(ready[0], &id, 1) != 1 || id < 0 || id > 1)
            failed = 1;
        else
            users[(int)id]++;
    }
    failed |= users[0] != 2 || users[1] != 1 || write(start[1], "go!", 3) != 3;
    close(start[1]);
    for (int i = 0; i < 3; i++) {
        int status;
        if (waitpid(children[i], &status, 0) != children[i] || !WIFEXITED(status) || WEXITSTATUS(status))
            failed = 1;
    }
    if (!failed)
        puts("STAGE11 concurrent users PASS");
    return failed;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "stress"))
        return stress();
    unsigned cycles = argc > 1 ? (unsigned)atoi(argv[1]) : 1;
    if (cycles < 1 || cycles > 100 || (argc > 2 && argc != 4))
        return 2;
    for (unsigned i = 0; i < cycles; i++) {
        if (cycle())
            return 1;
        if (!i && argc == 4) {
            char id = (char)(geteuid() - 1000);
            if (write(atoi(argv[2]), &id, 1) != 1 || read(atoi(argv[3]), &id, 1) != 1)
                return 1;
        }
    }
    printf("STAGE11 Vulkan PASS cycles=%u\n", cycles);
    return 0;
}
