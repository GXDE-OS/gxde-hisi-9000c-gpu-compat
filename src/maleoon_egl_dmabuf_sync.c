/*
 * MIT License — maleoon910-wayland-compat
 * Surgical DMA-BUF FBO implicit-sync & XR24 texture swizzle workaround.
 */
#include "maleoon_glvnd_internal.h"

/* ==================== Surgical DMA-BUF FBO implicit-sync workaround ====================
 * Huawei's /dev/hvgr0 + dpu_drm kernel driver does not attach a Linux dma_resv
 * exclusive dma_fence to imported dpu_drm DMA-BUFs on glFlush(). Clients that
 * render directly into EGL_LINUX_DMA_BUF_EXT FBOs and rely on implicit sync
 * (notably Chromium / Electron / QtWebEngine GbmSurfacelessWayland) otherwise
 * hand half-rendered tile buffers to KWin, causing partial-region UI flicker.
 *
 * We track ONLY EGL_LINUX_DMA_BUF_EXT images -> bound textures/renderbuffers ->
 * FBOs (keyed per EGLContext). Read-only DMA-BUF consumers (KWin compositing,
 * PipeWire ScreenCast) and standard wl_egl_window apps never mark an FBO dirty
 * and pay zero glFinish() overhead; only glFlush() after rendering into a
 * DMA-BUF FBO upgrades to glFinish(). Set MALEOON_NO_DMABUF_SYNC=1 to disable.
 */
#define EGL_LINUX_DRM_FOURCC_EXT_VAL         0x3271
#define DRM_FORMAT_XRGB8888_VAL              0x34325258U
#define GL_VERSION_VAL                       0x1F02
#define GL_TEXTURE_2D_VAL                    0x0DE1
#define GL_TEXTURE_EXTERNAL_OES_VAL          0x8D65
#define GL_TEXTURE_BINDING_2D_VAL            0x8069
#define GL_TEXTURE_BINDING_EXTERNAL_OES_VAL  0x8D67
#define GL_TEXTURE_SWIZZLE_A_VAL             0x8E45
#define GL_ALPHA_VAL                         0x1906
#define GL_ONE_VAL                           1
#define GL_RENDERBUFFER_BINDING_VAL          0x8CA7
#define GL_FRAMEBUFFER_VAL                   0x8D40
#define GL_READ_FRAMEBUFFER_VAL              0x8CA8
#define GL_DRAW_FRAMEBUFFER_VAL              0x8CA9
#define GL_DRAW_FRAMEBUFFER_BINDING_VAL      0x8CA6
#define GL_COLOR_ATTACHMENT0_VAL             0x8CE0
#define GL_COLOR_ATTACHMENT15_VAL            0x8CEF

#define DMABUF_SET_CAP 512
#define DMABUF_SET_MASK (DMABUF_SET_CAP - 1)

struct dmabuf_u64_set {
    uint64_t keys[DMABUF_SET_CAP]; /* 0 = empty */
    size_t count;
};

static inline size_t dmabuf_hash(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    return (size_t)k & DMABUF_SET_MASK;
}

static int u64_set_has(const struct dmabuf_u64_set *s, uint64_t k) {
    if (!k || s->count == 0) return 0;
    size_t idx = dmabuf_hash(k);
    for (size_t i = 0; i < DMABUF_SET_CAP; i++) {
        uint64_t cur = s->keys[idx];
        if (cur == 0) return 0;
        if (cur == k) return 1;
        idx = (idx + 1) & DMABUF_SET_MASK;
    }
    return 0;
}

static int u64_set_insert(struct dmabuf_u64_set *s, uint64_t k) {
    if (!k) return 0;
    if (s->count >= DMABUF_SET_CAP - 16) return 0;
    size_t idx = dmabuf_hash(k);
    for (size_t i = 0; i < DMABUF_SET_CAP; i++) {
        uint64_t cur = s->keys[idx];
        if (cur == k) return 0;
        if (cur == 0) {
            s->keys[idx] = k;
            s->count++;
            return 1;
        }
        idx = (idx + 1) & DMABUF_SET_MASK;
    }
    return 0;
}

