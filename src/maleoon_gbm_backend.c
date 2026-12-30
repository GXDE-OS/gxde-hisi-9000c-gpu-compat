/*
 * MIT License — maleoon910-wayland-compat
 *
 * Native Mesa GBM backend plugin (<libdir>/gbm/hisi-dpu_gbm.so).
 * Automatically loaded by system libgbm.so.1 whenever any process opens a
 * Kirin 9000C DRM node (/dev/dri/card0 or /dev/dri/renderD128, driver "hisi-dpu").
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MALEOON_LOG_TAG "GBM-MALEOON"
#include "maleoon_gbm_abi.h"
#include "maleoon_hisi_loader.h"
#include "maleoon_hvgr_sync.h"

#define DRM_FORMAT_MOD_LINEAR  0ULL
#define DRM_FORMAT_MOD_INVALID 0x00ffffffffffffffULL
#define MALEOON_MOD_HEBC       0x0900000000000002ULL
#define GBM_BO_FORMAT_XRGB8888 0
#define GBM_BO_FORMAT_ARGB8888 1
#define GBM_BO_USE_SCANOUT     (1U << 0)
#define GBM_BO_USE_RENDERING   (1U << 2)
#define GBM_BO_USE_LINEAR      (1U << 4)
#define DRM_CLOEXEC            O_CLOEXEC
#define DRM_RDWR               O_RDWR

#define GBM_BO_IMPORT_FD          0x5503
#define GBM_BO_IMPORT_FD_MODIFIER 0x5504

struct maleoon_gbm_import_fd_data {
    int fd;
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;
};

struct maleoon_gbm_import_fd_modifier_data {
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t num_fds;
    int fds[4];
    int strides[4];
    int offsets[4];
    uint64_t modifier;
};

#define FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | ((uint32_t)(d) << 24))

struct hisi_gbm_api {
    void *(*gbm_create_device)(int);
    void (*gbm_device_destroy)(void *);
    int (*gbm_device_is_format_supported)(void *, uint32_t, uint32_t);
    void *(*gbm_bo_create)(void *, uint32_t, uint32_t, uint32_t, uint32_t);
    void *(*gbm_bo_create_with_modifiers)(void *, uint32_t, uint32_t, uint32_t, const uint64_t *, const unsigned int);
    void *(*gbm_bo_import)(void *, uint32_t, void *, uint32_t);
    void (*gbm_bo_destroy)(void *);
    uint32_t (*gbm_bo_get_width)(void *);
    uint32_t (*gbm_bo_get_height)(void *);
    uint32_t (*gbm_bo_get_stride)(void *);
    uint32_t (*gbm_bo_get_format)(void *);
    union gbm_bo_handle (*gbm_bo_get_handle)(void *);
    union gbm_bo_handle (*gbm_bo_get_handle_for_plane)(void *, int);
    uint32_t (*gbm_bo_get_stride_for_plane)(void *, int);
    uint32_t (*gbm_bo_get_offset)(void *, int);
    uint64_t (*gbm_bo_get_modifier)(void *);
    int (*gbm_bo_get_fd)(void *);
    int (*gbm_bo_get_plane_count)(void *);
    void *(*gbm_bo_map)(void *, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t *, void **);
    void (*gbm_bo_unmap)(void *, void *);
    int (*gbm_bo_write)(void *, const void *, size_t);
    void *(*gbm_surface_create)(void *, uint32_t, uint32_t, uint32_t, uint32_t);
    void *(*gbm_surface_create_with_modifiers)(void *, uint32_t, uint32_t, uint32_t, const uint64_t *, const unsigned int);
    void *(*gbm_surface_lock_front_buffer)(void *);
    void (*gbm_surface_release_buffer)(void *, void *);
    int (*gbm_surface_has_free_buffers)(void *);
    void (*gbm_surface_destroy)(void *);
    int (*drmPrimeHandleToFD)(int, uint32_t, uint32_t, int *);
};

static const struct gbm_core *g_core = NULL;
static struct hisi_gbm_api g_api;
static pthread_once_t g_api_once = PTHREAD_ONCE_INIT;

static void init_gbm_api_once(void) {
    void *h = maleoon_hisi_handle();
    if (!h) return;
#define LOAD_SYM(field) *(void **)(&g_api.field) = dlsym(h, #field)
    LOAD_SYM(gbm_create_device);
    LOAD_SYM(gbm_device_destroy);
    LOAD_SYM(gbm_device_is_format_supported);
    LOAD_SYM(gbm_bo_create);
    LOAD_SYM(gbm_bo_create_with_modifiers);
    LOAD_SYM(gbm_bo_import);
    LOAD_SYM(gbm_bo_destroy);
    LOAD_SYM(gbm_bo_get_width);
    LOAD_SYM(gbm_bo_get_height);
    LOAD_SYM(gbm_bo_get_stride);
    LOAD_SYM(gbm_bo_get_format);
    LOAD_SYM(gbm_bo_get_handle);
    LOAD_SYM(gbm_bo_get_handle_for_plane);
    LOAD_SYM(gbm_bo_get_stride_for_plane);
    LOAD_SYM(gbm_bo_get_offset);
    LOAD_SYM(gbm_bo_get_modifier);
    LOAD_SYM(gbm_bo_get_fd);
    LOAD_SYM(gbm_bo_get_plane_count);
    LOAD_SYM(gbm_bo_map);
    LOAD_SYM(gbm_bo_unmap);
    LOAD_SYM(gbm_bo_write);
    LOAD_SYM(gbm_surface_create);
    LOAD_SYM(gbm_surface_create_with_modifiers);
    LOAD_SYM(gbm_surface_lock_front_buffer);
    LOAD_SYM(gbm_surface_release_buffer);
    LOAD_SYM(gbm_surface_has_free_buffers);
    LOAD_SYM(gbm_surface_destroy);
#undef LOAD_SYM
    *(void **)(&g_api.drmPrimeHandleToFD) = dlsym(RTLD_DEFAULT, "drmPrimeHandleToFD");
}

static inline const struct hisi_gbm_api *gbm_api(void) {
    pthread_once(&g_api_once, init_gbm_api_once);
    return &g_api;
}

static uint32_t normalize_fmt(uint32_t fmt) {
    if (g_core && g_core->v0.format_canonicalize) return g_core->v0.format_canonicalize(fmt);
    if (fmt == GBM_BO_FORMAT_XRGB8888) return FOURCC('X', 'R', '2', '4');
    if (fmt == GBM_BO_FORMAT_ARGB8888) return FOURCC('A', 'R', '2', '4');
    return fmt;
}

static struct maleoon_gbm_bo *wrap_hisi_bo(struct gbm_device *dev, void *hisi_bo,
                                           int owned_by_surface, uint32_t requested_fmt) {
    if (!hisi_bo) return NULL;
    struct maleoon_gbm_bo *w = calloc(1, sizeof(*w));
    if (!w) return NULL;

    const struct hisi_gbm_api *api = gbm_api();
    w->base.gbm = dev;
    w->base.v0.width = api->gbm_bo_get_width ? api->gbm_bo_get_width(hisi_bo) : 0;
    w->base.v0.height = api->gbm_bo_get_height ? api->gbm_bo_get_height(hisi_bo) : 0;
    w->base.v0.stride = api->gbm_bo_get_stride ? api->gbm_bo_get_stride(hisi_bo) : 0;
    /*
     * libGFX_hisi's gbm_bo_create_with_modifiers() clobbers the BO's reported
     * DRM fourcc (AR24/RA24/BA24 -> AB24, XR24/RX24/BX24 -> XB24), causing
     * KWin ScreenCast and modifier-aware GBM callers to render in swapped R/B
     * order and zero byte 3 (XB24). Preserve the canonical requested fourcc.
     */
    uint32_t hisi_fmt = api->gbm_bo_get_format ? normalize_fmt(api->gbm_bo_get_format(hisi_bo)) : 0;
    w->base.v0.format = requested_fmt ? requested_fmt : hisi_fmt;
    if (api->gbm_bo_get_handle) w->base.v0.handle = api->gbm_bo_get_handle(hisi_bo);
    w->magic = MALEOON_GBM_BO_MAGIC;
    w->hisi_bo = hisi_bo;
    w->owned_by_surface = owned_by_surface;
    return w;
}

