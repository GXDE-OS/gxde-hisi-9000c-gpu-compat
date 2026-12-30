/*
 * MIT License — maleoon910-wayland-compat
 *
 * Shared process-role & debug-flag helpers for Maleoon 910 plugins and shims.
 *
 * Upstream Xorg / Xwayland glamor lacks Huawei's proprietary Maleoon / HEBC
 * patches and aborts during ScreenInit() with:
 *   "(EE) modeset(0): Failed to create pixmap"
 *   "Fatal server error: failed to create screen resources"
 * if Maleoon 910 claims its GBM/EGL device (breaking SDDM/LightDM/GDM on X11
 * and Xwayland across distros). Returning NULL / EGL_NO_DISPLAY for X server
 * processes defers them to Mesa (llvmpipe), where libglamoregl cleanly logs
 * "Refusing to try glamor on llvmpipe" and modesetting falls back to 2D
 * ShadowFB KMS, while Wayland compositors and Wayland/GBM apps keep full
 * Maleoon 910 hardware acceleration.
 */
#ifndef MALEOON_PROC_H
#define MALEOON_PROC_H

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static inline int maleoon_has_hvgr(void) {
    static int cached = -1;
    int v = __atomic_load_n(&cached, __ATOMIC_RELAXED);
    if (v < 0) {
        v = (access("/dev/hvgr0", F_OK) == 0 || access("/dev/dri/hvgr0", F_OK) == 0) ? 1 : 0;
        __atomic_store_n(&cached, v, __ATOMIC_RELAXED);
    }
    return v;
}

static inline int maleoon_has_hvgr_rw(void) {
    return (access("/dev/hvgr0", R_OK | W_OK) == 0 ||
            access("/dev/dri/hvgr0", R_OK | W_OK) == 0);
}

static inline int maleoon_debug_enabled(void) {
    static int cached = -1;
    int v = __atomic_load_n(&cached, __ATOMIC_RELAXED);
    if (v < 0) {
        v = (getenv("MALEOON_WL_DEBUG") != NULL) ? 1 : 0;
        __atomic_store_n(&cached, v, __ATOMIC_RELAXED);
    }
    return v;
}

static inline int maleoon_match_xserver_name(const char *name) {
    if (!name || !name[0]) return 0;
    const char *base = strrchr(name, '/');
    if (base) name = base + 1;
    return strcmp(name, "X") == 0 ||
           strcmp(name, "Xorg") == 0 ||
           strcmp(name, "Xorg.bin") == 0 ||
           strcmp(name, "Xwayland") == 0 ||
           strcmp(name, "Xephyr") == 0 ||
           strcmp(name, "Xvfb") == 0 ||
           strcmp(name, "Xnest") == 0;
}

static inline int maleoon_is_xserver_process(void) {
    static int cached = -1;
    int v = __atomic_load_n(&cached, __ATOMIC_RELAXED);
    if (v >= 0) return v;

    const char *allow = getenv("MALEOON_ALLOW_XSERVER");
    if (allow && strcmp(allow, "1") == 0) {
        __atomic_store_n(&cached, 0, __ATOMIC_RELAXED);
        return 0;
    }

    if (maleoon_match_xserver_name(program_invocation_short_name)) {
        __atomic_store_n(&cached, 1, __ATOMIC_RELAXED);
        return 1;
    }

    char exe[256];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        if (maleoon_match_xserver_name(exe)) {
            __atomic_store_n(&cached, 1, __ATOMIC_RELAXED);
            return 1;
        }
    }

    __atomic_store_n(&cached, 0, __ATOMIC_RELAXED);
    return 0;
}

static inline int maleoon_match_compositor_name(const char *name) {
    if (!name || !name[0]) return 0;
    const char *base = strrchr(name, '/');
    if (base) name = base + 1;
    return strcmp(name, "kwin_wayland") == 0 ||
           strcmp(name, "kwin_wayland_wrapper") == 0 ||
           strcmp(name, "gnome-shell") == 0 ||
           strcmp(name, "sway") == 0 ||
           strcmp(name, "hyprland") == 0 ||
           strcmp(name, "Hyprland") == 0 ||
           strcmp(name, "weston") == 0 ||
           strcmp(name, "labwc") == 0 ||
           strcmp(name, "wayfire") == 0 ||
           strcmp(name, "river") == 0 ||
           strcmp(name, "niri") == 0 ||
           strcmp(name, "cage") == 0 ||
           strcmp(name, "gamescope") == 0 ||
           strcmp(name, "flakewm") == 0 ||
           strcmp(name, "flake-wm") == 0 ||
           strcmp(name, "gxde-wlcom") == 0;
}

/*
 * Wayland KMS compositors render internal swapchains (Overview, OffscreenData,
 * Blur, scanout) on the same /dev/hvgr0 GPU and already issue a single
 * glFinish() before scanout / PipeWire screencast when native fences are
 * absent. Advertising our synchronous-blocking EGL_ANDROID_native_fence_sync
 * emulation or upgrading every intermediate glFlush() to glFinish() inside the
 * compositor turns each Overview frame into 10+ main-thread GPU stalls.
 * Set MALEOON_COMPOSITOR_NATIVE_FENCE=1 to override for debugging.
 */
static inline int maleoon_is_wayland_compositor(void) {
    static int cached = -1;
    int v = __atomic_load_n(&cached, __ATOMIC_RELAXED);
    if (v >= 0) return v;

    const char *force = getenv("MALEOON_COMPOSITOR_NATIVE_FENCE");
    if (force && strcmp(force, "1") == 0) {
        __atomic_store_n(&cached, 0, __ATOMIC_RELAXED);
        return 0;
    }

    if (maleoon_match_compositor_name(program_invocation_short_name)) {
        __atomic_store_n(&cached, 1, __ATOMIC_RELAXED);
        return 1;
    }

    char exe[256];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        if (maleoon_match_compositor_name(exe)) {
            __atomic_store_n(&cached, 1, __ATOMIC_RELAXED);
            return 1;
        }
    }

    __atomic_store_n(&cached, 0, __ATOMIC_RELAXED);
    return 0;
}

#endif
