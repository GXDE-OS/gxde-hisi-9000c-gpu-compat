/*
 * MIT License — maleoon910-wayland-compat
 *
 * Internal declarations shared across the modular translation units of
 * libEGL_maleoon910.so.0 (GLVND EGL Vendor ICD).
 */
#ifndef MALEOON_GLVND_INTERNAL_H
#define MALEOON_GLVND_INTERNAL_H

#define _GNU_SOURCE
#include <dlfcn.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define MALEOON_LOG_TAG "GLVND-MALEOON"
#include "maleoon_drm.h"
#include "maleoon_gbm_abi.h"
#include "maleoon_hisi_loader.h"
#include "maleoon_hvgr_sync.h"

#define MALEOON_INTERNAL __attribute__((visibility("hidden")))

typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef void *EGLSurface;
typedef void *EGLImage;
typedef void *EGLImageKHR;
typedef void *EGLSync;
typedef void *EGLSyncKHR;
typedef void *EGLDeviceEXT;
typedef unsigned int EGLenum;
typedef unsigned int EGLBoolean;
typedef int32_t EGLint;
typedef intptr_t EGLAttrib;
typedef uint64_t EGLTime;
typedef uint64_t EGLTimeKHR;
typedef uint64_t EGLuint64KHR;
typedef unsigned char GLboolean;
typedef void (*__eglMustCastToProperFunctionPointerType)(void);

#define EGL_FALSE                       0
#define EGL_TRUE                        1
#define EGL_NO_DISPLAY                  ((EGLDisplay)0)
#define EGL_NO_CONTEXT                  ((EGLContext)0)
#define EGL_NO_SURFACE                  ((EGLSurface)0)
#define EGL_NO_IMAGE                    ((EGLImage)0)
#define EGL_NO_SYNC                     ((EGLSync)0)
#define EGL_NONE                        0x3038
#define EGL_BAD_ALLOC                   0x3003
#define EGL_BAD_ATTRIBUTE               0x3004
#define EGL_BAD_DISPLAY                 0x3008
#define EGL_BAD_PARAMETER               0x300C
#define EGL_VERSION                     0x3054
#define EGL_EXTENSIONS                  0x3055
#define EGL_SYNC_STATUS_KHR             0x30F1
#define EGL_SIGNALED_KHR                0x30F2
#define EGL_UNSIGNALED_KHR              0x30F3
#define EGL_TIMEOUT_EXPIRED_KHR         0x30F5
#define EGL_CONDITION_SATISFIED_KHR     0x30F6
#define EGL_SYNC_TYPE_KHR               0x30F7
#define EGL_SYNC_CONDITION_KHR          0x30F8
#define EGL_SYNC_FENCE_KHR              0x30F9
#define EGL_SYNC_FLUSH_COMMANDS_BIT_KHR 0x0001
#define EGL_FOREVER_KHR                 0xFFFFFFFFFFFFFFFFULL
#define EGL_SYNC_NATIVE_FENCE_ANDROID          0x3144
#define EGL_SYNC_NATIVE_FENCE_FD_ANDROID       0x3145
#define EGL_SYNC_NATIVE_FENCE_SIGNALED_ANDROID 0x3146
#define EGL_NO_NATIVE_FENCE_FD_ANDROID         (-1)
#define EGL_OPENGL_ES_API               0x30A0
#define EGL_CONTEXT_CLIENT_VERSION      0x3098
#define EGL_CONTEXT_MAJOR_VERSION       0x3098
#define EGL_CONTEXT_OPENGL_PROFILE_MASK 0x30FD
#define EGL_NATIVE_PIXMAP_KHR           0x30B0
#define EGL_PLATFORM_X11_KHR            0x31D5
#define EGL_PLATFORM_GBM_KHR            0x31D7
#define EGL_PLATFORM_WAYLAND_KHR        0x31D8
#define EGL_PLATFORM_XCB_EXT            0x31DC
#define EGL_PLATFORM_SURFACELESS_MESA   0x31DD
#define EGL_PLATFORM_DEVICE_EXT         0x313F
#define EGL_DEVICE_EXT                  0x322C
#define EGL_DRM_DEVICE_FILE_EXT         0x3233
#define EGL_DRM_RENDER_NODE_FILE_EXT    0x3377
#define EGL_LINUX_DMA_BUF_EXT_VAL       0x3270