static void *call_hisi_bo_create(void *hisi_dev, uint32_t width, uint32_t height, uint32_t format, uint32_t flags) {
    const struct hisi_gbm_api *api = gbm_api();
    if (!api->gbm_bo_create) return NULL;
    void *bo = api->gbm_bo_create(hisi_dev, width, height, format, flags);
    if (!bo && (flags & GBM_BO_USE_LINEAR)) {
        bo = api->gbm_bo_create(hisi_dev, width, height, format, flags & ~GBM_BO_USE_LINEAR);
    }
    if (!bo && flags != (GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING)) {
        bo = api->gbm_bo_create(hisi_dev, width, height, format, GBM_BO_USE_SCANOUT | GBM_BO_USE_RENDERING);
    }
    return bo;
}

/* ==================== gbm_device_v0 callbacks ==================== */
static void m_destroy(struct gbm_device *gbm) {
    struct maleoon_gbm_device *d = (struct maleoon_gbm_device *)gbm;
    if (!d) return;
    const struct hisi_gbm_api *api = gbm_api();
    if (d->hisi_dev && api->gbm_device_destroy) api->gbm_device_destroy(d->hisi_dev);
    d->magic = 0;
    free(d);
}

static int m_is_format_supported(struct gbm_device *gbm, uint32_t format, uint32_t usage) {
    struct maleoon_gbm_device *d = (struct maleoon_gbm_device *)gbm;
    const struct hisi_gbm_api *api = gbm_api();
    if (!d || !d->hisi_dev || !api->gbm_device_is_format_supported) return 0;
    return api->gbm_device_is_format_supported(d->hisi_dev, normalize_fmt(format), usage);
}

