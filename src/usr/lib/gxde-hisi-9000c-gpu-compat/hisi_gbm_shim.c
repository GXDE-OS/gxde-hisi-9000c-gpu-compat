/*
 * hisi_gbm_shim.c — LD_PRELOAD shim filling the gaps in hisi libGFX_hisi
 * (Maleoon 910 / Kirin 9000c) for the GXDE flakewm session.
 *
 * GBM:
 *   gbm_bo_create_with_modifiers2  (Mesa 21+ ABI, flags last)
 *   gbm_bo_create_with_modifiers   (hisi modifier-list quirk workaround)
 *   gbm_bo_get_fd_for_plane        (Xwayland/glamor needs)
 *   gbm_bo_get_bpp                 (Xtigervnc needs; Mesa table copy)
 *   gbm_format_get_name            (Mesa 17+ helper, pure fourcc formatting)
 *   gbm_device_get_format_modifier_plane_count
 *                                  (xdg-desktop-portal-gxde screencast needs)
 *
 * EGL:
 *   eglGetPlatformDisplay          (Qt5 wayland-egl links the core 1.5 name)
 *   eglCreatePlatformWindowSurface / eglCreatePlatformPixmapSurface
 *                                  (Qt6 wayland-egl links core 1.5 names)
 *   eglCreateImage / eglDestroyImage
 *                                  (Qt6 multimedia ffmpeg plugin links them)
 *   eglCreateSync / eglDestroySync / eglClientWaitSync / eglWaitSync /
 *   eglGetSyncAttrib               (EGL 1.5 core sync entry points, KHR
 *                                   backend; newer Qt/GTK/Chromium link them)
 *   eglChooseConfig                (desktop GL -> ES2 fallback + minimal cfg)
 *   eglCreateContext               (ES context fallback; rejects explicit
 *                                   desktop GL profile instead of faking it)
 *   eglGetProcAddress              (hands out the shims above to clients that
 *                                   resolve EGL 1.5 entry points via GPA)
 *   X11/XCB display rejection      (hisi is Wayland/GBM only; an X11 Display*
 *                                   must fail cleanly and let the app fall
 *                                   back to Mesa/GLX)
 *
 * Wayland:
 *   wl_proxy_ref / wl_proxy_unref / wl_proxy_get_refcount
 *                                  (UOS libwayland extensions required by the
 *                                   BIND_NOW hisi libEGL; system 1.26 lacks
 *                                   the exported symbols but has the same
 *                                   struct layout: flags@40 / refcount@44)
 *
 * Debug: set HISI_SHIM_DEBUG=1 to trace every fallback/rewrite (silent by
 * default). Logs are prefixed with "[hisi-shim]".
 *
 * Build: see the top-level Makefile (the shim is also built by debian/rules).
 *
 * Portions of the EGL compatibility logic (EGLAttrib -> EGLint conversion,
 * X11/XCB display detection, ES context retry) are adapted from
 * https://github.com/meanlint/maleoon910-wayland-compat (MIT License).
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <limits.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include <gbm.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>

struct wl_proxy;
struct wl_event_queue;

/* ------------------------------------------------------------------ */
/* Debug logging                                                      */
/*                                                                    */
/* HISI_SHIM_DEBUG=1 enables the trace.  Keep it silent by default:  */
/* the shim is preloaded into every GUI process, and the per-buffer   */
/* allocate path would otherwise flood stderr.                        */
/* ------------------------------------------------------------------ */
static int shim_debug_enabled(void)
{
    static int enabled = -1;

    if (enabled < 0)
        enabled = getenv("HISI_SHIM_DEBUG") != NULL;
    return enabled;
}

#define SHIM_DBG(...)                                                      \
    do {                                                                   \
        if (shim_debug_enabled()) {                                        \
            fprintf(stderr, "[hisi-shim] " __VA_ARGS__);                   \
        }                                                                  \
    } while (0)

/* ================================================================== */
/* GBM                                                                */
/* ================================================================== */

/* Kirin 9000c (Maleoon 910) gbm quirk workaround.                     */
/*                                                                    */
/* libGFX_hisi 的 gbm_bo_create_with_modifiers() 在 modifier 列表中   */
/* DRM_FORMAT_MOD_INVALID 排在 DRM_FORMAT_MOD_LINEAR 之前时会"成功"    */
/* 返回一个损坏的双平面 BO（modifier=INVALID、stride=0，驱动同时打印  */
/* "Multiplane buffers not supported"），随后按平面导出 dmabuf 必然    */
/* 失败。LINEAR 排在最前则得到正常的单平面线性 BO。                    */
/* 只含 {INVALID} 的列表会被驱动直接拒绝；改写为 {LINEAR}，让调用方   */
/* （如 wlroots 的 GBM 分配器）直接拿到可用的 BO。                     */
/* 含真实 modifier 的列表保持原样，不干扰驱动的正常选择。              */
#define SHIM_DRM_FORMAT_MOD_LINEAR  0ULL
#define SHIM_DRM_FORMAT_MOD_INVALID ((1ULL << 56) - 1)

static _Thread_local uint64_t hisi_fixed_mods[32];

static const uint64_t *hisi_fixup_modifier_list(const uint64_t *modifiers,
        uint32_t count, uint32_t width, uint32_t height, uint32_t format,
        uint32_t *out_count)
{
    *out_count = count;
    if (!modifiers || count == 0 || count > 32)
        return modifiers;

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
            SHIM_DBG("modifier list {INVALID} -> {LINEAR} for %ux%u fmt=0x%08x\n",
                     width, height, format);
            return hisi_fixed_mods;
        }
        return modifiers;
    }

    /* LINEAR 提前、INVALID 殿后 */
    uint32_t n = 0;
    if (has_linear)
        hisi_fixed_mods[n++] = SHIM_DRM_FORMAT_MOD_LINEAR;
    if (has_invalid)
        hisi_fixed_mods[n++] = SHIM_DRM_FORMAT_MOD_INVALID;
    *out_count = n;
    return hisi_fixed_mods;
}

