# 架构与实现细节

华为 Maleoon 910 原厂闭源用户态驱动（`libGFX_hisi.so.0.8.0` / `libhvgr.so`）最初面向旧版 Wayland/UKUI 环境构建。本项目从 v2.0.0 起彻底取消全局 `LD_PRELOAD` 与桌面环境专用注入脚本，通过 Linux 标准图形插件接口（GLVND / Mesa GBM / Vulkan ICD / Flatpak GL 扩展）配合**闭源私有 `DT_NEEDED` 隔离垫片**与**内核 `hvgr_kmd` CQ `dma_fence` 同步**接入现代 Wayland 图形栈。

> **2.1.0 回退说明**：在 `uname -r` 含 `9000c` 的原厂内核上，本包暂时恢复 v1 会话注入（`server-egl`、`libhisi_gbm_shim.so`、`startflakewm_9000c`、`startgxde_wlcom_9000c`、`xwayland-mesa`），用于规避 [issue #3](https://github.com/GXDE-OS/gxde-hisi-9000c-gpu-compat/issues/3) 中的 2.0 回归。下文“取消全局 `LD_PRELOAD`”描述的是主线 6.18 的 2.0 零注入路径；v1 移除条件见 [TODO.md](TODO.md)。

## 1. 零 `LD_PRELOAD` 闭源私有垫片架构

- **原地等长 `DT_NEEDED` 修补（`src/maleoon_elf_patch.c`）**：
  - 安装或打包阶段仅对目标副本 `libGFX_hisi.so.0.8.0` 和 `libhvgr.so` 的 `.dynstr` 执行等长原地替换（零 `patchelf` 依赖、不改任何 ELF 节偏移、幂等）：
    - `libwayland-client.so.0`（22B）→ `libmaleoon_wl_cli.so.0`（22B）
    - `libdrm.so.2`（11B）→ `libm_drm.so`（11B）
  - 配合 `dlopen(..., RTLD_LOCAL | RTLD_DEEPBIND)`（由 `libEGL_maleoon910.so.0`、`hisi-dpu_gbm.so` 与 `libvulkan_maleoon910.so` 执行），两个垫片仅对闭源驱动自身生效，宿主进程（`plasmashell`、`kwin_wayland`、Firefox、Flatpak 等）完全看不到任何被拦截的 `open` / `drmOpen` / `wl_proxy_*` 符号。
- **私有 Wayland 协议桥接（`src/wl_cli_main.c` + `src/wl_bridge_dmabuf.c` → `libmaleoon_wl_cli.so.0`）**：
  - 链接真实 `libwayland-client.so.0` 以透明透传所有未拦截符号，并通过 `dlopen("libwayland-client.so.0", RTLD_NOLOAD)` 避免 `RTLD_DEEPBIND` 自递归。
  - 内置 `wl_proxy_ref` / `wl_proxy_unref` / `wl_proxy_get_refcount`（取代旧版独立 `libmaleoon_wl_shim.so`）。
  - 将 `libGFX_hisi` 发出的私有 `maleoon_buffer_sharing` v5 实时翻译为标准 `zwp_linux_dmabuf_v1`（含华为 HEBC 32×4 双平面 modifier `0x0900000000000002`）。
  - 在 `wl_surface.commit` 前自动为对应 `wl_buffer` 的 DMA-BUF 附加内核 `hvgr` CQ `dma_fence`（新版 `hvgr_kmd`），并在 commit 发出后按 `wl_surface*` 广播完成序号。
  - 结合 `maleoon_hisi_loader.h` 的 LIFO `atexit()` 保护，防止退出期 `libGFX_hisi` 析构触发 `wl_proxy_destroy` UAF。
- **私有 DRM 与 `/dev/hvgr*` 垫片（`src/maleoon_drm_shim.c` + `src/libm_drm.ver` → `libm_drm.so`）**：
  - 链接真实 `libdrm.so.2` 透传其余 DRM 符号；仅拦截 `drmOpen(NULL, "dpu_drm")`（重定向至 render node）与 `drmGetMagic()`。
  - 仅在 `GLIBC_2.17` 符号版本下对闭源库自身拦截 `open`/`openat`/`access`/`realpath`，实现 Flatpak `--device=dri` 下的 `/dev/hvgr* → /dev/dri/hvgr*` 透明回退，同时记录已打开的 `/dev/hvgr0` fd 供内核异步同步使用。
- **Vulkan ICD 引导库（`src/maleoon_vulkan_icd.c` → `libvulkan_maleoon910.so`）**：
  - 由于上游 Vulkan Loader 调用 `dlopen()` 时不带 `RTLD_DEEPBIND`，通过薄封装以 `RTLD_LOCAL | RTLD_DEEPBIND` 加载 `libhvgr.so`，确保 Vulkan 应用在宿主与 Flatpak 下同样零 `LD_PRELOAD`。

## 2. GLVND EGL Vendor ICD（`src/maleoon_glvnd_egl.c` + `src/maleoon_egl_*.c`）

- **平台过滤与自动回落**：
  - 优先级排在 `50_mesa.json` 之前，仅接管 `EGL_PLATFORM_WAYLAND_KHR` 与 Maleoon `EGL_PLATFORM_GBM_KHR`；X11 / XCB / Surfaceless、非 Maleoon DRM 设备及 X Server 进程直接回落系统 Mesa。
- **按表面 `eglSwapBuffers` 提交同步（取代旧版 `xdg_surface` 劫持）**：
  - `libGFX_hisi` 在后台线程异步发送 `wl_surface.attach + commit`。`m_eglSwapBuffers*` 按 `EGLSurface → wl_surface*` 等待该表面的后台 commit 落盘后再返回，从根源消除 Qt6 / `plasmashell` 弹窗隐藏或重建 `xdg_surface` 触发的 protocol error 3，不再需要劫持宿主工具包的 Wayland 客户端。
- **内核真异步 `EGL_ANDROID_native_fence_sync`（`src/maleoon_hvgr_sync.h`）**：
  - 探测到新版 `kirin9000c-hvgr-dkms` 的 `HVGR_IOCTL_EXPORT_CQ_SYNC_FD` 后，导出真正的非阻塞 GPU CQ 硬件完成 `sync_file` 围栏（零 `glFinish()` 主线程阻塞），此时连 KWin 6 合成器也一并开启 `EGL_ANDROID_native_fence_sync`，直接对接 KMS `IN_FENCE_FD` 与 `wp_linux_drm_syncobj_v1`。
  - 在原厂 5.10 或旧版内核上自动降级为 `DMA_BUF_IOCTL_EXPORT_SYNC_FILE` 兼容路径与客户端 DMA-BUF FBO 同步。
- **EGL 1.5、着色器与色彩修复**：
  - 对齐 EGL 1.5 并桥接全部 10 个核心入口（使 `libepoxy` 解析 `epoxy_eglWaitSync()`）。
  - `XR24` DMA-BUF 纹理强制 `GL_TEXTURE_SWIZZLE_A = GL_ONE`（修复 Plasma 缩略图过曝）；修正 `#version 300 es` 中滞后的 `#extension` 与裸 `GL_OES_standard_derivatives`（兼容 KWin 6.7+）；`GL_VERSION` 追加 `(Maleoon 0.8.0)`；补齐 `glGetGraphicsResetStatus*` 别名。
- **`FlakeWM` / `kywc` 系合成器兼容**：
  - 客户端缓冲区已由 `libmaleoon_wl_cli.so.0` 转译为标准 `zwp_linux_dmabuf_v1`，不再提供旧式服务端 `wl_drm`。`m_eglQueryString(EGL_EXTENSIONS)` 会剥离 `EGL_WL_bind_wayland_display`，避免匹配 `hisi-dpu` / `HUAWEI` quirk 的 `FlakeWM`（`flakewm`）或 `gxde-wlcom` 在调用 `eglBindWaylandDisplayWL()` 时因缺失 GLVND dispatch entry 发生空指针崩溃；同时在 `g_disp_table` 注册 `eglBindWaylandDisplayWL`、`eglUnbindWaylandDisplayWL`、`eglQueryWaylandBufferWL` 安全回退 stub（返回 `EGL_FALSE`），并在 `maleoon_match_compositor_name()` 中识别 `flakewm`、`flake-wm` 与 `gxde-wlcom`。

## 3. Mesa GBM 后端插件（`src/maleoon_gbm_backend.c`）

- 实现标准 Mesa GBM Backend ABI v1，接管 `hisi-dpu` 节点。
- 保留调用方请求的规范 DRM fourcc（修复 PipeWire 录屏红蓝互换），处理 `DRM_FORMAT_MOD_INVALID` 与线性 `GBM_BO_IMPORT_FD_MODIFIER` 回退。
- 在 `gbm_surface_lock_front_buffer()` 中将当前活跃 GPU CQ `dma_fence` 附加至扫描输出 BO 的 `dma_resv`（`DMA_RESV_USAGE_WRITE`），使 `charlotte_dpu_drm` 的 `drm_gem_plane_helper_prepare_fb` 在内核中异步等待渲染完成。

## 4. Flatpak GL 扩展与最小环境配置

- **Flatpak GL 扩展（`scripts/sync-flatpak-gl.sh`）**：将已修补的闭源库与私有垫片打包为标准 `runtime/org.freedesktop.Platform.GL.host/aarch64/1.4`，无需任何 Flatpak 全局 override（升级时自动清理旧版 `LD_PRELOAD` 与 `--device=all` 残留）。
- **最小会话配置**：`config/environment.d/90-kwin-hisi-drm.conf` 仅保留 `KWIN_COMPOSE=O2ES`、`KWIN_DRM_USE_MODIFIERS=0`、`KWIN_DISABLE_VULKAN=1`、`QSG_RHI_BACKEND=opengl`、`XWAYLAND_NO_GLAMOR=1`。
- **5.10 / 旧版 KWin 兼容**：`maleoon910-kwin-margin` 仅在 5.10 `hisi-dpu` 上设置 KWin 6.4+ 提交裕量（Linux 6.x 自动跳过）；`libmaleoon_kwin_drm_shim.so` 仅在 KWin ≤ 6.3 上按需启用。

## 调试环境变量

| 变量 | 说明 |
| :--- | :--- |
| `MALEOON_WL_DEBUG=1` | 输出桥接库、GLVND、GBM 与 Vulkan 引导库调试日志 |
| `MALEOON_ASYNC_SWAP=1` | 关闭 `eglSwapBuffers` 后台 commit 等待（用于排查同步开销） |
| `MALEOON_NO_DMABUF_SYNC=1` | 关闭旧内核回退路径的 DMA-BUF FBO 同步 |
| `__EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json` | 标准 GLVND 方式让单个应用切回系统 Mesa |
