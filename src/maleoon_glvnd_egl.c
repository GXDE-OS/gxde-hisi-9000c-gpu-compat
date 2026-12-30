/*
 * MIT License — maleoon910-wayland-compat
 *
 * Native GLVND EGL Vendor ICD (<libdir>/libEGL_maleoon910.so.0), registered via
 * /usr/share/glvnd/egl_vendor.d/10_maleoon910.json (priority ahead of 50_mesa.json).
 *
 * Features:
 *  - Integrates Huawei Maleoon 910 (libGFX_hisi.so.0.8.0) directly into system
 *    libglvnd (libEGL.so.1 / libGLESv2.so.2 / libGL.so.1 / libGLdispatch.so.0)
 *    with zero LD_LIBRARY_PATH overrides.
 *  - Handles Wayland (EGL_PLATFORM_WAYLAND_KHR) and Maleoon GBM
 *    (EGL_PLATFORM_GBM_KHR) displays, while cleanly deferring X11, XCB,
 *    Surfaceless, and foreign GBM/Device platforms to Mesa (50_mesa.json).
 *  - Transparently adapts upstream libwayland-egl.so.1 (ABI v3) wl_egl_window
 *    handles and unwraps native Mesa GBM plugin (hisi-dpu_gbm.so) handles.
 *  - Bridges EGL 1.5 entrypoints, EGL_EXT_device_query / enumeration, GLES2
 *    extension & GLSL shims, GL_VERSION dotted driver version suffix, and
 *    aarch64 glGetGraphicsResetStatus* ARB/EXT/KHR aliases.
 */
#include "maleoon_glvnd_internal.h"

MALEOON_INTERNAL const __EGLapiExports *g_exports = NULL;
static __EGLvendorInfo *g_vendor = NULL;
static uint32_t g_abi_minor = 0;
static char maleoon_device_obj;

static struct hisi_egl_api g_api;
static pthread_once_t g_api_once = PTHREAD_ONCE_INIT;

static void init_egl_api_once(void) {
    void *h = maleoon_hisi_handle();
    if (!h) return;
#define LOAD_SYM(field) *(void **)(&g_api.field) = dlsym(h, #field)
    LOAD_SYM(eglGetProcAddress);
    LOAD_SYM(eglGetDisplay);
    LOAD_SYM(eglInitialize);
    LOAD_SYM(eglTerminate);
    LOAD_SYM(eglQueryString);
    LOAD_SYM(eglChooseConfig);
    LOAD_SYM(eglCreateContext);
    LOAD_SYM(eglBindAPI);
    LOAD_SYM(eglCreateWindowSurface);
    LOAD_SYM(eglCreatePixmapSurface);
    LOAD_SYM(eglDestroySurface);
    LOAD_SYM(eglCreateImageKHR);
    LOAD_SYM(eglDestroyImageKHR);
    LOAD_SYM(eglCreateSyncKHR);
    LOAD_SYM(eglDestroySyncKHR);
    LOAD_SYM(eglClientWaitSyncKHR);
    LOAD_SYM(eglWaitSyncKHR);
    LOAD_SYM(eglGetSyncAttribKHR);
    LOAD_SYM(eglMakeCurrent);
    LOAD_SYM(eglSwapBuffers);
    LOAD_SYM(wl_egl_window_create);
    LOAD_SYM(wl_egl_window_resize);
    LOAD_SYM(wl_egl_window_destroy);
    LOAD_SYM(gbm_create_device);
    LOAD_SYM(gbm_bo_create);
    LOAD_SYM(gbm_bo_get_fd);
    LOAD_SYM(gbm_bo_destroy);
    LOAD_SYM(glGetString);
    LOAD_SYM(glShaderSource);
    LOAD_SYM(glGetGraphicsResetStatus);
    LOAD_SYM(glFlush);
    LOAD_SYM(glFinish);
    LOAD_SYM(glGetIntegerv);
    LOAD_SYM(glBindFramebuffer);
    LOAD_SYM(glFramebufferTexture2D);
    LOAD_SYM(glFramebufferRenderbuffer);
    LOAD_SYM(glDeleteTextures);
    LOAD_SYM(glDeleteRenderbuffers);
    LOAD_SYM(glDeleteFramebuffers);
    LOAD_SYM(glTexParameteri);
    LOAD_SYM(glEGLImageTargetTexture2DOES);
    LOAD_SYM(glEGLImageTargetRenderbufferStorageOES);
#undef LOAD_SYM

    if (g_api.eglGetProcAddress) {
#define LOAD_EXT(field) *(void **)(&g_api.field) = (void *)g_api.eglGetProcAddress(#field)
        LOAD_EXT(eglGetPlatformDisplayEXT);
        LOAD_EXT(eglCreatePlatformWindowSurfaceEXT);
        LOAD_EXT(eglQueryDmaBufFormatsEXT);
        LOAD_EXT(eglQueryDmaBufModifiersEXT);
        LOAD_EXT(eglSwapBuffersWithDamageKHR);
        LOAD_EXT(eglSwapBuffersWithDamageEXT);
        if (!g_api.glEGLImageTargetTexture2DOES) LOAD_EXT(glEGLImageTargetTexture2DOES);
        if (!g_api.glEGLImageTargetRenderbufferStorageOES) LOAD_EXT(glEGLImageTargetRenderbufferStorageOES);
#undef LOAD_EXT
    }
}

MALEOON_INTERNAL const struct hisi_egl_api *egl_api(void) {
    pthread_once(&g_api_once, init_egl_api_once);
    return &g_api;
}

static EGLint *convert_attribs(const EGLAttrib *in, EGLint *buf, size_t cap) {
    if (!in) return NULL;
    size_t i = 0;
    while (in[i] != EGL_NONE && i + 2 < cap) {
        buf[i] = (EGLint)in[i];
        buf[i + 1] = (EGLint)in[i + 1];
        i += 2;
    }
    buf[i] = EGL_NONE;
    return buf;
}


/* ==================== Core & Extension EGL implementations ==================== */
static EGLenum m_findNativeDisplayPlatform(void *native_display) {
    if (!native_display || maleoon_is_xserver_process()) return EGL_NONE;
    if (is_wl_display_ptr(native_display)) return EGL_PLATFORM_WAYLAND_KHR;
    int foreign = 0;
    if (is_gbm_device_ptr(native_display) && unwrap_maleoon_gbm_device(native_display, &foreign) && !foreign) {
        return EGL_PLATFORM_GBM_KHR;
    }
    return EGL_NONE;
}