struct gbm_bo *gbm_bo_create_with_modifiers(struct gbm_device *dev,
        uint32_t width, uint32_t height, uint32_t format,
        const uint64_t *modifiers, unsigned int count)
{
    static struct gbm_bo *(*mod_fn)(struct gbm_device *, uint32_t, uint32_t,
            uint32_t, const uint64_t *, unsigned int);
    static struct gbm_bo *(*plain_fn)(struct gbm_device *, uint32_t, uint32_t,
            uint32_t, uint32_t);

    if (!mod_fn)
        mod_fn = (void *)dlsym(RTLD_NEXT, "gbm_bo_create_with_modifiers");
    if (!plain_fn)
        plain_fn = (void *)dlsym(RTLD_NEXT, "gbm_bo_create");

    if (!modifiers || count == 0) {
        SHIM_DBG("gbm_bo_create_with_modifiers(%ux%u fmt=0x%08x): no list -> "
                 "gbm_bo_create\n", width, height, format);
        return plain_fn ? plain_fn(dev, width, height, format, 0) : NULL;
    }

    uint32_t fixed_count = 0;
    const uint64_t *fixed = hisi_fixup_modifier_list(modifiers, count,
            width, height, format, &fixed_count);
    SHIM_DBG("gbm_bo_create_with_modifiers(%ux%u fmt=0x%08x): %u -> %u "
             "modifiers\n", width, height, format, count, fixed_count);
    if (!mod_fn) {
        errno = ENOSYS;
        return NULL;
    }
    return mod_fn(dev, width, height, format, fixed, fixed_count);
}

/*
 * Mesa 21+ ABI: flags is the LAST argument. 1.0.25 及更早的版本把 flags
 * 写在了 modifiers 前面，任何在 hisi 会话里直接链接这个符号的客户端
 * （Chromium/Electron、mpv、嵌套合成器）都会因为参数错位把 count 当
 * 指针解引用。1.1.0 按 <gbm.h> 修正（本文件直接 include 头文件，编译
 * 期就能发现同类问题）。
 */
struct gbm_bo *gbm_bo_create_with_modifiers2(struct gbm_device *dev,
        uint32_t width, uint32_t height, uint32_t format,
        const uint64_t *modifiers, unsigned int count, uint32_t flags)
{
    static struct gbm_bo *(*mod_fn)(struct gbm_device *, uint32_t, uint32_t,
            uint32_t, const uint64_t *, unsigned int);
    static struct gbm_bo *(*plain_fn)(struct gbm_device *, uint32_t, uint32_t,
            uint32_t, uint32_t);

    if (!mod_fn)
        mod_fn = (void *)dlsym(RTLD_NEXT, "gbm_bo_create_with_modifiers");
    if (!plain_fn)
        plain_fn = (void *)dlsym(RTLD_NEXT, "gbm_bo_create");

    if (!modifiers || count == 0) {
        SHIM_DBG("gbm_bo_create_with_modifiers2(%ux%u fmt=0x%08x flags=0x%x): "
                 "no list -> gbm_bo_create\n", width, height, format, flags);
        return plain_fn ? plain_fn(dev, width, height, format, flags) : NULL;
    }

    uint32_t fixed_count = 0;
    const uint64_t *fixed = hisi_fixup_modifier_list(modifiers, count,
            width, height, format, &fixed_count);
    SHIM_DBG("gbm_bo_create_with_modifiers2(%ux%u fmt=0x%08x flags=0x%x): %u "
             "-> %u modifiers\n", width, height, format, flags, count,
             fixed_count);

    /* The hisi modifier entry point has no flags argument; drop flags only
     * on that path (the plain path above honours them). */
    if (mod_fn)
        return mod_fn(dev, width, height, format, fixed, fixed_count);
    if (plain_fn)
        return plain_fn(dev, width, height, format, flags);
    errno = ENOSYS;
    return NULL;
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
        SHIM_DBG("gbm_bo_get_fd_for_plane(plane=%d): hisi is single-plane, "
                 "EINVAL\n", plane);
        errno = EINVAL;
        return -1;
    }
    return real_fn(bo);
}

/* ------------------------------------------------------------------ */
/* gbm_bo_get_bpp                                                     */
/*                                                                    */
/* Mesa 21+ 导出（Xtigervnc 直接链接），hisi libGFX_hisi 没有。        */
/* 语义就是「每像素位数」：Mesa 的实现是纯查表（gbm.c 的 switch），    */
/* 与设备无关，所以这里照抄同一张表，用 gbm_bo_get_format() 取格式，   */
/* 未列出的格式返回 0（与 Mesa 的 default: return 0 一致）。          */
/* 真 Mesa libgbm 在链上时优先转发。                                  */
/* ------------------------------------------------------------------ */
#define SHIM_FOURCC(a, b, c, d) \
    ((uint32_t)(a) | ((uint32_t)(b) << 8) | ((uint32_t)(c) << 16) | \
     ((uint32_t)(d) << 24))

