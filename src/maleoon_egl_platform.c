/*
 * MIT License — maleoon910-wayland-compat
 * Wayland wl_egl_window v3 & native Mesa GBM handle adaptation.
 */
#include "maleoon_glvnd_internal.h"

/* ==================== Upstream wl_egl_window v3 -> hisi adapter ==================== */
static void hisi_wl_resize_cb(struct upstream_wl_egl_window *win, void *priv) {
    if (!win || !priv) return;
    const struct hisi_egl_api *api = egl_api();
    if (api->wl_egl_window_resize) api->wl_egl_window_resize(priv, win->width, win->height, win->dx, win->dy);
    win->attached_width = win->width;
    win->attached_height = win->height;
}

static void hisi_wl_destroy_cb(void *priv) {
    if (!priv) return;
    const struct hisi_egl_api *api = egl_api();
    if (api->wl_egl_window_destroy) api->wl_egl_window_destroy(priv);
}

static void *adapt_wl_egl_window(void *native_window) {
    if (!native_window) return NULL;
    struct upstream_wl_egl_window *w = (struct upstream_wl_egl_window *)native_window;
    if (w->version == WL_EGL_WINDOW_VERSION && w->surface != NULL &&
        w->width > 0 && w->height > 0 && w->width < 32768 && w->height < 32768) {
        if (w->driver_private && w->resize_callback == hisi_wl_resize_cb) {
            return w->driver_private;
        }
        const struct hisi_egl_api *api = egl_api();
        if (api->wl_egl_window_create) {
            void *hw = api->wl_egl_window_create(w->surface, w->width, w->height);
            if (hw) {
                w->driver_private = hw;
                w->resize_callback = hisi_wl_resize_cb;
                w->destroy_window_callback = hisi_wl_destroy_cb;
                w->attached_width = w->width;
                w->attached_height = w->height;
                if (maleoon_debug_enabled()) {
                    fprintf(stderr, "[GLVND-MALEOON] Adapted wl_egl_window %p (%dx%d) -> hisi %p\n",
                            (void *)w, w->width, w->height, hw);
                }
                return hw;
            }
        }
    }
    return native_window;
}

/* ==================== Native Mesa GBM & Wayland pointer identification ==================== */
static void *g_gbm_create_sym = NULL;
static pthread_once_t g_gbm_sym_once = PTHREAD_ONCE_INIT;

static void init_gbm_sym_once(void) {
    g_gbm_create_sym = dlsym(RTLD_DEFAULT, "gbm_create_device");
    if (!g_gbm_create_sym) {
        void *gh = dlopen("libgbm.so.1", RTLD_LAZY | RTLD_NOLOAD);
        if (gh) g_gbm_create_sym = dlsym(gh, "gbm_create_device");
    }
}

MALEOON_INTERNAL int is_gbm_device_ptr(void *p) {
    if (!p) return 0;
    pthread_once(&g_gbm_sym_once, init_gbm_sym_once);
    return g_gbm_create_sym && (*(void **)p == g_gbm_create_sym);
}

static void *g_wl_disp_iface = NULL;
static pthread_once_t g_wl_sym_once = PTHREAD_ONCE_INIT;

static void init_wl_sym_once(void) {
    g_wl_disp_iface = dlsym(RTLD_DEFAULT, "wl_display_interface");
    if (!g_wl_disp_iface) {
        void *wh = dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_NOLOAD);
        if (wh) g_wl_disp_iface = dlsym(wh, "wl_display_interface");
    }
}

MALEOON_INTERNAL int is_wl_display_ptr(void *p) {
    if (!p) return 0;
    pthread_once(&g_wl_sym_once, init_wl_sym_once);
    return g_wl_disp_iface && (*(void **)p == g_wl_disp_iface);
}

MALEOON_INTERNAL void *unwrap_maleoon_gbm_device(void *native_dpy, int *is_foreign_gbm) {
    if (is_foreign_gbm) *is_foreign_gbm = 0;
    if (!native_dpy) return NULL;
    if (is_gbm_device_ptr(native_dpy)) {
        struct gbm_device *gd = (struct gbm_device *)native_dpy;
        if (gd->v0.name && strcmp(gd->v0.name, MALEOON_GBM_BACKEND_NAME) == 0) {
            struct maleoon_gbm_device *md = (struct maleoon_gbm_device *)native_dpy;
            if (md->magic == MALEOON_GBM_DEV_MAGIC && md->hisi_dev) {
                return md->hisi_dev;
            }
        }
        if (is_foreign_gbm) *is_foreign_gbm = 1;
        return NULL;
    }
    return native_dpy;
}

