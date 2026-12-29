/*
 * Native Polaris10 /dev/dri/renderD128 verification suite (Phase 3).
 * Exercises sysfs/devfs discovery, AMDGPU_INFO + MMR allowlist, VRAM/GTT BOs,
 * mmap + zeroing, 2-level GPUVM MAP/REPLACE/UNMAP/CLEAR, live GFX8 & SDMA0 IB
 * execution with syncobjs and user fences, concurrent 2-client VMID isolation,
 * GPUVM fault guilt isolation, and abrupt SIGKILL teardown.
 */
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Core DRM & AMDGPU ioctl numbers (x86_64 Linux ABI). */
#define DRM_IOCTL_VERSION            0xc0406400UL
#define DRM_IOCTL_GEM_CLOSE          0x40086409UL
#define DRM_IOCTL_GET_CAP            0xc010640cUL
#define DRM_IOCTL_SYNCOBJ_CREATE     0xc00864bfUL
#define DRM_IOCTL_SYNCOBJ_DESTROY    0xc00864c0UL
#define DRM_IOCTL_SYNCOBJ_WAIT       0xc02864c3UL
#define DRM_IOCTL_SYNCOBJ_RESET      0xc01064c4UL
#define DRM_IOCTL_SYNCOBJ_SIGNAL     0xc01064c5UL

#define DRM_IOCTL_AMDGPU_GEM_CREATE   0xc0206440UL
#define DRM_IOCTL_AMDGPU_GEM_MMAP     0xc0086441UL
#define DRM_IOCTL_AMDGPU_CTX          0xc0106442UL
#define DRM_IOCTL_AMDGPU_BO_LIST      0xc0186443UL
#define DRM_IOCTL_AMDGPU_CS           0xc0186444UL
#define DRM_IOCTL_AMDGPU_INFO         0x40206445UL
#define DRM_IOCTL_AMDGPU_GEM_METADATA 0xc1206446UL
#define DRM_IOCTL_AMDGPU_GEM_WAIT_IDLE 0xc0106447UL
#define DRM_IOCTL_AMDGPU_GEM_VA       0x40286448UL
#define DRM_IOCTL_AMDGPU_WAIT_CS      0xc0206449UL
#define DRM_IOCTL_AMDGPU_GEM_OP       0xc0106450UL
#define DRM_IOCTL_AMDGPU_WAIT_FENCES  0xc0186452UL

#define AMDGPU_GEM_DOMAIN_GTT   0x2ULL
#define AMDGPU_GEM_DOMAIN_VRAM  0x4ULL

#define AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED (1ULL << 0)
#define AMDGPU_GEM_CREATE_NO_CPU_ACCESS       (1ULL << 1)

#define AMDGPU_VA_OP_MAP     1
#define AMDGPU_VA_OP_UNMAP   2
#define AMDGPU_VA_OP_CLEAR   3
#define AMDGPU_VA_OP_REPLACE 4

#define AMDGPU_VM_PAGE_READABLE   (1U << 1)
#define AMDGPU_VM_PAGE_WRITEABLE  (1U << 2)
#define AMDGPU_VM_PAGE_EXECUTABLE (1U << 3)

#define AMDGPU_CTX_OP_ALLOC_CTX   1
#define AMDGPU_CTX_OP_FREE_CTX    2
#define AMDGPU_CTX_OP_QUERY_STATE 3
#define AMDGPU_CTX_OP_QUERY_STATE2 4
#define AMDGPU_CTX_NO_RESET       0
#define AMDGPU_CTX_GUILTY_RESET   1

#define AMDGPU_HW_IP_GFX 0
#define AMDGPU_HW_IP_DMA 2

#define AMDGPU_CHUNK_ID_IB          0x01
#define AMDGPU_CHUNK_ID_FENCE       0x02
#define AMDGPU_CHUNK_ID_SYNCOBJ_IN  0x04
#define AMDGPU_CHUNK_ID_SYNCOBJ_OUT 0x05
#define AMDGPU_CHUNK_ID_BO_HANDLES  0x06

#define AMDGPU_INFO_ACCEL_WORKING 0x00
#define AMDGPU_INFO_HW_IP_INFO    0x02
#define AMDGPU_INFO_HW_IP_COUNT   0x03
#define AMDGPU_INFO_FW_VERSION    0x0e
#define AMDGPU_INFO_VRAM_GTT      0x14
#define AMDGPU_INFO_READ_MMR_REG  0x15
#define AMDGPU_INFO_DEV_INFO      0x16
#define AMDGPU_INFO_MEMORY        0x19
#define AMDGPU_INFO_MAX_IBS       0x22

