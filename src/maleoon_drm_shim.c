/*
 * MIT License — maleoon910-wayland-compat
 *
 * Blob-private DRM & /dev/hvgr shim (libm_drm.so), referenced ONLY via
 * patched DT_NEEDED in libGFX_hisi.so.0.8.0 and libhvgr.so (loaded with
 * RTLD_LOCAL | RTLD_DEEPBIND). Never preloaded into host processes.
 *
 * Responsibilities:
 *  1. Redirect drmOpen(NULL, "dpu_drm") to Kirin DRM render node and fake
 *     drmGetMagic() on render nodes (so non-DRM-master Wayland clients work).
 *  2. Transparently fall back /dev/hvgr* -> /dev/dri/hvgr* on ENOENT inside
 *     Flatpak --device=dri sandboxes (zero --device=all, zero host hooks).
 *  3. Record the opened /dev/hvgr0 fd (maleoon_get_hvgr_fd()) so
 *     libEGL_maleoon910.so.0 / hisi-dpu_gbm.so / libmaleoon_wl_cli.so.0 can
 *     issue HVGR_IOCTL_EXPORT_CQ_SYNC_FD without scanning /proc/self/fd.
 *  4. Forward all other libdrm.so.2 symbols transparently via DT_NEEDED.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "maleoon_drm.h"
#include "maleoon_proc.h"

struct drm_real_api {
    int (*drmOpen)(const char *, const char *);
    int (*drmGetMagic)(int, uint32_t *);
    char *(*realpath)(const char *, char *);
};

static struct drm_real_api g_drm_api;
static pthread_once_t g_drm_api_once = PTHREAD_ONCE_INIT;
static int g_hvgr_fd = -1;

static void init_drm_api_once(void) {
    void *dh = dlopen("libdrm.so.2", RTLD_LAZY | RTLD_NOLOAD);
    if (!dh) dh = dlopen("libdrm.so.2", RTLD_LAZY | RTLD_LOCAL);
    if (dh) {
        *(void **)(&g_drm_api.drmOpen) = dlsym(dh, "drmOpen");
        *(void **)(&g_drm_api.drmGetMagic) = dlsym(dh, "drmGetMagic");
    }
    void *ch = dlopen("libc.so.6", RTLD_LAZY | RTLD_NOLOAD);
    if (!ch) ch = dlopen("libc.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (ch) {
        *(void **)(&g_drm_api.realpath) = dlsym(ch, "realpath");
    }
}

static inline const struct drm_real_api *drm_api(void) {
    pthread_once(&g_drm_api_once, init_drm_api_once);
    return &g_drm_api;
}

__attribute__((visibility("default")))
int maleoon_get_hvgr_fd(void) {
    return __atomic_load_n(&g_hvgr_fd, __ATOMIC_ACQUIRE);
}

static inline int is_hvgr_path(const char *path) {
    return path && (strncmp(path, "/dev/hvgr", 9) == 0 ||
                    strncmp(path, "/dev/dri/hvgr", 13) == 0);
}

static inline const char *hvgr_dri_fallback_path(const char *path, char *buf, size_t bufsz) {
    if (!path || path[0] != '/' || strncmp(path, "/dev/hvgr", 9) != 0) return NULL;
    const char *base = path + 5;
    if (strchr(base, '/') != NULL) return NULL;
    int n = snprintf(buf, bufsz, "/dev/dri/%s", base);
    return (n > 0 && (size_t)n < bufsz) ? buf : NULL;
}

static inline int open_flags_need_mode(int flags) {
#ifdef O_TMPFILE
    return (flags & O_CREAT) != 0 || (flags & O_TMPFILE) == O_TMPFILE;
#else
    return (flags & O_CREAT) != 0;
#endif
}

static int hvgr_openat_impl(int dirfd, const char *path, int flags, mode_t mode) {
    int fd = (int)syscall(SYS_openat, dirfd, path, flags, mode);
    if (fd < 0 && errno == ENOENT) {
        char alt[64];
        const char *fb = hvgr_dri_fallback_path(path, alt, sizeof(alt));
        if (fb) {
            int alt_fd = (int)syscall(SYS_openat, dirfd, fb, flags, mode);
            if (alt_fd >= 0) {
                if (maleoon_debug_enabled()) {
                    fprintf(stderr, "[MALEOON-DRM] open(%s) ENOENT -> %s fd=%d\n", path, fb, alt_fd);
                }
                __atomic_store_n(&g_hvgr_fd, alt_fd, __ATOMIC_RELEASE);
                return alt_fd;
            }
            errno = ENOENT;
        }
    } else if (fd >= 0 && is_hvgr_path(path)) {
        __atomic_store_n(&g_hvgr_fd, fd, __ATOMIC_RELEASE);
    }
    return fd;
}

__attribute__((visibility("default")))
int open(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (open_flags_need_mode(flags)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, unsigned int);
        va_end(ap);
    }
    return hvgr_openat_impl(AT_FDCWD, path, flags, mode);
}

__attribute__((visibility("default")))
int open64(const char *path, int flags, ...) {
    mode_t mode = 0;
    if (open_flags_need_mode(flags)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, unsigned int);
        va_end(ap);
    }
    return hvgr_openat_impl(AT_FDCWD, path, flags, mode);
}

__attribute__((visibility("default")))
int openat(int dirfd, const char *path, int flags, ...) {
    mode_t mode = 0;
    if (open_flags_need_mode(flags)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, unsigned int);
        va_end(ap);
    }
    return hvgr_openat_impl(dirfd, path, flags, mode);
}

__attribute__((visibility("default")))
int openat64(int dirfd, const char *path, int flags, ...) {
    mode_t mode = 0;
    if (open_flags_need_mode(flags)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, unsigned int);
        va_end(ap);
    }
    return hvgr_openat_impl(dirfd, path, flags, mode);
}

__attribute__((visibility("default")))
int access(const char *path, int mode) {
    int r = (int)syscall(SYS_faccessat, AT_FDCWD, path, mode, 0);
    if (r < 0 && errno == ENOENT) {
        char alt[64];
        const char *fb = hvgr_dri_fallback_path(path, alt, sizeof(alt));
        if (fb) {
            if ((int)syscall(SYS_faccessat, AT_FDCWD, fb, mode, 0) == 0) return 0;
            errno = ENOENT;
        }
    }
    return r;
}

__attribute__((visibility("default")))
int faccessat(int dirfd, const char *path, int mode, int flags) {
    int r = (int)syscall(SYS_faccessat, dirfd, path, mode, flags);
    if (r < 0 && errno == ENOENT) {
        char alt[64];
        const char *fb = hvgr_dri_fallback_path(path, alt, sizeof(alt));
        if (fb) {
            if ((int)syscall(SYS_faccessat, dirfd, fb, mode, flags) == 0) return 0;
            errno = ENOENT;
        }
    }
    return r;
}

__attribute__((visibility("default")))
char *realpath(const char *path, char *resolved_path) {
    const struct drm_real_api *api = drm_api();
    if (!api->realpath) {
        errno = ENOSYS;
        return NULL;
    }
    char *r = api->realpath(path, resolved_path);
    if (!r && errno == ENOENT) {
        char alt[64];
        const char *fb = hvgr_dri_fallback_path(path, alt, sizeof(alt));
        if (fb) {
            r = api->realpath(fb, resolved_path);
            if (r) {
                if (maleoon_debug_enabled()) {
                    fprintf(stderr, "[MALEOON-DRM] realpath(%s) ENOENT -> %s\n", path, r);
                }
                return r;
            }
            errno = ENOENT;
        }
    }
    return r;
}

__attribute__((visibility("default")))
int drmOpen(const char *name, const char *busid) {
    if (maleoon_has_hvgr() &&
        (!name || strcmp(name, "hisi-dpu-drm") == 0 || strcmp(name, "dpu_drm") == 0) &&
        busid && strcmp(busid, "dpu_drm") == 0) {
        const char *rnode = maleoon_hisi_render_node();
        int fd = (int)syscall(SYS_openat, AT_FDCWD, rnode, O_RDWR | O_CLOEXEC, 0);
        if (maleoon_debug_enabled()) {
            fprintf(stderr, "[MALEOON-DRM] drmOpen(NULL, \"dpu_drm\") -> %s fd=%d\n", rnode, fd);
        }
        if (fd >= 0) return fd;
    }
    const struct drm_real_api *api = drm_api();
    return api->drmOpen ? api->drmOpen(name, busid) : -1;
}

__attribute__((visibility("default")))
int drmGetMagic(int fd, uint32_t *magic) {
    const struct drm_real_api *api = drm_api();
    int r = api->drmGetMagic ? api->drmGetMagic(fd, magic) : -1;
    if (r != 0 && magic && maleoon_has_hvgr() && maleoon_is_hisi_drm_fd(fd, NULL, 0)) {
        *magic = 1;
        if (maleoon_debug_enabled()) {
            fprintf(stderr, "[MALEOON-DRM] drmGetMagic(fd=%d) faked -> 0 (render node)\n", fd);
        }
        return 0;
    }
    return r;
}