static int m_get_format_modifier_plane_count(struct gbm_device *gbm, uint32_t format, uint64_t modifier) {
    if (!gbm) return -1;
    uint32_t fmt = normalize_fmt(format);

    if (modifier == MALEOON_MOD_HEBC) {
        switch (fmt) {
            case FOURCC('X', 'R', '2', '4'):
            case FOURCC('X', 'B', '2', '4'):
            case FOURCC('R', 'X', '2', '4'):
            case FOURCC('B', 'X', '2', '4'):
            case FOURCC('A', 'R', '2', '4'):
            case FOURCC('A', 'B', '2', '4'):
            case FOURCC('R', 'A', '2', '4'):
            case FOURCC('B', 'A', '2', '4'):
            case FOURCC('X', 'R', '3', '0'):
            case FOURCC('X', 'B', '3', '0'):
            case FOURCC('A', 'R', '3', '0'):
            case FOURCC('A', 'B', '3', '0'):
            case FOURCC('R', 'G', '2', '4'):
            case FOURCC('B', 'G', '2', '4'):
                return 2;
            default:
                return -1;
        }
    }
    if (modifier == DRM_FORMAT_MOD_LINEAR || modifier == DRM_FORMAT_MOD_INVALID) {
        switch (fmt) {
            case FOURCC('N', 'V', '1', '2'):
            case FOURCC('N', 'V', '2', '1'):
            case FOURCC('N', 'V', '1', '6'):
            case FOURCC('N', 'V', '6', '1'):
            case FOURCC('P', '0', '1', '0'):
                return 2;
            case FOURCC('Y', 'U', '1', '2'):
            case FOURCC('Y', 'V', '1', '2'):
            case FOURCC('Y', 'U', '2', '4'):
            case FOURCC('Y', 'V', '2', '4'):
                return 3;
            default:
                return 1;
        }
    }
    return -1;
}

