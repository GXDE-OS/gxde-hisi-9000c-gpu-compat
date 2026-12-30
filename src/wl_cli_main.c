/*
 * MIT License — maleoon910-wayland-compat
 *
 * Blob-private Wayland client protocol bridge (libmaleoon_wl_cli.so.0),
 * referenced ONLY via patched DT_NEEDED in libGFX_hisi.so.0.8.0 and libhvgr.so
 * (loaded with RTLD_LOCAL | RTLD_DEEPBIND). Zero LD_PRELOAD required.
 *
 * Responsibilities:
 *  1. Provide wl_proxy_ref / wl_proxy_unref / wl_proxy_get_refcount (replaces
 *     standalone libmaleoon_wl_shim.so).
 *  2. Intercept libGFX_hisi's wl_registry listener to announce synthetic
 *     maleoon_buffer_sharing v5 and translate create_buffer <-> zwp_linux_dmabuf_v1
 *     (including Huawei HEBC 2-plane layout).
 *  3. Guard against libGFX_hisi post-disconnect wl_proxy_destroy UAF on exit.
 *  4. Track wl_buffer -> dmabuf_fd and attach real kernel hvgr CQ dma_fences to
 *     dmabuf->resv right before wl_surface.commit (on updated hvgr_kmd).
 *  5. Synchronize libGFX_hisi's async background wl_surface.commit() with
 *     libEGL_maleoon910.so.0's eglSwapBuffers() via maleoon_wl_commit_seq() /
 *     maleoon_wl_wait_commit(), eliminating the xdg_surface protocol error 3
 *     race at the root cause without hooking the host toolkit's Wayland client.
 *  6. Forward all other libwayland-client.so.0 symbols via DT_NEEDED.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "maleoon_hvgr_sync.h"
#include "maleoon_ref_table.h"
#include "wl_bridge_internal.h"

/* ==================== Real libwayland-client.so.0 symbol table ==================== */
static struct wl_real_api g_wl_api;
static int (*g_wl_display_flush)(struct wl_display *) = NULL;
static pthread_once_t g_wl_api_once = PTHREAD_ONCE_INIT;

static void init_wl_api_once(void) {
    /*
     * Resolve directly from the real libwayland-client.so.0 handle (NOT RTLD_NEXT)
     * so RTLD_DEEPBIND never loops back into our own exported symbols.
     */
    void *wl_lib = dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_NOLOAD);
    if (!wl_lib) wl_lib = dlopen("libwayland-client.so.0", RTLD_LAZY | RTLD_LOCAL);
    if (!wl_lib) return;

#define LOAD_WL(field, sym) *(void **)(&g_wl_api.field) = dlsym(wl_lib, #sym)
    LOAD_WL(proxy_get_id, wl_proxy_get_id);
    LOAD_WL(proxy_get_display, wl_proxy_get_display);
    LOAD_WL(proxy_get_class, wl_proxy_get_class);
    LOAD_WL(proxy_get_interface, wl_proxy_get_interface);
    LOAD_WL(proxy_get_queue, wl_proxy_get_queue);
    LOAD_WL(proxy_get_version, wl_proxy_get_version);
    LOAD_WL(proxy_set_queue, wl_proxy_set_queue);
    LOAD_WL(proxy_set_user_data, wl_proxy_set_user_data);
    LOAD_WL(proxy_set_tag, wl_proxy_set_tag);
    LOAD_WL(proxy_add_listener, wl_proxy_add_listener);
    LOAD_WL(proxy_destroy, wl_proxy_destroy);
    LOAD_WL(proxy_marshal, wl_proxy_marshal);
    LOAD_WL(proxy_marshal_constructor, wl_proxy_marshal_constructor);
    LOAD_WL(proxy_marshal_constructor_versioned, wl_proxy_marshal_constructor_versioned);
    LOAD_WL(proxy_marshal_array, wl_proxy_marshal_array);
    LOAD_WL(proxy_marshal_array_flags, wl_proxy_marshal_array_flags);
    LOAD_WL(proxy_marshal_array_constructor, wl_proxy_marshal_array_constructor);
    LOAD_WL(proxy_marshal_array_constructor_versioned, wl_proxy_marshal_array_constructor_versioned);
    LOAD_WL(display_connect, wl_display_connect);
    LOAD_WL(display_connect_to_fd, wl_display_connect_to_fd);
    LOAD_WL(display_disconnect, wl_display_disconnect);
    LOAD_WL(display_dispatch, wl_display_dispatch);
    LOAD_WL(display_dispatch_pending, wl_display_dispatch_pending);
    LOAD_WL(display_dispatch_timeout, wl_display_dispatch_timeout);
    LOAD_WL(display_dispatch_queue, wl_display_dispatch_queue);
    LOAD_WL(display_dispatch_queue_pending, wl_display_dispatch_queue_pending);
    LOAD_WL(display_dispatch_queue_timeout, wl_display_dispatch_queue_timeout);
