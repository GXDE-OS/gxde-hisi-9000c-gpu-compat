/*
 * MIT License — maleoon910-wayland-compat
 *
 * Userspace interface to kirin9000c-hvgr-dkms HVGR_IOCTL_EXPORT_CQ_SYNC_FD.
 * Allows libEGL_maleoon910.so.0, hisi-dpu_gbm.so, and libmaleoon_wl_cli.so.0
 * to export real asynchronous Linux sync_file fds backed by GPU CQ hardware
 * completion dma_fences and attach them directly to DMA-BUF dma_resv objects.
 *
 * Gracefully degrades to no-op / unsupported on stock Linux 5.10 or older
 * hvgr_kmd builds that do not implement HVGR_IOCTL_EXPORT_CQ_SYNC_FD.
 */
#ifndef MALEOON_HVGR_SYNC_H
#define MALEOON_HVGR_SYNC_H

#include <dirent.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#define HVGR_IOCTL_MODULE_SCH             0x54U
#define HVGR_IOCTL_CMD_EXPORT_CQ_SYNC_FD  10U

#define HVGR_CQ_SYNC_FLAG_WAIT_SUBMIT     (1U << 0)
#define HVGR_CQ_SYNC_FLAG_DMABUF_WRITE    (1U << 1)
#define HVGR_CQ_SYNC_FLAG_DMABUF_READ     (1U << 2)
#define HVGR_CQ_SYNC_FLAG_QUERY_SEQ_ONLY  (1U << 3)

union maleoon_hvgr_export_cq_sync_fd {
    struct {
        uint32_t flags;
        int32_t  dmabuf_fd;
        uint64_t wait_seq;
    } in;
    struct {
        int32_t  sync_fd;
        uint32_t reserved;
        uint64_t submit_seq;
    } out;
};

#define MALEOON_HVGR_IOCTL_EXPORT_CQ_SYNC_FD \
    _IOWR(HVGR_IOCTL_MODULE_SCH, HVGR_IOCTL_CMD_EXPORT_CQ_SYNC_FD, \
          union maleoon_hvgr_export_cq_sync_fd)

static int maleoon_hvgr_cached_fd = -1;
static int maleoon_hvgr_sync_cap = -1; /* -1 = unknown, 0 = unsupported, 1 = supported */

static int maleoon_hvgr_fd_is_valid(int fd) {
    if (fd < 0) return 0;
    char linkp[64], target[128];
    snprintf(linkp, sizeof(linkp), "/proc/self/fd/%d", fd);
    ssize_t n = readlink(linkp, target, sizeof(target) - 1);
    if (n <= 0) return 0;
    target[n] = '\0';
    return (strstr(target, "/dev/hvgr") != NULL || strstr(target, "/dev/dri/hvgr") != NULL);
}

static int maleoon_hvgr_find_fd(void) {
    /* Fast path 1: ask libm_drm.so directly if already loaded */
    static int (*get_fd_fn)(void) = NULL;
    static int resolved_fn = 0;
    if (!__atomic_load_n(&resolved_fn, __ATOMIC_ACQUIRE)) {
        void *dh = dlopen("libm_drm.so", RTLD_LAZY | RTLD_NOLOAD);
        if (dh) {
            void *sym = dlsym(dh, "maleoon_get_hvgr_fd");
            if (sym) __atomic_store_n(&get_fd_fn, (int (*)(void))sym, __ATOMIC_RELEASE);
            __atomic_store_n(&resolved_fn, 1, __ATOMIC_RELEASE);
        }
    }
    int (*fn)(void) = __atomic_load_n(&get_fd_fn, __ATOMIC_ACQUIRE);
    if (fn) {
        int fd = fn();
        if (fd >= 0) return fd;
    }

    /* Fast path 2: cached fd validated */
    int cached = __atomic_load_n(&maleoon_hvgr_cached_fd, __ATOMIC_ACQUIRE);
    if (cached >= 0) {
        if (maleoon_hvgr_fd_is_valid(cached)) return cached;
        __atomic_store_n(&maleoon_hvgr_cached_fd, -1, __ATOMIC_RELEASE);
    }

    /* Fallback: scan /proc/self/fd once */
    DIR *dir = opendir("/proc/self/fd");
    if (!dir) return -1;
    int found = -1;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        int fd = atoi(de->d_name);
        if (fd >= 0 && maleoon_hvgr_fd_is_valid(fd)) {
            found = fd;
            break;
        }
    }
    closedir(dir);
    if (found >= 0) __atomic_store_n(&maleoon_hvgr_cached_fd, found, __ATOMIC_RELEASE);
    return found;
}