static void *unwrap_maleoon_gbm_surface(void *native_win) {
    if (!native_win) return NULL;
    struct gbm_surface *gs = (struct gbm_surface *)native_win;
    if (gs->gbm && is_gbm_device_ptr(gs->gbm) &&
        gs->gbm->v0.name && strcmp(gs->gbm->v0.name, MALEOON_GBM_BACKEND_NAME) == 0) {
        struct maleoon_gbm_surface *ms = (struct maleoon_gbm_surface *)native_win;
        if (ms->magic == MALEOON_GBM_SURF_MAGIC && ms->hisi_surf) {
            return ms->hisi_surf;
        }
    }
    return native_win;
}

MALEOON_INTERNAL void *unwrap_maleoon_gbm_bo(void *buf) {
    if (!buf) return NULL;
    struct gbm_bo *gb = (struct gbm_bo *)buf;
    if (gb->gbm && is_gbm_device_ptr(gb->gbm) &&
        gb->gbm->v0.name && strcmp(gb->gbm->v0.name, MALEOON_GBM_BACKEND_NAME) == 0) {
        struct maleoon_gbm_bo *mb = (struct maleoon_gbm_bo *)buf;
        if (mb->magic == MALEOON_GBM_BO_MAGIC && mb->hisi_bo) {
            return mb->hisi_bo;
        }
    }
    return buf;
}

static void *g_default_hisi_gbm = NULL;
static pthread_once_t g_default_gbm_once = PTHREAD_ONCE_INIT;

static void init_default_hisi_gbm_once(void) {
    int fd = open(maleoon_hisi_render_node(), O_RDWR | O_CLOEXEC);
    if (fd < 0) fd = open(maleoon_hisi_card_node(), O_RDWR | O_CLOEXEC);
    if (fd >= 0) {
        const struct hisi_egl_api *api = egl_api();
        if (api->gbm_create_device) g_default_hisi_gbm = api->gbm_create_device(fd);
        if (!g_default_hisi_gbm) close(fd);
    }
}

MALEOON_INTERNAL void *get_default_hisi_gbm_dev(void) {
    pthread_once(&g_default_gbm_once, init_default_hisi_gbm_once);
    return g_default_hisi_gbm;
}

#define MAX_DPY_MAP 32
static struct { EGLDisplay dpy; EGLenum plat; } g_dpy_plats[MAX_DPY_MAP];
static pthread_mutex_t g_dpy_plat_mu = PTHREAD_MUTEX_INITIALIZER;

MALEOON_INTERNAL void record_dpy_platform(EGLDisplay dpy, EGLenum plat) {
    if (!dpy) return;
    pthread_mutex_lock(&g_dpy_plat_mu);
    int free_slot = -1;
    for (int i = 0; i < MAX_DPY_MAP; i++) {
        if (g_dpy_plats[i].dpy == dpy) {
            g_dpy_plats[i].plat = plat;
            pthread_mutex_unlock(&g_dpy_plat_mu);
            return;
        }
        if (g_dpy_plats[i].dpy == NULL && free_slot < 0) {
            free_slot = i;
        }
    }
    if (free_slot >= 0) {
        g_dpy_plats[free_slot].dpy = dpy;
        g_dpy_plats[free_slot].plat = plat;
    }
    pthread_mutex_unlock(&g_dpy_plat_mu);
}

MALEOON_INTERNAL void forget_dpy_platform(EGLDisplay dpy) {
    if (!dpy) return;
    pthread_mutex_lock(&g_dpy_plat_mu);
    for (int i = 0; i < MAX_DPY_MAP; i++) {
        if (g_dpy_plats[i].dpy == dpy) {
            g_dpy_plats[i].dpy = NULL;
            g_dpy_plats[i].plat = EGL_NONE;
            break;
        }
    }
    pthread_mutex_unlock(&g_dpy_plat_mu);
}

MALEOON_INTERNAL EGLenum lookup_dpy_platform(EGLDisplay dpy) {
    EGLenum p = EGL_NONE;
    pthread_mutex_lock(&g_dpy_plat_mu);
    for (int i = 0; i < MAX_DPY_MAP; i++) {
        if (g_dpy_plats[i].dpy == dpy) { p = g_dpy_plats[i].plat; break; }
    }
    pthread_mutex_unlock(&g_dpy_plat_mu);
    return p;
}

MALEOON_INTERNAL void *adapt_native_window(EGLDisplay dpy, void *native_win) {
    if (!native_win) return NULL;
    if (lookup_dpy_platform(dpy) == EGL_PLATFORM_GBM_KHR) {
        return unwrap_maleoon_gbm_surface(native_win);
    }
    return adapt_wl_egl_window(native_win);
}

