/*
 * MIT License — maleoon910-wayland-compat
 * EGL_ANDROID_native_fence_sync, EGL 1.5 sync, and EGL version/extensions.
 */
#include "maleoon_glvnd_internal.h"

/* ==================== EGL_ANDROID_native_fence_sync (Linux 6.0+ kernel sync_file) ==================== */
/*
 * Modern Chromium / Electron (GbmSurfacelessWayland + SkiaOutputDeviceBufferQueue)
 * skips per-frame glFlush() on single-context UI frames when EGL_ANDROID_native_fence_sync
 * is absent, handing unsynchronized DMA-BUFs to KWin. When the running kernel supports
 * DMA_BUF_IOCTL_EXPORT_SYNC_FILE (Linux 6.0+, e.g. 6.18 charlotte-dpu), we probe once at
 * startup to obtain an immutable signaled anon_inode:sync_file fd (dma_fence_get_stub())
 * and advertise EGL_ANDROID_native_fence_sync:
 *  - Export sync: wraps a real libGFX_hisi EGL_SYNC_FENCE_KHR; eglDupNativeFenceFDANDROID
 *    waits on GPU completion (EGL_SYNC_FLUSH_COMMANDS_BIT_KHR) before returning a dup of
 *    the kernel signaled sync_file fd (passes poll, SYNC_IOC_FILE_INFO, SYNC_IOC_MERGE,
 *    DMA_BUF_IOCTL_IMPORT_SYNC_FILE, and KMS IN_FENCE_FD cleanly).
 *  - Import sync: takes ownership of the caller's sync_file fd and waits via poll().
 * On Linux 5.10 (ENOTTY), the probe leaves g_signaled_sync_fd = -1 and the extension is
 * cleanly omitted (zero risk of non-sync_file fd errors in KWin/Chromium).
 */
struct maleoon_dma_buf_export_sync_file {
    uint32_t flags;
    int32_t fd;
};
#define MALEOON_DMA_BUF_SYNC_READ              (1U << 0)
#define MALEOON_DMA_BUF_IOCTL_EXPORT_SYNC_FILE _IOWR('b', 2, struct maleoon_dma_buf_export_sync_file)

#define MALEOON_NATIVE_SYNC_MAGIC 0x4D414C454F4E5359ULL /* "MALEONSY" */
#define NATIVE_SYNC_SLOTS 256

struct maleoon_native_sync {
    uint64_t magic;
    int in_use;
    int is_import;
    int fd;
    int waited;
    int has_hvgr_seq;
    pthread_t creator_tid;
    uint64_t create_finish_seq;
    uint64_t create_hvgr_seq;
    EGLSyncKHR inner;
};

static pthread_mutex_t g_nsync_lock = PTHREAD_MUTEX_INITIALIZER;
static struct maleoon_native_sync g_nsync_pool[NATIVE_SYNC_SLOTS];
static int g_signaled_sync_fd = -1;
static pthread_once_t g_sync_fd_once = PTHREAD_ONCE_INIT;

static void init_signaled_sync_fd_once(void) {
    if (!dmabuf_sync_enabled()) return;
    const struct hisi_egl_api *api = egl_api();
    if (!api->gbm_bo_create || !api->gbm_bo_get_fd || !api->gbm_bo_destroy) return;
    void *gdev = get_default_hisi_gbm_dev();
    if (!gdev) return;

    void *bo = api->gbm_bo_create(gdev, 4, 4, 0x34325241U /* AR24 */, 5U /* SCANOUT|RENDERING */);
    if (!bo) bo = api->gbm_bo_create(gdev, 4, 4, 0x34325241U, 4U /* RENDERING */);
    if (!bo) return;

    int dmabuf_fd = api->gbm_bo_get_fd(bo);
    if (dmabuf_fd >= 0) {
        struct maleoon_dma_buf_export_sync_file req = { MALEOON_DMA_BUF_SYNC_READ, -1 };
        if (ioctl(dmabuf_fd, MALEOON_DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &req) == 0 && req.fd >= 0) {
            g_signaled_sync_fd = req.fd;
            if (maleoon_debug_enabled()) {
                fprintf(stderr, "[GLVND-MALEOON] Kernel sync_file export OK (fd=%d); advertising EGL_ANDROID_native_fence_sync\n",
                        req.fd);
            }
        }
        close(dmabuf_fd);
    }
    api->gbm_bo_destroy(bo);
}