/*
 * libGFX_hisi's gbm_bo_create_with_modifiers() / gbm_surface_create_with_modifiers()
 * returns a broken 2-plane stride=0 BO when DRM_FORMAT_MOD_INVALID appears ahead of
 * DRM_FORMAT_MOD_LINEAR. Strip DRM_FORMAT_MOD_INVALID whenever any real modifier
 * (including DRM_FORMAT_MOD_LINEAR) is present.
 */
static const uint64_t *sanitize_hisi_modifiers(const uint64_t *modifiers, unsigned int count,
                                               uint64_t *scratch, unsigned int scratch_cap,
                                               unsigned int *out_count) {
    *out_count = count;
    if (!modifiers || count == 0 || count > scratch_cap) return modifiers;
    unsigned int n = 0;
    int saw_invalid = 0;
    for (unsigned int i = 0; i < count; i++) {
        if (modifiers[i] == DRM_FORMAT_MOD_INVALID) {
            saw_invalid = 1;
        } else {
            scratch[n++] = modifiers[i];
        }
    }
    if (saw_invalid && n > 0) {
        *out_count = n;
        return scratch;
    }
    return modifiers;
}

static struct gbm_bo *m_bo_create(struct gbm_device *gbm, uint32_t width, uint32_t height,
                                  uint32_t format, uint32_t usage,
                                  const uint64_t *modifiers, const unsigned int count) {
    struct maleoon_gbm_device *d = (struct maleoon_gbm_device *)gbm;
    if (!d || !d->hisi_dev) return NULL;
    const struct hisi_gbm_api *api = gbm_api();
    uint32_t fmt = normalize_fmt(format);
    void *hbo = NULL;

    if (!modifiers || count == 0 || (count == 1 && modifiers[0] == DRM_FORMAT_MOD_INVALID)) {
        hbo = call_hisi_bo_create(d->hisi_dev, width, height, fmt, usage);
    } else {
        uint64_t clean_mods[32];
        unsigned int clean_count = count;
        const uint64_t *use_mods = sanitize_hisi_modifiers(modifiers, count, clean_mods, 32, &clean_count);
        if (api->gbm_bo_create_with_modifiers) {
            hbo = api->gbm_bo_create_with_modifiers(d->hisi_dev, width, height, fmt, use_mods, clean_count);
        }
        if (!hbo) hbo = call_hisi_bo_create(d->hisi_dev, width, height, fmt, usage);
    }
    if (!hbo) return NULL;
    struct maleoon_gbm_bo *w = wrap_hisi_bo(gbm, hbo, 0, fmt);
    if (!w) {
        if (api->gbm_bo_destroy) api->gbm_bo_destroy(hbo);
        return NULL;
    }
    return &w->base;
}

static struct gbm_bo *m_bo_import(struct gbm_device *gbm, uint32_t type, void *buffer, uint32_t usage) {
    struct maleoon_gbm_device *d = (struct maleoon_gbm_device *)gbm;
    const struct hisi_gbm_api *api = gbm_api();
    if (!d || !d->hisi_dev || !api->gbm_bo_import || !buffer) return NULL;
    void *hbo = NULL;
    uint32_t req_fmt = 0;