#define AMDGPU_INFO_FW_GFX_ME  0x04
#define AMDGPU_INFO_FW_GFX_PFP 0x05
#define AMDGPU_INFO_FW_SDMA    0x0b

struct drm_version_req {
    int32_t major, minor, patch;
    uint64_t name_len, name_ptr;
    uint64_t date_len, date_ptr;
    uint64_t desc_len, desc_ptr;
};

struct drm_get_cap_req {
    uint64_t cap, value;
};

struct drm_gem_close_req {
    uint32_t handle, pad;
};

struct drm_syncobj_create_req {
    uint32_t handle, flags;
};

struct drm_syncobj_wait_req {
    uint64_t handles;
    int64_t timeout_nsec;
    uint32_t count_handles;
    uint32_t flags;
    uint32_t first_signaled;
    uint32_t pad;
    uint64_t deadline_nsec;
};

struct amdgpu_info_req {
    uint64_t return_pointer;
    uint32_t return_size;
    uint32_t query;
    uint32_t u0, u1, u2, u3;
};

struct amdgpu_gem_create_req {
    uint64_t bo_size;
    uint64_t alignment;
    uint64_t domains;
    uint64_t domain_flags;
};

struct amdgpu_gem_va_req {
    uint32_t handle;
    uint32_t pad;
    uint32_t operation;
    uint32_t flags;
    uint64_t va_address;
    uint64_t offset_in_bo;
    uint64_t map_size;
};

struct amdgpu_ctx_req {
    uint32_t op, flags, ctx_id, pad;
};

struct amdgpu_cs_req {
    uint32_t ctx_id;
    uint32_t bo_list_handle;
    uint32_t num_chunks;
    uint32_t flags;
    uint64_t chunks;
};

struct amdgpu_cs_chunk {
    uint32_t chunk_id;
    uint32_t length_dw;
    uint64_t chunk_data;
};

struct amdgpu_cs_ib {
    uint32_t pad;
    uint32_t flags;
    uint64_t va_start;
    uint32_t ib_bytes;
    uint32_t ip_type;
    uint32_t ip_instance;
    uint32_t ring;
};

struct amdgpu_cs_fence {
    uint32_t handle;
    uint32_t offset;
};

struct amdgpu_bo_list_entry {
    uint32_t bo_handle;
    uint32_t bo_priority;
};

struct amdgpu_bo_list_in {
    uint32_t operation;
    uint32_t list_handle;
    uint32_t bo_number;
    uint32_t bo_info_size;
    uint64_t bo_info_ptr;
};

struct amdgpu_wait_cs_req {
    uint64_t handle;
    uint64_t timeout;
    uint32_t ip_type;
    uint32_t ip_instance;
    uint32_t ring;
    uint32_t ctx_id;
};

static uint64_t monotonic_ns(void) {
    struct timespec ts;
    assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint32_t bo_create(int fd, uint64_t size, uint64_t domain, uint64_t flags) {
    struct amdgpu_gem_create_req req = {
        .bo_size = size,
        .alignment = 4096,
        .domains = domain,
        .domain_flags = flags,
    };
    assert(ioctl(fd, DRM_IOCTL_AMDGPU_GEM_CREATE, &req) == 0);
    uint32_t handle = 0;
    memcpy(&handle, &req, 4);
    assert(handle != 0);
    return handle;
}

static void *bo_map(int fd, uint32_t handle, uint64_t size) {
    uint64_t arg = handle;
    assert(ioctl(fd, DRM_IOCTL_AMDGPU_GEM_MMAP, &arg) == 0);
    void *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)arg);
    assert(p != MAP_FAILED);
    return p;
}

static void bo_va_map(int fd, uint32_t handle, uint64_t va, uint64_t size, uint32_t op) {
    struct amdgpu_gem_va_req va_req = {
        .handle = handle,
        .operation = op,
        .flags = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE | AMDGPU_VM_PAGE_EXECUTABLE,
        .va_address = va,
        .offset_in_bo = 0,
        .map_size = size,
    };
    assert(ioctl(fd, DRM_IOCTL_AMDGPU_GEM_VA, &va_req) == 0);
}

static void bo_close(int fd, uint32_t handle) {
    struct drm_gem_close_req c = {.handle = handle};
    assert(ioctl(fd, DRM_IOCTL_GEM_CLOSE, &c) == 0);
}

