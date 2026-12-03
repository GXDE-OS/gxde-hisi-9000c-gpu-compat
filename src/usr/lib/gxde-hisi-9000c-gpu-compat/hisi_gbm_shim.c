/*
 * hisi_gbm_shim.c — LD_PRELOAD shim filling the gaps in hisi libGFX_hisi
 * for wlcom/gxde-wlcom + Xwayland + Qt/GLES clients on the live desktop:
 *
 *   gbm_bo_create_with_modifiers2  (Xwayland/glamor needs)
 *   gbm_bo_create_with_modifiers   (hisi modifier-list quirk workaround)
 *   gbm_bo_get_fd_for_plane        (Xwayland/glamor needs)
 *   eglGetPlatformDisplay          (Qt5 wayland-egl plugin links this;
 *                                   hisi only exposes eglGetPlatformDisplayEXT
 *                                   via eglGetProcAddress)
 *   eglCreatePlatformWindowSurface /
 *   eglCreatePlatformPixmapSurface (EGL 1.5 entry points Qt6 wayland-egl links;
 *                                   forwarded to the EXT or old entry points)
 *   wl_proxy_ref / wl_proxy_unref /
 *   wl_proxy_get_refcount          (UOS libwayland extensions required by the
 *                                   BIND_NOW hisi libEGL; system 1.26 lacks them)
 *
 * Build: gcc -O2 -shared -fPIC -o libhisi_gbm_shim.so hisi_gbm_shim.c -ldl
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>

struct gbm_device;
struct gbm_bo;
struct wl_proxy;
struct wl_event_queue;

/* ------------------------------------------------------------------ */
/* Kirin 9000c (Maleoon 910) gbm quirk workaround.                     */
/*                                                                    */
/* libGFX_hisi 的 gbm_bo_create_with_modifiers() 在 modifier 列表中   */
/* DRM_FORMAT_MOD_INVALID 排在 DRM_FORMAT_MOD_LINEAR 之前时会"成功"    */
/* 返回一个损坏的双平面 BO（modifier=INVALID、stride=0，驱动同时打印  */
/* "Multiplane buffers not supported"），随后按平面导出 dmabuf 必然    */
/* 失败。LINEAR 排在最前则得到正常的单平面线性 BO。                    */
/* 只含 {INVALID} 的列表会被驱动直接拒绝；改写为 {LINEAR}，让调用方   */
/* （如 wlroots 的 GBM 分配器）直接拿到可用的 BO。                     */
/* 含真实 modifier 的列表保持原样，不干扰驱动的正常选择。             */
/* ------------------------------------------------------------------ */
#define SHIM_DRM_FORMAT_MOD_LINEAR  0ULL
#define SHIM_DRM_FORMAT_MOD_INVALID ((1ULL << 56) - 1)

static _Thread_local uint64_t hisi_fixed_mods[32];

static const uint64_t *hisi_fixup_modifier_list(const uint64_t *modifiers,
        uint32_t count, uint32_t width, uint32_t height, uint32_t *out_count)
{
    *out_count = count;
    if (!modifiers || count == 0 || count > 32) {
        return modifiers;
    }

    bool has_invalid = false, has_linear = false, has_real = false;
    for (uint32_t i = 0; i < count; i++) {
        if (modifiers[i] == SHIM_DRM_FORMAT_MOD_INVALID) {
            has_invalid = true;
        } else if (modifiers[i] == SHIM_DRM_FORMAT_MOD_LINEAR) {
            has_linear = true;
        } else {
            has_real = true;
        }
    }

    if (has_real) {
        /* 有真实 modifier，保持原样 */
        return modifiers;
    }
    if (!has_linear) {
        if (count == 1 && has_invalid && !(width == 1 && height == 1)) {
            /* 仅 {INVALID}：hisi 会拒绝，改写为 {LINEAR}。
             * 例外：Chromium/Electron 的 GPU 进程用 1x1 缓冲做
             * dmabuf 探针。若把探针改写成 {LINEAR}，驱动会造出一个
             * modifier=0 的 BO，随后 gbm_bo_import(FD_MODIFIER,
             * modifier=0) 永远失败，GPU 进程无限重试并刷屏
             * "modifier is 0"（clash-party 不加 --disable-gpu 打不开
             * 的根因）。1x1 探针必须保持失败，让 Chromium 走软件/
             * 回退路径。 */
            hisi_fixed_mods[0] = SHIM_DRM_FORMAT_MOD_LINEAR;
            *out_count = 1;
            return hisi_fixed_mods;
        }
        return modifiers;
    }

    /* LINEAR 提前、INVALID 殿后 */
    uint32_t n = 0;
    if (has_linear) {
        hisi_fixed_mods[n++] = SHIM_DRM_FORMAT_MOD_LINEAR;
    }
    if (has_invalid) {
        hisi_fixed_mods[n++] = SHIM_DRM_FORMAT_MOD_INVALID;
    }
    *out_count = n;
    return hisi_fixed_mods;
}