static EGLDisplay m_getPlatformDisplay(EGLenum platform, void *nativeDisplay, const EGLAttrib *attrib_list) {
    if (maleoon_is_xserver_process()) {
        if (maleoon_debug_enabled()) {
            fprintf(stderr, "[GLVND-MALEOON] Skipping X server process (%s); deferring to Mesa\n",
                    program_invocation_short_name ? program_invocation_short_name : "?");
        }
        return EGL_NO_DISPLAY;
    }
    if (!maleoon_has_hvgr_rw()) {
        return EGL_NO_DISPLAY;
    }
    if (platform == EGL_PLATFORM_X11_KHR || platform == EGL_PLATFORM_XCB_EXT ||
        platform == EGL_PLATFORM_SURFACELESS_MESA) {
        return EGL_NO_DISPLAY;
    }
    if (platform == EGL_PLATFORM_DEVICE_EXT) {
        if (nativeDisplay != &maleoon_device_obj) return EGL_NO_DISPLAY;
        platform = EGL_PLATFORM_GBM_KHR;
        nativeDisplay = NULL;
    }
    if (platform == EGL_NONE) {
        const char *qpa = getenv("QT_QPA_PLATFORM");
        if (qpa && strncmp(qpa, "xcb", 3) == 0) return EGL_NO_DISPLAY;
        if (!nativeDisplay && !getenv("WAYLAND_DISPLAY")) return EGL_NO_DISPLAY;
        if (nativeDisplay && !is_wl_display_ptr(nativeDisplay) && !is_gbm_device_ptr(nativeDisplay)) {
            return EGL_NO_DISPLAY;
        }
    }
    if (!maleoon_hisi_handle()) return EGL_NO_DISPLAY;
    const struct hisi_egl_api *api = egl_api();

    void *real_native = nativeDisplay;
    if (platform == EGL_PLATFORM_GBM_KHR || is_gbm_device_ptr(nativeDisplay)) {
        if (!nativeDisplay) {
            real_native = get_default_hisi_gbm_dev();
            if (!real_native) return EGL_NO_DISPLAY;
        } else {
            int foreign = 0;
            real_native = unwrap_maleoon_gbm_device(nativeDisplay, &foreign);
            if (foreign || !real_native) return EGL_NO_DISPLAY;
        }
        platform = EGL_PLATFORM_GBM_KHR;
    }

    EGLDisplay dpy = EGL_NO_DISPLAY;
    if (platform != EGL_NONE && api->eglGetPlatformDisplayEXT) {
        EGLint buf[64];
        EGLint *a = NULL;
        if (attrib_list) {
            size_t j = 0;
            for (size_t i = 0; attrib_list[i] != EGL_NONE && j + 2 < 64; i += 2) {
                if (attrib_list[i] == EGL_DEVICE_EXT) {
                    if ((void *)(uintptr_t)attrib_list[i + 1] != &maleoon_device_obj) return EGL_NO_DISPLAY;
                    continue;
                }
                buf[j++] = (EGLint)attrib_list[i];
                buf[j++] = (EGLint)attrib_list[i + 1];
            }
            buf[j] = EGL_NONE;
            a = buf;
        }
        dpy = api->eglGetPlatformDisplayEXT(platform, real_native, a);
    } else if (api->eglGetDisplay) {
        dpy = api->eglGetDisplay(real_native);
    }
    if (dpy) {
        record_dpy_platform(dpy, platform == EGL_NONE ? EGL_PLATFORM_WAYLAND_KHR : platform);
    }
    if (maleoon_debug_enabled()) {
        fprintf(stderr, "[GLVND-MALEOON] getPlatformDisplay(0x%x, %p) -> %p\n", platform, nativeDisplay, dpy);
    }
    return dpy;
}

static EGLBoolean m_eglTerminate(EGLDisplay dpy) {
    const struct hisi_egl_api *api = egl_api();
    EGLBoolean ok = api->eglTerminate ? api->eglTerminate(dpy) : EGL_FALSE;
    if (ok) forget_dpy_platform(dpy);
    return ok;
}

/*
 * Synchronize libGFX_hisi's async background wl_surface.attach + commit with
 * eglSwapBuffers* on Wayland displays. This prevents toolkits (Qt6/plasmashell
 * popups) from hiding/unmapping/recreating an xdg_surface before the frame
 * commit leaves libGFX_hisi's worker thread, eliminating xdg_surface error 3
 * at the root cause without requiring LD_PRELOAD on the host process.
 */
struct wl_commit_sync_api {
    uint64_t (*commit_seq_for)(void *);
    int (*wait_commit_for)(void *, uint64_t, int);
    int disabled;
};
static struct wl_commit_sync_api g_wl_sync;
static pthread_once_t g_wl_sync_once = PTHREAD_ONCE_INIT;

#define MAX_WL_SURF_MAP 128
static struct { EGLSurface egl_surf; void *wl_surf; } g_wl_surf_map[MAX_WL_SURF_MAP];
static pthread_mutex_t g_wl_surf_map_mu = PTHREAD_MUTEX_INITIALIZER;

static void *extract_wl_surface(void *native_win) {
    if (!native_win) return NULL;
    struct upstream_wl_egl_window *w = (struct upstream_wl_egl_window *)native_win;
    if (w->version == WL_EGL_WINDOW_VERSION && w->surface != NULL &&
        w->width > 0 && w->height > 0 && w->width < 32768 && w->height < 32768) {
        return w->surface;
    }
    return NULL;
}

static void record_wl_surf(EGLSurface egl_surf, void *wl_surf) {
    if (!egl_surf || !wl_surf) return;
    pthread_mutex_lock(&g_wl_surf_map_mu);
    int free_slot = -1;
    for (int i = 0; i < MAX_WL_SURF_MAP; i++) {
        if (g_wl_surf_map[i].egl_surf == egl_surf) {
            g_wl_surf_map[i].wl_surf = wl_surf;
            pthread_mutex_unlock(&g_wl_surf_map_mu);
            return;
        }
        if (!g_wl_surf_map[i].egl_surf && free_slot < 0) free_slot = i;
    }
    if (free_slot >= 0) {
        g_wl_surf_map[free_slot].egl_surf = egl_surf;
        g_wl_surf_map[free_slot].wl_surf = wl_surf;
    }
    pthread_mutex_unlock(&g_wl_surf_map_mu);
}

static void forget_wl_surf(EGLSurface egl_surf) {
    if (!egl_surf) return;
    pthread_mutex_lock(&g_wl_surf_map_mu);
    for (int i = 0; i < MAX_WL_SURF_MAP; i++) {
        if (g_wl_surf_map[i].egl_surf == egl_surf) {
            g_wl_surf_map[i].egl_surf = NULL;
            g_wl_surf_map[i].wl_surf = NULL;
            break;
        }
    }
    pthread_mutex_unlock(&g_wl_surf_map_mu);
}

static void *lookup_wl_surf(EGLSurface egl_surf) {
    if (!egl_surf) return NULL;
    void *ws = NULL;
    pthread_mutex_lock(&g_wl_surf_map_mu);
    for (int i = 0; i < MAX_WL_SURF_MAP; i++) {
        if (g_wl_surf_map[i].egl_surf == egl_surf) {
            ws = g_wl_surf_map[i].wl_surf;
            break;
        }
    }
    pthread_mutex_unlock(&g_wl_surf_map_mu);
    return ws;
}

