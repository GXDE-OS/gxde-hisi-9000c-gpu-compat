/*
 * MIT License — maleoon910-wayland-compat
 *
 * Mesa GBM Backend ABI v1 layout (compatible with upstream Mesa gbm_backend_abi.h)
 * and Maleoon 910 wrapper structures shared between hisi-dpu_gbm.so and
 * libEGL_maleoon910.so.0.
 */
#ifndef MALEOON_GBM_ABI_H
#define MALEOON_GBM_ABI_H

#include <stddef.h>
#include <stdint.h>

#define MALEOON_GBM_BACKEND_ABI_VERSION 1
#define MALEOON_GBM_BACKEND_NAME        "hisi-dpu"

#define MALEOON_GBM_DEV_MAGIC           0x4D4C4E47424D4431ULL
#define MALEOON_GBM_BO_MAGIC            0x4D4C4E47424D4231ULL
#define MALEOON_GBM_SURF_MAGIC          0x4D4C4E47424D5331ULL

struct gbm_device;
struct gbm_bo;
struct gbm_surface;
struct gbm_backend_desc;

union gbm_bo_handle {
    void *ptr;
    int32_t s32;
    uint32_t u32;
    int64_t s64;
    uint64_t u64;
};

struct gbm_device_v0 {
    const struct gbm_backend_desc *backend_desc;
    uint32_t backend_version;
    int fd;
    const char *name;

    void (*destroy)(struct gbm_device *gbm);
    int (*is_format_supported)(struct gbm_device *gbm, uint32_t format, uint32_t usage);
    int (*get_format_modifier_plane_count)(struct gbm_device *device, uint32_t format, uint64_t modifier);
    struct gbm_bo *(*bo_create)(struct gbm_device *gbm, uint32_t width, uint32_t height,
                                uint32_t format, uint32_t usage,
                                const uint64_t *modifiers, const unsigned int count);
    struct gbm_bo *(*bo_import)(struct gbm_device *gbm, uint32_t type, void *buffer, uint32_t usage);
    void *(*bo_map)(struct gbm_bo *bo, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                    uint32_t flags, uint32_t *stride, void **map_data);
    void (*bo_unmap)(struct gbm_bo *bo, void *map_data);
    int (*bo_write)(struct gbm_bo *bo, const void *buf, size_t data);
    int (*bo_get_fd)(struct gbm_bo *bo);
    int (*bo_get_planes)(struct gbm_bo *bo);
    union gbm_bo_handle (*bo_get_handle)(struct gbm_bo *bo, int plane);
    int (*bo_get_plane_fd)(struct gbm_bo *bo, int plane);
    uint32_t (*bo_get_stride)(struct gbm_bo *bo, int plane);
    uint32_t (*bo_get_offset)(struct gbm_bo *bo, int plane);
    uint64_t (*bo_get_modifier)(struct gbm_bo *bo);
    void (*bo_destroy)(struct gbm_bo *bo);
    struct gbm_surface *(*surface_create)(struct gbm_device *gbm, uint32_t width, uint32_t height,
                                          uint32_t format, uint32_t flags,
                                          const uint64_t *modifiers, const unsigned count);
    struct gbm_bo *(*surface_lock_front_buffer)(struct gbm_surface *surface);
    void (*surface_release_buffer)(struct gbm_surface *surface, struct gbm_bo *bo);
    int (*surface_has_free_buffers)(struct gbm_surface *surface);
    void (*surface_destroy)(struct gbm_surface *surface);
};

struct gbm_device {
    struct gbm_device *(*dummy)(int);
    struct gbm_device_v0 v0;
};

struct gbm_bo_v0 {
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    uint32_t format;
    union gbm_bo_handle handle;
    void *user_data;
    void (*destroy_user_data)(struct gbm_bo *, void *);
};

struct gbm_bo {
    struct gbm_device *gbm;
    struct gbm_bo_v0 v0;
};

struct gbm_surface_v0 {
    uint32_t width;
    uint32_t height;
    uint32_t format;
    uint32_t flags;
    struct {
        uint64_t *modifiers;
        unsigned count;
    };
};

struct gbm_surface {
    struct gbm_device *gbm;
    struct gbm_surface_v0 v0;
};

struct gbm_backend_v0 {
    uint32_t backend_version;
    const char *backend_name;
    struct gbm_device *(*create_device)(int fd, uint32_t gbm_backend_version);
};

struct gbm_backend {
    struct gbm_backend_v0 v0;
};

struct gbm_core_v0 {
    uint32_t core_version;
    uint32_t (*format_canonicalize)(uint32_t gbm_format);
};

struct gbm_core {
    struct gbm_core_v0 v0;
};

struct maleoon_gbm_device {
    struct gbm_device base;
    uint64_t magic;
    void *hisi_dev;
};

struct maleoon_gbm_bo {
    struct gbm_bo base;
    uint64_t magic;
    void *hisi_bo;
    int owned_by_surface;
};

#define MALEOON_GBM_SURF_MAX_BOS 16
struct maleoon_gbm_surface {
    struct gbm_surface base;
    uint64_t magic;
    void *hisi_surf;
    struct maleoon_gbm_bo *cached_bos[MALEOON_GBM_SURF_MAX_BOS];
};

#endif