struct gbm_bo *gbm_bo_create_with_modifiers(struct gbm_device *dev,
        uint32_t width, uint32_t height, uint32_t format,
        const uint64_t *modifiers, uint32_t count)
{
    static struct gbm_bo *(*real_fn)(struct gbm_device *, uint32_t, uint32_t,
        uint32_t, const uint64_t *, uint32_t);
    if (!real_fn)
        real_fn = (void *)dlsym(RTLD_NEXT, "gbm_bo_create_with_modifiers");
    if (!real_fn) {
        errno = ENOSYS;
        return NULL;
    }

    uint32_t fixed_count = 0;
    const uint64_t *fixed =
        hisi_fixup_modifier_list(modifiers, count, width, height, &fixed_count);
    return real_fn(dev, width, height, format, fixed, fixed_count);
}

struct gbm_bo *gbm_bo_create_with_modifiers2(struct gbm_device *dev,
        uint32_t width, uint32_t height, uint32_t format, uint32_t flags,
        const uint64_t *modifiers, uint32_t count)
{
    static struct gbm_bo *(*real_fn)(struct gbm_device *, uint32_t, uint32_t,
        uint32_t, const uint64_t *, uint32_t);
    if (!real_fn)
        real_fn = (void *)dlsym(RTLD_NEXT, "gbm_bo_create_with_modifiers");
    if (!real_fn) {
        errno = ENOSYS;
        return NULL;
    }

    uint32_t fixed_count = 0;
    const uint64_t *fixed =
        hisi_fixup_modifier_list(modifiers, count, width, height, &fixed_count);
    /* flags (GBM_BO_CREATE_*) unused by hisi path; forward the rest */
    return real_fn(dev, width, height, format, fixed, fixed_count);
}

int gbm_bo_get_fd_for_plane(struct gbm_bo *bo, int plane)
{
    static int (*real_fn)(struct gbm_bo *);
    if (!real_fn)
        real_fn = (void *)dlsym(RTLD_NEXT, "gbm_bo_get_fd");
    if (!real_fn) {
        errno = ENOSYS;
        return -1;
    }
    if (plane != 0) {
        errno = EINVAL;
        return -1;
    }
    return real_fn(bo);
}

/* ------------------------------------------------------------------ */
/* EGL: provide the standard eglGetPlatformDisplay entry point that   */
/* Qt5's wayland-graphics-integration-client plugin links directly.   */
/* hisi libGFX_hisi only ships eglGetPlatformDisplayEXT (resolvable   */
/* through eglGetProcAddress), so forward the standard name to it.    */
/* ------------------------------------------------------------------ */
typedef intptr_t EGLAttrib;
typedef void *EGLDisplay;
typedef int EGLenum;

EGLDisplay eglGetPlatformDisplay(EGLenum platform, void *native_display,
                                 const EGLAttrib *attrib_list)
{
    static EGLDisplay (*real_fn)(EGLenum, void *, const EGLAttrib *);
    if (!real_fn) {
        void *(*gpa)(const char *) = (void *)dlsym(RTLD_NEXT, "eglGetProcAddress");
        if (gpa)
            real_fn = (EGLDisplay (*)(EGLenum, void *, const EGLAttrib *))
                      gpa("eglGetPlatformDisplayEXT");
    }
    if (!real_fn) {
        errno = ENOSYS;
        return NULL;
    }
    return real_fn(platform, native_display, attrib_list);
}