static void init_wl_sync_once(void) {
    const char *env = getenv("MALEOON_ASYNC_SWAP");
    if (env && env[0] == '1') {
        g_wl_sync.disabled = 1;
        return;
    }
    void *wh = dlopen("libmaleoon_wl_cli.so.0", RTLD_LAZY | RTLD_NOLOAD);
    if (wh) {
        *(void **)(&g_wl_sync.commit_seq_for) = dlsym(wh, "maleoon_wl_commit_seq_for");
        *(void **)(&g_wl_sync.wait_commit_for) = dlsym(wh, "maleoon_wl_wait_commit_for");
    }
}

static inline uint64_t wl_swap_begin(EGLDisplay dpy, EGLSurface surf, void **wl_surf_out, int *want_wait) {
    *want_wait = 0;
    *wl_surf_out = NULL;
    if (lookup_dpy_platform(dpy) != EGL_PLATFORM_WAYLAND_KHR) return 0;
    pthread_once(&g_wl_sync_once, init_wl_sync_once);
    if (g_wl_sync.disabled || !g_wl_sync.commit_seq_for || !g_wl_sync.wait_commit_for) return 0;
    void *ws = lookup_wl_surf(surf);
    *wl_surf_out = ws;
    *want_wait = 1;
    return g_wl_sync.commit_seq_for(ws);
}

static inline void wl_swap_end(int want_wait, void *wl_surf, uint64_t prev_seq, EGLBoolean ok) {
    if (ok && want_wait && g_wl_sync.wait_commit_for) {
        g_wl_sync.wait_commit_for(wl_surf, prev_seq, 40);
    }
}

static EGLBoolean m_eglSwapBuffers(EGLDisplay dpy, EGLSurface surf) {
    const struct hisi_egl_api *api = egl_api();
    if (!api->eglSwapBuffers) return EGL_FALSE;
    int want_wait = 0;
    void *ws = NULL;
    uint64_t seq = wl_swap_begin(dpy, surf, &ws, &want_wait);
    EGLBoolean ok = api->eglSwapBuffers(dpy, surf);
    wl_swap_end(want_wait, ws, seq, ok);
    return ok;
}

static EGLBoolean m_eglSwapBuffersWithDamageKHR(EGLDisplay dpy, EGLSurface surf,
                                                const EGLint *rects, EGLint n_rects) {
    const struct hisi_egl_api *api = egl_api();
    int want_wait = 0;
    void *ws = NULL;
    uint64_t seq = wl_swap_begin(dpy, surf, &ws, &want_wait);
    EGLBoolean ok = api->eglSwapBuffersWithDamageKHR
                        ? api->eglSwapBuffersWithDamageKHR(dpy, surf, rects, n_rects)
                        : (api->eglSwapBuffers ? api->eglSwapBuffers(dpy, surf) : EGL_FALSE);
    wl_swap_end(want_wait, ws, seq, ok);
    return ok;
}

static EGLBoolean m_eglSwapBuffersWithDamageEXT(EGLDisplay dpy, EGLSurface surf,
                                                const EGLint *rects, EGLint n_rects) {
    const struct hisi_egl_api *api = egl_api();
    int want_wait = 0;
    void *ws = NULL;
    uint64_t seq = wl_swap_begin(dpy, surf, &ws, &want_wait);
    EGLBoolean ok = api->eglSwapBuffersWithDamageEXT
                        ? api->eglSwapBuffersWithDamageEXT(dpy, surf, rects, n_rects)
                        : (api->eglSwapBuffers ? api->eglSwapBuffers(dpy, surf) : EGL_FALSE);
    wl_swap_end(want_wait, ws, seq, ok);
    return ok;
}

static EGLBoolean m_eglDestroySurface(EGLDisplay dpy, EGLSurface surf) {
    forget_wl_surf(surf);
    const struct hisi_egl_api *api = egl_api();
    return api->eglDestroySurface ? api->eglDestroySurface(dpy, surf) : EGL_FALSE;
}

static EGLBoolean m_getSupportsAPI(EGLenum api) {
    return (api == EGL_OPENGL_ES_API) ? EGL_TRUE : EGL_FALSE;
}

static const char *m_getVendorString(int name) {
    if (name == __EGL_VENDOR_STRING_PLATFORM_EXTENSIONS) {
        return "EGL_KHR_platform_wayland EGL_EXT_platform_wayland "
               "EGL_KHR_platform_gbm EGL_MESA_platform_gbm "
               "EGL_EXT_device_query EGL_EXT_device_enumeration "
               "EGL_EXT_device_base EGL_EXT_explicit_device EGL_EXT_platform_device";
    }
    return NULL;
}

static EGLBoolean m_eglChooseConfig(EGLDisplay dpy, const EGLint *attribs, EGLConfig *configs,
                                    EGLint config_size, EGLint *num_config) {
    const struct hisi_egl_api *api = egl_api();
    if (!api->eglChooseConfig) return EGL_FALSE;
    EGLBoolean ok = api->eglChooseConfig(dpy, attribs, configs, config_size, num_config);
    if (ok && num_config && *num_config > 0) return ok;

    if (attribs) {
        EGLint patched[66];
        int j = 0;
        for (int i = 0; attribs[i] != EGL_NONE && i < 64 && j + 2 < 66; i += 2) {
            EGLint k = attribs[i], v = attribs[i + 1];
            if (k == 0x3040 /* EGL_RENDERABLE_TYPE */) {
                if (v & 0x0008) v = (v & ~0x0008) | 0x0004;
                if (v == 0) v = 0x0004;
            }
            if (k == 0x3033 /* EGL_SURFACE_TYPE */) {
                v = 0x0004;
            }
            patched[j++] = k;
            patched[j++] = v;
        }
        patched[j] = EGL_NONE;
        ok = api->eglChooseConfig(dpy, patched, configs, config_size, num_config);
        if (ok && num_config && *num_config > 0) return ok;
    }

    const EGLint minimal[] = { 0x3033, 0x0004, 0x3040, 0x0004, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, EGL_NONE };
    return api->eglChooseConfig(dpy, minimal, configs, config_size, num_config);
}