static inline int native_fence_supported(void) {
    if (maleoon_hvgr_sync_supported()) return 1;
    pthread_once(&g_sync_fd_once, init_signaled_sync_fd_once);
    return g_signaled_sync_fd >= 0;
}

static struct maleoon_native_sync *nsync_from_handle_locked(EGLSyncKHR h) {
    if (!h || h == EGL_NO_SYNC) return NULL;
    uintptr_t p = (uintptr_t)h;
    uintptr_t lo = (uintptr_t)&g_nsync_pool[0];
    uintptr_t hi = (uintptr_t)&g_nsync_pool[NATIVE_SYNC_SLOTS];
    if (p < lo || p >= hi || ((p - lo) % sizeof(struct maleoon_native_sync)) != 0) return NULL;
    struct maleoon_native_sync *s = (struct maleoon_native_sync *)h;
    return (s->magic == MALEOON_NATIVE_SYNC_MAGIC && s->in_use) ? s : NULL;
}

static struct maleoon_native_sync *nsync_alloc(void) {
    pthread_mutex_lock(&g_nsync_lock);
    for (int i = 0; i < NATIVE_SYNC_SLOTS; i++) {
        if (!g_nsync_pool[i].in_use) {
            memset(&g_nsync_pool[i], 0, sizeof(g_nsync_pool[i]));
            g_nsync_pool[i].magic = MALEOON_NATIVE_SYNC_MAGIC;
            g_nsync_pool[i].in_use = 1;
            g_nsync_pool[i].fd = -1;
            pthread_mutex_unlock(&g_nsync_lock);
            return &g_nsync_pool[i];
        }
    }
    pthread_mutex_unlock(&g_nsync_lock);
    return NULL;
}

MALEOON_INTERNAL EGLBoolean m_eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor) {
    const struct hisi_egl_api *api = egl_api();
    if (!api->eglInitialize) return EGL_FALSE;
    EGLint maj = 0, min = 0;
    EGLBoolean ok = api->eglInitialize(dpy, &maj, &min);
    if (ok) {
        /*
         * All 10 EGL 1.5 core entry points (GetPlatformDisplay,
         * CreatePlatform{Window,Pixmap}Surface, {Create,Destroy}Image,
         * {Create,Destroy,ClientWait,Wait,GetSyncAttrib}Sync) are bridged here,
         * and libGFX_hisi natively supports EGL_KHR_create_context,
         * EGL_EXT_create_context_robustness, EGL_KHR_surfaceless_context,
         * EGL_KHR_gl_colorspace, EGL_KHR_fence_sync and EGL_KHR_wait_sync.
         * Advertise EGL 1.5 so libepoxy resolves core EGL 1.5 functions such as
         * eglWaitSync() (required by KWin 6's EGLNativeFence::waitSync() for
         * OffscreenQuickView Overview/Outline and explicit-sync DMA-BUFs).
         */
        if (maj == 1 && min == 4) min = 5;
        if (major) *major = maj;
        if (minor) *minor = min;
    }
    return ok;
}