/* ------------------------------------------------------------------ */
/* EGL 1.5 API 缺失补丁: eglCreatePlatformWindowSurface /              */
/* eglCreatePlatformPixmapSurface.                                    */
/*                                                                     */
/* hisi 是 EGL 1.4，只导出旧的 eglCreateWindowSurface /                */
/* eglCreatePixmapSurface，以及经 eglGetProcAddress 才能取到的        */
/* eglCreatePlatform*SurfaceEXT。Qt 6.8 的 wayland-egl 客户端集成     */
/* （libQt6WaylandEglClientHwIntegration）直接链接标准 EGL 1.5 名字， */
/* 缺符号时 Qt 报 "Failed to load client buffer integration:          */
/* wayland-egl"，Qt Quick 退回软件渲染——GXDM 登录界面、所有 Qt 应用   */
/* 都会变成 llvmpipe。这里优先转发 EXT，EXT 也没有时把 EGLAttrib      */
/* 列表降级成 EGLint 列表调用旧接口。                                 */
/* ------------------------------------------------------------------ */
typedef void *EGLSurface;
typedef void *EGLConfig;
typedef int32_t EGLint;

#define SHIM_EGL_NONE 0x3038

static EGLSurface shim_legacy_surface(EGLDisplay dpy, EGLConfig config,
                                      void *native_surface,
                                      const EGLAttrib *attrib_list, bool pixmap)
{
    static EGLSurface (*window_fn)(EGLDisplay, EGLConfig, void *, const EGLint *);
    static EGLSurface (*pixmap_fn)(EGLDisplay, EGLConfig, void *, const EGLint *);
    EGLSurface (*legacy_fn)(EGLDisplay, EGLConfig, void *, const EGLint *) = NULL;

    if (pixmap) {
        if (!pixmap_fn)
            pixmap_fn = (void *)dlsym(RTLD_NEXT, "eglCreatePixmapSurface");
        legacy_fn = pixmap_fn;
    } else {
        if (!window_fn)
            window_fn = (void *)dlsym(RTLD_NEXT, "eglCreateWindowSurface");
        legacy_fn = window_fn;
    }
    if (!legacy_fn) {
        errno = ENOSYS;
        return NULL;
    }
    if (!attrib_list)
        return legacy_fn(dpy, config, native_surface, NULL);

    /* EGLAttrib is intptr_t, the legacy entry points take EGLint pairs. */
    EGLint attrs[32];
    size_t i = 0;
    for (; i + 1 < sizeof(attrs) / sizeof(attrs[0]); i += 2) {
        if (attrib_list[i] == SHIM_EGL_NONE) {
            attrs[i] = SHIM_EGL_NONE;
            break;
        }
        attrs[i] = (EGLint)attrib_list[i];
        attrs[i + 1] = (EGLint)attrib_list[i + 1];
    }
    return legacy_fn(dpy, config, native_surface, attrs);
}

EGLSurface eglCreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig config,
                                          void *native_window,
                                          const EGLAttrib *attrib_list)
{
    static EGLSurface (*ext_fn)(EGLDisplay, EGLConfig, void *, const EGLAttrib *);
    if (!ext_fn) {
        void *(*gpa)(const char *) = (void *)dlsym(RTLD_NEXT, "eglGetProcAddress");
        if (gpa)
            ext_fn = (EGLSurface (*)(EGLDisplay, EGLConfig, void *, const EGLAttrib *))
                     gpa("eglCreatePlatformWindowSurfaceEXT");
    }
    if (ext_fn)
        return ext_fn(dpy, config, native_window, attrib_list);
    return shim_legacy_surface(dpy, config, native_window, attrib_list, false);
}

EGLSurface eglCreatePlatformPixmapSurface(EGLDisplay dpy, EGLConfig config,
                                          void *native_pixmap,
                                          const EGLAttrib *attrib_list)
{
    static EGLSurface (*ext_fn)(EGLDisplay, EGLConfig, void *, const EGLAttrib *);
    if (!ext_fn) {
        void *(*gpa)(const char *) = (void *)dlsym(RTLD_NEXT, "eglGetProcAddress");
        if (gpa)
            ext_fn = (EGLSurface (*)(EGLDisplay, EGLConfig, void *, const EGLAttrib *))
                     gpa("eglCreatePlatformPixmapSurfaceEXT");
    }
    if (ext_fn)
        return ext_fn(dpy, config, native_pixmap, attrib_list);
    return shim_legacy_surface(dpy, config, native_pixmap, attrib_list, true);
}

