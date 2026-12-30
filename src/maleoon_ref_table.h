/*
 * MIT License — maleoon910-wayland-compat
 *
 * Open-addressing pointer refcount table with Knuth backward-shift deletion.
 * Shared by libmaleoon_wl_shim.so and libmaleoon_wl_bridge.so.
 *
 * Why backward-shift deletion instead of tombstones or naive NULL-clearing:
 *  - Naive NULL-clearing breaks linear-probing collision chains, stranding
 *    colliding entries permanently.
 *  - Tombstones without rehashing gradually saturate all slots in long-lived
 *    desktop processes (plasmashell, Firefox), degrading every lookup into a
 *    full-table scan under mutex.
 *  - Backward-shift deletion preserves probe invariants with zero tombstones
 *    and O(1) average lookup indefinitely.
 */
#ifndef MALEOON_REF_TABLE_H
#define MALEOON_REF_TABLE_H

#include <pthread.h>
#include <stdint.h>
#include <stddef.h>

struct maleoon_ref_entry {
    void *ptr;
    int refcount;
    int destroyed;
};

struct maleoon_ref_table {
    struct maleoon_ref_entry *entries;
    unsigned int mask;           /* size - 1 (size must be power of 2) */
    unsigned int count;          /* active entries (always <= mask) */
    unsigned int deferred_count; /* entries with destroyed == 1 */
    pthread_mutex_t lock;
};

#define MALEOON_REF_TABLE_INIT(arr, sz) { \
    .entries = (arr), \
    .mask = (unsigned int)((sz) - 1U), \
    .count = 0U, \
    .deferred_count = 0U, \
    .lock = PTHREAD_MUTEX_INITIALIZER, \
}

static inline unsigned int maleoon_ref_hash(void *p, unsigned int mask) {
    uintptr_t v = (uintptr_t)p;
    v ^= v >> 16;
    v *= 0x45d9f3bU;
    v ^= v >> 16;
    return (unsigned int)v & mask;
}

/* Remove slot while shifting subsequent entries in the same cluster back to keep probe chains intact. */
static inline void maleoon_ref_erase_slot_locked(struct maleoon_ref_table *rt, unsigned int slot) {
    struct maleoon_ref_entry *tbl = rt->entries;
    unsigned int mask = rt->mask;

    if (tbl[slot].destroyed && rt->deferred_count > 0U) {
        __atomic_store_n(&rt->deferred_count, rt->deferred_count - 1U, __ATOMIC_RELEASE);
    }
    if (rt->count > 0U) {
        __atomic_store_n(&rt->count, rt->count - 1U, __ATOMIC_RELEASE);
    }

    unsigned int hole = slot;
    unsigned int cur = (hole + 1U) & mask;
    while (cur != slot && tbl[cur].ptr != NULL) {
        unsigned int home = maleoon_ref_hash(tbl[cur].ptr, mask);
        /* Move tbl[cur] into hole iff hole lies cyclically in [home, cur). */
        if (((hole - home) & mask) < ((cur - home) & mask)) {
            tbl[hole] = tbl[cur];
            hole = cur;
        }
        cur = (cur + 1U) & mask;
    }
    tbl[hole].ptr = NULL;
    tbl[hole].refcount = 0;
    tbl[hole].destroyed = 0;
}

static inline void maleoon_ref_add(struct maleoon_ref_table *rt, void *proxy) {
    if (!proxy) return;
    pthread_mutex_lock(&rt->lock);
    struct maleoon_ref_entry *tbl = rt->entries;
    unsigned int mask = rt->mask;
    unsigned int idx = maleoon_ref_hash(proxy, mask);

    for (unsigned int i = 0; i <= mask; i++) {
        unsigned int s = (idx + i) & mask;
        if (tbl[s].ptr == proxy) {
            tbl[s].refcount++;
            pthread_mutex_unlock(&rt->lock);
            return;
        }
        if (tbl[s].ptr == NULL) {
            /* Always leave at least one NULL slot so probe loops terminate cleanly. */
            if (rt->count < mask) {
                tbl[s].ptr = proxy;
                tbl[s].refcount = 2; /* 1 owner implicit ref + 1 explicit ref */
                tbl[s].destroyed = 0;
                __atomic_store_n(&rt->count, rt->count + 1U, __ATOMIC_RELEASE);
            }
            pthread_mutex_unlock(&rt->lock);
            return;
        }
    }
    pthread_mutex_unlock(&rt->lock);
}