static EGLContext m_eglCreateContext(EGLDisplay dpy, EGLConfig config, EGLContext share_context,
                                     const EGLint *attrib_list) {
    const struct hisi_egl_api *api = egl_api();
    if (!api->eglCreateContext) return EGL_NO_CONTEXT;

    EGLenum cur_api = g_exports ? g_exports->getCurrentApi() : EGL_OPENGL_ES_API;
    if (cur_api != EGL_OPENGL_ES_API) {
        if (g_exports) g_exports->setEGLError(EGL_BAD_PARAMETER);
        return EGL_NO_CONTEXT;
    }

    if (attrib_list) {
        for (int i = 0; attrib_list[i] != EGL_NONE && i < 32; i += 2) {
            if (attrib_list[i] == EGL_CONTEXT_OPENGL_PROFILE_MASK) {
                if (g_exports) g_exports->setEGLError(EGL_BAD_ATTRIBUTE);
                return EGL_NO_CONTEXT;
            }
        }
    }

    if (api->eglBindAPI) api->eglBindAPI(EGL_OPENGL_ES_API);
    EGLContext ctx = api->eglCreateContext(dpy, config, share_context, attrib_list);
    if (ctx) return ctx;

    EGLint major = 2;
    if (attrib_list) {
        for (int i = 0; attrib_list[i] != EGL_NONE && i < 32; i += 2) {
            if (attrib_list[i] == EGL_CONTEXT_MAJOR_VERSION) major = attrib_list[i + 1];
        }
    }
    if (major > 3) major = 3;
    if (major < 2) major = 2;

    EGLConfig use_cfg = config;
    if (!use_cfg && api->eglChooseConfig) {
        const EGLint minimal[] = { 0x3033, 0x0004, 0x3040, 0x0004, 0x3024, 8, 0x3023, 8, 0x3022, 8, 0x3021, 8, EGL_NONE };
        EGLint n = 0;
        api->eglChooseConfig(dpy, minimal, &use_cfg, 1, &n);
    }

    EGLint clean[] = { EGL_CONTEXT_CLIENT_VERSION, major, EGL_NONE };
    ctx = api->eglCreateContext(dpy, use_cfg, share_context, clean);
    if (!ctx && major > 2) {
        clean[1] = 2;
        ctx = api->eglCreateContext(dpy, use_cfg, share_context, clean);
    }
    return ctx;
}

static EGLSurface m_eglCreateWindowSurface(EGLDisplay dpy, EGLConfig cfg, void *win, const EGLint *attribs) {
    const struct hisi_egl_api *api = egl_api();
    void *ws = (lookup_dpy_platform(dpy) == EGL_PLATFORM_WAYLAND_KHR) ? extract_wl_surface(win) : NULL;
    EGLSurface s = api->eglCreateWindowSurface ? api->eglCreateWindowSurface(dpy, cfg, adapt_native_window(dpy, win), attribs) : EGL_NO_SURFACE;
    if (s != EGL_NO_SURFACE && ws) record_wl_surf(s, ws);
    return s;
}

static EGLSurface m_eglCreatePlatformWindowSurface(EGLDisplay dpy, EGLConfig cfg, void *win,
                                                   const EGLAttrib *attribs) {
    EGLint buf[64];
    EGLint *a = convert_attribs(attribs, buf, 64);
    void *ws = (lookup_dpy_platform(dpy) == EGL_PLATFORM_WAYLAND_KHR) ? extract_wl_surface(win) : NULL;
    void *hw = adapt_native_window(dpy, win);
    const struct hisi_egl_api *api = egl_api();
    EGLSurface s = api->eglCreatePlatformWindowSurfaceEXT
                       ? api->eglCreatePlatformWindowSurfaceEXT(dpy, cfg, hw, a)
                       : (api->eglCreateWindowSurface ? api->eglCreateWindowSurface(dpy, cfg, hw, a) : EGL_NO_SURFACE);
    if (s != EGL_NO_SURFACE && ws) record_wl_surf(s, ws);
    return s;
}

static EGLSurface m_eglCreatePlatformWindowSurfaceEXT(EGLDisplay dpy, EGLConfig cfg, void *win,
                                                      const EGLint *attribs) {
    void *ws = (lookup_dpy_platform(dpy) == EGL_PLATFORM_WAYLAND_KHR) ? extract_wl_surface(win) : NULL;
    void *hw = adapt_native_window(dpy, win);
    const struct hisi_egl_api *api = egl_api();
    EGLSurface s = api->eglCreatePlatformWindowSurfaceEXT
                       ? api->eglCreatePlatformWindowSurfaceEXT(dpy, cfg, hw, attribs)
                       : (api->eglCreateWindowSurface ? api->eglCreateWindowSurface(dpy, cfg, hw, attribs) : EGL_NO_SURFACE);
    if (s != EGL_NO_SURFACE && ws) record_wl_surf(s, ws);
    return s;
}

static EGLSurface m_eglCreatePlatformPixmapSurface(EGLDisplay dpy, EGLConfig cfg, void *pix,
                                                   const EGLAttrib *attribs) {
    EGLint buf[64];
    EGLint *a = convert_attribs(attribs, buf, 64);
    const struct hisi_egl_api *api = egl_api();
    return api->eglCreatePixmapSurface ? api->eglCreatePixmapSurface(dpy, cfg, pix, a) : EGL_NO_SURFACE;
}

static EGLImageKHR m_eglCreateImageKHR(EGLDisplay dpy, EGLContext ctx, EGLenum target, void *buffer,
                                       const EGLint *attribs) {
    const struct hisi_egl_api *api = egl_api();
    void *real_buf = (target == EGL_NATIVE_PIXMAP_KHR) ? unwrap_maleoon_gbm_bo(buffer) : buffer;
    EGLImageKHR img = api->eglCreateImageKHR ? api->eglCreateImageKHR(dpy, ctx, target, real_buf, attribs) : EGL_NO_IMAGE;
    if (img != EGL_NO_IMAGE && target == EGL_LINUX_DMA_BUF_EXT_VAL) {
        dmabuf_track_image_create(img, dmabuf_attribs_is_xr24(attribs));
    }
    return img;
}

static EGLImage m_eglCreateImage(EGLDisplay dpy, EGLContext ctx, EGLenum target, void *buffer,
                                 const EGLAttrib *attribs) {
    EGLint buf[64];
    return m_eglCreateImageKHR(dpy, ctx, target, buffer, convert_attribs(attribs, buf, 64));
}

static EGLBoolean m_eglDestroyImage(EGLDisplay dpy, EGLImage img) {
    dmabuf_track_image_destroy(img);
    const struct hisi_egl_api *api = egl_api();
    return api->eglDestroyImageKHR ? api->eglDestroyImageKHR(dpy, img) : EGL_FALSE;
}

static EGLSync m_eglCreateSync(EGLDisplay dpy, EGLenum type, const EGLAttrib *attribs) {
    EGLint buf[64];
    return m_eglCreateSyncKHR(dpy, type, convert_attribs(attribs, buf, 64));
}

static EGLBoolean m_eglDestroySync(EGLDisplay dpy, EGLSync sync) {
    return m_eglDestroySyncKHR(dpy, sync);
}

static EGLint m_eglClientWaitSync(EGLDisplay dpy, EGLSync sync, EGLint flags, EGLTime timeout) {
    return m_eglClientWaitSyncKHR(dpy, sync, flags, timeout);
}

static EGLBoolean m_eglWaitSync(EGLDisplay dpy, EGLSync sync, EGLint flags) {
    return m_eglWaitSyncKHR(dpy, sync, flags) ? EGL_TRUE : EGL_FALSE;
}

static EGLBoolean m_eglGetSyncAttrib(EGLDisplay dpy, EGLSync sync, EGLint attribute, EGLAttrib *value) {
    EGLint v = 0;
    if (m_eglGetSyncAttribKHR(dpy, sync, attribute, &v)) {
        if (value) *value = (EGLAttrib)v;
        return EGL_TRUE;
    }
    return EGL_FALSE;
}

