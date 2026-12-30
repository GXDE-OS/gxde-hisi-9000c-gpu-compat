CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra
SHLIB_FLAGS = -fPIC -shared

BUILD_DIR ?= build
LIBDIR ?= $(shell if [ -d /usr/lib/aarch64-linux-gnu/gbm ] || [ -e /usr/lib/aarch64-linux-gnu/libgbm.so.1 ]; then echo /usr/lib/aarch64-linux-gnu; elif [ -d /usr/lib64 ]; then echo /usr/lib64; else echo /usr/lib; fi)
RUNTIME_MALEOON_DIR ?= $(LIBDIR)/maleoon910
RUNTIME_SHIM_DIR ?= $(LIBDIR)/maleoon910-gles
GBM_DIR ?= $(LIBDIR)/gbm

# Resolve real runtime shared objects directly so builds work even without
# -devel/-dev symlinks (libdrm.so / libwayland-client.so); ld records only
# their DT_SONAME (libdrm.so.2 / libwayland-client.so.0).
REAL_LIBDRM ?= $(firstword $(wildcard $(LIBDIR)/libdrm.so.2 /usr/lib64/libdrm.so.2 /usr/lib/aarch64-linux-gnu/libdrm.so.2 /usr/lib/libdrm.so.2))
REAL_LIBWL  ?= $(firstword $(wildcard $(LIBDIR)/libwayland-client.so.0 /usr/lib64/libwayland-client.so.0 /usr/lib/aarch64-linux-gnu/libwayland-client.so.0 /usr/lib/libwayland-client.so.0))

PLUGIN_DEFINES = -DMALEOON_DIR='"$(RUNTIME_MALEOON_DIR)"' \
                 -DMALEOON_SHIM_DIR='"$(RUNTIME_SHIM_DIR)"'
PLUGIN_LDFLAGS = -ldl -lpthread -Wl,-z,nodelete \
                 -Wl,-rpath,'$(RUNTIME_MALEOON_DIR):$(RUNTIME_SHIM_DIR):$$ORIGIN:$$ORIGIN/..'

WL_CLI_SRCS = \
	src/wl_cli_main.c \
	src/wl_bridge_dmabuf.c

WL_CLI_HDRS = \
	src/wl_bridge_internal.h \
	src/maleoon_hvgr_sync.h \
	src/maleoon_proc.h \
	src/maleoon_ref_table.h

GLVND_EGL_SRCS = \
	src/maleoon_glvnd_egl.c \
	src/maleoon_egl_platform.c \
	src/maleoon_egl_dmabuf_sync.c \
	src/maleoon_egl_sync.c \
	src/maleoon_egl_gles_shims.c

GLVND_EGL_HDRS = \
	src/maleoon_glvnd_internal.h \
	src/maleoon_drm.h \
	src/maleoon_gbm_abi.h \
	src/maleoon_proc.h \
	src/maleoon_hisi_loader.h \
	src/maleoon_hvgr_sync.h

TARGETS = \
	$(BUILD_DIR)/libm_drm.so \
	$(BUILD_DIR)/libmaleoon_wl_cli.so.0 \
	$(BUILD_DIR)/libvulkan_maleoon910.so \
	$(BUILD_DIR)/libmaleoon_kwin_drm_shim.so \
	$(BUILD_DIR)/libEGL_maleoon910.so.0 \
	$(BUILD_DIR)/hisi-dpu_gbm.so \
	$(BUILD_DIR)/maleoon910-kwin-margin \
	$(BUILD_DIR)/maleoon910-elf-patch \
	$(BUILD_DIR)/libhisi_gbm_shim.so

V1_SHIM_SRC = src/usr/lib/gxde-hisi-9000c-gpu-compat/hisi_gbm_shim.c

all: $(TARGETS)

$(BUILD_DIR):
	@mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/libm_drm.so: src/maleoon_drm_shim.c src/libm_drm.ver src/maleoon_drm.h src/maleoon_proc.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(SHLIB_FLAGS) -Isrc -Wl,-soname,libm_drm.so -Wl,--version-script=src/libm_drm.ver -Wl,-z,nodelete $< -Wl,--no-as-needed $(REAL_LIBDRM) -ldl -lpthread -o $@

$(BUILD_DIR)/libmaleoon_wl_cli.so.0: $(WL_CLI_SRCS) $(WL_CLI_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(SHLIB_FLAGS) -Isrc -Wl,-soname,libmaleoon_wl_cli.so.0 -Wl,-z,nodelete $(WL_CLI_SRCS) -Wl,--no-as-needed $(REAL_LIBWL) -ldl -lpthread -o $@

$(BUILD_DIR)/libvulkan_maleoon910.so: src/maleoon_vulkan_icd.c src/maleoon_proc.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(SHLIB_FLAGS) $(PLUGIN_DEFINES) -Isrc -Wl,-soname,libvulkan_maleoon910.so $< $(PLUGIN_LDFLAGS) -o $@

$(BUILD_DIR)/libmaleoon_kwin_drm_shim.so: src/maleoon_kwin_drm_shim.c src/maleoon_drm.h src/maleoon_proc.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(SHLIB_FLAGS) -Isrc -Wl,-soname,libmaleoon_kwin_drm_shim.so $< -ldl -o $@

$(BUILD_DIR)/libEGL_maleoon910.so.0: $(GLVND_EGL_SRCS) $(GLVND_EGL_HDRS) | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(SHLIB_FLAGS) $(PLUGIN_DEFINES) -Isrc -Wl,-soname,libEGL_maleoon910.so.0 $(GLVND_EGL_SRCS) $(PLUGIN_LDFLAGS) -o $@

$(BUILD_DIR)/hisi-dpu_gbm.so: src/maleoon_gbm_backend.c src/maleoon_gbm_abi.h src/maleoon_proc.h src/maleoon_hisi_loader.h src/maleoon_hvgr_sync.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $(SHLIB_FLAGS) $(PLUGIN_DEFINES) -Isrc -Wl,-soname,hisi-dpu_gbm.so $< $(PLUGIN_LDFLAGS) -o $@

$(BUILD_DIR)/maleoon910-kwin-margin: src/maleoon_kwin_margin.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -fPIE -Isrc $< -ldl -o $@

$(BUILD_DIR)/maleoon910-elf-patch: src/maleoon_elf_patch.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -fPIE -Isrc $< -o $@

$(BUILD_DIR)/libhisi_gbm_shim.so: $(V1_SHIM_SRC) | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) $(SHLIB_FLAGS) -std=gnu11 \
		-fstack-protector-strong -fno-omit-frame-pointer \
		-Wl,-soname,libhisi_gbm_shim.so -Wl,-z,relro -Wl,-z,now \
		$< -ldl -o $@

clean:
	rm -rf $(BUILD_DIR)

distclean: clean
	rm -rf blobs dist

.PHONY: all clean distclean