MALEOON_INTERNAL const char *m_eglQueryString(EGLDisplay dpy, EGLint name) {
    const struct hisi_egl_api *api = egl_api();
    const char *s = api->eglQueryString ? api->eglQueryString(dpy, name) : NULL;
    if (!s || dpy == EGL_NO_DISPLAY) return s;

    if (name == EGL_VERSION) {
        if (strncmp(s, "1.4", 3) == 0 && (s[3] == '\0' || s[3] == ' ')) {
            static pthread_mutex_t vmu = PTHREAD_MUTEX_INITIALIZER;
            static char vbuf[128] = {0};
            pthread_mutex_lock(&vmu);
            if (!vbuf[0]) {
                snprintf(vbuf, sizeof(vbuf), "1.5%s", s + 3);
            }
            pthread_mutex_unlock(&vmu);
            return vbuf;
        }
        return s;
    }

    if (name != EGL_EXTENSIONS) return s;

    /*
     * 1) Always strip EGL_WL_bind_wayland_display from Maleoon's display
     *    extension string: libmaleoon_wl_cli.so.0 translates client buffers to
     *    standard zwp_linux_dmabuf_v1 rather than legacy server-side wl_drm.
     *    Compositors like flakewm / gxde-wlcom (kywc) check this token and
     *    immediately call eglBindWaylandDisplayWL() without a NULL check.
     * 2) Advertise EGL_ANDROID_native_fence_sync to Wayland/GBM clients (and
     *    to compositors when kirin9000c-hvgr-dkms / 6.18 hvgr_kmd exposes
     *    HVGR_IOCTL_EXPORT_CQ_SYNC_FD).
     */
    int want_native_fence = native_fence_supported() &&
                            (!maleoon_is_wayland_compositor() || maleoon_hvgr_sync_supported());
    int has_wl_bind = (strstr(s, "EGL_WL_bind_wayland_display") != NULL);
    int need_append_nf = want_native_fence && (strstr(s, "EGL_ANDROID_native_fence_sync") == NULL);
    if (!has_wl_bind && !need_append_nf) return s;

    static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    static char *cached_src = NULL;
    static int cached_nf = -1;
    static char *patched = NULL;
    pthread_mutex_lock(&mu);
    if (!patched || !cached_src || cached_nf != want_native_fence || strcmp(cached_src, s) != 0) {
        size_t cap = strlen(s) + 64;
        char *ns = strdup(s);
        char *np = (char *)malloc(cap);
        if (ns && np) {
            char *dst = np;
            const char *p = s;
            while (*p) {
                while (*p == ' ') p++;
                if (!*p) break;
                const char *tok = p;
                while (*p && *p != ' ') p++;
                size_t tlen = (size_t)(p - tok);
                if (tlen == strlen("EGL_WL_bind_wayland_display") &&
                    memcmp(tok, "EGL_WL_bind_wayland_display", tlen) == 0) {
                    continue;
                }
                if (dst != np) *dst++ = ' ';
                memcpy(dst, tok, tlen);
                dst += tlen;
            }
            if (need_append_nf) {
                if (dst != np) *dst++ = ' ';
                const char *nf = "EGL_ANDROID_native_fence_sync";
                size_t nflen = strlen(nf);
                memcpy(dst, nf, nflen);
                dst += nflen;
            }
            *dst = '\0';
            free(cached_src);
            free(patched);
            cached_src = ns;
            cached_nf = want_native_fence;
            patched = np;
        } else {
            free(ns);
            free(np);
        }
    }
    const char *ret = (patched && cached_src && cached_nf == want_native_fence && strcmp(cached_src, s) == 0)
                          ? patched
                          : s;
    pthread_mutex_unlock(&mu);
    return ret;
}