static int u64_set_remove(struct dmabuf_u64_set *s, uint64_t k) {
    if (!k || s->count == 0) return 0;
    size_t idx = dmabuf_hash(k);
    for (size_t i = 0; i < DMABUF_SET_CAP; i++) {
        uint64_t cur = s->keys[idx];
        if (cur == 0) return 0;
        if (cur == k) {
            /* Knuth backward-shift deletion (no tombstones) */
            size_t hole = idx;
            size_t scan = (hole + 1) & DMABUF_SET_MASK;
            while (s->keys[scan] != 0) {
                size_t home = dmabuf_hash(s->keys[scan]);
                if (((scan - home) & DMABUF_SET_MASK) >= ((scan - hole) & DMABUF_SET_MASK)) {
                    s->keys[hole] = s->keys[scan];
                    hole = scan;
                }
                scan = (scan + 1) & DMABUF_SET_MASK;
            }
            s->keys[hole] = 0;
            s->count--;
            return 1;
        }
        idx = (idx + 1) & DMABUF_SET_MASK;
    }
    return 0;
}

static pthread_mutex_t g_dmabuf_lock = PTHREAD_MUTEX_INITIALIZER;
static struct dmabuf_u64_set g_dmabuf_images;
static struct dmabuf_u64_set g_xr24_images;
static struct dmabuf_u64_set g_xr24_swizzled_tex;
static struct dmabuf_u64_set g_dmabuf_textures;
static struct dmabuf_u64_set g_dmabuf_rbos;
static struct dmabuf_u64_set g_dmabuf_fbos;
static int g_dmabuf_image_count = 0;
static int g_xr24_image_count = 0;
static int g_xr24_swizzled_tex_count = 0;
static int g_dmabuf_tex_count = 0;
static int g_dmabuf_rbo_count = 0;
static int g_dmabuf_fbo_count = 0;
static __thread int tls_dmabuf_fbo_bound = 0;
MALEOON_INTERNAL __thread int tls_dmabuf_fbo_dirty = 0;
MALEOON_INTERNAL __thread uint64_t tls_finish_seq = 0;

MALEOON_INTERNAL int dmabuf_sync_enabled(void) {
    static int cached = -1;
    int v = __atomic_load_n(&cached, __ATOMIC_RELAXED);
    if (v < 0) {
        const char *no = getenv("MALEOON_NO_DMABUF_SYNC");
        v = (no && strcmp(no, "1") == 0) ? 0 : 1;
        __atomic_store_n(&cached, v, __ATOMIC_RELAXED);
    }
    return v;
}

static inline uint64_t dmabuf_fbo_key_for_ctx(EGLContext ctx, unsigned int fbo) {
    uint64_t c = (uint64_t)(uintptr_t)ctx;
    uint64_t k = (c << 21) ^ (c >> 11) ^ (uint64_t)fbo;
    return k ? k : 1;
}

static inline uint64_t dmabuf_fbo_key(unsigned int fbo) {
    EGLContext ctx = (g_exports && g_exports->getCurrentContext) ? g_exports->getCurrentContext() : NULL;
    return dmabuf_fbo_key_for_ctx(ctx, fbo);
}

MALEOON_INTERNAL int dmabuf_attribs_is_xr24(const EGLint *attribs) {
    if (!attribs) return 0;
    for (int i = 0; attribs[i] != EGL_NONE && i < 64; i += 2) {
        if (attribs[i] == EGL_LINUX_DRM_FOURCC_EXT_VAL) {
            return ((uint32_t)attribs[i + 1] == DRM_FORMAT_XRGB8888_VAL);
        }
    }
    return 0;
}

static int current_ctx_supports_tex_swizzle(const struct hisi_egl_api *api) {
    if (!api->glGetString) return 0;
    const char *ver = (const char *)api->glGetString(GL_VERSION_VAL);
    return (ver && strstr(ver, "OpenGL ES 3.") != NULL);
}

