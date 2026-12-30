/*
 * MIT License — maleoon910-wayland-compat
 *
 * Thread-safe libGFX_hisi.so.0.8.0 loader shared by libEGL_maleoon910.so.0
 * and hisi-dpu_gbm.so.
 *
 * Uses RTLD_LOCAL | RTLD_DEEPBIND so libGFX_hisi.so.0.8.0 resolves its
 * patched DT_NEEDED shims (libmaleoon_wl_cli.so.0 and libm_drm.so) ahead of
 * the host process's global symbol scope, eliminating global LD_PRELOAD.
 * Registers a LIFO atexit() hook so libmaleoon_wl_cli.so.0 marks process
 * teardown before libGFX_hisi destructors run.
 */
#ifndef MALEOON_HISI_LOADER_H
#define MALEOON_HISI_LOADER_H

#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "maleoon_proc.h"

#ifndef MALEOON_DIR
#define MALEOON_DIR "/usr/lib64/maleoon910"
#endif
#ifndef MALEOON_SHIM_DIR
#define MALEOON_SHIM_DIR "/usr/lib64/maleoon910-gles"
#endif
#ifndef MALEOON_LOG_TAG
#define MALEOON_LOG_TAG "MALEOON"
#endif

static void *g_maleoon_hisi_handle = NULL;
static pthread_once_t g_maleoon_hisi_once = PTHREAD_ONCE_INIT;

static void maleoon_on_process_exit(void) {
    void (*mark)(void) = NULL;
    void *wl_cli = dlopen("libmaleoon_wl_cli.so.0", RTLD_LAZY | RTLD_NOLOAD);
    if (wl_cli) {
        *(void **)(&mark) = dlsym(wl_cli, "maleoon_bridge_mark_exiting");
    }
    if (!mark) {
        *(void **)(&mark) = dlsym(RTLD_DEFAULT, "maleoon_bridge_mark_exiting");
    }
    if (mark) mark();
}

static void maleoon_hisi_init_once(void) {
    /*
     * Pre-load libstdc++.so.6 WITHOUT RTLD_DEEPBIND so processes overriding
     * malloc/operator new/delete (e.g. Chromium/Electron PartitionAlloc) do not
     * split allocations between glibc malloc (libstdc++ under DEEPBIND) and
     * PartitionAlloc (later non-DEEPBIND libraries such as Mesa libgallium).
     */
    (void)dlopen("libstdc++.so.6", RTLD_LAZY | RTLD_LOCAL | RTLD_NODELETE);
    void *h = dlopen(MALEOON_DIR "/libGFX_hisi.so.0.8.0",
                     RTLD_LAZY | RTLD_LOCAL | RTLD_DEEPBIND | RTLD_NODELETE);
    if (!h) {
        h = dlopen("libGFX_hisi.so.0.8.0",
                   RTLD_LAZY | RTLD_LOCAL | RTLD_DEEPBIND | RTLD_NODELETE);
    }

    if (h) {
        /* Register LIFO atexit AFTER libGFX_hisi loads so bridge teardown guard runs first. */
        atexit(maleoon_on_process_exit);
    } else if (maleoon_debug_enabled()) {
        fprintf(stderr, "[%s] dlopen libGFX_hisi failed: %s\n", MALEOON_LOG_TAG, dlerror());
    }
    g_maleoon_hisi_handle = h;
}

static inline void *maleoon_hisi_handle(void) {
    pthread_once(&g_maleoon_hisi_once, maleoon_hisi_init_once);
    return g_maleoon_hisi_handle;
}

#endif