    /*
     * libGFX_hisi's gbm_bo_import(GBM_BO_IMPORT_FD_MODIFIER) explicitly rejects
     * modifier == 0 ("modifier is 0" -> NULL), breaking Chromium/Electron Ozone
     * Wayland (e.g. Antigravity / VS Code) when importing linear DMA-BUFs.
     * Its GBM_BO_IMPORT_FD path handles single-plane linear buffers cleanly.
     */
    if (type == GBM_BO_IMPORT_FD_MODIFIER) {
        const struct maleoon_gbm_import_fd_modifier_data *md =
            (const struct maleoon_gbm_import_fd_modifier_data *)buffer;
        req_fmt = normalize_fmt(md->format);
        if (md->num_fds == 1 && md->offsets[0] == 0 &&
            (md->modifier == DRM_FORMAT_MOD_LINEAR || md->modifier == DRM_FORMAT_MOD_INVALID)) {
            struct maleoon_gbm_import_fd_data fd_data;
            fd_data.fd = md->fds[0];
            fd_data.width = md->width;
            fd_data.height = md->height;
            fd_data.stride = (uint32_t)md->strides[0];
            fd_data.format = req_fmt;
            hbo = api->gbm_bo_import(d->hisi_dev, GBM_BO_IMPORT_FD, &fd_data, usage);
            if (maleoon_debug_enabled()) {
                fprintf(stderr, "[GBM-MALEOON] bo_import FD_MODIFIER(mod=0x%llx) -> FD fallback %dx%d fmt=0x%x stride=%u -> %p\n",
                        (unsigned long long)md->modifier, fd_data.width, fd_data.height,
                        fd_data.format, fd_data.stride, hbo);
            }
        }
    } else if (type == GBM_BO_IMPORT_FD) {
        struct maleoon_gbm_import_fd_data fd_data = *(const struct maleoon_gbm_import_fd_data *)buffer;
        req_fmt = normalize_fmt(fd_data.format);
        fd_data.format = req_fmt;
        hbo = api->gbm_bo_import(d->hisi_dev, GBM_BO_IMPORT_FD, &fd_data, usage);
    }

    if (!hbo) {
        hbo = api->gbm_bo_import(d->hisi_dev, type, buffer, usage);
    }
    if (!hbo) return NULL;
    struct maleoon_gbm_bo *w = wrap_hisi_bo(gbm, hbo, 0, req_fmt);
    if (!w) {
        if (api->gbm_bo_destroy) api->gbm_bo_destroy(hbo);
        return NULL;
    }
    return &w->base;
}

static void *m_bo_map(struct gbm_bo *bo, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                      uint32_t flags, uint32_t *stride, void **map_data) {
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    const struct hisi_gbm_api *api = gbm_api();
    return (b && b->hisi_bo && api->gbm_bo_map)
               ? api->gbm_bo_map(b->hisi_bo, x, y, width, height, flags, stride, map_data)
               : NULL;
}

static void m_bo_unmap(struct gbm_bo *bo, void *map_data) {
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    const struct hisi_gbm_api *api = gbm_api();
    if (b && b->hisi_bo && api->gbm_bo_unmap) api->gbm_bo_unmap(b->hisi_bo, map_data);
}

static int m_bo_write(struct gbm_bo *bo, const void *buf, size_t count) {
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    const struct hisi_gbm_api *api = gbm_api();
    return (b && b->hisi_bo && api->gbm_bo_write) ? api->gbm_bo_write(b->hisi_bo, buf, count) : -1;
}

static int m_bo_get_fd(struct gbm_bo *bo) {
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    const struct hisi_gbm_api *api = gbm_api();
    return (b && b->hisi_bo && api->gbm_bo_get_fd) ? api->gbm_bo_get_fd(b->hisi_bo) : -1;
}

static int m_bo_get_planes(struct gbm_bo *bo) {
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    const struct hisi_gbm_api *api = gbm_api();
    return (b && b->hisi_bo && api->gbm_bo_get_plane_count) ? api->gbm_bo_get_plane_count(b->hisi_bo) : 1;
}

static union gbm_bo_handle m_bo_get_handle(struct gbm_bo *bo, int plane) {
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    const struct hisi_gbm_api *api = gbm_api();
    if (b && b->hisi_bo && api->gbm_bo_get_handle_for_plane) {
        return api->gbm_bo_get_handle_for_plane(b->hisi_bo, plane);
    }
    union gbm_bo_handle z;
    z.u64 = 0;
    return z;
}

