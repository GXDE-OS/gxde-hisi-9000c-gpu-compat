/*
 * MIT License — maleoon910-wayland-compat
 *
 * Minimal DRM capability shim for KWin <= 6.3 on Huawei Kirin 9000C (hisi-dpu).
 *
 * hisi-dpu advertises DRM_CAP_ADDFB2_MODIFIERS=1 while exposing plane
 * IN_FORMATS blobs with count_modifiers=0. Unlike KWin >= 6.4, KWin <= 6.3
 * (e.g. Debian 13 Plasma 6.3.6) ignores KWIN_DRM_USE_MODIFIERS=0 inside
 * DrmGpu::DrmGpu() and lets DrmPlane::init() parse the 0-modifier IN_FORMATS
 * blob into an empty format map, breaking Atomic Mode Setting (AMS).
 *
 * Returning 0 for DRM_CAP_ADDFB2_MODIFIERS exclusively when:
 *   1. current process is kwin_wayland, AND
 *   2. the queried DRM fd belongs to the hisi/kirin driver (DRM_IOCTL_VERSION)
 * lets KWin <= 6.3 take its standard non-modifier DrmPlane fallback and run
 * full Atomic Mode Setting without affecting any secondary/external GPU.
 *
 * On load inside kwin_wayland, the constructor removes this library from
 * LD_PRELOAD so child processes spawned by kwin_wayland (e.g. Xwayland,
 * plasma-keyboard) never inherit it. When loaded into kwin_wayland_wrapper,
 * LD_PRELOAD is left intact so kwin_wayland receives it.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "maleoon_drm.h"
#include "maleoon_proc.h"

#define DRM_CAP_ADDFB2_MODIFIERS 0x10ULL
#define SHIM_SONAME "libmaleoon_kwin_drm_shim.so"

static int is_kwin_wayland(void) {
    static int cached = -1;
    int v = __atomic_load_n(&cached, __ATOMIC_RELAXED);
    if (v >= 0) return v;

    v = 0;
    const char *name = program_invocation_short_name;
    if (name) {
        const char *slash = strrchr(name, '/');
        if (slash) name = slash + 1;
        if (strcmp(name, "kwin_wayland") == 0) v = 1;
    }
    __atomic_store_n(&cached, v, __ATOMIC_RELAXED);
    return v;
}

static int is_preload_sep(char c) {
    return c == ':' || c == ' ' || c == '\t';
}

/* Strip libmaleoon_kwin_drm_shim.so from LD_PRELOAD once inside kwin_wayland so child processes stay clean. */
__attribute__((constructor))
static void maleoon_kwin_drm_shim_clean_env(void) {
    if (!is_kwin_wayland()) {
        return;
    }
    const char *preload = getenv("LD_PRELOAD");
    if (!preload || !*preload || !strstr(preload, SHIM_SONAME)) {
        return;
    }

    size_t len = strlen(preload);
    char *out = (char *)malloc(len + 1);
    if (!out) return;

    size_t out_len = 0;
    const char *p = preload;
    while (*p) {
        while (*p && is_preload_sep(*p)) p++;
        if (!*p) break;
        const char *start = p;
        while (*p && !is_preload_sep(*p)) p++;
        size_t tok_len = (size_t)(p - start);

        /* Compare token basename against SHIM_SONAME. */
        const char *base = start;
        for (size_t i = 0; i < tok_len; i++) {
            if (start[i] == '/') base = start + i + 1;
        }
        size_t base_len = (size_t)(p - base);
        if (base_len == strlen(SHIM_SONAME) && memcmp(base, SHIM_SONAME, base_len) == 0) {
            continue;
        }

        if (out_len > 0) out[out_len++] = ':';
        memcpy(out + out_len, start, tok_len);
        out_len += tok_len;
    }

    if (out_len == 0) {
        unsetenv("LD_PRELOAD");
    } else {
        out[out_len] = '\0';
        setenv("LD_PRELOAD", out, 1);
    }
    free(out);
}

__attribute__((visibility("default")))
int drmGetCap(int fd, uint64_t capability, uint64_t *value) {
    if (capability == DRM_CAP_ADDFB2_MODIFIERS && is_kwin_wayland()) {
        char drv[32] = "";
        if (maleoon_is_hisi_drm_fd(fd, drv, sizeof(drv))) {
            if (value) *value = 0;
            if (maleoon_debug_enabled()) {
                fprintf(stderr,
                        "[KWIN-DRM-SHIM] Overriding DRM_CAP_ADDFB2_MODIFIERS -> 0 for kwin_wayland (driver=%s, fd=%d)\n",
                        drv, fd);
            }
            return 0;
        }
    }

    typedef int (*drm_get_cap_fn)(int, uint64_t, uint64_t *);
    static drm_get_cap_fn real_drmGetCap = NULL;
    drm_get_cap_fn fn = __atomic_load_n(&real_drmGetCap, __ATOMIC_ACQUIRE);
    if (!fn) {
        fn = (drm_get_cap_fn)dlsym(RTLD_NEXT, "drmGetCap");
        if (fn) __atomic_store_n(&real_drmGetCap, fn, __ATOMIC_RELEASE);
    }
    return fn ? fn(fd, capability, value) : -1;
}