static EGLBoolean m_eglQueryDmaBufFormatsEXT(EGLDisplay dpy, EGLint max_formats,
                                             EGLint *formats, EGLint *num_formats) {
    if (!num_formats) return EGL_FALSE;
    const struct hisi_egl_api *api = egl_api();
    if (!api->eglQueryDmaBufFormatsEXT) return EGL_FALSE;

    EGLint total = 0;
    if (!api->eglQueryDmaBufFormatsEXT(dpy, 0, NULL, &total) || total < 0) return EGL_FALSE;
    if (max_formats <= 0 || !formats) {
        *num_formats = total;
        return EGL_TRUE;
    }

    EGLint cap = (max_formats < total) ? max_formats : total;
    /* libGFX_hisi quirk: if *num_formats is 0 on entry, it can leave it 0 */
    EGLint out_n = cap;
    if (!api->eglQueryDmaBufFormatsEXT(dpy, cap, formats, &out_n)) return EGL_FALSE;
    *num_formats = (out_n > 0 && out_n <= cap) ? out_n : cap;
    return EGL_TRUE;
}

static EGLBoolean m_eglQueryDmaBufModifiersEXT(EGLDisplay dpy, EGLint format, EGLint max_modifiers,
                                               EGLuint64KHR *modifiers, EGLBoolean *external_only,
                                               EGLint *num_modifiers) {
    if (!num_modifiers) return EGL_FALSE;
    const struct hisi_egl_api *api = egl_api();
    if (!api->eglQueryDmaBufModifiersEXT) return EGL_FALSE;

    EGLint raw_n = 0;
    if (!api->eglQueryDmaBufModifiersEXT(dpy, format, 0, NULL, NULL, &raw_n) || raw_n < 0) return EGL_FALSE;

    EGLuint64KHR list[32];
    EGLBoolean ext_list[32];
    EGLint count = 0;

    if (raw_n > 0) {
        EGLint fetch = (raw_n < 31) ? raw_n : 31;
        EGLint tmp_n = fetch;
        memset(list, 0, sizeof(list));
        memset(ext_list, 0, sizeof(ext_list));
        if (!api->eglQueryDmaBufModifiersEXT(dpy, format, fetch, list, ext_list, &tmp_n)) return EGL_FALSE;
        /* libGFX_hisi never writes *num_modifiers when modifiers != NULL */
        count = fetch;
    }

    /*
     * libGFX_hisi omits DRM_FORMAT_MOD_LINEAR (0x0) from RGB/RGBA formats
     * (reporting only Huawei HEBC 0x0900000000000002), even though its
     * eglCreateImageKHR(EGL_LINUX_DMA_BUF_EXT) imports linear buffers cleanly.
     * KWin <= 6.4 (e.g. Debian 13 Plasma 6.3.6) requires DRM_FORMAT_MOD_LINEAR
     * in EglDisplay::queryImportFormats() when KWIN_DRM_USE_MODIFIERS=0;
     * prepend linear (0x0) so linear scanout buffers negotiate properly.
     */
    int has_linear = 0;
    for (EGLint i = 0; i < count; i++) {
        if (list[i] == 0ULL) { has_linear = 1; break; }
    }
    if (count > 0 && !has_linear && count < 32) {
        memmove(&list[1], &list[0], (size_t)count * sizeof(list[0]));
        memmove(&ext_list[1], &ext_list[0], (size_t)count * sizeof(ext_list[0]));
        list[0] = 0ULL;
        ext_list[0] = EGL_FALSE;
        count++;
    }

    if (max_modifiers <= 0 || !modifiers) {
        *num_modifiers = count;
        return EGL_TRUE;
    }

    EGLint out_n = (max_modifiers < count) ? max_modifiers : count;
    for (EGLint i = 0; i < out_n; i++) {
        modifiers[i] = list[i];
        if (external_only) external_only[i] = ext_list[i];
    }
    *num_modifiers = out_n;
    return EGL_TRUE;
}

/* EGL_EXT_device_query / EGL_EXT_device_enumeration / EGL_EXT_device_drm */
static EGLBoolean m_eglQueryDisplayAttribEXT(EGLDisplay dpy, EGLint attribute, EGLAttrib *value) {
    if (!dpy || !value) return EGL_FALSE;
    if (attribute == EGL_DEVICE_EXT) {
        *value = (EGLAttrib)(uintptr_t)&maleoon_device_obj;
        if (g_exports && g_abi_minor >= 2 && g_exports->setVendorForDevice) {
            g_exports->setVendorForDevice(&maleoon_device_obj, g_vendor);
        }
        return EGL_TRUE;
    }
    return EGL_FALSE;
}

static EGLBoolean m_eglQueryDevicesEXT(EGLint max_devices, EGLDeviceEXT *devices, EGLint *num_devices) {
    if (!num_devices) return EGL_FALSE;
    if (maleoon_is_xserver_process() || !maleoon_has_hvgr_rw()) {
        *num_devices = 0;
        return EGL_TRUE;
    }
    if (devices && max_devices > 0) {
        devices[0] = &maleoon_device_obj;
        if (g_exports && g_abi_minor >= 2 && g_exports->setVendorForDevice) {
            g_exports->setVendorForDevice(&maleoon_device_obj, g_vendor);
        }
        *num_devices = 1;
    } else {
        *num_devices = 1;
    }
    return EGL_TRUE;
}

static const char *m_eglQueryDeviceStringEXT(EGLDeviceEXT device, EGLint name) {
    if (device != &maleoon_device_obj) return NULL;
    if (name == EGL_EXTENSIONS) return "EGL_EXT_device_drm EGL_EXT_device_drm_render_node";
    if (name == EGL_DRM_DEVICE_FILE_EXT) return maleoon_hisi_card_node();
    if (name == EGL_DRM_RENDER_NODE_FILE_EXT) return maleoon_hisi_render_node();
    return NULL;
}

static EGLBoolean m_eglQueryDeviceAttribEXT(EGLDeviceEXT device, EGLint attribute, EGLAttrib *value) {
    (void)device; (void)attribute; (void)value;
    return EGL_FALSE;
}

/* Safe no-op stubs for stripped legacy EGL_WL_bind_wayland_display */
static EGLBoolean m_eglBindWaylandDisplayWL(EGLDisplay dpy, void *display) {
    (void)dpy; (void)display;
    if (g_exports) g_exports->setEGLError(EGL_BAD_PARAMETER);
    return EGL_FALSE;
}

static EGLBoolean m_eglUnbindWaylandDisplayWL(EGLDisplay dpy, void *display) {
    (void)dpy; (void)display;
    if (g_exports) g_exports->setEGLError(EGL_BAD_PARAMETER);
    return EGL_FALSE;
}

static EGLBoolean m_eglQueryWaylandBufferWL(EGLDisplay dpy, void *buffer, EGLint attribute, EGLint *value) {
    (void)dpy; (void)buffer; (void)attribute; (void)value;
    if (g_exports) g_exports->setEGLError(EGL_BAD_PARAMETER);
    return EGL_FALSE;
}