/* ------------------------------------------------------------------ */
/* 桌面 GL -> OpenGL ES 的 EGLConfig 兜底。                            */
/*                                                                     */
/* hisi 只支持 OpenGL ES，没有桌面 GL。Qt Quick / QtWebEngine 默认按   */
/* 桌面 GL 请求 EGLConfig（EGL_RENDERABLE_TYPE 含 EGL_OPENGL_BIT），   */
/* hisi 返回 0 个配置，随后窗口表面/QuickWidget 创建失败，应用表现为  */
/* 起不来或白屏。                                                      */
/*                                                                     */
/* 第一次 eglChooseConfig 没拿到配置时，若请求里包含 EGL_OPENGL_BIT，  */
/* 把它替换成 EGL_OPENGL_ES2_BIT 再试一次。真正支持桌面 GL 的驱动     */
/* （Mesa 等）第一次就有配置，不会进入这个重试，因此不影响 Mesa 应用。 */
/* ------------------------------------------------------------------ */
typedef unsigned int EGLBoolean;
#define SHIM_EGL_OPENGL_BIT 0x0008
#define SHIM_EGL_OPENGL_ES2_BIT 0x0004
#define SHIM_EGL_RENDERABLE_TYPE 0x3040

EGLBoolean eglChooseConfig(EGLDisplay dpy, const EGLint *attrib_list,
                           EGLConfig *configs, EGLint config_size,
                           EGLint *num_config)
{
    static EGLBoolean (*real_fn)(EGLDisplay, const EGLint *, EGLConfig *,
                                 EGLint, EGLint *);
    if (!real_fn)
        real_fn = (void *)dlsym(RTLD_NEXT, "eglChooseConfig");
    if (!real_fn) {
        errno = ENOSYS;
        return 0;
    }

    EGLBoolean ok = real_fn(dpy, attrib_list, configs, config_size, num_config);
    if ((ok && num_config && *num_config > 0) || !attrib_list)
        return ok;

    /* Retry with the ES2 renderable bit for hisi (no desktop GL). */
    EGLint patched[64];
    size_t i = 0, j = 0;
    bool rewrote = false;
    while (attrib_list[i] != SHIM_EGL_NONE && i + 1 < sizeof(patched) / sizeof(patched[0])) {
        EGLint attr = attrib_list[i];
        EGLint value = attrib_list[i + 1];
        if (attr == SHIM_EGL_RENDERABLE_TYPE && (value & SHIM_EGL_OPENGL_BIT)) {
            value = (value & ~SHIM_EGL_OPENGL_BIT) | SHIM_EGL_OPENGL_ES2_BIT;
            rewrote = true;
        }
        patched[j++] = attr;
        patched[j++] = value;
        i += 2;
    }
    patched[j++] = SHIM_EGL_NONE;
    if (!rewrote)
        return ok;

    return real_fn(dpy, patched, configs, config_size, num_config);
}

/* ------------------------------------------------------------------ */
/* UOS libwayland extensions used by libGFX_hisi (Maleoon 910).       */
/*                                                                    */
/* wl_proxy_ref / wl_proxy_unref / wl_proxy_get_refcount are UOS     */
/* patches (not upstream); system libwayland 1.26 has no such        */
/* symbols, but libGFX_hisi imports them.  The struct layout is the   */
/* same as UOS 1.21 / upstream 1.26 (flags@40, refcount@44), and the  */
/* semantics below match the UOS 1.21 binary.                        */
/* ------------------------------------------------------------------ */
struct uos_wl_proxy_layout {
    void *interface;
    void *implementation;
    uint32_t id;
    uint32_t pad;
    void *display;
    void *queue;
    uint32_t flags;
    int refcount;
};

void wl_proxy_ref(void *proxy)
{
    ((struct uos_wl_proxy_layout *)proxy)->refcount++;
}

int wl_proxy_get_refcount(void *proxy)
{
    return ((struct uos_wl_proxy_layout *)proxy)->refcount;
}

void wl_proxy_unref(void *proxy)
{
    struct uos_wl_proxy_layout *p = (struct uos_wl_proxy_layout *)proxy;

    if (p->refcount <= 0)
        abort();
    if (--p->refcount == 0) {
        if (p->flags & 2u) /* WL_PROXY_FLAG_DESTROYED */
            free(proxy);
        else
            abort();
    }
}
