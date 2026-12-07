# 历史踩坑记录

> 本文件从 README 拆出，保留 1.0.x 期间实测验证过的结论，供后续维护者
> 理解“为什么是现在这个样子”。不要轻易推翻，除非你能在真实 9000c 设备
> 上复现并验证。文中的“注意事项 N”指 [maintenance.md](maintenance.md)。

1. **libwayland 符号缺口**：hisi 驱动是按 UOS 的 libwayland 1.21 编译的，调用了
   上游没有的 `wl_proxy_ref` / `wl_proxy_unref` / `wl_proxy_get_refcount`。
   曾用外部 refcount 表实现，导致客户端段错误；1.0.19 改为整包携带 UOS 1.21。
   1.0.21 起改为：**所有进程只用系统 1.26**，shim 直接操作真实
   `struct wl_proxy` 的 refcount 字段（与 UOS 1.21 反汇编语义一致），
   不再有 1.21/1.26 混用。注意这次统一**没有**修复 `gxde-ai-see` 点汉堡
   菜单的 `xdg_popup.grab` 崩溃：单版本 1.26 实测仍在其他窗口复现，说明
   早先把它归因于 1.21/1.26 混用是误判（见第 7 条）。

2. **服务端 EGL 平台不兼容（已被后来的合成器绕过）**：hisi libEGL 没有标准
   `eglGetPlatformDisplay`，`eglGetDisplay(gbm_device)` 也直接 `EGL_BAD_DISPLAY`。
   早期 `gxde-wlcom`（2.1.6 时代）的 wlroots EGL 初始化走标准 API，所以服务端
   只能退回 Mesa 软渲染，不通告 `wl_drm` / `zwp_linux_dmabuf_v1`，客户端的
   hisi EGL 也跟着废。后来的合成器（`gxde-wlcom` 2.3.x / flakewm）的
   `ky_egl_create_with_drm_fd()` 改为直接调用
   `eglGetPlatformDisplayEXT(EGL_PLATFORM_GBM_KHR, gbm_device, ...)`，hisi 支持
   这个 EXT 入口，所以 **9000c 上 flakewm 能用 hisi 服务端渲染**。本包因此不再
   需要为服务端 EGL 做任何转发（shim 里的 `eglGetPlatformDisplay` 仍保留，是给
   Qt5 wayland-egl 等**客户端**用的）。注意 `gxde-wlcom` 2.3.x 也用同一套
   `ky_egl` 代码，所以旧会话同样能硬件渲染；本包在两种会话下都只是提供启动
   环境和客户端兼容件。

3. **hvgr 4G 预留 EPERM 之谜**：`libhvgr` 与 `libGFX_hisi` 都会对 `/dev/hvgr0`
   发 rsv-add ioctl，旧内核一律 `EPERM`（root、持有 DRM master 都不行）。
   通过反汇编内核（kallsyms 全量可读 + `vmlinux-to-elf` 恢复符号）定位到：
   `hvgr_ioctl` 有 `ctx->flags bit2` 门控，只有 `hvgr_ioctl_cfg_driver`
   （`0x40305101`）能置位，而旧内核的 hvgr mem ioctl 表**根本不实现**
   `0xc010530e`（rsv-add），是纯 UAPI 版本错配。曾写 `hvgr_shim.so` 伪造
   cfg_driver + rsv-add 成功用于突破调试，但那是旧内核的临时手段，9000c 内核
   上**不再需要**任何 hvgr 补丁。

4. **换 9000c 内核后**：`vulkaninfo` / GLES / 合成器全部免 shim 通过，
   `GL_RENDERER = Maleoon 910`，硬件桌面成立。

5. **客户端兼容补丁（本包的核心内容）**：即便服务端跑通，桌面上还有几类客户端
   问题需要 `libhisi_gbm_shim.so` 处理：
   - `wl_surface_interface` v5→v6 补丁和 `wl_proxy_get_queue` /
     `wl_display_create_queue_with_name` 兼容函数在 1.0.21 已删除：
     系统 libwayland 1.26 原生就是 v6 接口并提供这两个函数。
   - Qt5 wayland-egl 插件直接链接标准 `eglGetPlatformDisplay`，hisi 只有
     `eglGetPlatformDisplayEXT`（需 `eglGetProcAddress`），shim 负责转发。
   - Xwayland/glamor 需要的 `gbm_bo_create_with_modifiers2` /
     `gbm_bo_get_fd_for_plane` 由 shim 转发到旧版接口；hisi gbm 的 modifier
     顺序坑也在这里修（详见 shim 注释）。
   - `gbm_device_get_format_modifier_plane_count`（Mesa gbm 的 dmabuf
     modifier 平面数查询，hisi gbm 是旧版没有）：xdg-desktop-portal-gxde 的
     ScreenCast 后端在**链接期**就引用它，会话里 `LD_LIBRARY_PATH` 让
     `libgbm.so.1` 指向 libGFX_hisi 时，portal 会在 ld.so 阶段直接
     `undefined symbol` 退出。shim 转发给真 Mesa libgbm，找不到就按 hisi
     单平面能力返回 1。见 1.0.24 changelog。
   - `gbm_bo_get_bpp`（Xtigervnc 链接）：语义就是“每像素位数”，Mesa 自己
     也是纯查表，shim 用 `gbm_bo_get_format()` + 同一张 DRM fourcc 表实现，
     未列出的格式返回 0（与 Mesa 的 default 一致）。见 1.0.25 changelog。
   - `eglCreateImage` / `eglDestroyImage`（Qt6 multimedia ffmpeg 插件链接，
     BIND_NOW）：hisi 只有 `eglCreateImageKHR` / `eglDestroyImageKHR`；
     shim 把 EGL 1.5 的 EGLAttrib 属性对降级成 EGLint 对再调 KHR，没有 KHR
     实现时退回真正的核心版。实测 dmabuf 建 EGLImage/destroy 成功。见
     1.0.25 changelog。

6. **命名与迁移**：会话启动器最初叫 `startgxde_wlcom_hisi9000c`，后按统一
   命名改为 `startgxde_wlcom_9000c`（gxde-wlcom 侧对应 `2.1.6-gxde5`）。
   flakewm 侧新增的检测块期望的路径是 **`/usr/bin/startflakewm_9000c`**
   （`data/scripts/startflakewm`，随 `gxde-flake-session (>= 3.0.6-gxde5)`
   提供）。两个名字必须和各自合成器的检测块一字不差。

7. **误判：ai-see 汉堡菜单崩溃不是本包造成的**（2026-12-04）。现象是点 chat
   标题栏汉堡菜单、或从菜单打开“设置”时，客户端被 Wayland 协议错误终止：
   `wl_display@1: error 1: invalid arguments for xdg_popup#77.grab`，随后出现
   `eglSwapBuffers failed 0x3003`——后者是连接已断后的连带错误，不是根因。
   早先的排查报告把原因归到“9000c 兼容层让客户端用 UOS libwayland 1.21、
   服务端用 1.26，客户端/服务端对象表与 opcode 错位”。1.0.21 把整个会话统一
   到系统 1.26 后，崩溃在其他窗口、其他应用仍可复现，**该归因不成立**；问题
   不在 GPU/EGL，也不在本包。当前线索指向 `gxde-bernese` 的私有 event queue
   在仍有 proxy 挂载时销毁（1.26 会报
   `queue ... destroyed while proxies still attached`），但尚未定论，另行跟踪。
   教训：版本不一致只能算嫌疑，必须用“只剩一个版本”的配置复现验证，不要把
   `eglSwapBuffers` 这类断开后的连带错误当成根因。