uint32_t gbm_bo_get_bpp(struct gbm_bo *bo)
{
    static uint32_t (*real_fn)(struct gbm_bo *);
    static uint32_t (*get_format)(struct gbm_bo *);

    if (!real_fn)
        real_fn = (void *)dlsym(RTLD_NEXT, "gbm_bo_get_bpp");
    if (real_fn)
        return real_fn(bo);

    if (!get_format)
        get_format = (void *)dlsym(RTLD_NEXT, "gbm_bo_get_format");
    if (!get_format)
        return 0;

    switch (get_format(bo)) {
    default:
        return 0;
    case SHIM_FOURCC('C', '8', ' ', ' '):
    case SHIM_FOURCC('R', '8', ' ', ' '):
    case SHIM_FOURCC('R', 'G', 'B', '8'):
    case SHIM_FOURCC('B', 'G', 'R', '8'):
        return 8;
    case SHIM_FOURCC('R', '1', '6', ' '):
    case SHIM_FOURCC('G', 'R', '8', '8'):
    case SHIM_FOURCC('X', 'R', '1', '2'):
    case SHIM_FOURCC('X', 'B', '1', '2'):
    case SHIM_FOURCC('R', 'X', '1', '2'):
    case SHIM_FOURCC('B', 'X', '1', '2'):
    case SHIM_FOURCC('A', 'R', '1', '2'):
    case SHIM_FOURCC('A', 'B', '1', '2'):
    case SHIM_FOURCC('R', 'A', '1', '2'):
    case SHIM_FOURCC('B', 'A', '1', '2'):
    case SHIM_FOURCC('X', 'R', '1', '5'):
    case SHIM_FOURCC('X', 'B', '1', '5'):
    case SHIM_FOURCC('R', 'X', '1', '5'):
    case SHIM_FOURCC('B', 'X', '1', '5'):
    case SHIM_FOURCC('A', 'R', '1', '5'):
    case SHIM_FOURCC('A', 'B', '1', '5'):
    case SHIM_FOURCC('R', 'A', '1', '5'):
    case SHIM_FOURCC('B', 'A', '1', '5'):
    case SHIM_FOURCC('R', 'G', '1', '6'):
    case SHIM_FOURCC('B', 'G', '1', '6'):
        return 16;
    case SHIM_FOURCC('R', 'G', '2', '4'):
    case SHIM_FOURCC('B', 'G', '2', '4'):
        return 24;
    case SHIM_FOURCC('R', 'G', '3', '2'):
    case SHIM_FOURCC('G', 'R', '3', '2'):
    case SHIM_FOURCC('X', 'R', '2', '4'):
    case SHIM_FOURCC('X', 'B', '2', '4'):
    case SHIM_FOURCC('R', 'X', '2', '4'):
    case SHIM_FOURCC('B', 'X', '2', '4'):
    case SHIM_FOURCC('A', 'R', '2', '4'):
    case SHIM_FOURCC('A', 'B', '2', '4'):
    case SHIM_FOURCC('R', 'A', '2', '4'):
    case SHIM_FOURCC('B', 'A', '2', '4'):
    case SHIM_FOURCC('X', 'R', '3', '0'):
    case SHIM_FOURCC('X', 'B', '3', '0'):
    case SHIM_FOURCC('R', 'X', '3', '0'):
    case SHIM_FOURCC('B', 'X', '3', '0'):
    case SHIM_FOURCC('A', 'R', '3', '0'):
    case SHIM_FOURCC('A', 'B', '3', '0'):
    case SHIM_FOURCC('R', 'A', '3', '0'):
    case SHIM_FOURCC('B', 'A', '3', '0'):
        return 32;
    case SHIM_FOURCC('X', 'B', '4', '8'):
    case SHIM_FOURCC('A', 'B', '4', '8'):
    case SHIM_FOURCC('X', 'B', '4', 'H'):
    case SHIM_FOURCC('A', 'B', '4', 'H'):
        return 64;
    }
}

/* ------------------------------------------------------------------ */
/* gbm_format_get_name                                                */
/*                                                                    */
/* Mesa 17+ 的纯工具函数（只把 fourcc 拼成 4 字符名字），hisi 没有。   */
/* 有些 gbm 使用者（调试输出、日志）会直接链接它；不需要 GPU，直接实现。*/
/* 兼容旧的 GBM_BO_FORMAT_XRGB8888/ARGB8888 别名。                     */
/* ------------------------------------------------------------------ */
char *gbm_format_get_name(uint32_t gbm_format,
                          struct gbm_format_name_desc *desc)
{
    if (!desc)
        return NULL;

    if (gbm_format == GBM_BO_FORMAT_XRGB8888)
        gbm_format = SHIM_FOURCC('X', 'R', '2', '4');
    else if (gbm_format == GBM_BO_FORMAT_ARGB8888)
        gbm_format = SHIM_FOURCC('A', 'R', '2', '4');

    desc->name[0] = (char)(gbm_format & 0xff);
    desc->name[1] = (char)((gbm_format >> 8) & 0xff);
    desc->name[2] = (char)((gbm_format >> 16) & 0xff);
    desc->name[3] = (char)((gbm_format >> 24) & 0xff);
    desc->name[4] = '\0';
    return desc->name;
}

/* ------------------------------------------------------------------ */
/* gbm_device_get_format_modifier_plane_count                         */
/*                                                                    */
/* xdg-desktop-portal-gxde 的 ScreenCast（PipeWire dmabuf）后端直接链 */
/* 接 Mesa gbm 的这个入口（AbstractPipeWireStream::countDmabufModifiers */
/*  / queryDmabufModifiers），hisi libGFX_hisi 是旧版 gbm，没有导出它。 */
/* 缺符号不是「某个功能不可用」，而是整个 portal 进程在加载           */
/* libxdg-desktop-portal-gxde-wayland.so 时就被 ld.so 判死：           */
/*   symbol lookup error: ... undefined symbol:                       */
/*   gbm_device_get_format_modifier_plane_count                       */
/* 所以在 hisi 会话里 portal 永远起不来。                             */
/*                                                                    */
/* 语义：调用方拿它的返回值过滤 modifier 列表（<=0 视为不支持）。     */
/* hisi 只支持单平面 BO（同一文件里 gbm_bo_get_fd_for_plane 也只认    */
/* plane 0），因此这里返回 1，等价于「单平面可用」。真正的 Mesa      */
/* libgbm 若已在链上（Xwayland 用 mesa、非 hisi 会话等），优先转发。 */
/* ------------------------------------------------------------------ */
int gbm_device_get_format_modifier_plane_count(struct gbm_device *dev,
        uint32_t format, uint64_t modifier)
{
    static int (*real_fn)(struct gbm_device *, uint32_t, uint64_t);

    if (!real_fn)
        real_fn = (void *)dlsym(RTLD_NEXT,
                "gbm_device_get_format_modifier_plane_count");
    if (real_fn)
        return real_fn(dev, format, modifier);

    (void)dev;
    (void)format;
    (void)modifier;
    return 1;
}

