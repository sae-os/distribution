/* Exercise the public libdrm_amdgpu interface on the diskless Polaris guest. */
#include <assert.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <xf86drm.h>
#include <amdgpu.h>
#include <amdgpu_drm.h>

#define CHECK(expr) do { int rc = (expr); if (rc) { printf("FAIL %s: %d\n", #expr, rc); return 1; } } while (0)

int main(void) {
    int fd = open("/dev/dri/renderD128", O_RDWR);
    assert(fd >= 0 && getuid() != 0);
    int alias = dup(fd);
    assert(alias >= 0 && fcntl(fd, F_DUPFD_QUERY, alias) == 1);
    assert(fcntl(fd, F_DUPFD_QUERY, STDOUT_FILENO) == 0);
    close(alias);
    assert(drmGetNodeTypeFromFd(fd) == DRM_NODE_RENDER);
    char *str = NULL;
    size_t len = 0;
    FILE *mem = open_memstream(&str, &len);
    assert(mem && fprintf(mem, "gpu=%x", 0x67df) == 8);
    assert(!fflush(mem) && len == 8 && !strcmp(str, "gpu=67df"));
    assert(!fseek(mem, 10, SEEK_SET) && fputc('!', mem) == '!');
    assert(!fclose(mem) && len == 11 && !memcmp(str, "gpu=67df\0\0!", 12));
    free(str);
    puts("memory stream PASS");
    drmDevicePtr devices[8], device = NULL;
    int count = drmGetDevices2(0, devices, 8);
    printf("libdrm: devices=%d\n", count);
    assert(count > 0);
    CHECK(drmGetDevice2(fd, DRM_DEVICE_GET_PCI_REVISION, &device));
    assert(device->bustype == DRM_BUS_PCI && device->deviceinfo.pci->device_id == 0x67df);
    assert(device->available_nodes & (1 << DRM_NODE_RENDER));
    drmFreeDevice(&device);
    drmFreeDevices(devices, count);
    uint32_t major, minor;
    amdgpu_device_handle dev;
    CHECK(amdgpu_device_initialize(fd, &major, &minor, &dev));
    struct amdgpu_gpu_info info;
    CHECK(amdgpu_query_gpu_info(dev, &info));
    assert(info.asic_id == 0x67df);
    printf("libdrm: Polaris %x DRM %u.%u\n", info.asic_id, major, minor);
    amdgpu_context_handle ctx;
    CHECK(amdgpu_cs_ctx_create(dev, &ctx));
    struct amdgpu_bo_alloc_request req = {.alloc_size=8192,.phys_alignment=4096,.preferred_heap=AMDGPU_GEM_DOMAIN_GTT};
    amdgpu_bo_handle bo;
    CHECK(amdgpu_bo_alloc(dev, &req, &bo));
    amdgpu_va_handle va;
    uint64_t addr;
    CHECK(amdgpu_va_range_alloc(dev, amdgpu_gpu_va_range_general, 8192, 4096, 0, &addr, &va, 0));
    CHECK(amdgpu_bo_va_op(bo, 0, 8192, addr, 0, AMDGPU_VA_OP_MAP));
    void *ptr;
    CHECK(amdgpu_bo_cpu_map(bo, &ptr));
    volatile uint32_t *words = ptr;
    words[0]=0xc0033700;
    words[1]=(5U << 8) | (1U << 20);
    words[2]=(uint32_t)(addr+4096);
    words[3]=(uint32_t)((addr+4096)>>32);
    words[4]=0x53544139;
    words[5]=words[6]=words[7]=0xffff1000;
    words[1024]=0;
    amdgpu_bo_list_handle list;
    CHECK(amdgpu_bo_list_create(dev,1,&bo,NULL,&list));
    struct amdgpu_cs_ib_info ib = {.ib_mc_address=addr,.size=8};
    struct amdgpu_cs_request cs = {.ip_type=AMDGPU_HW_IP_GFX,.resources=list,.number_of_ibs=1,.ibs=&ib};
    CHECK(amdgpu_cs_submit(ctx,0,&cs,1));
    struct amdgpu_cs_fence fence = {.context=ctx,.ip_type=AMDGPU_HW_IP_GFX,.fence=cs.seq_no};
    uint32_t expired=0;
    CHECK(amdgpu_cs_query_fence_status(&fence,2000000000,0,&expired));
    assert(expired && words[1024]==0x53544139);
    CHECK(amdgpu_bo_list_destroy(list));
    CHECK(amdgpu_bo_cpu_unmap(bo));
    CHECK(amdgpu_bo_va_op(bo,0,8192,addr,0,AMDGPU_VA_OP_UNMAP));
    CHECK(amdgpu_va_range_free(va));
    CHECK(amdgpu_bo_free(bo));
    CHECK(amdgpu_cs_ctx_free(ctx));
    CHECK(amdgpu_device_deinitialize(dev));
    close(fd);
    puts("STAGE9: libdrm BO+CS PASS");
    return 0;
}