#undef LOAD_WL
    *(void **)(&g_wl_display_flush) = dlsym(wl_lib, "wl_display_flush");
    g_wl_api.wl_buffer_interface = (const struct wl_interface *)dlsym(wl_lib, "wl_buffer_interface");
}

const struct wl_real_api *wl_bridge_api(void) {
    pthread_once(&g_wl_api_once, init_wl_api_once);
    return &g_wl_api;
}

/* ==================== Part 1: Teardown guard ==================== */
static int g_process_exiting = 0;
static int g_active_wl_displays = 0;
static int g_disconnected_any_display = 0;
static pthread_mutex_t g_dpy_lock = PTHREAD_MUTEX_INITIALIZER;

__attribute__((visibility("default")))
void maleoon_bridge_mark_exiting(void) {
    __atomic_store_n(&g_process_exiting, 1, __ATOMIC_RELEASE);
}

__attribute__((visibility("default")))
struct wl_display *wl_display_connect(const char *name) {
    const struct wl_real_api *api = wl_bridge_api();
    struct wl_display *d = api->display_connect ? api->display_connect(name) : NULL;
    if (d) {
        pthread_mutex_lock(&g_dpy_lock);
        g_active_wl_displays++;
        pthread_mutex_unlock(&g_dpy_lock);
    }
    return d;
}

__attribute__((visibility("default")))
struct wl_display *wl_display_connect_to_fd(int fd) {
    const struct wl_real_api *api = wl_bridge_api();
    struct wl_display *d = api->display_connect_to_fd ? api->display_connect_to_fd(fd) : NULL;
    if (d) {
        pthread_mutex_lock(&g_dpy_lock);
        g_active_wl_displays++;
        pthread_mutex_unlock(&g_dpy_lock);
    }
    return d;
}

__attribute__((visibility("default")))
void wl_display_disconnect(struct wl_display *display) {
    const struct wl_real_api *api = wl_bridge_api();
    if (api->display_disconnect && display) api->display_disconnect(display);
    pthread_mutex_lock(&g_dpy_lock);
    g_disconnected_any_display = 1;
    if (g_active_wl_displays > 0) g_active_wl_displays--;
    pthread_mutex_unlock(&g_dpy_lock);
}

int wl_bridge_no_live_displays(void) {
    if (__atomic_load_n(&g_process_exiting, __ATOMIC_ACQUIRE)) return 1;
    pthread_mutex_lock(&g_dpy_lock);
    int dead = (g_disconnected_any_display && g_active_wl_displays <= 0);
    pthread_mutex_unlock(&g_dpy_lock);
    return dead;
}

/* ==================== Part 2: wl_proxy_ref / unref / get_refcount ==================== */
#define CLI_REF_TABLE_SIZE 8192U
static struct maleoon_ref_entry g_ref_entries[CLI_REF_TABLE_SIZE];
static struct maleoon_ref_table g_ref_table =
    MALEOON_REF_TABLE_INIT(g_ref_entries, CLI_REF_TABLE_SIZE);

__attribute__((visibility("default")))
void wl_proxy_ref(void *proxy) {
    maleoon_ref_add(&g_ref_table, proxy);
}

__attribute__((visibility("default")))
void wl_proxy_unref(void *proxy) {
    if (maleoon_ref_sub(&g_ref_table, proxy) && !wl_bridge_no_live_displays()) {
        const struct wl_real_api *api = wl_bridge_api();
        if (api->proxy_destroy) api->proxy_destroy((struct wl_proxy *)proxy);
    }
}

__attribute__((visibility("default")))
int wl_proxy_get_refcount(void *proxy) {
    return maleoon_ref_get(&g_ref_table, proxy);
}

/* ==================== Part 3: wl_buffer -> dmabuf_fd & commit sync ==================== */
#define MAX_TRACKED_BUFS 256
#define MAX_TRACKED_SURFS 64