static int m_bo_get_plane_fd(struct gbm_bo *bo, int plane) {
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    if (!b || !b->hisi_bo || plane < 0) return -1;
    if (plane == 0) {
        int fd = m_bo_get_fd(bo);
        if (fd >= 0) return fd;
    }
    const struct hisi_gbm_api *api = gbm_api();
    if (api->drmPrimeHandleToFD && bo->gbm) {
        int drm_fd = bo->gbm->v0.fd;
        uint32_t handle = m_bo_get_handle(bo, plane).u32;
        int prime_fd = -1;
        if (drm_fd >= 0 && handle != 0 &&
            api->drmPrimeHandleToFD(drm_fd, handle, DRM_CLOEXEC | DRM_RDWR, &prime_fd) == 0) {
            return prime_fd;
        }
    }
    return -1;
}

static uint32_t m_bo_get_stride(struct gbm_bo *bo, int plane) {
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    const struct hisi_gbm_api *api = gbm_api();
    if (b && b->hisi_bo && api->gbm_bo_get_stride_for_plane) {
        return api->gbm_bo_get_stride_for_plane(b->hisi_bo, plane);
    }
    return (plane == 0 && bo) ? bo->v0.stride : 0;
}

static uint32_t m_bo_get_offset(struct gbm_bo *bo, int plane) {
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    const struct hisi_gbm_api *api = gbm_api();
    return (b && b->hisi_bo && api->gbm_bo_get_offset) ? api->gbm_bo_get_offset(b->hisi_bo, plane) : 0;
}

static uint64_t m_bo_get_modifier(struct gbm_bo *bo) {
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    const struct hisi_gbm_api *api = gbm_api();
    return (b && b->hisi_bo && api->gbm_bo_get_modifier)
               ? api->gbm_bo_get_modifier(b->hisi_bo)
               : DRM_FORMAT_MOD_INVALID;
}

static void m_bo_destroy(struct gbm_bo *bo) {
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    if (!b) return;
    const struct hisi_gbm_api *api = gbm_api();
    if (b->hisi_bo && api->gbm_bo_destroy && !b->owned_by_surface) {
        api->gbm_bo_destroy(b->hisi_bo);
    }
    b->magic = 0;
    free(b);
}

static struct gbm_surface *m_surface_create(struct gbm_device *gbm, uint32_t width, uint32_t height,
                                            uint32_t format, uint32_t flags,
                                            const uint64_t *modifiers, const unsigned count) {
    struct maleoon_gbm_device *d = (struct maleoon_gbm_device *)gbm;
    if (!d || !d->hisi_dev) return NULL;
    const struct hisi_gbm_api *api = gbm_api();
    uint32_t fmt = normalize_fmt(format);

    void *hs = NULL;
    if (modifiers && count > 0 && !(count == 1 && modifiers[0] == DRM_FORMAT_MOD_INVALID) &&
        api->gbm_surface_create_with_modifiers) {
        uint64_t clean_mods[32];
        unsigned int clean_count = count;
        const uint64_t *use_mods = sanitize_hisi_modifiers(modifiers, count, clean_mods, 32, &clean_count);
        hs = api->gbm_surface_create_with_modifiers(d->hisi_dev, width, height, fmt, use_mods, clean_count);
    }
    if (!hs && api->gbm_surface_create) {
        hs = api->gbm_surface_create(d->hisi_dev, width, height, fmt, flags);
        if (!hs && (flags & GBM_BO_USE_LINEAR)) {
            hs = api->gbm_surface_create(d->hisi_dev, width, height, fmt, flags & ~GBM_BO_USE_LINEAR);
        }
    }
    if (!hs) return NULL;

    struct maleoon_gbm_surface *s = calloc(1, sizeof(*s));
    if (!s) {
        if (api->gbm_surface_destroy) api->gbm_surface_destroy(hs);
        return NULL;
    }
    s->base.gbm = gbm;
    s->base.v0.width = width;
    s->base.v0.height = height;
    s->base.v0.format = fmt;
    s->base.v0.flags = flags;
    s->magic = MALEOON_GBM_SURF_MAGIC;
    s->hisi_surf = hs;
    return &s->base;
}