/* ==================== GLVND Dynamic EGL Extension Dispatch Stubs ==================== */
enum {
    DI_eglCreateImageKHR = 0,
    DI_eglDestroyImageKHR,
    DI_eglCreateSyncKHR,
    DI_eglDestroySyncKHR,
    DI_eglClientWaitSyncKHR,
    DI_eglWaitSyncKHR,
    DI_eglGetSyncAttribKHR,
    DI_eglDupNativeFenceFDANDROID,
    DI_eglCreatePlatformWindowSurfaceEXT,
    DI_eglQueryDmaBufFormatsEXT,
    DI_eglQueryDmaBufModifiersEXT,
    DI_eglSetDamageRegionKHR,
    DI_eglSwapBuffersWithDamageKHR,
    DI_eglSwapBuffersWithDamageEXT,
    DI_eglQueryDisplayAttribEXT,
    DI_eglQueryDeviceStringEXT,
    DI_eglQueryDeviceAttribEXT,
    DI_eglBindWaylandDisplayWL,
    DI_eglUnbindWaylandDisplayWL,
    DI_eglQueryWaylandBufferWL,
    DI_COUNT
};
static int g_disp_idx[DI_COUNT];

static void *fetch_dpy_fn(EGLDisplay dpy, int idx_enum) {
    g_exports->threadInit();
    __EGLvendorInfo *v = g_exports->getVendorFromDisplay(dpy);
    if (!v) { g_exports->setEGLError(EGL_BAD_DISPLAY); return NULL; }
    void *fn = (void *)g_exports->fetchDispatchEntry(v, g_disp_idx[idx_enum]);
    if (!fn) { g_exports->setEGLError(EGL_BAD_PARAMETER); return NULL; }
    g_exports->setLastVendor(v);
    return fn;
}

static EGLImageKHR disp_eglCreateImageKHR(EGLDisplay dpy, EGLContext ctx, EGLenum target, void *buf, const EGLint *attr) {
    EGLImageKHR (*fn)(EGLDisplay, EGLContext, EGLenum, void *, const EGLint *) = fetch_dpy_fn(dpy, DI_eglCreateImageKHR);
    return fn ? fn(dpy, ctx, target, buf, attr) : EGL_NO_IMAGE;
}
static EGLBoolean disp_eglDestroyImageKHR(EGLDisplay dpy, EGLImageKHR img) {
    EGLBoolean (*fn)(EGLDisplay, EGLImageKHR) = fetch_dpy_fn(dpy, DI_eglDestroyImageKHR);
    return fn ? fn(dpy, img) : EGL_FALSE;
}
static EGLSyncKHR disp_eglCreateSyncKHR(EGLDisplay dpy, EGLenum type, const EGLint *attr) {
    EGLSyncKHR (*fn)(EGLDisplay, EGLenum, const EGLint *) = fetch_dpy_fn(dpy, DI_eglCreateSyncKHR);
    return fn ? fn(dpy, type, attr) : EGL_NO_SYNC;
}
static EGLBoolean disp_eglDestroySyncKHR(EGLDisplay dpy, EGLSyncKHR sync) {
    EGLBoolean (*fn)(EGLDisplay, EGLSyncKHR) = fetch_dpy_fn(dpy, DI_eglDestroySyncKHR);
    return fn ? fn(dpy, sync) : EGL_FALSE;
}
static EGLint disp_eglClientWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags, EGLTimeKHR timeout) {
    EGLint (*fn)(EGLDisplay, EGLSyncKHR, EGLint, EGLTimeKHR) = fetch_dpy_fn(dpy, DI_eglClientWaitSyncKHR);
    return fn ? fn(dpy, sync, flags, timeout) : 0;
}
static EGLint disp_eglWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags) {
    EGLint (*fn)(EGLDisplay, EGLSyncKHR, EGLint) = fetch_dpy_fn(dpy, DI_eglWaitSyncKHR);
    return fn ? fn(dpy, sync, flags) : 0;
}
static EGLBoolean disp_eglGetSyncAttribKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint attr, EGLint *val) {
    EGLBoolean (*fn)(EGLDisplay, EGLSyncKHR, EGLint, EGLint *) = fetch_dpy_fn(dpy, DI_eglGetSyncAttribKHR);
    return fn ? fn(dpy, sync, attr, val) : EGL_FALSE;
}
static EGLint disp_eglDupNativeFenceFDANDROID(EGLDisplay dpy, EGLSyncKHR sync) {
    EGLint (*fn)(EGLDisplay, EGLSyncKHR) = fetch_dpy_fn(dpy, DI_eglDupNativeFenceFDANDROID);
    return fn ? fn(dpy, sync) : EGL_NO_NATIVE_FENCE_FD_ANDROID;
}
static EGLSurface disp_eglCreatePlatformWindowSurfaceEXT(EGLDisplay dpy, EGLConfig cfg, void *win, const EGLint *attr) {
    EGLSurface (*fn)(EGLDisplay, EGLConfig, void *, const EGLint *) = fetch_dpy_fn(dpy, DI_eglCreatePlatformWindowSurfaceEXT);
    return fn ? fn(dpy, cfg, win, attr) : EGL_NO_SURFACE;
}
static EGLBoolean disp_eglQueryDmaBufFormatsEXT(EGLDisplay dpy, EGLint max_f, EGLint *fmts, EGLint *num_f) {
    EGLBoolean (*fn)(EGLDisplay, EGLint, EGLint *, EGLint *) = fetch_dpy_fn(dpy, DI_eglQueryDmaBufFormatsEXT);
    return fn ? fn(dpy, max_f, fmts, num_f) : EGL_FALSE;
}
static EGLBoolean disp_eglQueryDmaBufModifiersEXT(EGLDisplay dpy, EGLint fmt, EGLint max_m, EGLuint64KHR *mods, EGLBoolean *ext, EGLint *num_m) {
    EGLBoolean (*fn)(EGLDisplay, EGLint, EGLint, EGLuint64KHR *, EGLBoolean *, EGLint *) = fetch_dpy_fn(dpy, DI_eglQueryDmaBufModifiersEXT);
    return fn ? fn(dpy, fmt, max_m, mods, ext, num_m) : EGL_FALSE;
}
static EGLBoolean disp_eglSetDamageRegionKHR(EGLDisplay dpy, EGLSurface surf, EGLint *rects, EGLint n_rects) {
    EGLBoolean (*fn)(EGLDisplay, EGLSurface, EGLint *, EGLint) = fetch_dpy_fn(dpy, DI_eglSetDamageRegionKHR);
    return fn ? fn(dpy, surf, rects, n_rects) : EGL_FALSE;
}
static EGLBoolean disp_eglSwapBuffersWithDamageKHR(EGLDisplay dpy, EGLSurface surf, const EGLint *rects, EGLint n_rects) {
    EGLBoolean (*fn)(EGLDisplay, EGLSurface, const EGLint *, EGLint) = fetch_dpy_fn(dpy, DI_eglSwapBuffersWithDamageKHR);
    return fn ? fn(dpy, surf, rects, n_rects) : EGL_FALSE;
}
static EGLBoolean disp_eglSwapBuffersWithDamageEXT(EGLDisplay dpy, EGLSurface surf, const EGLint *rects, EGLint n_rects) {
    EGLBoolean (*fn)(EGLDisplay, EGLSurface, const EGLint *, EGLint) = fetch_dpy_fn(dpy, DI_eglSwapBuffersWithDamageEXT);
    return fn ? fn(dpy, surf, rects, n_rects) : EGL_FALSE;
}
static EGLBoolean disp_eglQueryDisplayAttribEXT(EGLDisplay dpy, EGLint attr, EGLAttrib *val) {
    EGLBoolean (*fn)(EGLDisplay, EGLint, EGLAttrib *) = fetch_dpy_fn(dpy, DI_eglQueryDisplayAttribEXT);
    return fn ? fn(dpy, attr, val) : EGL_FALSE;
}
static const char *disp_eglQueryDeviceStringEXT(EGLDeviceEXT dev, EGLint name) {
    g_exports->threadInit();
    __EGLvendorInfo *v = g_exports->getVendorFromDevice(dev);
    if (!v) { g_exports->setEGLError(EGL_BAD_PARAMETER); return NULL; }
    const char *(*fn)(EGLDeviceEXT, EGLint) =
        (const char *(*)(EGLDeviceEXT, EGLint))g_exports->fetchDispatchEntry(v, g_disp_idx[DI_eglQueryDeviceStringEXT]);
    if (!fn) { g_exports->setEGLError(EGL_BAD_PARAMETER); return NULL; }
    g_exports->setLastVendor(v);
    return fn(dev, name);
}
static EGLBoolean disp_eglQueryDeviceAttribEXT(EGLDeviceEXT dev, EGLint attr, EGLAttrib *val) {
    g_exports->threadInit();
    __EGLvendorInfo *v = g_exports->getVendorFromDevice(dev);
    if (!v) { g_exports->setEGLError(EGL_BAD_PARAMETER); return EGL_FALSE; }
    EGLBoolean (*fn)(EGLDeviceEXT, EGLint, EGLAttrib *) =
        (EGLBoolean (*)(EGLDeviceEXT, EGLint, EGLAttrib *))g_exports->fetchDispatchEntry(v, g_disp_idx[DI_eglQueryDeviceAttribEXT]);
    if (!fn) { g_exports->setEGLError(EGL_BAD_PARAMETER); return EGL_FALSE; }
    g_exports->setLastVendor(v);
    return fn(dev, attr, val);
}
static EGLBoolean disp_eglBindWaylandDisplayWL(EGLDisplay dpy, void *display) {
    EGLBoolean (*fn)(EGLDisplay, void *) = fetch_dpy_fn(dpy, DI_eglBindWaylandDisplayWL);
    return fn ? fn(dpy, display) : EGL_FALSE;
}
static EGLBoolean disp_eglUnbindWaylandDisplayWL(EGLDisplay dpy, void *display) {
    EGLBoolean (*fn)(EGLDisplay, void *) = fetch_dpy_fn(dpy, DI_eglUnbindWaylandDisplayWL);
    return fn ? fn(dpy, display) : EGL_FALSE;
}
static EGLBoolean disp_eglQueryWaylandBufferWL(EGLDisplay dpy, void *buffer, EGLint attr, EGLint *val) {
    EGLBoolean (*fn)(EGLDisplay, void *, EGLint, EGLint *) = fetch_dpy_fn(dpy, DI_eglQueryWaylandBufferWL);
    return fn ? fn(dpy, buffer, attr, val) : EGL_FALSE;
}