/* ================================================================== */
/* EGL helpers                                                        */
/* ================================================================== */

static void *shim_real_gpa(const char *name)
{
    typedef void *(*gpa_fn)(const char *);
    static gpa_fn gpa;
    static __thread int in_call;
    void *ret;

    if (!gpa)
        gpa = (gpa_fn)dlsym(RTLD_NEXT, "eglGetProcAddress");
    if (!gpa || in_call)
        return NULL;
    in_call = 1;
    ret = gpa(name);
    in_call = 0;
    return ret;
}

/* EGL 1.5 uses EGLAttrib (intptr_t) pairs; the KHR/EXT entry points use
 * EGLint (32-bit) pairs.  Passing one where the other is expected is a
 * silent ABI mismatch (hisi would read half a 64-bit attribute as two
 * attributes), so always convert. */
static EGLint *shim_attribs_to_int(const EGLAttrib *in, EGLint *buf,
                                   size_t cap)
{
    size_t i = 0;

    if (!in)
        return NULL;
    while (in[i] != EGL_NONE && i + 2 < cap) {
        buf[i] = (EGLint)in[i];
        buf[i + 1] = (EGLint)in[i + 1];
        i += 2;
    }
    buf[i] = EGL_NONE;
    return buf;
}

static int shim_is_wl_display(const void *p)
{
    static const void *wl_display_iface;

    if (!p)
        return 0;
    if (!wl_display_iface) {
        void *h;
        wl_display_iface = dlsym(RTLD_DEFAULT, "wl_display_interface");
        if (!wl_display_iface) {
            h = dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_NOLOAD);
            if (h)
                wl_display_iface = dlsym(h, "wl_display_interface");
        }
    }
    if (!wl_display_iface)
        return 0;
    return *(const void *const *)p == wl_display_iface;
}

static int shim_is_xcb_mode(void)
{
    const char *qpa = getenv("QT_QPA_PLATFORM");

    return qpa && strncmp(qpa, "xcb", 3) == 0;
}

/*
 * 只有真正的 hisi libEGL 才需要下面这些“hisi 专属”的兜底/拒绝。
 * shim 是会话级 LD_PRELOAD，firefox wrapper 这类进程会把 libEGL 换回
 * Mesa 但保留 LD_PRELOAD；如果无条件拒绝 X11 Display，会把 Mesa 本来
 * 可用的 X11 EGL 也一起拒掉。用 dladdr 看 RTLD_NEXT 的 eglGetDisplay
 * 到底由谁提供。
 */
static int shim_real_egl_is_hisi(void)
{
    static int cached = -1;

    if (cached < 0) {
        void *fn = dlsym(RTLD_NEXT, "eglGetDisplay");
        Dl_info info;

        cached = 0;
        if (fn && dladdr(fn, &info) && info.dli_fname) {
            char resolved[PATH_MAX];

            SHIM_DBG("EGL provider: %s\n", info.dli_fname);
            if (realpath(info.dli_fname, resolved))
                SHIM_DBG("EGL provider (resolved): %s\n", resolved);
            if (strstr(info.dli_fname, "libGFX_hisi") ||
                (realpath(info.dli_fname, resolved) &&
                 strstr(resolved, "libGFX_hisi")) ||
                strstr(info.dli_fname, "/server-egl/"))
                cached = 1;
        }
    }
    return cached;
}

/*
 * hisi libGFX_hisi 完全不支持 X11：二进制里没有任何 X11/xcb/DRI2/DRI3
 * 字符串，也不 import XOpenDisplay。会话级 LD_LIBRARY_PATH 却会让 X11
 * 客户端把 Display* 交给 hisi libEGL，行为未定义（可能直接崩）。
 * 这里识别 X11 Display 并返回 EGL_NO_DISPLAY，让调用方干净地回退到
 * Mesa/GLX。偏移量对应 64 位 Xlib Display（proto_major/minor @24/@28）。
 */
static int shim_is_x11_display(const void *p)
{
    void *x11;
    uint32_t major = 0, minor = 0;

    if (!p || shim_is_wl_display(p))
        return 0;
    if (shim_is_xcb_mode())
        return 1;
    x11 = dlopen("libX11.so.6", RTLD_LAZY | RTLD_NOLOAD);
    if (!x11)
        return 0;
    memcpy(&major, (const char *)p + 24, sizeof(major));
    memcpy(&minor, (const char *)p + 28, sizeof(minor));
    return major == 11 && minor == 0;
}

static int rejected_x11_display;

/* ================================================================== */
/* EGL platform / display                                             */
/* ================================================================== */

EGLDisplay eglGetDisplay(EGLNativeDisplayType display_id)
{
    static EGLDisplay (*real_fn)(EGLNativeDisplayType);

    if (shim_real_egl_is_hisi() && display_id &&
        shim_is_x11_display(display_id)) {
        rejected_x11_display = 1;
        SHIM_DBG("eglGetDisplay(X11 %p): rejected, hisi has no X11 support\n",
                 display_id);
        return EGL_NO_DISPLAY;
    }
    if (shim_real_egl_is_hisi() && !display_id &&
        (rejected_x11_display || shim_is_xcb_mode())) {
        SHIM_DBG("eglGetDisplay(DEFAULT): rejected in X11/xcb mode\n");
        return EGL_NO_DISPLAY;
    }
    if (!real_fn)
        real_fn = (void *)dlsym(RTLD_NEXT, "eglGetDisplay");
    if (!real_fn) {
        errno = ENOSYS;
        return EGL_NO_DISPLAY;
    }
    return real_fn(display_id);
}