static struct gbm_bo *m_surface_lock_front_buffer(struct gbm_surface *surf) {
    struct maleoon_gbm_surface *s = (struct maleoon_gbm_surface *)surf;
    const struct hisi_gbm_api *api = gbm_api();
    if (!s || !s->hisi_surf || !api->gbm_surface_lock_front_buffer) return NULL;
    void *hbo = api->gbm_surface_lock_front_buffer(s->hisi_surf);
    if (!hbo) return NULL;

    /*
     * On updated kirin9000c-hvgr-dkms, attach the active GPU CQ dma_fence to
     * the scanout BO's dma_resv (DMA_RESV_USAGE_WRITE) so DRM atomic commits
     * (drm_gem_plane_helper_prepare_fb) synchronize asynchronously in kernel.
     */
    if (maleoon_hvgr_sync_supported() && api->gbm_bo_get_fd) {
        int bfd = api->gbm_bo_get_fd(hbo);
        if (bfd >= 0) {
            maleoon_hvgr_attach_dmabuf_fence(bfd, 1);
            close(bfd);
        }
    }

    int free_slot = -1;
    for (int i = 0; i < MALEOON_GBM_SURF_MAX_BOS; i++) {
        if (s->cached_bos[i]) {
            if (s->cached_bos[i]->hisi_bo == hbo) {
                return &s->cached_bos[i]->base;
            }
        } else if (free_slot < 0) {
            free_slot = i;
        }
    }
    if (free_slot < 0) {
        if (maleoon_debug_enabled()) {
            fprintf(stderr, "[GBM-MALEOON] WARNING: surface cached_bos[%d] full, releasing front buffer\n",
                    MALEOON_GBM_SURF_MAX_BOS);
        }
        if (api->gbm_surface_release_buffer) api->gbm_surface_release_buffer(s->hisi_surf, hbo);
        return NULL;
    }
    struct maleoon_gbm_bo *w = wrap_hisi_bo(surf->gbm, hbo, 1, s->base.v0.format);
    if (!w) {
        if (api->gbm_surface_release_buffer) api->gbm_surface_release_buffer(s->hisi_surf, hbo);
        return NULL;
    }
    s->cached_bos[free_slot] = w;
    return &w->base;
}

static void m_surface_release_buffer(struct gbm_surface *surf, struct gbm_bo *bo) {
    struct maleoon_gbm_surface *s = (struct maleoon_gbm_surface *)surf;
    struct maleoon_gbm_bo *b = (struct maleoon_gbm_bo *)bo;
    const struct hisi_gbm_api *api = gbm_api();
    if (s && s->hisi_surf && b && b->hisi_bo && api->gbm_surface_release_buffer) {
        api->gbm_surface_release_buffer(s->hisi_surf, b->hisi_bo);
    }
}

static int m_surface_has_free_buffers(struct gbm_surface *surf) {
    struct maleoon_gbm_surface *s = (struct maleoon_gbm_surface *)surf;
    const struct hisi_gbm_api *api = gbm_api();
    return (s && s->hisi_surf && api->gbm_surface_has_free_buffers)
               ? api->gbm_surface_has_free_buffers(s->hisi_surf)
               : 0;
}