MALEOON_INTERNAL EGLSyncKHR m_eglCreateSyncKHR(EGLDisplay dpy, EGLenum type, const EGLint *attribs) {
    const struct hisi_egl_api *api = egl_api();
    if (type == EGL_SYNC_NATIVE_FENCE_ANDROID && native_fence_supported()) {
        int in_fd = EGL_NO_NATIVE_FENCE_FD_ANDROID;
        if (attribs) {
            for (int i = 0; attribs[i] != EGL_NONE && i < 32; i += 2) {
                if (attribs[i] == EGL_SYNC_NATIVE_FENCE_FD_ANDROID) {
                    in_fd = attribs[i + 1];
                } else {
                    if (g_exports) g_exports->setEGLError(EGL_BAD_ATTRIBUTE);
                    return EGL_NO_SYNC;
                }
            }
        }
        struct maleoon_native_sync *s = nsync_alloc();
        if (!s) {
            if (g_exports) g_exports->setEGLError(EGL_BAD_ALLOC);
            return EGL_NO_SYNC;
        }
        if (in_fd >= 0) {
            s->is_import = 1;
            s->fd = in_fd;
        } else {
            s->is_import = 0;
            s->creator_tid = pthread_self();
            s->create_finish_seq = tls_finish_seq;
            s->has_hvgr_seq = maleoon_hvgr_query_seq(&s->create_hvgr_seq);
            s->inner = api->eglCreateSyncKHR ? api->eglCreateSyncKHR(dpy, EGL_SYNC_FENCE_KHR, NULL) : EGL_NO_SYNC;
            if (!s->inner) {
                pthread_mutex_lock(&g_nsync_lock);
                s->in_use = 0;
                s->magic = 0;
                pthread_mutex_unlock(&g_nsync_lock);
                return EGL_NO_SYNC;
            }
            if (s->has_hvgr_seq && api->glFlush) {
                /* Kick libGFX_hisi's gpu-work-server asynchronously (non-blocking) */
                api->glFlush();
            }
        }
        return (EGLSyncKHR)s;
    }
    return api->eglCreateSyncKHR ? api->eglCreateSyncKHR(dpy, type, attribs) : EGL_NO_SYNC;
}

MALEOON_INTERNAL EGLBoolean m_eglDestroySyncKHR(EGLDisplay dpy, EGLSyncKHR sync) {
    int is_ours = 0, is_import = 0, fd = -1;
    EGLSyncKHR inner = EGL_NO_SYNC;
    pthread_mutex_lock(&g_nsync_lock);
    struct maleoon_native_sync *s = nsync_from_handle_locked(sync);
    if (s) {
        is_ours = 1;
        is_import = s->is_import;
        fd = s->fd;
        inner = s->inner;
        s->in_use = 0;
        s->magic = 0;
    }
    pthread_mutex_unlock(&g_nsync_lock);
    if (is_ours) {
        const struct hisi_egl_api *api = egl_api();
        if (is_import && fd >= 0) close(fd);
        if (inner && api->eglDestroySyncKHR) api->eglDestroySyncKHR(dpy, inner);
        return EGL_TRUE;
    }
    const struct hisi_egl_api *api = egl_api();
    return api->eglDestroySyncKHR ? api->eglDestroySyncKHR(dpy, sync) : EGL_FALSE;
}

MALEOON_INTERNAL EGLint m_eglClientWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags, EGLTimeKHR timeout) {
    int is_ours = 0, is_import = 0, fd = -1;
    EGLSyncKHR inner = EGL_NO_SYNC;
    pthread_mutex_lock(&g_nsync_lock);
    struct maleoon_native_sync *s = nsync_from_handle_locked(sync);
    if (s) {
        is_ours = 1;
        is_import = s->is_import;
        fd = s->fd;
        inner = s->inner;
    }
    pthread_mutex_unlock(&g_nsync_lock);
    if (is_ours) {
        if (is_import) {
            if (fd < 0) return EGL_CONDITION_SATISFIED_KHR;
            struct pollfd pfd = { fd, POLLIN, 0 };
            int tmo = (timeout == EGL_FOREVER_KHR) ? -1
                      : (timeout / 1000000ULL > 2147483647ULL ? 2147483647 : (int)(timeout / 1000000ULL));
            return (poll(&pfd, 1, tmo) > 0) ? EGL_CONDITION_SATISFIED_KHR : EGL_TIMEOUT_EXPIRED_KHR;
        }
        const struct hisi_egl_api *api = egl_api();
        EGLint res = (inner && api->eglClientWaitSyncKHR)
                     ? api->eglClientWaitSyncKHR(dpy, inner, flags, timeout)
                     : EGL_CONDITION_SATISFIED_KHR;
        if (res == EGL_CONDITION_SATISFIED_KHR) {
            pthread_mutex_lock(&g_nsync_lock);
            s = nsync_from_handle_locked(sync);
            if (s) s->waited = 1;
            pthread_mutex_unlock(&g_nsync_lock);
            tls_dmabuf_fbo_dirty = 0;
        }
        return res;
    }
    const struct hisi_egl_api *api = egl_api();
    return api->eglClientWaitSyncKHR ? api->eglClientWaitSyncKHR(dpy, sync, flags, timeout) : 0;
}