static uint32_t ctx_alloc(int fd) {
    struct amdgpu_ctx_req req = {.op = AMDGPU_CTX_OP_ALLOC_CTX};
    assert(ioctl(fd, DRM_IOCTL_AMDGPU_CTX, &req) == 0);
    uint32_t id = 0;
    memcpy(&id, &req, 4);
    assert(id != 0);
    return id;
}

static uint32_t syncobj_create(int fd, uint32_t flags) {
    struct drm_syncobj_create_req req = {.flags = flags};
    assert(ioctl(fd, DRM_IOCTL_SYNCOBJ_CREATE, &req) == 0);
    assert(req.handle != 0);
    return req.handle;
}

static void syncobj_wait(int fd, uint32_t handle, uint64_t rel_ns) {
    uint32_t handles[1] = {handle};
    struct drm_syncobj_wait_req w = {
        .handles = (uint64_t)(uintptr_t)handles,
        .timeout_nsec = (int64_t)(monotonic_ns() + rel_ns),
        .count_handles = 1,
        .flags = 1,
    };
    assert(ioctl(fd, DRM_IOCTL_SYNCOBJ_WAIT, &w) == 0);
}

static uint32_t pkt3(uint8_t op, uint16_t count) {
    return (3U << 30) | (((uint32_t)count & 0x3fffU) << 16) | ((uint32_t)op << 8);
}

/* Emit a GFX8 PACKET3_WRITE_DATA (DST_SEL=5 memory, WR_CONFIRM=1) + NOP pad to 32 bytes. */
static uint32_t build_gfx_write_ib(uint32_t *ib, uint64_t va, uint32_t val) {
    uint32_t n = 0;
    ib[n++] = pkt3(0x37, 3);
    ib[n++] = (5U << 8) | (1U << 20);
    ib[n++] = (uint32_t)va;
    ib[n++] = (uint32_t)(va >> 32);
    ib[n++] = val;
    while (n & 7) ib[n++] = pkt3(0x10, 0x3fff);
    return n * 4;
}

static int submit_ib(
    int fd, uint32_t ctx_id, uint32_t ip_type,
    uint64_t ib_va, uint32_t ib_bytes,
    uint32_t fence_bo, uint32_t syncobj_out,
    const uint32_t *bos, uint32_t n_bos,
    uint64_t *out_seq
) {
    struct amdgpu_cs_ib ib = {
        .ip_type = ip_type,
        .va_start = ib_va,
        .ib_bytes = ib_bytes,
    };
    struct amdgpu_cs_fence uf = {.handle = fence_bo, .offset = 0};
    struct amdgpu_bo_list_entry entries[16];
    assert(n_bos <= 16);
    for (uint32_t i = 0; i < n_bos; i++) {
        entries[i].bo_handle = bos[i];
        entries[i].bo_priority = 0;
    }
    struct amdgpu_bo_list_in bl = {
        .bo_number = n_bos,
        .bo_info_size = sizeof(entries[0]),
        .bo_info_ptr = (uint64_t)(uintptr_t)entries,
    };

    struct amdgpu_cs_chunk chunks[4];
    uint64_t ptrs[4];
    uint32_t nc = 0;

    chunks[nc] = (struct amdgpu_cs_chunk){
        .chunk_id = AMDGPU_CHUNK_ID_IB,
        .length_dw = sizeof(ib) / 4,
        .chunk_data = (uint64_t)(uintptr_t)&ib,
    };
    ptrs[nc] = (uint64_t)(uintptr_t)&chunks[nc];
    nc++;

    if (fence_bo) {
        chunks[nc] = (struct amdgpu_cs_chunk){
            .chunk_id = AMDGPU_CHUNK_ID_FENCE,
            .length_dw = 2,
            .chunk_data = (uint64_t)(uintptr_t)&uf,
        };
        ptrs[nc] = (uint64_t)(uintptr_t)&chunks[nc];
        nc++;
    }
    if (syncobj_out) {
        chunks[nc] = (struct amdgpu_cs_chunk){
            .chunk_id = AMDGPU_CHUNK_ID_SYNCOBJ_OUT,
            .length_dw = 1,
            .chunk_data = (uint64_t)(uintptr_t)&syncobj_out,
        };
        ptrs[nc] = (uint64_t)(uintptr_t)&chunks[nc];
        nc++;
    }
    if (n_bos) {
        chunks[nc] = (struct amdgpu_cs_chunk){
            .chunk_id = AMDGPU_CHUNK_ID_BO_HANDLES,
            .length_dw = sizeof(bl) / 4,
            .chunk_data = (uint64_t)(uintptr_t)&bl,
        };
        ptrs[nc] = (uint64_t)(uintptr_t)&chunks[nc];
        nc++;
    }

    struct amdgpu_cs_req cs = {
        .ctx_id = ctx_id,
        .num_chunks = nc,
        .chunks = (uint64_t)(uintptr_t)ptrs,
    };
    int r = ioctl(fd, DRM_IOCTL_AMDGPU_CS, &cs);
    if (r == 0 && out_seq) {
        memcpy(out_seq, &cs, 8);
    }
    return r;
}