static void m_surface_destroy(struct gbm_surface *surf) {
    struct maleoon_gbm_surface *s = (struct maleoon_gbm_surface *)surf;
    if (!s) return;
    for (int i = 0; i < MALEOON_GBM_SURF_MAX_BOS; i++) {
        struct maleoon_gbm_bo *b = s->cached_bos[i];
        if (b) {
            if (b->base.v0.destroy_user_data) {
                b->base.v0.destroy_user_data(&b->base, b->base.v0.user_data);
            }
            b->magic = 0;
            free(b);
            s->cached_bos[i] = NULL;
        }
    }
    const struct hisi_gbm_api *api = gbm_api();
    if (s->hisi_surf && api->gbm_surface_destroy) api->gbm_surface_destroy(s->hisi_surf);
    s->magic = 0;
    free(s);
}

static struct gbm_device *m_create_device(int fd, uint32_t gbm_backend_version) {
    if (maleoon_is_xserver_process()) {
        if (maleoon_debug_enabled()) {
            fprintf(stderr, "[GBM-MALEOON] Skipping X server process (%s); deferring to Mesa\n",
                    program_invocation_short_name ? program_invocation_short_name : "?");
        }
        return NULL;
    }
    if (!maleoon_has_hvgr_rw()) return NULL;
    const struct hisi_gbm_api *api = gbm_api();
    if (!api->gbm_create_device) return NULL;

    void *hdev = api->gbm_create_device(fd);
    if (!hdev) return NULL;

    struct maleoon_gbm_device *d = calloc(1, sizeof(*d));
    if (!d) {
        if (api->gbm_device_destroy) api->gbm_device_destroy(hdev);
        return NULL;
    }

    d->base.v0.backend_version = gbm_backend_version;
    d->base.v0.fd = fd;
    d->base.v0.name = MALEOON_GBM_BACKEND_NAME;
    d->base.v0.destroy = m_destroy;
    d->base.v0.is_format_supported = m_is_format_supported;
    d->base.v0.get_format_modifier_plane_count = m_get_format_modifier_plane_count;
    d->base.v0.bo_create = m_bo_create;
    d->base.v0.bo_import = m_bo_import;
    d->base.v0.bo_map = m_bo_map;
    d->base.v0.bo_unmap = m_bo_unmap;
    d->base.v0.bo_write = m_bo_write;
    d->base.v0.bo_get_fd = m_bo_get_fd;
    d->base.v0.bo_get_planes = m_bo_get_planes;
    d->base.v0.bo_get_handle = m_bo_get_handle;
    d->base.v0.bo_get_plane_fd = m_bo_get_plane_fd;
    d->base.v0.bo_get_stride = m_bo_get_stride;
    d->base.v0.bo_get_offset = m_bo_get_offset;
    d->base.v0.bo_get_modifier = m_bo_get_modifier;
    d->base.v0.bo_destroy = m_bo_destroy;
    d->base.v0.surface_create = m_surface_create;
    d->base.v0.surface_lock_front_buffer = m_surface_lock_front_buffer;
    d->base.v0.surface_release_buffer = m_surface_release_buffer;
    d->base.v0.surface_has_free_buffers = m_surface_has_free_buffers;
    d->base.v0.surface_destroy = m_surface_destroy;
    d->magic = MALEOON_GBM_DEV_MAGIC;
    d->hisi_dev = hdev;

    if (maleoon_debug_enabled()) {
        fprintf(stderr, "[GBM-MALEOON] create_device(fd=%d abi=%u) -> %p (hisi=%p)\n",
                fd, gbm_backend_version, (void *)d, hdev);
    }
    return &d->base;
}

static const struct gbm_backend maleoon_gbm_backend = {
    .v0 = {
        .backend_version = MALEOON_GBM_BACKEND_ABI_VERSION,
        .backend_name = MALEOON_GBM_BACKEND_NAME,
        .create_device = m_create_device,
    },
};

__attribute__((visibility("default")))
const struct gbm_backend *gbmint_get_backend(const struct gbm_core *gbm_core) {
    g_core = gbm_core;
    return &maleoon_gbm_backend;
}