MALEOON_INTERNAL EGLint m_eglWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags) {
    int is_ours = 0, is_import = 0, fd = -1;
    EGLSyncKHR inner = EGL_NO_SYNC;
    pthread_mutex_lock(&g_nsync_lock);
    struct maleoon_native_sync *s = nsync_from_handle_locked(sync);
    if (s) {
        is_ours = 1;
        is_import = s->is_import;
        fd = s->fd;
        inner = s->inner;
    }
    pthread_mutex_unlock(&g_nsync_lock);
    if (is_ours) {
        if (is_import) {
            if (fd >= 0) {
                struct pollfd pfd = { fd, POLLIN, 0 };
                poll(&pfd, 1, 5000);
            }
            return EGL_TRUE;
        }
        const struct hisi_egl_api *api = egl_api();
        return (inner && api->eglWaitSyncKHR) ? api->eglWaitSyncKHR(dpy, inner, flags) : EGL_TRUE;
    }
    const struct hisi_egl_api *api = egl_api();
    return api->eglWaitSyncKHR ? api->eglWaitSyncKHR(dpy, sync, flags) : 0;
}

MALEOON_INTERNAL EGLBoolean m_eglGetSyncAttribKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint attribute, EGLint *value) {
    int is_ours = 0, is_import = 0, fd = -1, waited = 0;
    EGLSyncKHR inner = EGL_NO_SYNC;
    pthread_mutex_lock(&g_nsync_lock);
    struct maleoon_native_sync *s = nsync_from_handle_locked(sync);
    if (s) {
        is_ours = 1;
        is_import = s->is_import;
        fd = s->fd;
        waited = s->waited;
        inner = s->inner;
    }
    pthread_mutex_unlock(&g_nsync_lock);
    if (is_ours) {
        if (!value) {
            if (g_exports) g_exports->setEGLError(EGL_BAD_PARAMETER);
            return EGL_FALSE;
        }
        if (attribute == EGL_SYNC_TYPE_KHR) {
            *value = EGL_SYNC_NATIVE_FENCE_ANDROID;
            return EGL_TRUE;
        }
        if (attribute == EGL_SYNC_CONDITION_KHR) {
            *value = EGL_SYNC_NATIVE_FENCE_SIGNALED_ANDROID;
            return EGL_TRUE;
        }
        if (attribute == EGL_SYNC_STATUS_KHR) {
            if (is_import) {
                struct pollfd pfd = { fd, POLLIN, 0 };
                *value = (fd < 0 || poll(&pfd, 1, 0) > 0) ? EGL_SIGNALED_KHR : EGL_UNSIGNALED_KHR;
                return EGL_TRUE;
            }
            if (waited) {
                *value = EGL_SIGNALED_KHR;
                return EGL_TRUE;
            }
            const struct hisi_egl_api *api = egl_api();
            return (inner && api->eglGetSyncAttribKHR) ? api->eglGetSyncAttribKHR(dpy, inner, attribute, value) : EGL_FALSE;
        }
        if (g_exports) g_exports->setEGLError(EGL_BAD_ATTRIBUTE);
        return EGL_FALSE;
    }
    const struct hisi_egl_api *api = egl_api();
    return api->eglGetSyncAttribKHR ? api->eglGetSyncAttribKHR(dpy, sync, attribute, value) : EGL_FALSE;
}