static void test_sysfs_and_info(int fd) {
    struct stat st;
    assert(fstat(fd, &st) == 0);
    assert(S_ISCHR(st.st_mode));
    assert(major(st.st_rdev) == 226 && minor(st.st_rdev) == 128);

    struct stat drm_st;
    assert(stat("/sys/dev/char/226:128/device/drm/renderD128", &drm_st) == 0);
    char link[256] = {0};
    ssize_t n = readlink("/sys/dev/char/226:128/device/subsystem", link, sizeof(link) - 1);
    assert(n > 4 && strcmp(link + n - 4, "/pci") == 0);

    char name[32] = {0}, date[32] = {0}, desc[32] = {0};
    struct drm_version_req ver = {
        .name_len = sizeof(name) - 1, .name_ptr = (uint64_t)(uintptr_t)name,
        .date_len = sizeof(date) - 1, .date_ptr = (uint64_t)(uintptr_t)date,
        .desc_len = sizeof(desc) - 1, .desc_ptr = (uint64_t)(uintptr_t)desc,
    };
    assert(ioctl(fd, DRM_IOCTL_VERSION, &ver) == 0);
    assert(ver.major == 3 && ver.minor == 35 && strcmp(name, "amdgpu") == 0);

    struct drm_get_cap_req cap = {.cap = 19};
    assert(ioctl(fd, DRM_IOCTL_GET_CAP, &cap) == 0 && cap.value == 1);

    uint8_t dev_info[440] = {0};
    struct amdgpu_info_req ireq = {
        .return_pointer = (uint64_t)(uintptr_t)dev_info,
        .return_size = sizeof(dev_info),
        .query = AMDGPU_INFO_DEV_INFO,
    };
    assert(ioctl(fd, DRM_IOCTL_AMDGPU_INFO, &ireq) == 0);
    uint32_t dev_id = 0, family = 0, num_se = 0, cu_active = 0;
    memcpy(&dev_id, dev_info + 0, 4);
    memcpy(&family, dev_info + 16, 4);
    memcpy(&num_se, dev_info + 20, 4);
    memcpy(&cu_active, dev_info + 48, 4);
    assert(dev_id == 0x67df && family == 130 && num_se == 4 && cu_active == 32);

    uint32_t gb_addr = 0;
    struct amdgpu_info_req mmr = {
        .return_pointer = (uint64_t)(uintptr_t)&gb_addr,
        .return_size = 4,
        .query = AMDGPU_INFO_READ_MMR_REG,
        .u0 = 0x263e, .u1 = 1, .u2 = 0xffffffffU,
    };
    assert(ioctl(fd, DRM_IOCTL_AMDGPU_INFO, &mmr) == 0);
    assert(gb_addr == 0x22011003U);

    uint32_t tile[32] = {0};
    mmr.return_pointer = (uint64_t)(uintptr_t)tile;
    mmr.return_size = sizeof(tile);
    mmr.u0 = 0x2644; mmr.u1 = 32;
    assert(ioctl(fd, DRM_IOCTL_AMDGPU_INFO, &mmr) == 0);
    assert(tile[0] == 0x00800310U && tile[8] == 0x00000304U);

    /* Privileged MMR register must be rejected. */
    mmr.return_pointer = (uint64_t)(uintptr_t)&gb_addr;
    mmr.return_size = 4;
    mmr.u0 = 0x0505; mmr.u1 = 1;
    assert(ioctl(fd, DRM_IOCTL_AMDGPU_INFO, &mmr) < 0 && errno == EINVAL);

    uint32_t fw_ver[2] = {0};
    struct amdgpu_info_req fw = {
        .return_pointer = (uint64_t)(uintptr_t)fw_ver,
        .return_size = 8,
        .query = AMDGPU_INFO_FW_VERSION,
        .u0 = AMDGPU_INFO_FW_GFX_ME,
    };
    assert(ioctl(fd, DRM_IOCTL_AMDGPU_INFO, &fw) == 0 && fw_ver[0] != 0 && fw_ver[1] != 0);

    printf("STAGE9: sysfs+info PASS dev=0x%x gb_addr=0x%x me_fw=%u.%u\n",
           dev_id, gb_addr, fw_ver[0], fw_ver[1]);
}