EGLDisplay eglGetPlatformDisplay(EGLenum platform, void *native_display,
                                 const EGLAttrib *attrib_list)
{
    PFNEGLGETPLATFORMDISPLAYEXTPROC ext_fn;
    EGLint attrs[64];

    if (shim_real_egl_is_hisi() &&
        (platform == EGL_PLATFORM_X11_KHR ||
         platform == EGL_PLATFORM_XCB_EXT)) {
        rejected_x11_display = 1;
        SHIM_DBG("eglGetPlatformDisplay(platform=0x%x): rejected, hisi has "
                 "no X11/XCB support\n", platform);
        return EGL_NO_DISPLAY;
    }
    ext_fn = (PFNEGLGETPLATFORMDISPLAYEXTPROC)
             shim_real_gpa("eglGetPlatformDisplayEXT");
    if (ext_fn)
        return ext_fn(platform, native_display,
                      shim_attribs_to_int(attrib_list, attrs, 64));

    SHIM_DBG("eglGetPlatformDisplay(platform=0x%x): no EXT entry, falling "
             "back to eglGetDisplay\n", platform);
    return eglGetDisplay((EGLNativeDisplayType)native_display);
}

EGLSurface eglCreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig config,
        void *native_window, const EGLAttrib *attrib_list)
{
    PFNEGLCREATEPLATFORMWINDOWSURFACEEXTPROC ext_fn;
    static EGLSurface (*legacy_fn)(EGLDisplay, EGLConfig, void *,
                                   const EGLint *);
    EGLint attrs[64];
    EGLint *a = shim_attribs_to_int(attrib_list, attrs, 64);

    ext_fn = (PFNEGLCREATEPLATFORMWINDOWSURFACEEXTPROC)
             shim_real_gpa("eglCreatePlatformWindowSurfaceEXT");
    if (ext_fn)
        return ext_fn(dpy, config, native_window, a);

    if (!legacy_fn)
        legacy_fn = (void *)dlsym(RTLD_NEXT, "eglCreateWindowSurface");
    if (!legacy_fn) {
        errno = ENOSYS;
        return EGL_NO_SURFACE;
    }
    SHIM_DBG("eglCreatePlatformWindowSurface: EXT missing, using legacy "
             "eglCreateWindowSurface\n");
    return legacy_fn(dpy, config, native_window, a);
}

EGLSurface eglCreatePlatformPixmapSurface(EGLDisplay dpy, EGLConfig config,
        void *native_pixmap, const EGLAttrib *attrib_list)
{
    PFNEGLCREATEPLATFORMPIXMAPSURFACEEXTPROC ext_fn;
    static EGLSurface (*legacy_fn)(EGLDisplay, EGLConfig, void *,
                                   const EGLint *);
    EGLint attrs[64];
    EGLint *a = shim_attribs_to_int(attrib_list, attrs, 64);

    ext_fn = (PFNEGLCREATEPLATFORMPIXMAPSURFACEEXTPROC)
             shim_real_gpa("eglCreatePlatformPixmapSurfaceEXT");
    if (ext_fn)
        return ext_fn(dpy, config, native_pixmap, a);

    if (!legacy_fn)
        legacy_fn = (void *)dlsym(RTLD_NEXT, "eglCreatePixmapSurface");
    if (!legacy_fn) {
        errno = ENOSYS;
        return EGL_NO_SURFACE;
    }
    SHIM_DBG("eglCreatePlatformPixmapSurface: EXT missing, using legacy "
             "eglCreatePixmapSurface\n");
    return legacy_fn(dpy, config, native_pixmap, a);
}

/* ================================================================== */
/* EGL config / context fallbacks                                     */
/* ================================================================== */

/*
 * 桌面 GL -> OpenGL ES 的 EGLConfig 兜底。
 *
 * hisi 只支持 OpenGL ES，没有桌面 GL。Qt Quick / QtWebEngine 默认按
 * 桌面 GL 请求 EGLConfig（EGL_RENDERABLE_TYPE 含 EGL_OPENGL_BIT），
 * hisi 返回 0 个配置，随后窗口表面创建失败，应用表现为起不来或白屏。
 *
 * 第一次 eglChooseConfig 没拿到配置时，若请求里包含 EGL_OPENGL_BIT，
 * 把它替换成 EGL_OPENGL_ES2_BIT 再试一次。真正支持桌面 GL 的驱动
 * （Mesa 等）第一次就有配置，不会进入这个重试，因此不影响 Mesa 应用。
 * 仍然失败时再用一个最小窗口配置兜底（1.1.0 起，借鉴参考仓库）。
 */
EGLBoolean eglChooseConfig(EGLDisplay dpy, const EGLint *attrib_list,
                           EGLConfig *configs, EGLint config_size,
                           EGLint *num_config)
{
    static EGLBoolean (*real_fn)(EGLDisplay, const EGLint *, EGLConfig *,
                                 EGLint, EGLint *);
    EGLint patched[66];
    size_t i, j = 0;
    bool rewrote = false;
    EGLBoolean ok;

    if (!real_fn)
        real_fn = (void *)dlsym(RTLD_NEXT, "eglChooseConfig");
    if (!real_fn) {
        errno = ENOSYS;
        return EGL_FALSE;
    }

    ok = real_fn(dpy, attrib_list, configs, config_size, num_config);
    if ((ok && num_config && *num_config > 0) || !attrib_list)
        return ok;

    /* Mesa (firefox wrapper etc.) has a real desktop GL; never substitute
     * its configs. */
    if (!shim_real_egl_is_hisi())
        return ok;

    SHIM_DBG("eglChooseConfig returned no config (ok=%u), retrying with "
             "ES2/minimal fallbacks\n", ok);

    i = 0;
    while (attrib_list[i] != EGL_NONE && i + 1 < 64) {
        EGLint attr = attrib_list[i];
        EGLint value = attrib_list[i + 1];

        if (attr == EGL_RENDERABLE_TYPE && (value & EGL_OPENGL_BIT)) {
            value = (value & ~EGL_OPENGL_BIT) | EGL_OPENGL_ES2_BIT;
            rewrote = true;
        }
        patched[j++] = attr;
        patched[j++] = value;
        i += 2;
    }
    if (rewrote) {
        patched[j++] = EGL_NONE;
        ok = real_fn(dpy, patched, configs, config_size, num_config);
        if (ok && num_config && *num_config > 0) {
            SHIM_DBG("eglChooseConfig ES2 retry: %d configs\n", *num_config);
            return ok;
        }
    }

    /* Last resort: window + ES2 + RGBA8888.  This mirrors the reference
     * shim; apps that asked for an impossible config get a usable one
     * instead of failing surface creation. */
    {
        static const EGLint minimal[] = {
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
            EGL_RED_SIZE, 8,
            EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8,
            EGL_ALPHA_SIZE, 8,
            EGL_NONE
        };
        ok = real_fn(dpy, minimal, configs, config_size, num_config);
        SHIM_DBG("eglChooseConfig minimal fallback: ok=%u num=%d\n", ok,
                 num_config ? *num_config : -1);
    }
    return ok;
}