struct tracked_wl_buf {
    struct wl_proxy *buf;
    int dmabuf_fd;
};

struct tracked_wl_surf {
    struct wl_proxy *surf;
    struct wl_proxy *pending_buf;
    uint64_t commit_seq;
};

static pthread_mutex_t g_sync_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_commit_cond;
static pthread_once_t g_commit_cond_once = PTHREAD_ONCE_INIT;
static uint64_t g_commit_seq = 0;

static struct tracked_wl_buf g_bufs[MAX_TRACKED_BUFS];
static int g_buf_cnt = 0;

static struct tracked_wl_surf g_surfs[MAX_TRACKED_SURFS];
static int g_surf_cnt = 0;

static void init_commit_cond_once(void) {
    pthread_condattr_t attr;
    pthread_condattr_init(&attr);
    pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    pthread_cond_init(&g_commit_cond, &attr);
    pthread_condattr_destroy(&attr);
}

void wl_bridge_buf_track_dmabuf(struct wl_proxy *buf, int dmabuf_fd) {
    if (!buf || dmabuf_fd < 0 || !maleoon_hvgr_sync_supported()) return;
    int dup_fd = fcntl(dmabuf_fd, F_DUPFD_CLOEXEC, 0);
    if (dup_fd < 0) return;

    pthread_mutex_lock(&g_sync_lock);
    for (int i = 0; i < g_buf_cnt; i++) {
        if (g_bufs[i].buf == buf) {
            if (g_bufs[i].dmabuf_fd >= 0) close(g_bufs[i].dmabuf_fd);
            g_bufs[i].dmabuf_fd = dup_fd;
            pthread_mutex_unlock(&g_sync_lock);
            return;
        }
    }
    if (g_buf_cnt < MAX_TRACKED_BUFS) {
        g_bufs[g_buf_cnt].buf = buf;
        g_bufs[g_buf_cnt].dmabuf_fd = dup_fd;
        g_buf_cnt++;
    } else {
        close(dup_fd);
    }
    pthread_mutex_unlock(&g_sync_lock);
}

static void untrack_wl_buf(struct wl_proxy *buf) {
    if (!buf) return;
    pthread_mutex_lock(&g_sync_lock);
    for (int i = g_buf_cnt - 1; i >= 0; i--) {
        if (g_bufs[i].buf == buf) {
            if (g_bufs[i].dmabuf_fd >= 0) close(g_bufs[i].dmabuf_fd);
            g_bufs[i] = g_bufs[g_buf_cnt - 1];
            g_buf_cnt--;
        }
    }
    for (int i = 0; i < g_surf_cnt; i++) {
        if (g_surfs[i].pending_buf == buf) g_surfs[i].pending_buf = NULL;
    }
    pthread_mutex_unlock(&g_sync_lock);
}

static void record_surf_attach(struct wl_proxy *surf, struct wl_proxy *buf) {
    if (!surf) return;
    pthread_mutex_lock(&g_sync_lock);
    for (int i = 0; i < g_surf_cnt; i++) {
        if (g_surfs[i].surf == surf) {
            g_surfs[i].pending_buf = buf;
            pthread_mutex_unlock(&g_sync_lock);
            return;
        }
    }
    if (g_surf_cnt < MAX_TRACKED_SURFS) {
        g_surfs[g_surf_cnt].surf = surf;
        g_surfs[g_surf_cnt].pending_buf = buf;
        g_surfs[g_surf_cnt].commit_seq = 0;
        g_surf_cnt++;
    }
    pthread_mutex_unlock(&g_sync_lock);
}

static void untrack_wl_surf(struct wl_proxy *surf) {
    if (!surf) return;
    pthread_mutex_lock(&g_sync_lock);
    for (int i = g_surf_cnt - 1; i >= 0; i--) {
        if (g_surfs[i].surf == surf) {
            g_surfs[i] = g_surfs[g_surf_cnt - 1];
            g_surf_cnt--;
        }
    }
    pthread_mutex_unlock(&g_sync_lock);
}