/* libglvnd EGL Vendor ABI v0.2 (MIT-licensed NVIDIA/libglvnd libeglabi.h) */
typedef struct __EGLvendorInfoRec __EGLvendorInfo;
typedef GLboolean (*DispatchPatchLookupStubOffset)(const char *funcName, void **writePtr, const void **execPtr);

typedef struct __EGLapiExportsRec {
    void (*threadInit)(void);
    EGLenum (*getCurrentApi)(void);
    __EGLvendorInfo *(*getCurrentVendor)(void);
    EGLContext (*getCurrentContext)(void);
    EGLDisplay (*getCurrentDisplay)(void);
    EGLSurface (*getCurrentSurface)(EGLint readDraw);
    __eglMustCastToProperFunctionPointerType (*fetchDispatchEntry)(__EGLvendorInfo *dynDispatch, int index);
    void (*setEGLError)(EGLint errorCode);
    EGLBoolean (*setLastVendor)(__EGLvendorInfo *vendor);
    __EGLvendorInfo *(*getVendorFromDisplay)(EGLDisplay dpy);
    __EGLvendorInfo *(*getVendorFromDevice)(EGLDeviceEXT dev);
    EGLBoolean (*setVendorForDevice)(EGLDeviceEXT dev, __EGLvendorInfo *vendor);
} __EGLapiExports;

enum {
    __EGL_VENDOR_STRING_PLATFORM_EXTENSIONS = 0,
};

typedef struct __EGLapiImportsRec {
    EGLDisplay (*getPlatformDisplay)(EGLenum platform, void *nativeDisplay, const EGLAttrib *attrib_list);
    EGLBoolean (*getSupportsAPI)(EGLenum api);
    const char *(*getVendorString)(int name);
    void *(*getProcAddress)(const char *procName);
    void *(*getDispatchAddress)(const char *procName);
    void (*setDispatchIndex)(const char *procName, int index);
    GLboolean (*isPatchSupported)(int type, int stubSize);
    GLboolean (*initiatePatch)(int type, int stubSize, DispatchPatchLookupStubOffset lookupStubOffset);
    void (*releasePatch)(void);
    void (*patchThreadAttach)(void);
    EGLenum (*findNativeDisplayPlatform)(void *native_display);
} __EGLapiImports;

/* Upstream Wayland wl_egl_window ABI v3 (wayland-egl-backend.h) */
#define WL_EGL_WINDOW_VERSION 3
struct upstream_wl_egl_window {
    const intptr_t version;
    int width;
    int height;
    int dx;
    int dy;
    int attached_width;
    int attached_height;
    void *driver_private;
    void (*resize_callback)(struct upstream_wl_egl_window *, void *);
    void (*destroy_window_callback)(void *);
    void *surface;
};