static inline int maleoon_hvgr_sync_supported(void) {
    int cap = __atomic_load_n(&maleoon_hvgr_sync_cap, __ATOMIC_ACQUIRE);
    if (cap >= 0) return cap;

    int hfd = maleoon_hvgr_find_fd();
    if (hfd < 0) return 0;

    union maleoon_hvgr_export_cq_sync_fd req;
    memset(&req, 0, sizeof(req));
    req.in.flags = HVGR_CQ_SYNC_FLAG_QUERY_SEQ_ONLY;
    req.in.dmabuf_fd = -1;
    int ok = (ioctl(hfd, MALEOON_HVGR_IOCTL_EXPORT_CQ_SYNC_FD, &req) == 0) ? 1 : 0;
    __atomic_store_n(&maleoon_hvgr_sync_cap, ok, __ATOMIC_RELEASE);
    return ok;
}

static inline int maleoon_hvgr_query_seq(uint64_t *seq_out) {
    int hfd = maleoon_hvgr_find_fd();
    if (hfd < 0) return 0;
    union maleoon_hvgr_export_cq_sync_fd req;
    memset(&req, 0, sizeof(req));
    req.in.flags = HVGR_CQ_SYNC_FLAG_QUERY_SEQ_ONLY;
    req.in.dmabuf_fd = -1;
    if (ioctl(hfd, MALEOON_HVGR_IOCTL_EXPORT_CQ_SYNC_FD, &req) == 0) {
        if (seq_out) *seq_out = req.out.submit_seq;
        __atomic_store_n(&maleoon_hvgr_sync_cap, 1, __ATOMIC_RELEASE);
        return 1;
    }
    return 0;
}

static inline int maleoon_hvgr_export_sync_fd(uint32_t flags, int dmabuf_fd,
                                              uint64_t wait_seq, uint64_t *seq_out) {
    int hfd = maleoon_hvgr_find_fd();
    if (hfd < 0) return -1;
    union maleoon_hvgr_export_cq_sync_fd req;
    memset(&req, 0, sizeof(req));
    req.in.flags = flags;
    req.in.dmabuf_fd = dmabuf_fd;
    req.in.wait_seq = wait_seq;
    if (ioctl(hfd, MALEOON_HVGR_IOCTL_EXPORT_CQ_SYNC_FD, &req) == 0 && req.out.sync_fd >= 0) {
        if (seq_out) *seq_out = req.out.submit_seq;
        __atomic_store_n(&maleoon_hvgr_sync_cap, 1, __ATOMIC_RELEASE);
        return req.out.sync_fd;
    }
    return -1;
}

static inline void maleoon_hvgr_attach_dmabuf_fence(int dmabuf_fd, int is_write) {
    if (dmabuf_fd < 0 || !maleoon_hvgr_sync_supported()) return;
    uint32_t fl = is_write ? HVGR_CQ_SYNC_FLAG_DMABUF_WRITE : HVGR_CQ_SYNC_FLAG_DMABUF_READ;
    int sfd = maleoon_hvgr_export_sync_fd(fl, dmabuf_fd, 0, NULL);
    if (sfd >= 0) close(sfd);
}

#endif