/*
 * EGL 1.5 sync objects: hisi 只有 KHR 版本（eglCreateSyncKHR 等，需经
 * eglGetProcAddress 获取），而新版 Qt/GTK/Chromium 会直接链接核心
 * 1.5 名字。缺符号时对应组件在加载期就失败。这里把 EGLAttrib 属性对
 * 降级成 EGLint 对再转发；没有 KHR 实现时返回失败。
 */
EGLSync eglCreateSync(EGLDisplay dpy, EGLenum type,
                      const EGLAttrib *attrib_list)
{
    PFNEGLCREATESYNCKHRPROC khr_fn;
    EGLint attrs[64];

    khr_fn = (PFNEGLCREATESYNCKHRPROC)shim_real_gpa("eglCreateSyncKHR");
    if (!khr_fn) {
        SHIM_DBG("eglCreateSync: no eglCreateSyncKHR, ENOSYS\n");
        errno = ENOSYS;
        return EGL_NO_SYNC;
    }
    return (EGLSync)khr_fn(dpy, type,
                           shim_attribs_to_int(attrib_list, attrs, 64));
}

EGLBoolean eglDestroySync(EGLDisplay dpy, EGLSync sync)
{
    PFNEGLDESTROYSYNCKHRPROC khr_fn;

    khr_fn = (PFNEGLDESTROYSYNCKHRPROC)shim_real_gpa("eglDestroySyncKHR");
    if (!khr_fn) {
        errno = ENOSYS;
        return EGL_FALSE;
    }
    return khr_fn(dpy, (EGLSyncKHR)sync);
}

EGLint eglClientWaitSync(EGLDisplay dpy, EGLSync sync, EGLint flags,
                         EGLTime timeout)
{
    PFNEGLCLIENTWAITSYNCKHRPROC khr_fn;

    khr_fn = (PFNEGLCLIENTWAITSYNCKHRPROC)
             shim_real_gpa("eglClientWaitSyncKHR");
    if (!khr_fn) {
        errno = ENOSYS;
        return EGL_FALSE;
    }
    return khr_fn(dpy, (EGLSyncKHR)sync, flags, (EGLTimeKHR)timeout);
}

EGLBoolean eglWaitSync(EGLDisplay dpy, EGLSync sync, EGLint flags)
{
    PFNEGLWAITSYNCKHRPROC khr_fn;

    khr_fn = (PFNEGLWAITSYNCKHRPROC)shim_real_gpa("eglWaitSyncKHR");
    if (!khr_fn) {
        errno = ENOSYS;
        return EGL_FALSE;
    }
    return khr_fn(dpy, (EGLSyncKHR)sync, flags);
}

EGLBoolean eglGetSyncAttrib(EGLDisplay dpy, EGLSync sync, EGLint attribute,
                            EGLAttrib *value)
{
    PFNEGLGETSYNCATTRIBKHRPROC khr_fn;
    EGLint v = 0;
    EGLBoolean ok;

    khr_fn = (PFNEGLGETSYNCATTRIBKHRPROC)
             shim_real_gpa("eglGetSyncAttribKHR");
    if (!khr_fn) {
        errno = ENOSYS;
        return EGL_FALSE;
    }
    ok = khr_fn(dpy, (EGLSyncKHR)sync, attribute, &v);
    if (ok && value)
        *value = (EGLAttrib)v;
    return ok;
}

/*
 * EGL 1.5: eglCreateImage / eglDestroyImage
 *
 * Qt 6 的多媒体 ffmpeg 插件（libffmpegmediaplugin.so，BIND_NOW）直接
 * 链接这两个 EGL 1.5 核心入口，而 hisi 是 EGL 1.4，只有
 * eglCreateImageKHR / eglDestroyImageKHR（且要经 eglGetProcAddress
 * 获取）。缺符号时整个插件 dlopen 失败，QtMultimedia 在 hisi 会话里
 * 直接不可用。
 *
 * 注意两种原型不一样：EGL 1.5 核心版收 EGLAttrib（intptr_t）数组，
 * KHR 版收 EGLint（32 位）数组。eglCreateImage 的属性全是小整数
 * （modifier 在 dmabuf 扩展里本来就拆成 LO/HI 两个 32 位属性），
 * 所以这里把 EGLAttrib 列表按对降级成 EGLint 列表再调 KHR；没有 KHR
 * 实现时才退回真正的核心版（原样传 EGLAttrib 列表）。
 */