struct hisi_egl_api {
    __eglMustCastToProperFunctionPointerType (*eglGetProcAddress)(const char *);
    EGLDisplay (*eglGetDisplay)(void *);
    EGLBoolean (*eglInitialize)(EGLDisplay, EGLint *, EGLint *);
    EGLBoolean (*eglTerminate)(EGLDisplay);
    const char *(*eglQueryString)(EGLDisplay, EGLint);
    EGLBoolean (*eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    EGLContext (*eglCreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    EGLBoolean (*eglBindAPI)(EGLenum);
    EGLSurface (*eglCreateWindowSurface)(EGLDisplay, EGLConfig, void *, const EGLint *);
    EGLSurface (*eglCreatePixmapSurface)(EGLDisplay, EGLConfig, void *, const EGLint *);
    EGLBoolean (*eglDestroySurface)(EGLDisplay, EGLSurface);
    EGLImageKHR (*eglCreateImageKHR)(EGLDisplay, EGLContext, EGLenum, void *, const EGLint *);
    EGLBoolean (*eglDestroyImageKHR)(EGLDisplay, EGLImageKHR);
    EGLSyncKHR (*eglCreateSyncKHR)(EGLDisplay, EGLenum, const EGLint *);
    EGLBoolean (*eglDestroySyncKHR)(EGLDisplay, EGLSyncKHR);
    EGLint (*eglClientWaitSyncKHR)(EGLDisplay, EGLSyncKHR, EGLint, EGLTimeKHR);
    EGLint (*eglWaitSyncKHR)(EGLDisplay, EGLSyncKHR, EGLint);
    EGLBoolean (*eglGetSyncAttribKHR)(EGLDisplay, EGLSyncKHR, EGLint, EGLint *);
    EGLBoolean (*eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLBoolean (*eglSwapBuffers)(EGLDisplay, EGLSurface);
    EGLBoolean (*eglSwapBuffersWithDamageKHR)(EGLDisplay, EGLSurface, const EGLint *, EGLint);
    EGLBoolean (*eglSwapBuffersWithDamageEXT)(EGLDisplay, EGLSurface, const EGLint *, EGLint);
    EGLDisplay (*eglGetPlatformDisplayEXT)(EGLenum, void *, const EGLint *);
    EGLSurface (*eglCreatePlatformWindowSurfaceEXT)(EGLDisplay, EGLConfig, void *, const EGLint *);
    EGLBoolean (*eglQueryDmaBufFormatsEXT)(EGLDisplay, EGLint, EGLint *, EGLint *);
    EGLBoolean (*eglQueryDmaBufModifiersEXT)(EGLDisplay, EGLint, EGLint, EGLuint64KHR *, EGLBoolean *, EGLint *);
    void *(*wl_egl_window_create)(void *, int, int);
    void (*wl_egl_window_resize)(void *, int, int, int, int);
    void (*wl_egl_window_destroy)(void *);
    void *(*gbm_create_device)(int);
    void *(*gbm_bo_create)(void *, uint32_t, uint32_t, uint32_t, uint32_t);
    int (*gbm_bo_get_fd)(void *);
    void (*gbm_bo_destroy)(void *);
    const unsigned char *(*glGetString)(unsigned int);
    void (*glShaderSource)(unsigned int, int, const char *const *, const int *);
    unsigned int (*glGetGraphicsResetStatus)(void);
    void (*glFlush)(void);
    void (*glFinish)(void);
    void (*glGetIntegerv)(unsigned int, int *);
    void (*glBindFramebuffer)(unsigned int, unsigned int);
    void (*glFramebufferTexture2D)(unsigned int, unsigned int, unsigned int, unsigned int, int);
    void (*glFramebufferRenderbuffer)(unsigned int, unsigned int, unsigned int, unsigned int);
    void (*glDeleteTextures)(int, const unsigned int *);
    void (*glDeleteRenderbuffers)(int, const unsigned int *);
    void (*glDeleteFramebuffers)(int, const unsigned int *);
    void (*glTexParameteri)(unsigned int, unsigned int, int);
    void (*glEGLImageTargetTexture2DOES)(unsigned int, void *);
    void (*glEGLImageTargetRenderbufferStorageOES)(unsigned int, void *);
};

/* Core GLVND state & API table (maleoon_glvnd_egl.c) */
extern MALEOON_INTERNAL const __EGLapiExports *g_exports;
MALEOON_INTERNAL const struct hisi_egl_api *egl_api(void);

/* Platform handle adaptation (maleoon_egl_platform.c) */
MALEOON_INTERNAL int is_gbm_device_ptr(void *p);
MALEOON_INTERNAL int is_wl_display_ptr(void *p);
MALEOON_INTERNAL void *unwrap_maleoon_gbm_device(void *native_dpy, int *is_foreign_gbm);
MALEOON_INTERNAL void *unwrap_maleoon_gbm_bo(void *buf);
MALEOON_INTERNAL void *get_default_hisi_gbm_dev(void);
MALEOON_INTERNAL void record_dpy_platform(EGLDisplay dpy, EGLenum plat);
MALEOON_INTERNAL void forget_dpy_platform(EGLDisplay dpy);
MALEOON_INTERNAL EGLenum lookup_dpy_platform(EGLDisplay dpy);
MALEOON_INTERNAL void *adapt_native_window(EGLDisplay dpy, void *native_win);

/* DMA-BUF FBO implicit-sync & XR24 swizzle (maleoon_egl_dmabuf_sync.c) */
extern MALEOON_INTERNAL __thread int tls_dmabuf_fbo_dirty;
extern MALEOON_INTERNAL __thread uint64_t tls_finish_seq;
MALEOON_INTERNAL int dmabuf_sync_enabled(void);
MALEOON_INTERNAL int dmabuf_attribs_is_xr24(const EGLint *attribs);
MALEOON_INTERNAL void dmabuf_track_image_create(EGLImageKHR img, int is_xr24);
MALEOON_INTERNAL void dmabuf_track_image_destroy(EGLImageKHR img);
MALEOON_INTERNAL void m_glEGLImageTargetTexture2DOES(unsigned int target, void *image);
MALEOON_INTERNAL void m_glEGLImageTargetRenderbufferStorageOES(unsigned int target, void *image);
MALEOON_INTERNAL void m_glFramebufferTexture2D(unsigned int target, unsigned int attachment,
                                               unsigned int textarget, unsigned int texture, int level);
MALEOON_INTERNAL void m_glFramebufferRenderbuffer(unsigned int target, unsigned int attachment,
                                                  unsigned int renderbuffertarget, unsigned int renderbuffer);
MALEOON_INTERNAL void m_glBindFramebuffer(unsigned int target, unsigned int fbo);
MALEOON_INTERNAL void m_glDeleteTextures(int n, const unsigned int *textures);
MALEOON_INTERNAL void m_glDeleteRenderbuffers(int n, const unsigned int *rbos);
MALEOON_INTERNAL void m_glDeleteFramebuffers(int n, const unsigned int *fbos);
MALEOON_INTERNAL void m_glFlush(void);
MALEOON_INTERNAL void m_glFinish(void);
MALEOON_INTERNAL EGLBoolean m_eglMakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx);

/* Native fence & EGL 1.5 sync + version/extensions (maleoon_egl_sync.c) */
MALEOON_INTERNAL EGLBoolean m_eglInitialize(EGLDisplay dpy, EGLint *major, EGLint *minor);
MALEOON_INTERNAL const char *m_eglQueryString(EGLDisplay dpy, EGLint name);
MALEOON_INTERNAL EGLSyncKHR m_eglCreateSyncKHR(EGLDisplay dpy, EGLenum type, const EGLint *attribs);
MALEOON_INTERNAL EGLBoolean m_eglDestroySyncKHR(EGLDisplay dpy, EGLSyncKHR sync);
MALEOON_INTERNAL EGLint m_eglClientWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags, EGLTimeKHR timeout);
MALEOON_INTERNAL EGLint m_eglWaitSyncKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint flags);
MALEOON_INTERNAL EGLBoolean m_eglGetSyncAttribKHR(EGLDisplay dpy, EGLSyncKHR sync, EGLint attr, EGLint *val);
MALEOON_INTERNAL EGLint m_eglDupNativeFenceFDANDROID(EGLDisplay dpy, EGLSyncKHR sync);

/* GLES2 shims (maleoon_egl_gles_shims.c) */
MALEOON_INTERNAL const unsigned char *m_glGetString(unsigned int name);
MALEOON_INTERNAL void m_glShaderSource(unsigned int shader, int count,
                                       const char *const *string, const int *length);
MALEOON_INTERNAL unsigned int m_glGetGraphicsResetStatus(void);

#endif /* MALEOON_GLVND_INTERNAL_H */