static const struct { const char *name; void *stub; int idx; } g_disp_table[] = {
    { "eglCreateImageKHR",                 (void *)disp_eglCreateImageKHR,                 DI_eglCreateImageKHR },
    { "eglDestroyImageKHR",                (void *)disp_eglDestroyImageKHR,                DI_eglDestroyImageKHR },
    { "eglCreateSyncKHR",                  (void *)disp_eglCreateSyncKHR,                  DI_eglCreateSyncKHR },
    { "eglDestroySyncKHR",                 (void *)disp_eglDestroySyncKHR,                 DI_eglDestroySyncKHR },
    { "eglClientWaitSyncKHR",              (void *)disp_eglClientWaitSyncKHR,              DI_eglClientWaitSyncKHR },
    { "eglWaitSyncKHR",                    (void *)disp_eglWaitSyncKHR,                    DI_eglWaitSyncKHR },
    { "eglGetSyncAttribKHR",               (void *)disp_eglGetSyncAttribKHR,               DI_eglGetSyncAttribKHR },
    { "eglDupNativeFenceFDANDROID",        (void *)disp_eglDupNativeFenceFDANDROID,        DI_eglDupNativeFenceFDANDROID },
    { "eglCreatePlatformWindowSurfaceEXT", (void *)disp_eglCreatePlatformWindowSurfaceEXT, DI_eglCreatePlatformWindowSurfaceEXT },
    { "eglQueryDmaBufFormatsEXT",          (void *)disp_eglQueryDmaBufFormatsEXT,          DI_eglQueryDmaBufFormatsEXT },
    { "eglQueryDmaBufModifiersEXT",        (void *)disp_eglQueryDmaBufModifiersEXT,        DI_eglQueryDmaBufModifiersEXT },
    { "eglSetDamageRegionKHR",             (void *)disp_eglSetDamageRegionKHR,             DI_eglSetDamageRegionKHR },
    { "eglSwapBuffersWithDamageKHR",       (void *)disp_eglSwapBuffersWithDamageKHR,       DI_eglSwapBuffersWithDamageKHR },
    { "eglSwapBuffersWithDamageEXT",       (void *)disp_eglSwapBuffersWithDamageEXT,       DI_eglSwapBuffersWithDamageEXT },
    { "eglQueryDisplayAttribEXT",          (void *)disp_eglQueryDisplayAttribEXT,          DI_eglQueryDisplayAttribEXT },
    { "eglQueryDeviceStringEXT",           (void *)disp_eglQueryDeviceStringEXT,           DI_eglQueryDeviceStringEXT },
    { "eglQueryDeviceAttribEXT",           (void *)disp_eglQueryDeviceAttribEXT,           DI_eglQueryDeviceAttribEXT },
    { "eglBindWaylandDisplayWL",           (void *)disp_eglBindWaylandDisplayWL,           DI_eglBindWaylandDisplayWL },
    { "eglUnbindWaylandDisplayWL",         (void *)disp_eglUnbindWaylandDisplayWL,         DI_eglUnbindWaylandDisplayWL },
    { "eglQueryWaylandBufferWL",           (void *)disp_eglQueryWaylandBufferWL,           DI_eglQueryWaylandBufferWL },
};

static void *m_getDispatchAddress(const char *procName) {
    if (!procName) return NULL;
    for (size_t i = 0; i < sizeof(g_disp_table) / sizeof(g_disp_table[0]); i++) {
        if (strcmp(procName, g_disp_table[i].name) == 0) return g_disp_table[i].stub;
    }
    return NULL;
}