MALEOON_INTERNAL void dmabuf_track_image_create(EGLImageKHR img, int is_xr24) {
    if (!img || img == EGL_NO_IMAGE) return;
    pthread_mutex_lock(&g_dmabuf_lock);
    if (u64_set_insert(&g_dmabuf_images, (uint64_t)(uintptr_t)img)) {
        __atomic_add_fetch(&g_dmabuf_image_count, 1, __ATOMIC_RELEASE);
    }
    if (is_xr24 && u64_set_insert(&g_xr24_images, (uint64_t)(uintptr_t)img)) {
        __atomic_add_fetch(&g_xr24_image_count, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_dmabuf_lock);
}

MALEOON_INTERNAL void dmabuf_track_image_destroy(EGLImageKHR img) {
    if (!img || img == EGL_NO_IMAGE) return;
    if (__atomic_load_n(&g_dmabuf_image_count, __ATOMIC_ACQUIRE) == 0 &&
        __atomic_load_n(&g_xr24_image_count, __ATOMIC_ACQUIRE) == 0) {
        return;
    }
    pthread_mutex_lock(&g_dmabuf_lock);
    if (u64_set_remove(&g_dmabuf_images, (uint64_t)(uintptr_t)img)) {
        __atomic_sub_fetch(&g_dmabuf_image_count, 1, __ATOMIC_RELEASE);
    }
    if (u64_set_remove(&g_xr24_images, (uint64_t)(uintptr_t)img)) {
        __atomic_sub_fetch(&g_xr24_image_count, 1, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&g_dmabuf_lock);
}

MALEOON_INTERNAL void m_glEGLImageTargetTexture2DOES(unsigned int target, void *image) {
    const struct hisi_egl_api *api = egl_api();
    if (api->glEGLImageTargetTexture2DOES) api->glEGLImageTargetTexture2DOES(target, image);
    if (!image || !api->glGetIntegerv) return;
    if (__atomic_load_n(&g_dmabuf_image_count, __ATOMIC_ACQUIRE) == 0 &&
        __atomic_load_n(&g_xr24_swizzled_tex_count, __ATOMIC_ACQUIRE) == 0) {
        return;
    }

    unsigned int binding_pname = 0;
    if (target == GL_TEXTURE_2D_VAL) binding_pname = GL_TEXTURE_BINDING_2D_VAL;
    else if (target == GL_TEXTURE_EXTERNAL_OES_VAL) binding_pname = GL_TEXTURE_BINDING_EXTERNAL_OES_VAL;
    else return;

    int tex = 0;
    api->glGetIntegerv(binding_pname, &tex);
    if (tex <= 0) return;

    int swizzle_action = 0; /* 1 = force GL_ONE (XR24), -1 = restore GL_ALPHA */
    pthread_mutex_lock(&g_dmabuf_lock);
    if (u64_set_has(&g_dmabuf_images, (uint64_t)(uintptr_t)image)) {
        if (u64_set_insert(&g_dmabuf_textures, (uint64_t)(unsigned int)tex)) {
            __atomic_add_fetch(&g_dmabuf_tex_count, 1, __ATOMIC_RELEASE);
        }
    } else {
        if (u64_set_remove(&g_dmabuf_textures, (uint64_t)(unsigned int)tex)) {
            __atomic_sub_fetch(&g_dmabuf_tex_count, 1, __ATOMIC_RELEASE);
        }
    }
    if (target == GL_TEXTURE_2D_VAL) {
        uint64_t tkey = dmabuf_fbo_key((unsigned int)tex);
        if (u64_set_has(&g_xr24_images, (uint64_t)(uintptr_t)image)) {
            swizzle_action = 1;
            if (u64_set_insert(&g_xr24_swizzled_tex, tkey)) {
                __atomic_add_fetch(&g_xr24_swizzled_tex_count, 1, __ATOMIC_RELEASE);
            }
        } else if (u64_set_remove(&g_xr24_swizzled_tex, tkey)) {
            __atomic_sub_fetch(&g_xr24_swizzled_tex_count, 1, __ATOMIC_RELEASE);
            swizzle_action = -1;
        }
    }
    pthread_mutex_unlock(&g_dmabuf_lock);

    /*
     * libGFX_hisi samples DRM_FORMAT_XRGB8888 (XR24) DMA-BUF EGLImages using
     * the undefined X byte as alpha (returning A=0 when X=0) instead of forcing
     * A=1.0 per EGL_EXT_image_dma_buf_import. In premultiplied-alpha compositors
     * and Qt6 Scene Graph / DropShadow, A=0 turns blending into additive src+dst
     * (2x overexposed white thumbnails with missing shadows). Force SWIZZLE_A=1
     * on GLES 3.0+ textures bound to XR24 images and restore GL_ALPHA on reuse.
     */
    if (swizzle_action != 0 && api->glTexParameteri && current_ctx_supports_tex_swizzle(api)) {
        api->glTexParameteri(GL_TEXTURE_2D_VAL, GL_TEXTURE_SWIZZLE_A_VAL,
                             swizzle_action > 0 ? GL_ONE_VAL : GL_ALPHA_VAL);
    }
}

MALEOON_INTERNAL void m_glEGLImageTargetRenderbufferStorageOES(unsigned int target, void *image) {
    const struct hisi_egl_api *api = egl_api();
    if (api->glEGLImageTargetRenderbufferStorageOES) api->glEGLImageTargetRenderbufferStorageOES(target, image);
    if (!image || __atomic_load_n(&g_dmabuf_image_count, __ATOMIC_ACQUIRE) == 0 || !api->glGetIntegerv) return;

    int rbo = 0;
    api->glGetIntegerv(GL_RENDERBUFFER_BINDING_VAL, &rbo);
    if (rbo <= 0) return;

    pthread_mutex_lock(&g_dmabuf_lock);
    if (u64_set_has(&g_dmabuf_images, (uint64_t)(uintptr_t)image)) {
        if (u64_set_insert(&g_dmabuf_rbos, (uint64_t)(unsigned int)rbo)) {
            __atomic_add_fetch(&g_dmabuf_rbo_count, 1, __ATOMIC_RELEASE);
        }
    } else {
        if (u64_set_remove(&g_dmabuf_rbos, (uint64_t)(unsigned int)rbo)) {
            __atomic_sub_fetch(&g_dmabuf_rbo_count, 1, __ATOMIC_RELEASE);
        }
    }
    pthread_mutex_unlock(&g_dmabuf_lock);
}

static void dmabuf_update_fbo_attachment(unsigned int target, unsigned int attachment,
                                         unsigned int obj_id, int is_rbo) {
    if (target == GL_READ_FRAMEBUFFER_VAL) return;
    if (attachment < GL_COLOR_ATTACHMENT0_VAL || attachment > GL_COLOR_ATTACHMENT15_VAL) return;
    const struct hisi_egl_api *api = egl_api();
    if (!api->glGetIntegerv) return;

    int fbo = 0;
    api->glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_VAL, &fbo);
    if (fbo <= 0) return;

    uint64_t fkey = dmabuf_fbo_key((unsigned int)fbo);
    pthread_mutex_lock(&g_dmabuf_lock);
    int is_dmabuf = 0;
    if (obj_id != 0) {
        is_dmabuf = is_rbo ? u64_set_has(&g_dmabuf_rbos, (uint64_t)obj_id)
                           : u64_set_has(&g_dmabuf_textures, (uint64_t)obj_id);
    }
    if (is_dmabuf) {
        if (u64_set_insert(&g_dmabuf_fbos, fkey)) {
            __atomic_add_fetch(&g_dmabuf_fbo_count, 1, __ATOMIC_RELEASE);
        }
        tls_dmabuf_fbo_bound = 1;
        tls_dmabuf_fbo_dirty = 1;
    } else if (attachment == GL_COLOR_ATTACHMENT0_VAL) {
        if (u64_set_remove(&g_dmabuf_fbos, fkey)) {
            __atomic_sub_fetch(&g_dmabuf_fbo_count, 1, __ATOMIC_RELEASE);
        }
        tls_dmabuf_fbo_bound = 0;
    }
    pthread_mutex_unlock(&g_dmabuf_lock);
}

MALEOON_INTERNAL void m_glFramebufferTexture2D(unsigned int target, unsigned int attachment,
                                     unsigned int textarget, unsigned int texture, int level) {
    const struct hisi_egl_api *api = egl_api();
    if (api->glFramebufferTexture2D) {
        api->glFramebufferTexture2D(target, attachment, textarget, texture, level);
    }
    if (__atomic_load_n(&g_dmabuf_tex_count, __ATOMIC_ACQUIRE) > 0 ||
        __atomic_load_n(&g_dmabuf_fbo_count, __ATOMIC_ACQUIRE) > 0) {
        dmabuf_update_fbo_attachment(target, attachment, texture, 0);
    }
}

MALEOON_INTERNAL void m_glFramebufferRenderbuffer(unsigned int target, unsigned int attachment,
                                        unsigned int rbotarget, unsigned int rbo) {
    const struct hisi_egl_api *api = egl_api();
    if (api->glFramebufferRenderbuffer) {
        api->glFramebufferRenderbuffer(target, attachment, rbotarget, rbo);
    }
    if (__atomic_load_n(&g_dmabuf_rbo_count, __ATOMIC_ACQUIRE) > 0 ||
        __atomic_load_n(&g_dmabuf_fbo_count, __ATOMIC_ACQUIRE) > 0) {
        dmabuf_update_fbo_attachment(target, attachment, rbo, 1);
    }
}

MALEOON_INTERNAL void m_glBindFramebuffer(unsigned int target, unsigned int fbo) {
    const struct hisi_egl_api *api = egl_api();
    if (api->glBindFramebuffer) api->glBindFramebuffer(target, fbo);
    if (target == GL_READ_FRAMEBUFFER_VAL) return;
    if (__atomic_load_n(&g_dmabuf_fbo_count, __ATOMIC_ACQUIRE) == 0) {
        tls_dmabuf_fbo_bound = 0;
        return;
    }
    if (fbo == 0) {
        tls_dmabuf_fbo_bound = 0;
        return;
    }
    uint64_t fkey = dmabuf_fbo_key(fbo);
    pthread_mutex_lock(&g_dmabuf_lock);
    int is_dmabuf = u64_set_has(&g_dmabuf_fbos, fkey);
    pthread_mutex_unlock(&g_dmabuf_lock);
    tls_dmabuf_fbo_bound = is_dmabuf;
    if (is_dmabuf) tls_dmabuf_fbo_dirty = 1;
}

MALEOON_INTERNAL void m_glDeleteTextures(int n, const unsigned int *textures) {
    if (n > 0 && textures &&
        (__atomic_load_n(&g_dmabuf_tex_count, __ATOMIC_ACQUIRE) > 0 ||
         __atomic_load_n(&g_xr24_swizzled_tex_count, __ATOMIC_ACQUIRE) > 0)) {
        pthread_mutex_lock(&g_dmabuf_lock);
        for (int i = 0; i < n; i++) {
            if (textures[i] != 0) {
                if (u64_set_remove(&g_dmabuf_textures, (uint64_t)textures[i])) {
                    __atomic_sub_fetch(&g_dmabuf_tex_count, 1, __ATOMIC_RELEASE);
                }
                if (u64_set_remove(&g_xr24_swizzled_tex, dmabuf_fbo_key(textures[i]))) {
                    __atomic_sub_fetch(&g_xr24_swizzled_tex_count, 1, __ATOMIC_RELEASE);
                }
            }
        }
        pthread_mutex_unlock(&g_dmabuf_lock);
    }
    const struct hisi_egl_api *api = egl_api();
    if (api->glDeleteTextures) api->glDeleteTextures(n, textures);
}

MALEOON_INTERNAL void m_glDeleteRenderbuffers(int n, const unsigned int *rbos) {
    if (n > 0 && rbos && __atomic_load_n(&g_dmabuf_rbo_count, __ATOMIC_ACQUIRE) > 0) {
        pthread_mutex_lock(&g_dmabuf_lock);
        for (int i = 0; i < n; i++) {
            if (rbos[i] != 0 && u64_set_remove(&g_dmabuf_rbos, (uint64_t)rbos[i])) {
                __atomic_sub_fetch(&g_dmabuf_rbo_count, 1, __ATOMIC_RELEASE);
            }
        }
        pthread_mutex_unlock(&g_dmabuf_lock);
    }
    const struct hisi_egl_api *api = egl_api();
    if (api->glDeleteRenderbuffers) api->glDeleteRenderbuffers(n, rbos);
}

MALEOON_INTERNAL void m_glDeleteFramebuffers(int n, const unsigned int *fbos) {
    if (n > 0 && fbos && __atomic_load_n(&g_dmabuf_fbo_count, __ATOMIC_ACQUIRE) > 0) {
        pthread_mutex_lock(&g_dmabuf_lock);
        for (int i = 0; i < n; i++) {
            if (fbos[i] != 0 && u64_set_remove(&g_dmabuf_fbos, dmabuf_fbo_key(fbos[i]))) {
                __atomic_sub_fetch(&g_dmabuf_fbo_count, 1, __ATOMIC_RELEASE);
            }
        }
        pthread_mutex_unlock(&g_dmabuf_lock);
    }
    const struct hisi_egl_api *api = egl_api();
    if (api->glDeleteFramebuffers) api->glDeleteFramebuffers(n, fbos);
}

MALEOON_INTERNAL void m_glFlush(void) {
    const struct hisi_egl_api *api = egl_api();
    if (!maleoon_is_wayland_compositor() &&
        (tls_dmabuf_fbo_dirty || tls_dmabuf_fbo_bound) &&
        dmabuf_sync_enabled() && api->glFinish) {
        tls_dmabuf_fbo_dirty = 0;
        api->glFinish();
        tls_finish_seq++;
        if (maleoon_debug_enabled()) {
            static int logged = 0;
            if (__atomic_exchange_n(&logged, 1, __ATOMIC_RELAXED) == 0) {
                fprintf(stderr, "[GLVND-MALEOON] glFlush -> glFinish active for DMA-BUF FBO sync\n");
            }
        }
        return;
    }
    if (api->glFlush) api->glFlush();
}

MALEOON_INTERNAL void m_glFinish(void) {
    tls_dmabuf_fbo_dirty = 0;
    const struct hisi_egl_api *api = egl_api();
    if (api->glFinish) {
        api->glFinish();
        tls_finish_seq++;
    }
}

MALEOON_INTERNAL EGLBoolean m_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx) {
    const struct hisi_egl_api *api = egl_api();
    if (tls_dmabuf_fbo_dirty && dmabuf_sync_enabled() && api->glFinish) {
        tls_dmabuf_fbo_dirty = 0;
        api->glFinish();
        tls_finish_seq++;
    }
    EGLBoolean ok = api->eglMakeCurrent ? api->eglMakeCurrent(dpy, draw, read, ctx) : EGL_FALSE;
    if (ok) {
        tls_dmabuf_fbo_bound = 0;
        tls_dmabuf_fbo_dirty = 0;
        if (ctx != EGL_NO_CONTEXT &&
            __atomic_load_n(&g_dmabuf_fbo_count, __ATOMIC_ACQUIRE) > 0 &&
            api->glGetIntegerv) {
            int fbo = 0;
            api->glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING_VAL, &fbo);
            if (fbo > 0) {
                uint64_t fkey = dmabuf_fbo_key_for_ctx(ctx, (unsigned int)fbo);
                pthread_mutex_lock(&g_dmabuf_lock);
                tls_dmabuf_fbo_bound = u64_set_has(&g_dmabuf_fbos, fkey);
                pthread_mutex_unlock(&g_dmabuf_lock);
            }
        }
    }
    return ok;
}

