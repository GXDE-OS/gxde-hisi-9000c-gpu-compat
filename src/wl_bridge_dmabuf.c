/*
 * MIT License — maleoon910-wayland-compat
 *
 * Protocol bridge: Huawei proprietary maleoon_buffer_sharing v5 <-> standard
 * zwp_linux_dmabuf_v1 (including Huawei HEBC 2-plane layout calculation).
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>

#include "wl_bridge_internal.h"

#define FAKE_MALEOON_GLOBAL_NAME 0x7f009100U
#define FAKE_MALEOON_VERSION     5U
#define FAKE_PROXY_MAGIC         0x4D414C454F4F4E35ULL
#define HUAWEI_HEBC_MODIFIER     0x0900000000000002ULL

static const struct wl_interface *dmabuf_types_null[] = {
    NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL
};
static const struct wl_interface zwp_linux_buffer_params_v1_interface;
static const struct wl_interface *dmabuf_create_params_types[] = {
    &zwp_linux_buffer_params_v1_interface
};
static const struct wl_interface *params_create_immed_types[] = {
    NULL, NULL, NULL, NULL, NULL,
};
static const struct wl_interface *params_created_types[] = {
    NULL
};

static const struct wl_message zwp_linux_buffer_params_v1_requests[] = {
    { "destroy", "", dmabuf_types_null },
    { "add", "huuuuu", dmabuf_types_null },
    { "create", "iiuu", dmabuf_types_null },
    { "create_immed", "2niiuu", params_create_immed_types },
};
static const struct wl_message zwp_linux_buffer_params_v1_events[] = {
    { "created", "n", params_created_types },
    { "failed", "", dmabuf_types_null },
};
static const struct wl_interface zwp_linux_buffer_params_v1_interface = {
    "zwp_linux_buffer_params_v1", 3,
    4, zwp_linux_buffer_params_v1_requests,
    2, zwp_linux_buffer_params_v1_events,
};

static const struct wl_message zwp_linux_dmabuf_v1_requests[] = {
    { "destroy", "", dmabuf_types_null },
    { "create_params", "n", dmabuf_create_params_types },
};
static const struct wl_message zwp_linux_dmabuf_v1_events[] = {
    { "format", "u", dmabuf_types_null },
    { "modifier", "3uuu", dmabuf_types_null },
};
static const struct wl_interface zwp_linux_dmabuf_v1_interface = {
    "zwp_linux_dmabuf_v1", 3,
    2, zwp_linux_dmabuf_v1_requests,
    2, zwp_linux_dmabuf_v1_events,
};

static const struct wl_interface *g_buf_iface = NULL;
static pthread_once_t g_buf_iface_once = PTHREAD_ONCE_INIT;

static void init_buf_iface_once(void) {
    const struct wl_real_api *api = wl_bridge_api();
    if (api->wl_buffer_interface) {
        params_create_immed_types[0] = api->wl_buffer_interface;
        params_created_types[0] = api->wl_buffer_interface;
        g_buf_iface = api->wl_buffer_interface;
    }
}

static const struct wl_interface *get_wl_buffer_iface(void) {
    pthread_once(&g_buf_iface_once, init_buf_iface_once);
    return g_buf_iface;
}

struct reg_wrap {
    struct wl_proxy *reg;
    void (*orig_global)(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver);
    void (*orig_global_remove)(void *data, struct wl_registry *reg, uint32_t name);
    void *orig_data;
    uint32_t dmabuf_name;
    uint32_t dmabuf_ver;
    int announced_maleoon;
};

struct fake_maleoon_proxy {
    uint64_t magic;
    struct wl_proxy *reg;
    struct wl_proxy *dmabuf;
    struct wl_event_queue *queue;
    void (*alloc_device_cb)(void *data, void *obj, const char *name);
    void *cb_data;
    int alloc_fired;
};

#define MAX_REGS  256
#define MAX_FAKES 128

static struct reg_wrap *reg_wraps[MAX_REGS];
static int reg_count = 0;

static struct fake_maleoon_proxy *fake_proxies[MAX_FAKES];
static int fake_count = 0;

static pthread_mutex_t bridge_lock = PTHREAD_MUTEX_INITIALIZER;

int wl_bridge_is_fake_proxy(void *p) {
    if (!p) return 0;
    if (__atomic_load_n(&fake_count, __ATOMIC_ACQUIRE) == 0) return 0;

    pthread_mutex_lock(&bridge_lock);
    for (int i = 0; i < fake_count; i++) {
        if (fake_proxies[i] == p) {
            pthread_mutex_unlock(&bridge_lock);
            return 1;
        }
    }
    pthread_mutex_unlock(&bridge_lock);
    return 0;
}

static struct reg_wrap *find_reg_wrap(struct wl_proxy *reg) {
    if (!reg || __atomic_load_n(&reg_count, __ATOMIC_ACQUIRE) == 0) return NULL;
    struct reg_wrap *found = NULL;
    pthread_mutex_lock(&bridge_lock);
    for (int i = 0; i < reg_count; i++) {
        if (reg_wraps[i]->reg == reg) {
            found = reg_wraps[i];
            break;
        }
    }
    pthread_mutex_unlock(&bridge_lock);
    return found;
}

void wl_bridge_remove_reg_wrap(struct wl_proxy *reg) {
    if (!reg || __atomic_load_n(&reg_count, __ATOMIC_ACQUIRE) == 0) return;
    pthread_mutex_lock(&bridge_lock);
    for (int i = 0; i < reg_count; i++) {
        if (reg_wraps[i]->reg == reg) {
            free(reg_wraps[i]);
            reg_wraps[i] = reg_wraps[reg_count - 1];
            reg_wraps[reg_count - 1] = NULL;
            __atomic_store_n(&reg_count, reg_count - 1, __ATOMIC_RELEASE);
            break;
        }
    }
    pthread_mutex_unlock(&bridge_lock);
}

static void wrapped_registry_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    struct reg_wrap *w = (struct reg_wrap *)data;
    if (w->orig_global) {
        w->orig_global(w->orig_data, reg, name, iface, ver);
    }
    if (iface && strcmp(iface, "zwp_linux_dmabuf_v1") == 0) {
        w->dmabuf_name = name;
        w->dmabuf_ver = ver >= 3 ? 3 : ver;
        if (!w->announced_maleoon && w->orig_global) {
            w->announced_maleoon = 1;
            if (maleoon_debug_enabled()) {
                fprintf(stderr, "[MALEOON-BRIDGE] Saw zwp_linux_dmabuf_v1 (name=%u ver=%u), announcing maleoon_buffer_sharing v%u\n",
                        name, ver, FAKE_MALEOON_VERSION);
            }
            w->orig_global(w->orig_data, reg, FAKE_MALEOON_GLOBAL_NAME, "maleoon_buffer_sharing", FAKE_MALEOON_VERSION);
        }
    }
}

static void wrapped_registry_global_remove(void *data, struct wl_registry *reg, uint32_t name) {
    struct reg_wrap *w = (struct reg_wrap *)data;
    if (w->orig_global_remove) {
        w->orig_global_remove(w->orig_data, reg, name);
    }
}

static void (*wrapped_registry_listener[2])(void) = {
    (void (*)(void))wrapped_registry_global,
    (void (*)(void))wrapped_registry_global_remove,
};

int wl_bridge_wrap_registry_listener(struct wl_proxy *proxy, void (**implementation)(void), void *data) {
    const struct wl_real_api *api = wl_bridge_api();
    if (!api->proxy_add_listener) return -1;

    struct reg_wrap *w = calloc(1, sizeof(*w));
    if (!w) return api->proxy_add_listener(proxy, implementation, data);

    w->reg = proxy;
    w->orig_global = (void (*)(void *, struct wl_registry *, uint32_t, const char *, uint32_t))implementation[0];
    w->orig_global_remove = (void (*)(void *, struct wl_registry *, uint32_t))implementation[1];
    w->orig_data = data;

    pthread_mutex_lock(&bridge_lock);
    if (reg_count >= MAX_REGS) {
        pthread_mutex_unlock(&bridge_lock);
        free(w);
        if (maleoon_debug_enabled()) {
            fprintf(stderr, "[MALEOON-BRIDGE] WARNING: reg_wraps full (%d), bypassing registry wrapper\n", MAX_REGS);
        }
        return api->proxy_add_listener(proxy, implementation, data);
    }
    reg_wraps[reg_count] = w;
    __atomic_store_n(&reg_count, reg_count + 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&bridge_lock);

    return api->proxy_add_listener(proxy, wrapped_registry_listener, w);
}

int wl_bridge_fake_add_listener(struct wl_proxy *proxy, void (**implementation)(void), void *data) {
    struct fake_maleoon_proxy *fp = (struct fake_maleoon_proxy *)proxy;
    if (implementation && implementation[0]) {
        fp->alloc_device_cb = (void (*)(void *, void *, const char *))implementation[0];
        fp->cb_data = data;
        if (!fp->alloc_fired) {
            fp->alloc_fired = 1;
            if (maleoon_debug_enabled()) {
                fprintf(stderr, "[MALEOON-BRIDGE] Firing alloc_device(\"dpu_drm\") to client listener\n");
            }
            fp->alloc_device_cb(fp->cb_data, fp, "dpu_drm");
        }
    }
    return 0;
}

void wl_bridge_fake_set_queue(struct wl_proxy *proxy, struct wl_event_queue *queue) {
    struct fake_maleoon_proxy *fp = (struct fake_maleoon_proxy *)proxy;
    fp->queue = queue;
    if (fp->dmabuf) {
        const struct wl_real_api *api = wl_bridge_api();
        if (api->proxy_set_queue) api->proxy_set_queue(fp->dmabuf, queue);
    }
}

void wl_bridge_fake_destroy(struct wl_proxy *proxy) {
    struct fake_maleoon_proxy *fp = (struct fake_maleoon_proxy *)proxy;
    const struct wl_real_api *api = wl_bridge_api();
    if (fp->dmabuf && api->proxy_destroy && !wl_bridge_no_live_displays()) {
        if (api->proxy_marshal) api->proxy_marshal(fp->dmabuf, 0);
        api->proxy_destroy(fp->dmabuf);
    }
    pthread_mutex_lock(&bridge_lock);
    for (int i = 0; i < fake_count; i++) {
        if (fake_proxies[i] == fp) {
            fake_proxies[i] = fake_proxies[fake_count - 1];
            fake_proxies[fake_count - 1] = NULL;
            __atomic_store_n(&fake_count, fake_count - 1, __ATOMIC_RELEASE);
            break;
        }
    }
    pthread_mutex_unlock(&bridge_lock);
    free(fp);
}

int wl_bridge_is_maleoon_bind(const struct wl_interface *interface, union wl_argument *args) {
    if (interface && interface->name && strcmp(interface->name, "maleoon_buffer_sharing") == 0) {
        return 1;
    }
    if (args && (args[0].u == FAKE_MALEOON_GLOBAL_NAME ||
                 (args[1].s && strcmp(args[1].s, "maleoon_buffer_sharing") == 0))) {
        return 1;
    }
    return 0;
}

struct wl_proxy *wl_bridge_create_fake_maleoon_proxy(struct wl_proxy *reg) {
    struct reg_wrap *w = find_reg_wrap(reg);
    if (!w || w->dmabuf_name == 0) {
        fprintf(stderr, "[MALEOON-BRIDGE] ERROR: Cannot bind maleoon_buffer_sharing without zwp_linux_dmabuf_v1\n");
        return NULL;
    }
    const struct wl_real_api *api = wl_bridge_api();
    if (!api->proxy_marshal_constructor_versioned) return NULL;

    struct wl_proxy *dmabuf = api->proxy_marshal_constructor_versioned(
        reg, 0, &zwp_linux_dmabuf_v1_interface, w->dmabuf_ver,
        w->dmabuf_name, zwp_linux_dmabuf_v1_interface.name, w->dmabuf_ver, NULL);
    if (!dmabuf) {
        fprintf(stderr, "[MALEOON-BRIDGE] ERROR: Failed to bind zwp_linux_dmabuf_v1\n");
        return NULL;
    }
    if (api->proxy_set_queue) api->proxy_set_queue(dmabuf, NULL);

    struct fake_maleoon_proxy *fp = calloc(1, sizeof(*fp));
    if (!fp) {
        if (api->proxy_marshal) api->proxy_marshal(dmabuf, 0);
        if (api->proxy_destroy) api->proxy_destroy(dmabuf);
        return NULL;
    }
    fp->magic = FAKE_PROXY_MAGIC;
    fp->reg = reg;
    fp->dmabuf = dmabuf;

    pthread_mutex_lock(&bridge_lock);
    if (fake_count >= MAX_FAKES) {
        pthread_mutex_unlock(&bridge_lock);
        fprintf(stderr, "[MALEOON-BRIDGE] ERROR: fake_proxies table full (%d)\n", MAX_FAKES);
        if (api->proxy_marshal) api->proxy_marshal(dmabuf, 0);
        if (api->proxy_destroy) api->proxy_destroy(dmabuf);
        free(fp);
        return NULL;
    }
    fake_proxies[fake_count] = fp;
    __atomic_store_n(&fake_count, fake_count + 1, __ATOMIC_RELEASE);
    pthread_mutex_unlock(&bridge_lock);

    if (maleoon_debug_enabled()) {
        fprintf(stderr, "[MALEOON-BRIDGE] Bound fake maleoon_buffer_sharing=%p backed by dmabuf=%p\n",
                (void *)fp, (void *)dmabuf);
    }
    return (struct wl_proxy *)fp;
}

struct wl_proxy *wl_bridge_translate_create_buffer(struct wl_proxy *fake_proxy,
                                                   int32_t width, int32_t height,
                                                   uint32_t stride, uint32_t format,
                                                   uint32_t mod_hi, uint32_t mod_lo,
                                                   int32_t dmabuf_fd) {
    struct fake_maleoon_proxy *fp = (struct fake_maleoon_proxy *)fake_proxy;
    const struct wl_interface *buf_iface = get_wl_buffer_iface();
    if (!buf_iface) return NULL;
    const struct wl_real_api *api = wl_bridge_api();
    if (!api->proxy_marshal_constructor || !api->proxy_marshal || !api->proxy_destroy) return NULL;

    uint64_t modifier = ((uint64_t)mod_hi << 32) | (uint64_t)mod_lo;
    struct wl_proxy *params = api->proxy_marshal_constructor(
        fp->dmabuf, 1, &zwp_linux_buffer_params_v1_interface, NULL);
    if (!params) return NULL;

    if (modifier == HUAWEI_HEBC_MODIFIER && width > 0 && height > 0) {
        uint32_t p0_stride = (((uint32_t)width + 255U) / 256U) * 32U;
        uint32_t p1_offset = (p0_stride * (((uint32_t)height + 3U) / 4U) + 4095U) & ~4095U;
        uint32_t p1_stride = (((uint32_t)width + 31U) & ~31U) * 16U;

        if (maleoon_debug_enabled()) {
            fprintf(stderr, "[MALEOON-BRIDGE] create_buffer HEBC 2-plane(%dx%d fmt=0x%08x fd=%d) p0=(0,0x%x) p1=(0x%x,0x%x)\n",
                    width, height, format, dmabuf_fd, p0_stride, p1_offset, p1_stride);
        }
        api->proxy_marshal(params, 1, dmabuf_fd, (uint32_t)0, (uint32_t)0, p0_stride, mod_hi, mod_lo);
        api->proxy_marshal(params, 1, dmabuf_fd, (uint32_t)1, p1_offset, p1_stride, mod_hi, mod_lo);
    } else {
        if (maleoon_debug_enabled()) {
            fprintf(stderr, "[MALEOON-BRIDGE] create_buffer 1-plane(%dx%d stride=%u fmt=0x%08x mod=0x%08x%08x fd=%d)\n",
                    width, height, stride, format, mod_hi, mod_lo, dmabuf_fd);
        }
        api->proxy_marshal(params, 1, dmabuf_fd, (uint32_t)0, (uint32_t)0, stride, mod_hi, mod_lo);
    }

    struct wl_proxy *buf = api->proxy_marshal_constructor(
        params, 3, buf_iface, NULL, width, height, format, (uint32_t)0);

    api->proxy_marshal(params, 0);
    api->proxy_destroy(params);

    if (buf) wl_bridge_buf_track_create(buf);
    if (maleoon_debug_enabled()) {
        fprintf(stderr, "[MALEOON-BRIDGE] -> zwp_linux_dmabuf_v1 wl_buffer=%p\n", (void *)buf);
    }
    return buf;
}