/*
 * Decrement refcount. Returns 1 if the proxy had been marked for deferred
 * destroy and its final reference just dropped to 0 (caller should invoke real
 * wl_proxy_destroy), or 0 otherwise.
 */
static inline int maleoon_ref_sub(struct maleoon_ref_table *rt, void *proxy) {
    if (!proxy) return 0;
    if (__atomic_load_n(&rt->count, __ATOMIC_ACQUIRE) == 0U) return 0;

    int need_real_destroy = 0;
    pthread_mutex_lock(&rt->lock);
    struct maleoon_ref_entry *tbl = rt->entries;
    unsigned int mask = rt->mask;
    unsigned int idx = maleoon_ref_hash(proxy, mask);

    for (unsigned int i = 0; i <= mask; i++) {
        unsigned int s = (idx + i) & mask;
        if (tbl[s].ptr == proxy) {
            tbl[s].refcount--;
            if (tbl[s].destroyed) {
                if (tbl[s].refcount <= 0) {
                    maleoon_ref_erase_slot_locked(rt, s);
                    need_real_destroy = 1;
                }
            } else if (tbl[s].refcount <= 1) {
                /* Back to owner's sole implicit ref */
                maleoon_ref_erase_slot_locked(rt, s);
            }
            break;
        }
        if (tbl[s].ptr == NULL) break;
    }
    pthread_mutex_unlock(&rt->lock);
    return need_real_destroy;
}

static inline int maleoon_ref_get(struct maleoon_ref_table *rt, void *proxy) {
    if (!proxy) return 0;
    if (__atomic_load_n(&rt->count, __ATOMIC_ACQUIRE) == 0U) return 1;

    int rc = 1;
    pthread_mutex_lock(&rt->lock);
    struct maleoon_ref_entry *tbl = rt->entries;
    unsigned int mask = rt->mask;
    unsigned int idx = maleoon_ref_hash(proxy, mask);

    for (unsigned int i = 0; i <= mask; i++) {
        unsigned int s = (idx + i) & mask;
        if (tbl[s].ptr == proxy) {
            rc = tbl[s].refcount > 0 ? tbl[s].refcount : 1;
            break;
        }
        if (tbl[s].ptr == NULL) break;
    }
    pthread_mutex_unlock(&rt->lock);
    return rc;
}

/*
 * Mark an actively referenced proxy as deferred-destroy and release the owner's
 * implicit reference. Returns 1 if deferred, 0 if caller should destroy now.
 */
static inline int maleoon_ref_defer_destroy(struct maleoon_ref_table *rt, void *proxy) {
    if (!proxy) return 0;
    if (__atomic_load_n(&rt->count, __ATOMIC_ACQUIRE) == 0U) return 0;

    int defer = 0;
    pthread_mutex_lock(&rt->lock);
    struct maleoon_ref_entry *tbl = rt->entries;
    unsigned int mask = rt->mask;
    unsigned int idx = maleoon_ref_hash(proxy, mask);

    for (unsigned int i = 0; i <= mask; i++) {
        unsigned int s = (idx + i) & mask;
        if (tbl[s].ptr == proxy) {
            if (!tbl[s].destroyed && tbl[s].refcount > 1) {
                tbl[s].destroyed = 1;
                tbl[s].refcount--;
                __atomic_store_n(&rt->deferred_count, rt->deferred_count + 1U, __ATOMIC_RELEASE);
                defer = 1;
            }
            break;
        }
        if (tbl[s].ptr == NULL) break;
    }
    pthread_mutex_unlock(&rt->lock);
    return defer;
}

/* Lock-free O(1) fast path when no proxy is currently in deferred-destroy state. */
static inline int maleoon_ref_is_destroyed(struct maleoon_ref_table *rt, void *proxy) {
    if (!proxy) return 0;
    if (__atomic_load_n(&rt->deferred_count, __ATOMIC_ACQUIRE) == 0U) return 0;

    int d = 0;
    pthread_mutex_lock(&rt->lock);
    struct maleoon_ref_entry *tbl = rt->entries;
    unsigned int mask = rt->mask;
    unsigned int idx = maleoon_ref_hash(proxy, mask);

    for (unsigned int i = 0; i <= mask; i++) {
        unsigned int s = (idx + i) & mask;
        if (tbl[s].ptr == proxy) {
            d = tbl[s].destroyed;
            break;
        }
        if (tbl[s].ptr == NULL) break;
    }
    pthread_mutex_unlock(&rt->lock);
    return d;
}

#endif
