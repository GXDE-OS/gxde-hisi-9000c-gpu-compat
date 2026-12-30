/*
 * MIT License — maleoon910-wayland-compat
 *
 * Thin Vulkan ICD loader trampoline (libvulkan_maleoon910.so).
 *
 * The Khronos Vulkan loader calls dlopen() without RTLD_DEEPBIND. Loading
 * Huawei's patched libhvgr.so via RTLD_LOCAL | RTLD_DEEPBIND here guarantees
 * that libhvgr.so resolves its own DT_NEEDED shims (libm_drm.so for Flatpak
 * /dev/dri/hvgr0 fallback & drmOpen, libmaleoon_wl_cli.so.0 for Wayland WSI)
 * ahead of the host process's global symbol scope, with zero LD_PRELOAD.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>

#include "maleoon_proc.h"

#ifndef MALEOON_DIR
#define MALEOON_DIR "/usr/lib64/maleoon910"
#endif

typedef int32_t VkResult;
typedef void (*PFN_vkVoidFunction)(void);

struct hvgr_vk_api {
    VkResult (*negotiate)(uint32_t *);
    PFN_vkVoidFunction (*get_inst_proc)(void *, const char *);
    PFN_vkVoidFunction (*get_pdev_proc)(void *, const char *);
};

static struct hvgr_vk_api g_vk_api;
static pthread_once_t g_vk_once = PTHREAD_ONCE_INIT;

static void init_hvgr_vk_once(void) {
    if (!maleoon_has_hvgr()) return;
    (void)dlopen("libstdc++.so.6", RTLD_LAZY | RTLD_LOCAL | RTLD_NODELETE);

    void *h = dlopen(MALEOON_DIR "/libhvgr.so",
                     RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND | RTLD_NODELETE);
    if (!h) {
        h = dlopen("libhvgr.so",
                   RTLD_NOW | RTLD_LOCAL | RTLD_DEEPBIND | RTLD_NODELETE);
    }
    if (!h) {
        if (maleoon_debug_enabled()) {
            fprintf(stderr, "[VK-MALEOON] dlopen libhvgr.so failed: %s\n", dlerror());
        }
        return;
    }

    *(void **)(&g_vk_api.negotiate) = dlsym(h, "vk_icdNegotiateLoaderICDInterfaceVersion");
    *(void **)(&g_vk_api.get_inst_proc) = dlsym(h, "vk_icdGetInstanceProcAddr");
    *(void **)(&g_vk_api.get_pdev_proc) = dlsym(h, "vk_icdGetPhysicalDeviceProcAddr");
}

static inline const struct hvgr_vk_api *hvgr_vk_api(void) {
    pthread_once(&g_vk_once, init_hvgr_vk_once);
    return &g_vk_api;
}

__attribute__((visibility("default")))
VkResult vk_icdNegotiateLoaderICDInterfaceVersion(uint32_t *pSupportedVersion) {
    const struct hvgr_vk_api *api = hvgr_vk_api();
    if (!api->negotiate) return -7 /* VK_ERROR_INCOMPATIBLE_DRIVER */;
    return api->negotiate(pSupportedVersion);
}

__attribute__((visibility("default")))
PFN_vkVoidFunction vk_icdGetInstanceProcAddr(void *instance, const char *pName) {
    const struct hvgr_vk_api *api = hvgr_vk_api();
    if (!api->get_inst_proc) return NULL;
    return api->get_inst_proc(instance, pName);
}

__attribute__((visibility("default")))
PFN_vkVoidFunction vk_icdGetPhysicalDeviceProcAddr(void *instance, const char *pName) {
    const struct hvgr_vk_api *api = hvgr_vk_api();
    if (!api->get_pdev_proc) return NULL;
    return api->get_pdev_proc(instance, pName);
}
