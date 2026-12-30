/*
 * MIT License — maleoon910-wayland-compat
 *
 * Internal declarations shared across libmaleoon_wl_bridge.so modules:
 *   - wl_bridge_main.c   : cached libwayland/libdrm symbols, DRM render-node redirect,
 *                          teardown & deferred wl_proxy_ref, unified marshal hooks
 *   - wl_bridge_dmabuf.c : maleoon_buffer_sharing v5 <-> zwp_linux_dmabuf_v1 bridge
 *   - wl_bridge_xdg.c    : xdg_surface configure guard & synthetic wl_buffer.release
 */
#ifndef WL_BRIDGE_INTERNAL_H
#define WL_BRIDGE_INTERNAL_H

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "maleoon_proc.h"

#define WL_BRIDGE_INTERNAL __attribute__((visibility("hidden")))

struct wl_proxy;
struct wl_display;
struct wl_registry;
struct wl_buffer;
struct wl_event_queue;

struct wl_message {
    const char *name;
    const char *signature;
    const struct wl_interface **types;
};

struct wl_interface {
    const char *name;
    int version;
    int method_count;
    const struct wl_message *methods;
    int event_count;
    const struct wl_message *events;
};

union wl_argument {
    int32_t i;
    uint32_t u;
    int32_t f;
    const char *s;
    void *o;
    uint32_t n;
    void *a;
    int32_t h;
};

#define WL_MARSHAL_FLAG_DESTROY (1U << 0)

enum marshal_kind {
    MARSHAL_ARRAY_NOFLAGS = 0,
    MARSHAL_ARRAY_FLAGS = 1,
    MARSHAL_ARRAY_CONSTRUCTOR = 2,
    MARSHAL_ARRAY_CONSTRUCTOR_VERSIONED = 3,
};

struct wl_real_api {
    uint32_t (*proxy_get_id)(struct wl_proxy *);
    struct wl_display *(*proxy_get_display)(struct wl_proxy *);
    const char *(*proxy_get_class)(struct wl_proxy *);
    const struct wl_interface *(*proxy_get_interface)(struct wl_proxy *);
    struct wl_event_queue *(*proxy_get_queue)(struct wl_proxy *);
    uint32_t (*proxy_get_version)(struct wl_proxy *);
    void (*proxy_set_queue)(struct wl_proxy *, struct wl_event_queue *);
    void (*proxy_set_user_data)(struct wl_proxy *, void *);
    void (*proxy_set_tag)(struct wl_proxy *, const char * const *);
    int (*proxy_add_listener)(struct wl_proxy *, void (**)(void), void *);
    void (*proxy_destroy)(struct wl_proxy *);
    void (*proxy_marshal)(struct wl_proxy *, uint32_t, ...);
    struct wl_proxy *(*proxy_marshal_constructor)(struct wl_proxy *, uint32_t, const struct wl_interface *, ...);
    struct wl_proxy *(*proxy_marshal_constructor_versioned)(struct wl_proxy *, uint32_t, const struct wl_interface *, uint32_t, ...);
    void (*proxy_marshal_array)(struct wl_proxy *, uint32_t, union wl_argument *);
    struct wl_proxy *(*proxy_marshal_array_flags)(struct wl_proxy *, uint32_t, const struct wl_interface *, uint32_t, uint32_t, union wl_argument *);
    struct wl_proxy *(*proxy_marshal_array_constructor)(struct wl_proxy *, uint32_t, union wl_argument *, const struct wl_interface *);
    struct wl_proxy *(*proxy_marshal_array_constructor_versioned)(struct wl_proxy *, uint32_t, union wl_argument *, const struct wl_interface *, uint32_t);
    struct wl_display *(*display_connect)(const char *);
    struct wl_display *(*display_connect_to_fd)(int);
    void (*display_disconnect)(struct wl_display *);
    int (*display_dispatch)(struct wl_display *);
    int (*display_dispatch_pending)(struct wl_display *);
    int (*display_dispatch_timeout)(struct wl_display *, const struct timespec *);
    int (*display_dispatch_queue)(struct wl_display *, struct wl_event_queue *);
    int (*display_dispatch_queue_pending)(struct wl_display *, struct wl_event_queue *);
    int (*display_dispatch_queue_timeout)(struct wl_display *, struct wl_event_queue *, const struct timespec *);
    const struct wl_interface *wl_buffer_interface;
};