EGLImage eglCreateImage(EGLDisplay dpy, EGLContext ctx, EGLenum target,
                        EGLClientBuffer buffer, const EGLAttrib *attrib_list)
{
    PFNEGLCREATEIMAGEKHRPROC khr_fn;
    static EGLImage (*core_fn)(EGLDisplay, EGLContext, EGLenum,
                               EGLClientBuffer, const EGLAttrib *);
    EGLint attrs[64];
    EGLint *a = shim_attribs_to_int(attrib_list, attrs, 64);

    khr_fn = (PFNEGLCREATEIMAGEKHRPROC)shim_real_gpa("eglCreateImageKHR");
    if (khr_fn)
        return (EGLImage)khr_fn(dpy, ctx, target, buffer, a);

    if (!core_fn)
        core_fn = (void *)dlsym(RTLD_NEXT, "eglCreateImage");
    if (core_fn)
        return core_fn(dpy, ctx, target, buffer, attrib_list);

    errno = ENOSYS;
    return EGL_NO_IMAGE;
}

EGLBoolean eglDestroyImage(EGLDisplay dpy, EGLImage image)
{
    PFNEGLDESTROYIMAGEKHRPROC khr_fn;
    static EGLBoolean (*core_fn)(EGLDisplay, EGLImage);

    khr_fn = (PFNEGLDESTROYIMAGEKHRPROC)
             shim_real_gpa("eglDestroyImageKHR");
    if (khr_fn)
        return khr_fn(dpy, (EGLImageKHR)image);

    if (!core_fn)
        core_fn = (void *)dlsym(RTLD_NEXT, "eglDestroyImage");
    if (core_fn)
        return core_fn(dpy, image);

    errno = ENOSYS;
    return EGL_FALSE;
}

/*
 * EGL context fallback (adapted from maleoon910-wayland-compat):
 *
 * 1. Call the real eglCreateContext first; Mesa always wins and is never
 *    affected by this path.
 * 2. If it failed and the caller explicitly requested a Desktop OpenGL
 *    profile (EGL_CONTEXT_OPENGL_PROFILE_MASK), return EGL_NO_CONTEXT —
 *    never hand out a GLES context pretending to be desktop GL (this is
 *    what used to make Xwayland/glamor render garbage).
 * 3. Otherwise retry with a normalized ES context attribution, clamping
 *    the requested version to 2..3 and retrying ES2 after an ES3 failure.
 */