static void m_setDispatchIndex(const char *procName, int index) {
    if (!procName) return;
    for (size_t i = 0; i < sizeof(g_disp_table) / sizeof(g_disp_table[0]); i++) {
        if (strcmp(procName, g_disp_table[i].name) == 0) {
            g_disp_idx[g_disp_table[i].idx] = index;
            return;
        }
    }
}

static const struct { const char *name; void *fn; } g_proc_overrides[] = {
    /* GLES2 shims, DMA-BUF FBO sync & aarch64 reset-status aliases */
    { "glGetString",                       (void *)m_glGetString },
    { "glShaderSource",                    (void *)m_glShaderSource },
    { "glFlush",                           (void *)m_glFlush },
    { "glFinish",                          (void *)m_glFinish },
    { "glBindFramebuffer",                 (void *)m_glBindFramebuffer },
    { "glFramebufferTexture2D",            (void *)m_glFramebufferTexture2D },
    { "glFramebufferRenderbuffer",         (void *)m_glFramebufferRenderbuffer },
    { "glDeleteTextures",                  (void *)m_glDeleteTextures },
    { "glDeleteRenderbuffers",             (void *)m_glDeleteRenderbuffers },
    { "glDeleteFramebuffers",              (void *)m_glDeleteFramebuffers },
    { "glEGLImageTargetTexture2DOES",      (void *)m_glEGLImageTargetTexture2DOES },
    { "glEGLImageTargetRenderbufferStorageOES", (void *)m_glEGLImageTargetRenderbufferStorageOES },
    { "glGetGraphicsResetStatus",          (void *)m_glGetGraphicsResetStatus },
    { "glGetGraphicsResetStatusKHR",       (void *)m_glGetGraphicsResetStatus },
    { "glGetGraphicsResetStatusEXT",       (void *)m_glGetGraphicsResetStatus },
    { "glGetGraphicsResetStatusARB",       (void *)m_glGetGraphicsResetStatus },
    /* EGL shims, EGL 1.5 bridges & device extensions */
    { "eglInitialize",                     (void *)m_eglInitialize },
    { "eglTerminate",                      (void *)m_eglTerminate },
    { "eglQueryString",                    (void *)m_eglQueryString },
    { "eglMakeCurrent",                    (void *)m_eglMakeCurrent },
    { "eglSwapBuffers",                    (void *)m_eglSwapBuffers },
    { "eglSwapBuffersWithDamageKHR",       (void *)m_eglSwapBuffersWithDamageKHR },
    { "eglSwapBuffersWithDamageEXT",       (void *)m_eglSwapBuffersWithDamageEXT },
    { "eglChooseConfig",                   (void *)m_eglChooseConfig },
    { "eglCreateContext",                  (void *)m_eglCreateContext },
    { "eglCreateWindowSurface",            (void *)m_eglCreateWindowSurface },
    { "eglCreatePlatformWindowSurface",    (void *)m_eglCreatePlatformWindowSurface },
    { "eglCreatePlatformWindowSurfaceEXT", (void *)m_eglCreatePlatformWindowSurfaceEXT },
    { "eglCreatePlatformPixmapSurface",    (void *)m_eglCreatePlatformPixmapSurface },
    { "eglDestroySurface",                 (void *)m_eglDestroySurface },
    { "eglCreateImage",                    (void *)m_eglCreateImage },
    { "eglCreateImageKHR",                 (void *)m_eglCreateImageKHR },
    { "eglDestroyImage",                   (void *)m_eglDestroyImage },
    { "eglDestroyImageKHR",                (void *)m_eglDestroyImage },
    { "eglCreateSync",                     (void *)m_eglCreateSync },
    { "eglDestroySync",                    (void *)m_eglDestroySync },
    { "eglClientWaitSync",                 (void *)m_eglClientWaitSync },
    { "eglWaitSync",                       (void *)m_eglWaitSync },
    { "eglGetSyncAttrib",                  (void *)m_eglGetSyncAttrib },
    { "eglCreateSyncKHR",                  (void *)m_eglCreateSyncKHR },
    { "eglDestroySyncKHR",                 (void *)m_eglDestroySyncKHR },
    { "eglClientWaitSyncKHR",              (void *)m_eglClientWaitSyncKHR },
    { "eglWaitSyncKHR",                    (void *)m_eglWaitSyncKHR },
    { "eglGetSyncAttribKHR",               (void *)m_eglGetSyncAttribKHR },
    { "eglDupNativeFenceFDANDROID",        (void *)m_eglDupNativeFenceFDANDROID },
    { "eglQueryDmaBufFormatsEXT",          (void *)m_eglQueryDmaBufFormatsEXT },
    { "eglQueryDmaBufModifiersEXT",        (void *)m_eglQueryDmaBufModifiersEXT },
    { "eglQueryDisplayAttribEXT",          (void *)m_eglQueryDisplayAttribEXT },
    { "eglQueryDeviceStringEXT",           (void *)m_eglQueryDeviceStringEXT },
    { "eglQueryDeviceAttribEXT",           (void *)m_eglQueryDeviceAttribEXT },
    { "eglQueryDevicesEXT",                (void *)m_eglQueryDevicesEXT },
    { "eglBindWaylandDisplayWL",           (void *)m_eglBindWaylandDisplayWL },
    { "eglUnbindWaylandDisplayWL",         (void *)m_eglUnbindWaylandDisplayWL },
    { "eglQueryWaylandBufferWL",           (void *)m_eglQueryWaylandBufferWL },
};

static void *m_getProcAddress(const char *procName) {
    if (!procName) return NULL;

    for (size_t i = 0; i < sizeof(g_proc_overrides) / sizeof(g_proc_overrides[0]); i++) {
        if (strcmp(procName, g_proc_overrides[i].name) == 0) return g_proc_overrides[i].fn;
    }

    void *h = maleoon_hisi_handle();
    if (!h) return NULL;
    const struct hisi_egl_api *api = egl_api();
    void *p = api->eglGetProcAddress ? (void *)api->eglGetProcAddress(procName) : NULL;
    if (!p) p = dlsym(h, procName);
    return p;
}

__attribute__((visibility("default")))
EGLBoolean __egl_Main(uint32_t version, const __EGLapiExports *exports,
                      __EGLvendorInfo *vendor, __EGLapiImports *imports) {
    if ((version >> 16) != 0) return EGL_FALSE;
    g_exports = exports;
    g_vendor = vendor;
    g_abi_minor = version & 0xFFFF;

    for (int i = 0; i < DI_COUNT; i++) g_disp_idx[i] = -1;

    imports->getPlatformDisplay = m_getPlatformDisplay;
    imports->getSupportsAPI = m_getSupportsAPI;
    imports->getVendorString = m_getVendorString;
    imports->getProcAddress = m_getProcAddress;
    imports->getDispatchAddress = m_getDispatchAddress;
    imports->setDispatchIndex = m_setDispatchIndex;
    imports->isPatchSupported = NULL;
    imports->initiatePatch = NULL;
    imports->releasePatch = NULL;
    imports->patchThreadAttach = NULL;
    imports->findNativeDisplayPlatform = m_findNativeDisplayPlatform;
    return EGL_TRUE;
}