static void test_gfx_and_sdma(int fd) {
    uint32_t ctx = ctx_alloc(fd);
    uint32_t so = syncobj_create(fd, 0);

    /* Verify invisible VRAM rejects CPU mmap. */
    uint32_t inv_bo = bo_create(fd, 4096, AMDGPU_GEM_DOMAIN_VRAM, AMDGPU_GEM_CREATE_NO_CPU_ACCESS);
    uint64_t inv_arg = inv_bo;
    assert(ioctl(fd, DRM_IOCTL_AMDGPU_GEM_MMAP, &inv_arg) < 0 && errno == EPERM);
    bo_close(fd, inv_bo);

    /* Allocate IB BO (GTT), fence BO (GTT), VRAM dst BO, GTT src/dst BOs. */
    uint32_t ib_bo = bo_create(fd, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
    uint32_t fence_bo = bo_create(fd, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
    uint32_t vram_bo = bo_create(fd, 8192, AMDGPU_GEM_DOMAIN_VRAM, AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED);
    uint32_t gtt_src = bo_create(fd, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
    uint32_t gtt_dst = bo_create(fd, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);

    uint32_t *ib_ptr = bo_map(fd, ib_bo, 4096);
    volatile uint64_t *fence_ptr = bo_map(fd, fence_bo, 4096);
    volatile uint32_t *vram_ptr = bo_map(fd, vram_bo, 8192);
    uint32_t *src_ptr = bo_map(fd, gtt_src, 4096);
    volatile uint32_t *dst_ptr = bo_map(fd, gtt_dst, 4096);

    /* Verify VRAM BO was zeroed by SDMA CONSTANT_FILL on allocation. */
    for (int i = 0; i < 2048; i++) assert(vram_ptr[i] == 0);

    /* Map across distinct 2 MiB PDEs to exercise multi-PT allocation. */
    const uint64_t VA_IB   = 0x00100000ULL;
    const uint64_t VA_VRAM = 0x00200000ULL;
    const uint64_t VA_SRC  = 0x00400000ULL;
    const uint64_t VA_DST  = 0x00600000ULL;
    bo_va_map(fd, ib_bo, VA_IB, 4096, AMDGPU_VA_OP_MAP);
    bo_va_map(fd, vram_bo, VA_VRAM, 8192, AMDGPU_VA_OP_MAP);
    bo_va_map(fd, gtt_src, VA_SRC, 4096, AMDGPU_VA_OP_MAP);
    bo_va_map(fd, gtt_dst, VA_DST, 4096, AMDGPU_VA_OP_MAP);

    /* Overlapping VA_OP_MAP must fail with EINVAL. */
    struct amdgpu_gem_va_req bad_va = {
        .handle = gtt_dst, .operation = AMDGPU_VA_OP_MAP,
        .flags = AMDGPU_VM_PAGE_READABLE | AMDGPU_VM_PAGE_WRITEABLE,
        .va_address = VA_VRAM, .map_size = 4096,
    };
    assert(ioctl(fd, DRM_IOCTL_AMDGPU_GEM_VA, &bad_va) < 0 && errno == EINVAL);

    /* Mesa's newer 64-byte VA request must not discard input fences. */
    struct {
        struct amdgpu_gem_va_req base;
        uint64_t point;
        uint32_t output, inputs;
        uint64_t handles;
    } ext = {.base = bad_va, .inputs = 1};
    _Static_assert(sizeof(ext) == 64, "extended VA request");
    assert(ioctl(fd, 0xc0406448UL, &ext) < 0 && errno == EOPNOTSUPP);
    ext.inputs = 0;
    assert(ioctl(fd, 0xc0406448UL, &ext) < 0 && errno == EINVAL);

    /* 1. GFX8 IB: write 0xCAFEBABE to VRAM and 0xDEADBEEF to GTT. */
    uint32_t n = 0;
    ib_ptr[n++] = pkt3(0x37, 3);
    ib_ptr[n++] = (5U << 8) | (1U << 20);
    ib_ptr[n++] = (uint32_t)VA_VRAM;
    ib_ptr[n++] = (uint32_t)(VA_VRAM >> 32);
    ib_ptr[n++] = 0xCAFEBABEU;
    ib_ptr[n++] = pkt3(0x37, 3);
    ib_ptr[n++] = (5U << 8) | (1U << 20);
    ib_ptr[n++] = (uint32_t)VA_DST;
    ib_ptr[n++] = (uint32_t)(VA_DST >> 32);
    ib_ptr[n++] = 0xDEADBEEFU;
    while (n & 7) ib_ptr[n++] = pkt3(0x10, 0x3fff);

    uint32_t bos[4] = {ib_bo, vram_bo, gtt_src, gtt_dst};
    uint64_t seq = 0;
    assert(submit_ib(fd, ctx, AMDGPU_HW_IP_GFX, VA_IB, n * 4, fence_bo, so, bos, 4, &seq) == 0);
    syncobj_wait(fd, so, 2000000000ULL);
    assert(*fence_ptr >= seq);
    assert(vram_ptr[0] == 0xCAFEBABEU);
    assert(dst_ptr[0] == 0xDEADBEEFU);

    /* 2. SDMA0 IB #1: linear copy GTT_SRC -> VRAM(+4096). */
    for (uint32_t i = 0; i < 1024; i++) src_ptr[i] = 0x5AE00000U ^ (i * 0x9e3779b9U);
    n = 0;
    ib_ptr[n++] = 1;
    ib_ptr[n++] = 4096;
    ib_ptr[n++] = 0;
    ib_ptr[n++] = (uint32_t)VA_SRC;
    ib_ptr[n++] = (uint32_t)(VA_SRC >> 32);
    ib_ptr[n++] = (uint32_t)(VA_VRAM + 4096);
    ib_ptr[n++] = (uint32_t)((VA_VRAM + 4096) >> 32);
    while (n & 7) ib_ptr[n++] = 0;

    uint64_t sdma_seq = 0;
    assert(submit_ib(fd, ctx, AMDGPU_HW_IP_DMA, VA_IB, n * 4, fence_bo, so, bos, 4, &sdma_seq) == 0);
    syncobj_wait(fd, so, 2000000000ULL);
    for (uint32_t i = 0; i < 1024; i++) {
        uint32_t want = 0x5AE00000U ^ (i * 0x9e3779b9U);
        if (vram_ptr[1024 + i] != want) {
            printf("FAIL vram[%u]=0x%x want=0x%x\n", i, vram_ptr[1024 + i], want);
            assert(0);
        }
    }

    /* 3. SDMA0 IB #2: linear copy VRAM(+4096) -> GTT_DST. */
    n = 0;
    ib_ptr[n++] = 1;
    ib_ptr[n++] = 4096;
    ib_ptr[n++] = 0;
    ib_ptr[n++] = (uint32_t)(VA_VRAM + 4096);
    ib_ptr[n++] = (uint32_t)((VA_VRAM + 4096) >> 32);
    ib_ptr[n++] = (uint32_t)VA_DST;
    ib_ptr[n++] = (uint32_t)(VA_DST >> 32);
    while (n & 7) ib_ptr[n++] = 0;

    assert(submit_ib(fd, ctx, AMDGPU_HW_IP_DMA, VA_IB, n * 4, fence_bo, so, bos, 4, &sdma_seq) == 0);
    syncobj_wait(fd, so, 2000000000ULL);
    for (uint32_t i = 0; i < 1024; i++) {
        uint32_t want = 0x5AE00000U ^ (i * 0x9e3779b9U);
        if (dst_ptr[i] != want) {
            printf("FAIL dst[%u]=0x%x want=0x%x\n", i, dst_ptr[i], want);
            assert(0);
        }
    }

    munmap((void *)ib_ptr, 4096);
    munmap((void *)fence_ptr, 4096);
    munmap((void *)vram_ptr, 8192);
    munmap((void *)src_ptr, 4096);
    munmap((void *)dst_ptr, 4096);
    bo_close(fd, ib_bo);
    bo_close(fd, fence_bo);
    bo_close(fd, vram_bo);
    bo_close(fd, gtt_src);
    bo_close(fd, gtt_dst);
    printf("STAGE9: gfx+sdma PASS gfx_seq=%lu sdma_seq=%lu\n",
           (unsigned long)seq, (unsigned long)sdma_seq);
}

static void run_isolated_client(uint32_t tag, int rounds) {
    int fd = open("/dev/dri/renderD128", O_RDWR);
    assert(fd >= 0);
    uint32_t ctx = ctx_alloc(fd);
    uint32_t so = syncobj_create(fd, 0);
    uint32_t ib_bo = bo_create(fd, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
    uint32_t dst_bo = bo_create(fd, 4096, AMDGPU_GEM_DOMAIN_VRAM, AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED);
    uint32_t *ib = bo_map(fd, ib_bo, 4096);
    volatile uint32_t *dst = bo_map(fd, dst_bo, 4096);

    /* Both clients intentionally reuse the EXACT SAME GPUVA! */
    const uint64_t SHARED_VA_IB  = 0x00100000ULL;
    const uint64_t SHARED_VA_DST = 0x00400000ULL;
    bo_va_map(fd, ib_bo, SHARED_VA_IB, 4096, AMDGPU_VA_OP_MAP);
    bo_va_map(fd, dst_bo, SHARED_VA_DST, 4096, AMDGPU_VA_OP_MAP);

    uint32_t bos[2] = {ib_bo, dst_bo};
    for (int r = 0; r < rounds; r++) {
        uint32_t stamp = tag | (uint32_t)r;
        uint32_t bytes = build_gfx_write_ib(ib, SHARED_VA_DST, stamp);
        assert(submit_ib(fd, ctx, AMDGPU_HW_IP_GFX, SHARED_VA_IB, bytes, 0, so, bos, 2, NULL) == 0);
        syncobj_wait(fd, so, 2000000000ULL);
        assert(dst[0] == stamp);
    }
    munmap(ib, 4096);
    munmap((void *)dst, 4096);
    close(fd);
    _exit(0);
}

static void test_isolation_and_fault(void) {
    /* 1. Concurrent 2-client same-GPUVA VMID isolation. */
    pid_t p1 = fork();
    assert(p1 >= 0);
    if (p1 == 0) run_isolated_client(0xAAAA0000U, 20);
    pid_t p2 = fork();
    assert(p2 >= 0);
    if (p2 == 0) run_isolated_client(0xBBBB0000U, 20);
    int st1 = 0, st2 = 0;
    assert(waitpid(p1, &st1, 0) == p1 && WIFEXITED(st1) && WEXITSTATUS(st1) == 0);
    assert(waitpid(p2, &st2, 0) == p2 && WIFEXITED(st2) && WEXITSTATUS(st2) == 0);

    /* 2. Faulting client vs innocent client isolation. */
    int innocent = open("/dev/dri/renderD128", O_RDWR);
    assert(innocent >= 0);
    uint32_t ictx = ctx_alloc(innocent);
    uint32_t iso = syncobj_create(innocent, 0);
    uint32_t iib_bo = bo_create(innocent, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
    uint32_t idst_bo = bo_create(innocent, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
    uint32_t *iib = bo_map(innocent, iib_bo, 4096);
    volatile uint32_t *idst = bo_map(innocent, idst_bo, 4096);
    bo_va_map(innocent, iib_bo, 0x00100000ULL, 4096, AMDGPU_VA_OP_MAP);
    bo_va_map(innocent, idst_bo, 0x00400000ULL, 4096, AMDGPU_VA_OP_MAP);

    int guilty = open("/dev/dri/renderD128", O_RDWR);
    assert(guilty >= 0);
    uint32_t gctx = ctx_alloc(guilty);
    uint32_t gso = syncobj_create(guilty, 0);
    uint32_t gib_bo = bo_create(guilty, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
    uint32_t *gib = bo_map(guilty, gib_bo, 4096);
    bo_va_map(guilty, gib_bo, 0x00100000ULL, 4096, AMDGPU_VA_OP_MAP);
    /* Write to UNMAPPED GPUVA 0x00800000 to provoke a VM_CONTEXT1 fault! */
    uint32_t gbytes = build_gfx_write_ib(gib, 0x00800000ULL, 0xBAD0F00DU);
    assert(submit_ib(guilty, gctx, AMDGPU_HW_IP_GFX, 0x00100000ULL, gbytes, 0, gso, &gib_bo, 1, NULL) == 0);
    syncobj_wait(guilty, gso, 2000000000ULL);

    /* Guilty client must report GUILTY_RESET and reject subsequent CS with EIO. */
    struct amdgpu_ctx_req q = {.op = AMDGPU_CTX_OP_QUERY_STATE, .ctx_id = gctx};
    assert(ioctl(guilty, DRM_IOCTL_AMDGPU_CTX, &q) == 0);
    uint64_t gstate = 0;
    memcpy(&gstate, &q, 8);
    assert(gstate == AMDGPU_CTX_GUILTY_RESET);
    assert(submit_ib(guilty, gctx, AMDGPU_HW_IP_GFX, 0x00100000ULL, gbytes, 0, gso, &gib_bo, 1, NULL) < 0);
    assert(errno == EIO);
    munmap(gib, 4096);
    close(guilty);

    /* Innocent client must remain unaffected and keep rendering cleanly. */
    struct amdgpu_ctx_req iq = {.op = AMDGPU_CTX_OP_QUERY_STATE, .ctx_id = ictx};
    assert(ioctl(innocent, DRM_IOCTL_AMDGPU_CTX, &iq) == 0);
    uint64_t istate = 99;
    memcpy(&istate, &iq, 8);
    assert(istate == AMDGPU_CTX_NO_RESET);
    uint32_t ibos[2] = {iib_bo, idst_bo};
    uint32_t ibytes = build_gfx_write_ib(iib, 0x00400000ULL, 0x600D1234U);
    assert(submit_ib(innocent, ictx, AMDGPU_HW_IP_GFX, 0x00100000ULL, ibytes, 0, iso, ibos, 2, NULL) == 0);
    syncobj_wait(innocent, iso, 2000000000ULL);
    assert(idst[0] == 0x600D1234U);
    munmap(iib, 4096);
    munmap((void *)idst, 4096);
    close(innocent);

    /* 3. Mid-flight SIGKILL teardown test. */
    pid_t pk = fork();
    assert(pk >= 0);
    if (pk == 0) {
        int kfd = open("/dev/dri/renderD128", O_RDWR);
        assert(kfd >= 0);
        uint32_t kctx = ctx_alloc(kfd);
        uint32_t kib_bo = bo_create(kfd, 4096, AMDGPU_GEM_DOMAIN_GTT, 0);
        uint32_t kdst_bo = bo_create(kfd, 4096, AMDGPU_GEM_DOMAIN_VRAM, AMDGPU_GEM_CREATE_CPU_ACCESS_REQUIRED);
        uint32_t *kib = bo_map(kfd, kib_bo, 4096);
        (void)bo_map(kfd, kdst_bo, 4096);
        bo_va_map(kfd, kib_bo, 0x00100000ULL, 4096, AMDGPU_VA_OP_MAP);
        bo_va_map(kfd, kdst_bo, 0x00400000ULL, 4096, AMDGPU_VA_OP_MAP);
        uint32_t kbytes = build_gfx_write_ib(kib, 0x00400000ULL, 0x99999999U);
        uint32_t kbos[2] = {kib_bo, kdst_bo};
        for (;;) {
            submit_ib(kfd, kctx, AMDGPU_HW_IP_GFX, 0x00100000ULL, kbytes, 0, 0, kbos, 2, NULL);
        }
    }
    usleep(50000);
    assert(kill(pk, SIGKILL) == 0);
    int stk = 0;
    assert(waitpid(pk, &stk, 0) == pk && WIFSIGNALED(stk) && WTERMSIG(stk) == SIGKILL);

    /* waitpid includes VMA teardown. The last mmap may outlive its fd. */
    int probe = open("/dev/dri/renderD128", O_RDWR);
    assert(probe >= 0);
    for (unsigned query = 0x10; query <= 0x11; ++query) {
        uint64_t used = UINT64_MAX;
        struct amdgpu_info_req info = {
            .return_pointer = (uintptr_t)&used, .return_size = sizeof used, .query = query
        };
        assert(ioctl(probe, DRM_IOCTL_AMDGPU_INFO, &info) == 0 && used == 0);
    }
    close(probe);
    printf("STAGE9: isolation+fault+sigkill PASS\n");
}

int main(void) {
    int fd = open("/dev/dri/renderD128", O_RDWR);
    assert(fd >= 0);
    test_sysfs_and_info(fd);
    test_gfx_and_sdma(fd);
    close(fd);
    /* After closing fd, kernel auto-quiesces (bm=0); reopening must re-activate cleanly. */
    test_isolation_and_fault();
    printf("STAGE9: ALL NATIVE RENDER TESTS PASS\n");
    return 0;
}