EGLContext eglCreateContext(EGLDisplay dpy, EGLConfig config,
                            EGLContext share_context,
                            const EGLint *attrib_list)
{
    static EGLContext (*real_fn)(EGLDisplay, EGLConfig, EGLContext,
                                 const EGLint *);
    static EGLenum (*query_api_fn)(void);
    static EGLBoolean (*bind_api_fn)(EGLenum);
    EGLint major = 2;
    EGLConfig use_config = config;
    EGLContext ctx;
    EGLint clean[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    int i;

    if (!real_fn)
        real_fn = (void *)dlsym(RTLD_NEXT, "eglCreateContext");
    if (!real_fn) {
        errno = ENOSYS;
        return EGL_NO_CONTEXT;
    }

    ctx = real_fn(dpy, config, share_context, attrib_list);
    if (ctx)
        return ctx;

    /* Only the hisi driver needs the GLES substitution; leave Mesa's
     * failure semantics untouched. */
    if (!shim_real_egl_is_hisi())
        return EGL_NO_CONTEXT;

    if (attrib_list) {
        for (i = 0; i < 32 && attrib_list[i] != EGL_NONE; i += 2) {
            if (attrib_list[i] == EGL_CONTEXT_OPENGL_PROFILE_MASK) {
                SHIM_DBG("eglCreateContext: explicit desktop GL profile "
                         "(0x%x), refusing to fake it\n",
                         attrib_list[i + 1]);
                return EGL_NO_CONTEXT;
            }
        }
        for (i = 0; i < 32 && attrib_list[i] != EGL_NONE; i += 2) {
            if (attrib_list[i] == EGL_CONTEXT_CLIENT_VERSION) {
                major = attrib_list[i + 1];
                break;
            }
        }
    }

    if (!query_api_fn)
        query_api_fn = (void *)dlsym(RTLD_NEXT, "eglQueryAPI");
    if (query_api_fn && query_api_fn() != EGL_OPENGL_ES_API) {
        SHIM_DBG("eglCreateContext: current API is not OpenGL ES, not "
                 "substituting a GLES context\n");
        return EGL_NO_CONTEXT;
    }

    if (major < 2)
        major = 2;
    if (major > 3)
        major = 3;

    if (!use_config) {
        static const EGLint minimal[] = {
            EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
            EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
            EGL_RED_SIZE, 8,
            EGL_GREEN_SIZE, 8,
            EGL_BLUE_SIZE, 8,
            EGL_ALPHA_SIZE, 8,
            EGL_NONE
        };
        EGLBoolean (*choose_fn)(EGLDisplay, const EGLint *, EGLConfig *,
                                EGLint, EGLint *);
        EGLint n = 0;

        choose_fn = (void *)dlsym(RTLD_NEXT, "eglChooseConfig");
        if (choose_fn)
            choose_fn(dpy, minimal, &use_config, 1, &n);
    }

    if (!bind_api_fn)
        bind_api_fn = (void *)dlsym(RTLD_NEXT, "eglBindAPI");
    if (bind_api_fn)
        bind_api_fn(EGL_OPENGL_ES_API);

    clean[1] = major;
    ctx = real_fn(dpy, use_config, share_context, clean);
    if (!ctx && major > 2) {
        clean[1] = 2;
        ctx = real_fn(dpy, use_config, share_context, clean);
    }
    SHIM_DBG("eglCreateContext fallback: ES%d cfg=%p -> %p\n", clean[1],
             (void *)use_config, (void *)ctx);
    return ctx;
}

/* ================================================================== */
/* EGL eglGetProcAddress                                              */
/* ================================================================== */
/*
 * 只导出符号是不够的：epoxy/GLAD/Chromium/SDL 这类调用方经常用
 * eglGetProcAddress 解析 EGL 1.5 入口。hisi 是 EGL 1.4，对
 * eglCreateImage / eglCreateSync / eglCreatePlatformWindowSurface /
 * eglGetPlatformDisplay 这些核心名字一律返回 NULL（EXT/KHR 名字才有）。
 * 这里把本 shim 实现的入口按名字返回，其余原样交给驱动的 GPA。
 */
__eglMustCastToProperFunctionPointerType eglGetProcAddress(const char *procname)
{
    static __eglMustCastToProperFunctionPointerType (*real_fn)(const char *);

    if (procname) {
        if (strcmp(procname, "eglGetDisplay") == 0)
            return (__eglMustCastToProperFunctionPointerType)eglGetDisplay;
        if (strcmp(procname, "eglChooseConfig") == 0)
            return (__eglMustCastToProperFunctionPointerType)eglChooseConfig;
        if (strcmp(procname, "eglCreateContext") == 0)
            return (__eglMustCastToProperFunctionPointerType)eglCreateContext;
        if (strcmp(procname, "eglGetPlatformDisplay") == 0)
            return (__eglMustCastToProperFunctionPointerType)
                   eglGetPlatformDisplay;
        if (strcmp(procname, "eglCreatePlatformWindowSurface") == 0)
            return (__eglMustCastToProperFunctionPointerType)
                   eglCreatePlatformWindowSurface;
        if (strcmp(procname, "eglCreatePlatformPixmapSurface") == 0)
            return (__eglMustCastToProperFunctionPointerType)
                   eglCreatePlatformPixmapSurface;
        if (strcmp(procname, "eglCreateImage") == 0)
            return (__eglMustCastToProperFunctionPointerType)eglCreateImage;
        if (strcmp(procname, "eglDestroyImage") == 0)
            return (__eglMustCastToProperFunctionPointerType)eglDestroyImage;
        if (strcmp(procname, "eglCreateSync") == 0)
            return (__eglMustCastToProperFunctionPointerType)eglCreateSync;
        if (strcmp(procname, "eglDestroySync") == 0)
            return (__eglMustCastToProperFunctionPointerType)eglDestroySync;
        if (strcmp(procname, "eglClientWaitSync") == 0)
            return (__eglMustCastToProperFunctionPointerType)
                   eglClientWaitSync;
        if (strcmp(procname, "eglWaitSync") == 0)
            return (__eglMustCastToProperFunctionPointerType)eglWaitSync;
        if (strcmp(procname, "eglGetSyncAttrib") == 0)
            return (__eglMustCastToProperFunctionPointerType)
                   eglGetSyncAttrib;
    }

    if (!real_fn)
        real_fn = (void *)dlsym(RTLD_NEXT, "eglGetProcAddress");
    return real_fn ? real_fn(procname) : NULL;
}

/* ================================================================== */
/* UOS libwayland extensions used by libGFX_hisi (Maleoon 910)        */
/* ================================================================== */
/*
 * wl_proxy_ref / wl_proxy_unref / wl_proxy_get_refcount are UOS
 * patches (not upstream); system libwayland 1.26 has no such exported
 * symbols, but libGFX_hisi imports them.  The struct layout is the
 * same as UOS 1.21 / upstream 1.26 (flags@40, refcount@44), and the
 * semantics below match the UOS 1.21 binary.
 *
 * 1.1.0: use atomic ops (the driver may call these from its own
 * threads) and sanity-check the layout before touching the fields.
 * A future libwayland that changes struct wl_proxy would otherwise
 * silently corrupt memory.  On mismatch we log once and skip the
 * update instead of crashing the whole session.
 */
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

static int uos_proxy_layout_ok(const struct uos_wl_proxy_layout *p)
{
    int refcount;
    uint32_t flags;

    if (!p)
        return 0;
    refcount = __atomic_load_n(&p->refcount, __ATOMIC_RELAXED);
    flags = __atomic_load_n(&p->flags, __ATOMIC_RELAXED);
    /* 1.26 uses bits 0..2 (ID_DELETED / DESTROYED / WRAPPER). */
    return refcount > 0 && refcount < (1 << 20) && (flags & ~0x7u) == 0;
}

static void uos_layout_warn_once(void *proxy)
{
    static int warned;

    if (warned)
        return;
    warned = 1;
    fprintf(stderr, "[hisi-shim] wl_proxy layout check failed for %p; "
            "refcount helpers disabled (unexpected libwayland ABI?)\n",
            proxy);
}

void wl_proxy_ref(void *proxy)
{
    struct uos_wl_proxy_layout *p = (struct uos_wl_proxy_layout *)proxy;

    if (!proxy)
        return;
    if (!uos_proxy_layout_ok(p)) {
        uos_layout_warn_once(proxy);
        return;
    }
    __atomic_add_fetch(&p->refcount, 1, __ATOMIC_RELAXED);
}

int wl_proxy_get_refcount(void *proxy)
{
    struct uos_wl_proxy_layout *p = (struct uos_wl_proxy_layout *)proxy;

    if (!proxy)
        return 0;
    if (!uos_proxy_layout_ok(p)) {
        uos_layout_warn_once(proxy);
        return 1;
    }
    return __atomic_load_n(&p->refcount, __ATOMIC_RELAXED);
}

void wl_proxy_unref(void *proxy)
{
    struct uos_wl_proxy_layout *p = (struct uos_wl_proxy_layout *)proxy;
    int refcount;

    if (!proxy)
        return;
    if (!uos_proxy_layout_ok(p)) {
        uos_layout_warn_once(proxy);
        return;
    }

    refcount = __atomic_sub_fetch(&p->refcount, 1, __ATOMIC_RELAXED);
    if (refcount < 0) {
        fprintf(stderr, "[hisi-shim] wl_proxy_unref(%p): refcount went "
                "negative, aborting\n", proxy);
        abort();
    }
    if (refcount == 0) {
        if (p->flags & 2u) /* WL_PROXY_FLAG_DESTROYED */
            free(proxy);
        else
            abort();
    }
}