static void attach_cq_fence_before_commit(struct wl_proxy *surf) {
    if (!surf || !maleoon_hvgr_sync_supported()) return;
    int dmabuf_fd = -1;
    pthread_mutex_lock(&g_sync_lock);
    struct wl_proxy *buf = NULL;
    for (int i = 0; i < g_surf_cnt; i++) {
        if (g_surfs[i].surf == surf) {
            buf = g_surfs[i].pending_buf;
            g_surfs[i].pending_buf = NULL;
            break;
        }
    }
    if (buf) {
        for (int i = 0; i < g_buf_cnt; i++) {
            if (g_bufs[i].buf == buf && g_bufs[i].dmabuf_fd >= 0) {
                dmabuf_fd = fcntl(g_bufs[i].dmabuf_fd, F_DUPFD_CLOEXEC, 0);
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_sync_lock);

    if (dmabuf_fd >= 0) {
        maleoon_hvgr_attach_dmabuf_fence(dmabuf_fd, 1);
        close(dmabuf_fd);
    }
}

static void notify_wl_commit_done(struct wl_proxy *surf) {
    pthread_once(&g_commit_cond_once, init_commit_cond_once);
    pthread_mutex_lock(&g_sync_lock);
    g_commit_seq++;
    if (surf) {
        int found = 0;
        for (int i = 0; i < g_surf_cnt; i++) {
            if (g_surfs[i].surf == surf) {
                g_surfs[i].commit_seq++;
                found = 1;
                break;
            }
        }
        if (!found && g_surf_cnt < MAX_TRACKED_SURFS) {
            g_surfs[g_surf_cnt].surf = surf;
            g_surfs[g_surf_cnt].pending_buf = NULL;
            g_surfs[g_surf_cnt].commit_seq = 1;
            g_surf_cnt++;
        }
    }
    pthread_cond_broadcast(&g_commit_cond);
    pthread_mutex_unlock(&g_sync_lock);
}

static uint64_t get_surf_commit_seq_locked(void *wl_surf) {
    if (!wl_surf) return g_commit_seq;
    for (int i = 0; i < g_surf_cnt; i++) {
        if (g_surfs[i].surf == (struct wl_proxy *)wl_surf) {
            return g_surfs[i].commit_seq;
        }
    }
    return 0;
}

__attribute__((visibility("default")))
uint64_t maleoon_wl_commit_seq(void) {
    pthread_mutex_lock(&g_sync_lock);
    uint64_t s = g_commit_seq;
    pthread_mutex_unlock(&g_sync_lock);
    return s;
}

__attribute__((visibility("default")))
uint64_t maleoon_wl_commit_seq_for(void *wl_surf) {
    pthread_mutex_lock(&g_sync_lock);
    uint64_t s = get_surf_commit_seq_locked(wl_surf);
    pthread_mutex_unlock(&g_sync_lock);
    return s;
}

__attribute__((visibility("default")))
int maleoon_wl_wait_commit_for(void *wl_surf, uint64_t prev_seq, int timeout_ms) {
    pthread_once(&g_commit_cond_once, init_commit_cond_once);
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += timeout_ms / 1000;
    ts.tv_nsec += (long)(timeout_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec++;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&g_sync_lock);
    while (get_surf_commit_seq_locked(wl_surf) == prev_seq) {
        if (pthread_cond_timedwait(&g_commit_cond, &g_sync_lock, &ts) == ETIMEDOUT) {
            break;
        }
    }
    int ok = (get_surf_commit_seq_locked(wl_surf) != prev_seq);
    pthread_mutex_unlock(&g_sync_lock);
    return ok;
}

__attribute__((visibility("default")))
int maleoon_wl_wait_commit(uint64_t prev_seq, int timeout_ms) {
    return maleoon_wl_wait_commit_for(NULL, prev_seq, timeout_ms);
}

/* Stubs for wl_bridge_dmabuf.c compatibility (no xdg table needed in blob-only shim) */
void wl_bridge_buf_track_create(struct wl_proxy *buf) {
    (void)buf;
}

/* ==================== Part 4: Proxy lifecycle hooks ==================== */
__attribute__((visibility("default")))
int wl_proxy_add_listener(struct wl_proxy *proxy, void (**implementation)(void), void *data) {
    if (!proxy) return -1;
    const struct wl_real_api *api = wl_bridge_api();
    if (!maleoon_has_hvgr()) {
        return api->proxy_add_listener ? api->proxy_add_listener(proxy, implementation, data) : -1;
    }
    if (wl_bridge_is_fake_proxy(proxy)) {
        return wl_bridge_fake_add_listener(proxy, implementation, data);
    }
    if (!api->proxy_add_listener) return -1;

    const char *cls = wl_bridge_proxy_class(proxy);
    if (cls && implementation && strcmp(cls, "wl_registry") == 0) {
        return wl_bridge_wrap_registry_listener(proxy, implementation, data);
    }
    return api->proxy_add_listener(proxy, implementation, data);
}

__attribute__((visibility("default")))
void wl_proxy_set_queue(struct wl_proxy *proxy, struct wl_event_queue *queue) {
    if (!proxy) return;
    const struct wl_real_api *api = wl_bridge_api();
    if (maleoon_has_hvgr() && wl_bridge_is_fake_proxy(proxy)) {
        wl_bridge_fake_set_queue(proxy, queue);
        return;
    }
    if (api->proxy_set_queue) api->proxy_set_queue(proxy, queue);
}

__attribute__((visibility("default")))
void wl_proxy_destroy(struct wl_proxy *proxy) {
    if (!proxy) return;
    const struct wl_real_api *api = wl_bridge_api();
    if (!maleoon_has_hvgr()) {
        if (api->proxy_destroy) api->proxy_destroy(proxy);
        return;
    }
    if (wl_bridge_is_fake_proxy(proxy)) {
        wl_bridge_fake_destroy(proxy);
        return;
    }
    wl_bridge_remove_reg_wrap(proxy);
    untrack_wl_buf(proxy);
    untrack_wl_surf(proxy);

    if (wl_bridge_no_live_displays()) return;
    if (api->proxy_destroy) api->proxy_destroy(proxy);
}

/* ==================== Part 5: Unified Wayland marshal hooks ==================== */
static __thread int g_in_bridge_marshal = 0;

struct wl_proxy *wl_bridge_invoke_real_marshal(enum marshal_kind kind,
                                               struct wl_proxy *proxy, uint32_t opcode,
                                               const struct wl_interface *interface,
                                               uint32_t version, uint32_t flags,
                                               union wl_argument *args) {
    g_in_bridge_marshal++;
    struct wl_proxy *ret = NULL;
    const struct wl_real_api *api = wl_bridge_api();

    if (api->proxy_marshal_array_flags) {
        uint32_t ver = (kind == MARSHAL_ARRAY_FLAGS || kind == MARSHAL_ARRAY_CONSTRUCTOR_VERSIONED)
                           ? version
                           : wl_bridge_proxy_version(proxy);
        uint32_t fl = (kind == MARSHAL_ARRAY_FLAGS) ? flags : 0U;
        const struct wl_interface *iface = (kind == MARSHAL_ARRAY_NOFLAGS) ? NULL : interface;
        ret = api->proxy_marshal_array_flags(proxy, opcode, iface, ver, fl, args);
        g_in_bridge_marshal--;
        return ret;
    }

    switch (kind) {
        case MARSHAL_ARRAY_NOFLAGS:
            if (api->proxy_marshal_array) api->proxy_marshal_array(proxy, opcode, args);
            break;
        case MARSHAL_ARRAY_FLAGS:
            break;
        case MARSHAL_ARRAY_CONSTRUCTOR:
            if (api->proxy_marshal_array_constructor) {
                ret = api->proxy_marshal_array_constructor(proxy, opcode, args, interface);
            }
            break;
        case MARSHAL_ARRAY_CONSTRUCTOR_VERSIONED:
            if (api->proxy_marshal_array_constructor_versioned) {
                ret = api->proxy_marshal_array_constructor_versioned(proxy, opcode, args, interface, version);
            }
            break;
    }
    g_in_bridge_marshal--;
    return ret;
}

static void unpack_wl_args(struct wl_proxy *proxy, uint32_t opcode, va_list ap, union wl_argument *args) {
    if (!proxy) return;
    const struct wl_interface *piface = wl_bridge_proxy_interface(proxy);
    int idx = 0;
    if (piface && piface->methods && opcode < (uint32_t)piface->method_count) {
        const char *sig = piface->methods[opcode].signature;
        if (!sig) return;
        for (const char *p = sig; *p && idx < 20; p++) {
            if (*p >= '0' && *p <= '9') continue;
            if (*p == '?') continue;
            switch (*p) {
                case 'i': case 'f': case 'h': args[idx++].i = va_arg(ap, int32_t); break;
                case 'u': case 'n': args[idx++].u = va_arg(ap, uint32_t); break;
                case 's': args[idx++].s = va_arg(ap, const char *); break;
                case 'o': case 'a': args[idx++].o = va_arg(ap, void *); break;
            }
        }
    }
}

static struct wl_proxy *cli_marshal_core(enum marshal_kind kind,
                                         struct wl_proxy *proxy, uint32_t opcode,
                                         const struct wl_interface *interface,
                                         uint32_t version, uint32_t flags,
                                         union wl_argument *args) {
    if (!proxy) return NULL;
    if (g_in_bridge_marshal > 0 || !maleoon_has_hvgr()) {
        return wl_bridge_invoke_real_marshal(kind, proxy, opcode, interface, version, flags, args);
    }

    if (wl_bridge_is_fake_proxy(proxy)) {
        if (opcode == 0 && args && (kind == MARSHAL_ARRAY_CONSTRUCTOR ||
                                    kind == MARSHAL_ARRAY_CONSTRUCTOR_VERSIONED ||
                                    kind == MARSHAL_ARRAY_FLAGS)) {
            int dmabuf_fd = args[7].h;
            struct wl_proxy *buf = wl_bridge_translate_create_buffer(
                proxy, args[1].i, args[2].i, args[3].u, args[4].u,
                args[5].u, args[6].u, dmabuf_fd);
            if (buf) wl_bridge_buf_track_dmabuf(buf, dmabuf_fd);
            return buf;
        }
        if (maleoon_debug_enabled()) {
            fprintf(stderr, "[MALEOON-WL] Swallowed maleoon_buffer_sharing opcode=%u\n", opcode);
        }
        return NULL;
    }

    const char *cls = wl_bridge_proxy_class(proxy);

    /* wl_registry.bind for synthetic maleoon_buffer_sharing */
    if (cls && strcmp(cls, "wl_registry") == 0 && opcode == 0 &&
        wl_bridge_is_maleoon_bind(interface, args)) {
        return wl_bridge_create_fake_maleoon_proxy(proxy);
    }

    if (cls && strcmp(cls, "wl_buffer") == 0 && opcode == 0) {
        untrack_wl_buf(proxy);
    }

    if (cls && strcmp(cls, "wl_surface") == 0) {
        if (opcode == 1 /* attach */ && args) {
            record_surf_attach(proxy, (struct wl_proxy *)args[0].o);
        } else if (opcode == 6 /* commit */) {
            attach_cq_fence_before_commit(proxy);
            struct wl_proxy *ret = wl_bridge_invoke_real_marshal(kind, proxy, opcode, interface, version, flags, args);
            struct wl_display *dpy = wl_bridge_proxy_display(proxy);
            if (dpy && g_wl_display_flush) g_wl_display_flush(dpy);
            notify_wl_commit_done(proxy);
            return ret;
        }
    }

    if (kind == MARSHAL_ARRAY_FLAGS && (flags & WL_MARSHAL_FLAG_DESTROY)) {
        wl_bridge_remove_reg_wrap(proxy);
        untrack_wl_buf(proxy);
    }

    return wl_bridge_invoke_real_marshal(kind, proxy, opcode, interface, version, flags, args);
}

__attribute__((visibility("default")))
struct wl_proxy *wl_proxy_marshal_array_flags(struct wl_proxy *proxy, uint32_t opcode,
                                              const struct wl_interface *interface,
                                              uint32_t version, uint32_t flags,
                                              union wl_argument *args) {
    return cli_marshal_core(MARSHAL_ARRAY_FLAGS, proxy, opcode, interface, version, flags, args);
}

__attribute__((visibility("default")))
struct wl_proxy *wl_proxy_marshal_flags(struct wl_proxy *proxy, uint32_t opcode,
                                        const struct wl_interface *interface,
                                        uint32_t version, uint32_t flags, ...) {
    if (!proxy) return NULL;
    va_list ap;
    va_start(ap, flags);
    union wl_argument args[20];
    memset(args, 0, sizeof(args));
    unpack_wl_args(proxy, opcode, ap, args);
    va_end(ap);
    return cli_marshal_core(MARSHAL_ARRAY_FLAGS, proxy, opcode, interface, version, flags, args);
}

__attribute__((visibility("default")))
struct wl_proxy *wl_proxy_marshal_array_constructor_versioned(struct wl_proxy *proxy, uint32_t opcode,
                                                              union wl_argument *args,
                                                              const struct wl_interface *interface,
                                                              uint32_t version) {
    return cli_marshal_core(MARSHAL_ARRAY_CONSTRUCTOR_VERSIONED, proxy, opcode, interface, version, 0, args);
}

__attribute__((visibility("default")))
struct wl_proxy *wl_proxy_marshal_constructor_versioned(struct wl_proxy *proxy, uint32_t opcode,
                                                        const struct wl_interface *interface,
                                                        uint32_t version, ...) {
    if (!proxy) return NULL;
    va_list ap;
    va_start(ap, version);
    if (opcode == 0 && interface && interface->name && strcmp(interface->name, "maleoon_buffer_sharing") == 0) {
        va_end(ap);
        return wl_bridge_create_fake_maleoon_proxy(proxy);
    }
    const char *cls = wl_bridge_proxy_class(proxy);
    if (cls && strcmp(cls, "wl_registry") == 0 && opcode == 0) {
        union wl_argument args[4];
        args[0].u = va_arg(ap, uint32_t);
        args[1].s = va_arg(ap, const char *);
        args[2].u = va_arg(ap, uint32_t);
        args[3].o = va_arg(ap, void *);
        va_end(ap);
        return cli_marshal_core(MARSHAL_ARRAY_CONSTRUCTOR_VERSIONED, proxy, opcode, interface, version, 0, args);
    }
    union wl_argument args[20];
    memset(args, 0, sizeof(args));
    unpack_wl_args(proxy, opcode, ap, args);
    va_end(ap);
    return cli_marshal_core(MARSHAL_ARRAY_CONSTRUCTOR_VERSIONED, proxy, opcode, interface, version, 0, args);
}

__attribute__((visibility("default")))
struct wl_proxy *wl_proxy_marshal_array_constructor(struct wl_proxy *proxy, uint32_t opcode,
                                                    union wl_argument *args,
                                                    const struct wl_interface *interface) {
    return cli_marshal_core(MARSHAL_ARRAY_CONSTRUCTOR, proxy, opcode, interface, 0, 0, args);
}

__attribute__((visibility("default")))
struct wl_proxy *wl_proxy_marshal_constructor(struct wl_proxy *proxy, uint32_t opcode,
                                              const struct wl_interface *interface, ...) {
    if (!proxy) return NULL;
    va_list ap;
    va_start(ap, interface);
    if (wl_bridge_is_fake_proxy(proxy) && opcode == 0) {
        (void)va_arg(ap, void *);
        int32_t w = va_arg(ap, int32_t);
        int32_t h = va_arg(ap, int32_t);
        uint32_t stride = va_arg(ap, uint32_t);
        uint32_t format = va_arg(ap, uint32_t);
        uint32_t mod_hi = va_arg(ap, uint32_t);
        uint32_t mod_lo = va_arg(ap, uint32_t);
        int32_t fd = va_arg(ap, int32_t);
        va_end(ap);
        struct wl_proxy *buf = wl_bridge_translate_create_buffer(proxy, w, h, stride, format, mod_hi, mod_lo, fd);
        if (buf) wl_bridge_buf_track_dmabuf(buf, fd);
        return buf;
    }
    union wl_argument args[20];
    memset(args, 0, sizeof(args));
    unpack_wl_args(proxy, opcode, ap, args);
    va_end(ap);
    return cli_marshal_core(MARSHAL_ARRAY_CONSTRUCTOR, proxy, opcode, interface, 0, 0, args);
}

__attribute__((visibility("default")))
void wl_proxy_marshal_array(struct wl_proxy *proxy, uint32_t opcode, union wl_argument *args) {
    (void)cli_marshal_core(MARSHAL_ARRAY_NOFLAGS, proxy, opcode, NULL, 0, 0, args);
}

__attribute__((visibility("default")))
void wl_proxy_marshal(struct wl_proxy *proxy, uint32_t opcode, ...) {
    if (!proxy) return;
    if (wl_bridge_is_fake_proxy(proxy)) {
        if (maleoon_debug_enabled()) {
            fprintf(stderr, "[MALEOON-WL] Swallowed maleoon_buffer_sharing opcode=%u (auth)\n", opcode);
        }
        return;
    }
    va_list ap;
    va_start(ap, opcode);
    union wl_argument args[20];
    memset(args, 0, sizeof(args));
    unpack_wl_args(proxy, opcode, ap, args);
    va_end(ap);
    (void)cli_marshal_core(MARSHAL_ARRAY_NOFLAGS, proxy, opcode, NULL, 0, 0, args);
}
