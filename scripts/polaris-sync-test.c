/* Binary sync object contract used by Mesa's emulated Vulkan timelines. */
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <xf86drm.h>

static int fd;
static uint32_t handles[2];
static unsigned delay_us = 20000;

static int64_t now(void) {
    struct timespec ts;
    assert(!clock_gettime(CLOCK_MONOTONIC, &ts));
    return ts.tv_sec * 1000000000LL + ts.tv_nsec;
}

static void *signal_later(void *unused) {
    (void)unused;
    usleep(delay_us);
    assert(!drmSyncobjSignal(fd, handles, 1));
    return NULL;
}

int main(void) {
    fd = open("/dev/dri/renderD128", O_RDWR);
    assert(fd >= 0 && getuid() != 0);
    assert(!drmSyncobjCreate(fd, 0, &handles[0]));
    assert(!drmSyncobjCreate(fd, DRM_SYNCOBJ_CREATE_SIGNALED, &handles[1]));
    /* An idle GPU raises no interrupts, so only the signal can end these waits. */
    uint32_t first = 99;
    /* Nothing was submitted to the first object. That is an error by default. */
    assert(drmSyncobjWait(fd, handles, 2, 0, 0, &first) == -EINVAL);
    assert(!drmSyncobjWait(fd, handles, 2, 0, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT, &first));
    assert(first == 1);
    unsigned all = DRM_SYNCOBJ_WAIT_FLAGS_WAIT_ALL | DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT;
    assert(drmSyncobjWait(fd, handles, 2, 0, all, NULL) == -ETIME);
    int64_t start = now();
    assert(drmSyncobjWait(fd, handles, 2, start + 5000000, all, NULL) == -ETIME);
    assert(now() >= start + 5000000);
    for (int i = 0; i < 50; i++) {
        pthread_t thread;
        assert(!drmSyncobjReset(fd, handles, 1));
        start = now();
        assert(!pthread_create(&thread, NULL, signal_later, NULL));
        assert(!drmSyncobjWait(fd, handles, 2, i ? start + 2000000000LL : INT64_MAX, all, NULL));
        assert(now() - start < 1000000000LL);
        assert(!pthread_join(thread, NULL));
    }
    /* Outlast the kernel's hang limit, which applies only to submitted work. */
    delay_us = 5500000;
    pthread_t slow;
    assert(!drmSyncobjReset(fd, handles, 1));
    assert(!pthread_create(&slow, NULL, signal_later, NULL));
    assert(!drmSyncobjWait(fd, handles, 2, INT64_MAX, all, NULL));
    assert(!pthread_join(slow, NULL));
    assert(!drmSyncobjReset(fd, handles, 2));
    assert(drmSyncobjWait(fd, handles, 2, 0, all, NULL) == -ETIME);
    assert(!drmSyncobjSignal(fd, handles, 2));
    assert(!drmSyncobjWait(fd, handles, 2, 0, all, NULL));
    assert(!drmSyncobjDestroy(fd, handles[0]));
    assert(drmSyncobjWait(fd, handles, 2, 0, all, NULL) < 0);
    assert(!drmSyncobjDestroy(fd, handles[1]));
    close(fd);
    puts("STAGE11 syncobj PASS");
    return 0;
}