MALEOON_INTERNAL EGLint m_eglDupNativeFenceFDANDROID(EGLDisplay dpy, EGLSyncKHR sync) {
    int is_ours = 0, is_import = 0, fd = -1, waited = 0, has_hvgr_seq = 0;
    pthread_t creator_tid = 0;
    uint64_t create_finish_seq = 0, create_hvgr_seq = 0;
    EGLSyncKHR inner = EGL_NO_SYNC;
    pthread_mutex_lock(&g_nsync_lock);
    struct maleoon_native_sync *s = nsync_from_handle_locked(sync);
    if (s) {
        is_ours = 1;
        is_import = s->is_import;
        fd = s->fd;
        waited = s->waited;
        has_hvgr_seq = s->has_hvgr_seq;
        creator_tid = s->creator_tid;
        create_finish_seq = s->create_finish_seq;
        create_hvgr_seq = s->create_hvgr_seq;
        inner = s->inner;
    }
    pthread_mutex_unlock(&g_nsync_lock);
    if (!is_ours) {
        if (g_exports) g_exports->setEGLError(EGL_BAD_PARAMETER);
        return EGL_NO_NATIVE_FENCE_FD_ANDROID;
    }
    if (is_import) {
        return (fd >= 0) ? fcntl(fd, F_DUPFD_CLOEXEC, 0) : EGL_NO_NATIVE_FENCE_FD_ANDROID;
    }

    /* Fast path: real asynchronous kernel hvgr CQ dma_fence sync_file (zero glFinish!) */
    if (maleoon_hvgr_sync_supported()) {
        int already_finished = waited || (pthread_equal(pthread_self(), creator_tid) &&
                                          tls_finish_seq != create_finish_seq);
        if (!already_finished && inner) {
            const struct hisi_egl_api *api = egl_api();
            if (api->eglClientWaitSyncKHR &&
                api->eglClientWaitSyncKHR(dpy, inner, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, 0) ==
                    EGL_CONDITION_SATISFIED_KHR) {
                already_finished = 1;
            }
        }
        uint32_t fl = (!already_finished && has_hvgr_seq) ? HVGR_CQ_SYNC_FLAG_WAIT_SUBMIT : 0U;
        int sfd = maleoon_hvgr_export_sync_fd(fl, -1, create_hvgr_seq, NULL);
        if (sfd >= 0) {
            tls_dmabuf_fbo_dirty = 0;
            return sfd;
        }
    }

    if (!waited) {
        int already_finished = (pthread_equal(pthread_self(), creator_tid) &&
                                tls_finish_seq != create_finish_seq);
        if (!already_finished) {
            const struct hisi_egl_api *api = egl_api();
            EGLint wres = 0;
            if (inner && api->eglClientWaitSyncKHR) {
                wres = api->eglClientWaitSyncKHR(dpy, inner, EGL_SYNC_FLUSH_COMMANDS_BIT_KHR, EGL_FOREVER_KHR);
            }
            if (wres != EGL_CONDITION_SATISFIED_KHR && api->glFinish) {
                api->glFinish();
                tls_finish_seq++;
            }
        }
        pthread_mutex_lock(&g_nsync_lock);
        s = nsync_from_handle_locked(sync);
        if (s) s->waited = 1;
        pthread_mutex_unlock(&g_nsync_lock);
        tls_dmabuf_fbo_dirty = 0;
    }
    return (g_signaled_sync_fd >= 0) ? fcntl(g_signaled_sync_fd, F_DUPFD_CLOEXEC, 0) : EGL_NO_NATIVE_FENCE_FD_ANDROID;
}