/* Core helpers in wl_bridge_main.c */
WL_BRIDGE_INTERNAL const struct wl_real_api *wl_bridge_api(void);
WL_BRIDGE_INTERNAL int wl_bridge_no_live_displays(void);
WL_BRIDGE_INTERNAL struct wl_proxy *wl_bridge_invoke_real_marshal(
    enum marshal_kind kind,
    struct wl_proxy *proxy, uint32_t opcode,
    const struct wl_interface *interface,
    uint32_t version, uint32_t flags,
    union wl_argument *args);

static inline uint32_t wl_bridge_proxy_id(struct wl_proxy *proxy) {
    if (!proxy) return 0;
    const struct wl_real_api *api = wl_bridge_api();
    return api->proxy_get_id ? api->proxy_get_id(proxy) : 0;
}

static inline struct wl_display *wl_bridge_proxy_display(struct wl_proxy *proxy) {
    if (!proxy) return NULL;
    const struct wl_real_api *api = wl_bridge_api();
    return api->proxy_get_display ? api->proxy_get_display(proxy) : NULL;
}

static inline const char *wl_bridge_proxy_class(struct wl_proxy *proxy) {
    if (!proxy) return NULL;
    const struct wl_real_api *api = wl_bridge_api();
    return api->proxy_get_class ? api->proxy_get_class(proxy) : NULL;
}

static inline const struct wl_interface *wl_bridge_proxy_interface(struct wl_proxy *proxy) {
    if (!proxy) return NULL;
    const struct wl_real_api *api = wl_bridge_api();
    if (api->proxy_get_interface) return api->proxy_get_interface(proxy);
    return *(const struct wl_interface *const *)proxy;
}

static inline uint32_t wl_bridge_proxy_version(struct wl_proxy *proxy) {
    if (!proxy) return 0;
    const struct wl_real_api *api = wl_bridge_api();
    return api->proxy_get_version ? api->proxy_get_version(proxy) : 0;
}

/* DMA-BUF / maleoon_buffer_sharing bridge in wl_bridge_dmabuf.c */
WL_BRIDGE_INTERNAL int wl_bridge_is_fake_proxy(void *p);
WL_BRIDGE_INTERNAL int wl_bridge_fake_add_listener(struct wl_proxy *proxy, void (**implementation)(void), void *data);
WL_BRIDGE_INTERNAL void wl_bridge_fake_set_queue(struct wl_proxy *proxy, struct wl_event_queue *queue);
WL_BRIDGE_INTERNAL void wl_bridge_fake_destroy(struct wl_proxy *proxy);
WL_BRIDGE_INTERNAL int wl_bridge_wrap_registry_listener(struct wl_proxy *proxy, void (**implementation)(void), void *data);
WL_BRIDGE_INTERNAL void wl_bridge_remove_reg_wrap(struct wl_proxy *reg);
WL_BRIDGE_INTERNAL struct wl_proxy *wl_bridge_create_fake_maleoon_proxy(struct wl_proxy *reg);
WL_BRIDGE_INTERNAL struct wl_proxy *wl_bridge_translate_create_buffer(
    struct wl_proxy *fake_proxy,
    int32_t width, int32_t height,
    uint32_t stride, uint32_t format,
    uint32_t mod_hi, uint32_t mod_lo,
    int32_t dmabuf_fd);
WL_BRIDGE_INTERNAL int wl_bridge_is_maleoon_bind(const struct wl_interface *interface, union wl_argument *args);

/* xdg_surface guard & buffer release tracker in wl_bridge_xdg.c */
WL_BRIDGE_INTERNAL void wl_bridge_buf_track_create(struct wl_proxy *buf);
WL_BRIDGE_INTERNAL void wl_bridge_buf_track_set_queue(struct wl_proxy *buf, struct wl_event_queue *queue);
WL_BRIDGE_INTERNAL void wl_bridge_buf_track_listener(struct wl_proxy *buf, void (**implementation)(void), void *data);
WL_BRIDGE_INTERNAL void wl_bridge_xdg_on_proxy_destroy(struct wl_proxy *proxy, const char *cls);
WL_BRIDGE_INTERNAL void wl_bridge_xdg_purge_display(struct wl_display *dpy);
WL_BRIDGE_INTERNAL int wl_bridge_xdg_handle_marshal(
    enum marshal_kind kind,
    struct wl_proxy *proxy, uint32_t opcode,
    const struct wl_interface *interface,
    uint32_t version, uint32_t flags,
    union wl_argument *args,
    const char *cls, int orig_destroy,
    struct wl_proxy **ret_out);

#endif
