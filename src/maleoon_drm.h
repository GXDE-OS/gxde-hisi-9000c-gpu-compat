/*
 * MIT License — maleoon910-wayland-compat
 *
 * Dynamic Huawei hisi/kirin DRM device discovery & driver identification.
 * Shared by libEGL_maleoon910.so.0, libmaleoon_wl_bridge.so,
 * libmaleoon_kwin_drm_shim.so, and maleoon910-kwin-margin.
 *
 * Avoids hardcoding /dev/dri/card0 or /dev/dri/renderD128 so secondary GPUs,
 * USB display adapters (evdi/DisplayLink), or vkms probing ahead of hisi-dpu
 * never break Maleoon 910 device discovery.
 */
#ifndef MALEOON_DRM_H
#define MALEOON_DRM_H

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* Stable Linux kernel UAPI layout (<drm/drm.h>) to avoid libdrm-devel build dep. */
struct maleoon_drm_version {
    int version_major;
    int version_minor;
    int version_patchlevel;
    size_t name_len;
    char *name;
    size_t date_len;
    char *date;
    size_t desc_len;
    char *desc;
};

#define MALEOON_DRM_IOCTL_VERSION _IOWR('d', 0x00, struct maleoon_drm_version)

static inline int maleoon_is_hisi_drm_fd(int fd, char *drv_out, size_t drv_out_size) {
    if (fd < 0) return 0;
    int saved_errno = errno;

    char name[32];
    memset(name, 0, sizeof(name));

    struct maleoon_drm_version ver;
    memset(&ver, 0, sizeof(ver));
    ver.name_len = sizeof(name) - 1;
    ver.name = name;

    int rc = ioctl(fd, MALEOON_DRM_IOCTL_VERSION, &ver);
    errno = saved_errno;
    if (rc != 0) return 0;

    name[sizeof(name) - 1] = '\0';
    if (drv_out && drv_out_size > 0) {
        snprintf(drv_out, drv_out_size, "%s", name);
    }
    return (strncmp(name, "hisi", 4) == 0 || strncmp(name, "kirin", 5) == 0);
}

static inline int maleoon_find_hisi_drm_node(const char *prefix, int start, int count,
                                             char *out, size_t out_size) {
    for (int i = 0; i < count; i++) {
        char path[64];
        snprintf(path, sizeof(path), "%s%d", prefix, start + i);
        int fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        int match = maleoon_is_hisi_drm_fd(fd, NULL, 0);
        close(fd);
        if (match) {
            snprintf(out, out_size, "%s", path);
            return 1;
        }
    }
    return 0;
}

static char g_maleoon_drm_card[64] = "/dev/dri/card0";
static char g_maleoon_drm_render[64] = "/dev/dri/renderD128";
static pthread_once_t g_maleoon_drm_once = PTHREAD_ONCE_INIT;

static void maleoon_drm_discover_once(void) {
    maleoon_find_hisi_drm_node("/dev/dri/card", 0, 16,
                               g_maleoon_drm_card, sizeof(g_maleoon_drm_card));
    maleoon_find_hisi_drm_node("/dev/dri/renderD", 128, 16,
                               g_maleoon_drm_render, sizeof(g_maleoon_drm_render));
}

static inline const char *maleoon_hisi_card_node(void) {
    pthread_once(&g_maleoon_drm_once, maleoon_drm_discover_once);
    return g_maleoon_drm_card;
}

static inline const char *maleoon_hisi_render_node(void) {
    pthread_once(&g_maleoon_drm_once, maleoon_drm_discover_once);
    return g_maleoon_drm_render;
}

#endif
