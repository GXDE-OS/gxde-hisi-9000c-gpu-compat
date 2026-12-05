# gxde-hisi-9000c-gpu-compat

麒麟 9000c（HiSilicon Maleoon 910）GPU 在 GXDE 下的硬件加速兼容层。

当前 GXDE 的默认合成器已由 `gxde-wlcom` 换成 **flakewm**（本机 25.5.1 Beta
即如此），本包的主入口相应改为 `startflakewm_9000c`：由 flakewm 的 GXDE 会话脚本
`/usr/bin/startflakewm` 检测到 9000c 内核且存在
`/usr/bin/startflakewm_9000c` 时跳转到本包提供的硬件加速会话启动器，
未安装本包则继续默认（hisi 驱动不可用时的软件渲染）流程。

旧合成器 `gxde-wlcom` 的启动器 `startgxde_wlcom_9000c` 仍保留，
只有系统里还装着 `gxde-wlcom` 并选择旧会话时才会用到。

> 适用范围：运行麒麟 `5.10.97-38-9000c` 系列内核的麒麟 9000c 设备。
>
> 2026-12-04 修正：会话已统一到系统 libwayland 1.26（不再随包注入 UOS 1.21）；
> `gxde-ai-see` 汉堡菜单崩溃经单版本复现确认与本包无关（见“一路的艰辛”第 7 条）；
> TLPM 改为按 DTK 布局自动探测，DTK 全 0.5.9 时恢复模糊/透明（1.0.22）。
>
> 1.0.23 清理：源码树里的 UOS libwayland 1.21 残留已删除；
> `dedit` / `gxde-editor` / `gxde-movie` 的启动劫持已移除（实测可直接运行），
> `firefox` / `obs` 因 hisi 只有 OpenGL ES、缺桌面 GL 而保留。

---

## 背景：为什么还需要这个包

麒麟 9000c 的 GPU（Maleoon 910）只有闭源驱动，且同时存在两套：

| 驱动 | 提供 | 位置 |
|---|---|---|
| `libGFX_hisi.so.0.8.0` | EGL / gbm / GLESv2 / wayland-egl（统一客户端+服务端） | `/usr/lib/aarch64-linux-gnu/`（由 `hw-maleoon-910` 提供） |
| `libhvgr.so` | Vulkan（官方 ICD） | `/etc/vulkan/icd.d/maleoon_vulkan.json` 指向 |

这两套驱动都不是为 Debian/GXDE 生态写的，用户态仍有几个硬缺口：

- hisi 驱动是按 UOS 的 **libwayland 1.21** 编译的，引用 UOS 扩展
  `wl_proxy_ref` / `wl_proxy_unref` / `wl_proxy_get_refcount`；上游/Debian
  的 libwayland 1.26 没有这些符号，而 hisi libEGL 带 `BIND_NOW`，加载时
  必须全部解析。1.0.21 起**不再把 UOS 1.21 注入会话**：所有进程使用系统
  libwayland 1.26，这 3 个符号由 `libhisi_gbm_shim.so` 直接按真实
  `struct wl_proxy` 布局实现（flags@40 / refcount@44）。
- hisi **不导出标准 `eglGetPlatformDisplay`**，只有 `eglGetPlatformDisplayEXT`
  （通过 `eglGetProcAddress` 获取），且 `eglGetDisplay(gbm_device)` 直接
  `EGL_BAD_DISPLAY`。flakewm 的服务端 EGL 恰好直接走
  `eglGetPlatformDisplayEXT`（`src/render/opengl/egl.c`，由 epoxy 解析），
  所以 9000c 上 flakewm 可以真正用 hisi 服务端渲染——这是 25.6 能切换的
  前提之一。
- hisi libgbm 缺 `gbm_bo_create_with_modifiers2` /
  `gbm_bo_get_fd_for_plane` / `gbm_bo_get_bpp` /
  `gbm_device_get_format_modifier_plane_count`，并且对 modifier 列表有坑，
  Xwayland/glamor、xdg-desktop-portal-gxde、Xtigervnc 和各种客户端需要 shim
  兜底。其中 `gbm_device_get_format_modifier_plane_count` 是**加载期**符号：
  缺了它，portal 的 wayland 后端 .so 会让整个进程起不来。
- hisi 是 **EGL 1.4**，没有标准 EGL 1.5 的
  `eglCreatePlatformWindowSurface` / `eglCreatePlatformPixmapSurface` /
  `eglCreateImage` / `eglDestroyImage`（后者只有 KHR 版本，需经
  `eglGetProcAddress` 获取；Qt6 的 multimedia ffmpeg 插件直接链接核心名字，
  缺符号时整个插件 dlopen 失败，QtMultimedia 不可用）。
  Qt 6.8 的 wayland-egl 客户端集成直接链接这两个名字，缺符号时整个
  wayland-egl buffer integration 加载失败（日志：
  `Failed to load client buffer integration: wayland-egl`），Qt Quick
  只能退回软件渲染。shim 把标准 1.5 名字转发到 hisi 的 EXT 版本，EXT
  没有时再降级到旧的 `eglCreateWindowSurface` / `eglCreatePixmapSurface`。
  这既影响普通 Qt 应用，也直接影响 GXDM 登录界面的流畅度。
- hisi EGL 只支持 **OpenGL ES**，没有桌面 GL。Qt Quick 默认会按桌面 GL
  找 EGLConfig，hisi 返回 0 个配置，窗口表面创建失败（`Cannot find
  EGLConfig` / `Could not create EGL surface` / `eglSwapBuffers ... surface 0x0`），
  应用表现为起不来或白屏。GXDM 的 neo greeter 显式请求
  `QSurfaceFormat::OpenGLES`；对于其它 Qt Quick 应用，shim 在
  `eglChooseConfig` 第一次返回 0 个配置且请求包含 `EGL_OPENGL_BIT` 时，
  会自动改成 `EGL_OPENGL_ES2_BIT` 重试。这样 `gxde-ai-see` 这类没有做
  特殊处理的 Qt Quick 应用也能直接拿到 ES 配置、走 hisi 硬件渲染
  （真正支持桌面 GL 的 Mesa 第一次就有配置，不会进入这个重试）。
- QtWebEngine（例如 `gxde-ai-see` 的 chat 网页）在 hisi 上做 GPU 合成时
  会走 dma-buf/Vulkan 纹理，Qt 的 OpenGL RHI 无法消费，网页表现为白屏
  （日志里是 `dma_buf acquisition failure` / `Backend texture is not a
  Vulkan texture` / `Compositor returned null texture`）。会话启动器会设置
  `QTWEBENGINE_CHROMIUM_FLAGS=--disable-gpu-compositing`，让 Chromium
  改用软件合成；传送门等 Qt Quick 部分仍然走 hisi 硬件渲染。
- Vulkan 那边 `libhvgr` 在**旧内核**上 4G 显存预留 ioctl（`0xc010530e`）永远
  返回 `EPERM`，与内核 hvgr UAPI 不匹配，Mesa→ZINK→libhvgr 的硬件路径也走不通。

结论：**必须是麒麟 9000c 内核（`5.10.97-38-9000c`）**，此时 hvgr UAPI 匹配、
驱动原生可用；用户态这边再补齐 libwayland / gbm / EGL 的兼容缺口，就是本包。

flakewm 自身也已内置了 9000c 相关处理（不是本包重复实现）：

- `src/util/quirks.c`：`hisi`（EGL vendor `ARM`）/ `hisi-dpu`（`HUAWEI`）
  条目，带 `QUIRKS_MASK_MASTER_FD | QUIRKS_MASK_EGL_WAYLAND`，让 EGL/GBM
  用 DRM master fd 而不是 render node；
- `src/render/opengl/egl.c`：9000c gbm modifier 顺序的 workaround
  （`DRM_FORMAT_MOD_INVALID` 排在 `LINEAR` 前会产生损坏的双平面 BO）；
- 默认渲染器是 OpenGL/GLES2（`KYWC_RENDERER` 不设或设 `gles2`），
  Vulkan 只在显式 `KYWC_RENDERER=vulkan` 时才用。

---

## 一路的艰辛（历史踩坑记录）

> 以下均为实测验证过的结论，供后续维护者理解"为什么是现在这个样子"，
> 不要轻易推翻，除非你能在真实 9000c 设备上复现并验证。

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

---

## 包内容与工作原理

安装后提供：

```
/usr/bin/startflakewm_9000c                     # flakewm 硬件加速会话启动器（主入口）
/usr/bin/startgxde_wlcom_9000c                  # gxde-wlcom 旧会话兼容启动器（保留）
/usr/local/bin/{firefox,obs}                     # 应用级启动劫持（剥离 hisi 环境，见注意事项 15）
/usr/lib/gxde-hisi-9000c-gpu-compat/
├── libhisi_gbm_shim.so                         # LD_PRELOAD 兼容 shim（构建时编译）
│                                               # 含 UOS wl_proxy_ref/unref/get_refcount
├── xwayland-mesa                               # Xwayland 剥离 hisi 环境、走系统 Mesa
└── hisi_gbm_shim.c                             # shim 源码

/usr/lib/systemd/user/xdg-desktop-portal-gxde.service.d/hisi-9000c.conf
                                                # 给 portal 固定 hisi 栈（ScreenCast 要 hisi gbm）
```

`xdg-desktop-portal-gxde` 单独一个 drop-in 的原因见注意事项 20：它由
systemd --user 启动时拿不到会话里的 `LD_LIBRARY_PATH`/`LD_PRELOAD`，
只能用 Mesa libgbm，而 Mesa gbm 在这块 GPU 的 render 节点上分配不出
dmabuf BO；反过来在会话终端里手动启动会继承 hisi 环境、却因缺
`gbm_device_get_format_modifier_plane_count` 整进程起不来。drop-in 把
两边统一成 hisi 栈。

调用链（新会话）：

```
gxdm（默认会话已迁移到 gxde-flakewm.desktop）
  └─ /usr/bin/startflakewm                     # gxde-flake-session 提供
       └─ 检测: uname -r 含 "9000c" 且 /usr/bin/startflakewm_9000c 存在？
            ├─ 是 → export WLR_BACKENDS=drm,libinput
            │        exec /usr/bin/startflakewm_9000c
            └─ 否 → 原流程: exec /usr/bin/flakewm -s /usr/bin/startdde

startflakewm_9000c
  ├─ LD_LIBRARY_PATH=$HISI_DIR/server-egl      # 仅 hisi EGL/gbm/GLESv2；libwayland 用系统 1.26
  ├─ LD_PRELOAD=$HISI_DIR/libhisi_gbm_shim.so
  ├─ unset WAYLAND_DISPLAY/WAYLAND_SOCKET/DISPLAY
  ├─ WLR_BACKENDS=drm,libinput                  # 防 flakewm 的 backend autocreate
  │                                             # 误选嵌套后端
  ├─ WLR_EGL_NO_MODIFIERS=1 / KYWC_EGL_NO_MODIFIERS=1
  ├─ WLR_XWAYLAND=$HISI_DIR/xwayland-mesa
  ├─ 清理陈旧 /tmp/.X*-lock
  └─ exec /usr/bin/flakewm -s /usr/bin/startdde
```

旧会话（系统仍装 `gxde-wlcom` 且用户选择它时）：

```
gxde-wlcom 的 /usr/bin/startgxde_wlcom
  └─ 检测: uname -r 含 "9000c" 且 /usr/bin/startgxde_wlcom_9000c 存在？
       ├─ 是 → export WLR_BACKENDS=drm,libinput; exec startgxde_wlcom_9000c
       └─ 否 → 原流程: exec gxde-wlcom -s startdde（软件渲染兜底）

startgxde_wlcom_9000c
  └─ 同上 hisi 环境，但 DDE_CURRENT_COMPOSITOR=GXWM、DISPLAY=:0，
     exec /usr/bin/gxde-wlcom -s /usr/bin/startdde
```

### 关键环境变量差异（flakewm vs gxde-wlcom）

| 变量 | 旧会话 | 新会话 | 说明 |
|---|---|---|---|
| `DDE_CURRENT_COMPOSITOR` | `GXWM` | `flakewm` | DDE 据此判断合成器 |
| `GXWM_DONOT_BROADCAST_TLPM` | `ON` | — | wlcom 的 TLPM 开关 |
| `FLAKEWM_DONOT_BROADCAST_TLPM` | — | 仅混装时 `TRUE` | flakewm 的 TLPM 总开关；自动探测为混装时关闭 |
| `FLAKEWM_PERSONALIZATION` | — | 仅 `GXDE_9000C_TLPM=058/059` 时 | 强制 flakewm 服务 0.5.8/0.5.9 布局 |
| `QT_QPA_PLATFORM` | unset | `wayland` | startflakewm 已设置，启动器兜底 |
| `DISPLAY` | 预先 `:0` | **不导出** | flakewm 在 Xwayland ready 后自己 `setenv` |
| `WAYLAND_DISPLAY` | 可能残留 | **unset** | 否则 flakewm 误选嵌套后端 |

flakewm 一次只能服务一种 TLPM 线协议布局：它在启动时决定布局，可以用
`FLAKEWM_PERSONALIZATION=058|059`（也接受 `0.5.8` / `0.5.9`）强制，否则扫描
`libdtk6gui` / `libdtkgui`，只要有库还带着
`treeland_personalization_wallpaper_context_v1`（0.5.8 标记）就按 0.5.8 服务。
DTK 混装时 0.5.9 客户端（`gxde-dock`、`gxde-desktop-panel`、`gxde-ai-see` 等）
起不来：既没有壁纸也没有任务栏，表现就是**登录后黑屏**（startdde 日志里
`gxde-dock / gxde-desktop-panel "exit status 255"`）。

`startflakewm_9000c` 用与 flakewm 相同的标记探测：
- 全部 0.5.8 / 全部 0.5.9 → 不设置 `FLAKEWM_DONOT_BROADCAST_TLPM`，让 flakewm
  按探测结果服务，DTK 能拿到 `hasBlurWindow()` / `hasNoTitlebar()`，窗口模糊、
  圆角、终端透明正常工作；
- 混装 → 设置 `FLAKEWM_DONOT_BROADCAST_TLPM=TRUE`，不广播该 global，所有客户端
  回退默认外观，会话仍可启动（但没有模糊/圆角）。这不是唯一选择：也可以接受
  `GXDE_9000C_TLPM=059`（保住已重编的 DTK6 客户端特效，牺牲仍是 0.5.8 的
  DTK5 客户端）或 `058`（反过来），比一刀切关广播多保留一半特效；
- 没有 DTK（chroot 等）→ 让 flakewm 按协议包自行判断。

临时强制：`GXDE_9000C_TLPM=off|058|059|on`。`058` / `059` 会设置
`FLAKEWM_PERSONALIZATION`；`off` 只关广播；`on` 让 flakewm 自行探测。flakewm
只在启动时决定布局，改完必须重新登录会话。

本机（2026-12-04）`libdtkgui 6.7.44` 与 `libdtk6gui 6.0.48` 都已不含 0.5.8
标记，启动器探测为 059；重启后确认会话里 `treeland_personalization_manager_v1`
已广播，模糊/圆角/终端透明由 TLPM 提供。

### GXDM 默认登录会话

`debian/postinst` 在安装/升级时**只迁移旧默认**：

- 没有 `/var/lib/gxdm/state.conf` → 写入
  `Session=/usr/share/wayland-sessions/gxde-flakewm.desktop`；
- `[Last] Session` 仍是 `gxde-wlcom.desktop` / `deepin.desktop` / `dde.desktop`
  → 改成 `gxde-flakewm.desktop`，保留 `[Last] User`、`[Greeter]` 等其他配置；
- 用户已手动选择其他会话（labwc/weston/...）→ **保持不动**。

同时会放置 gxdm 自己的迁移标记 `/var/lib/gxdm/.migrate-to-flakewm`：
gxdm（>= `1.3.8-gxde1`）在运行期间会把内存里的会话状态写回 `state.conf`，
该标记让 gxdm 下次启动时再迁移一次，避免刚改完又被旧状态覆盖。

仅在系统已安装 `gxdm` 且存在 `gxde-flakewm.desktop` 时生效，不会给本包增加
gxdm 的硬依赖，也不重启正在运行的 gxdm——下次登录界面/重启生效。

---

## 构建与安装

```bash
# 依赖: debhelper, gcc；生成上级目录的 gxde-hisi-9000c-gpu-compat_*.deb
./build.sh
# 或手动
dpkg-buildpackage -b -us -uc -d
```

CI（`.github/workflows/building.yml`）在推送 tag 时自动构建。

安装依赖：`flakewm (>= 3.0.6-gxde5；本机实测 3.0.6-gxde16)`、
`gxde-flake-session (>= 3.0.6-gxde5)`（提供 `/usr/bin/startflakewm` 与 9000c
跳转块）、`hw-maleoon-910`（提供 hisi 驱动）、`libwayland-client0`、
`libwayland-cursor0`。

> 旧依赖 `gxde-wlcom` 已移除：flakewm 成为默认合成器后本包不再需要它；
> 若系统仍装有 gxde-wlcom，旧的 `startgxde_wlcom_9000c` 仍可继续工作。

---

## 维护注意事项（务必逐条看）

1. **`server-egl/` 已随包提供**，符号链接指向系统路径：
   - `libEGL.so[.1]` / `libgbm.so[.1]` / `libGLESv2.so[.2]` / `libwayland-egl.so[.1]`
     → `/usr/lib/aarch64-linux-gnu/libGFX_hisi.so.0.8.0`
   - 1.0.21 起 server-egl **不再提供** `libwayland-client` / `libwayland-cursor`；
     它们由系统 `libwayland-client0` / `libwayland-cursor0` 提供（1.26）。
     1.0.23 起源码树里也删除了 1.21 的库文件和链接，`debian/rules` 不再需要
     打包时删除；如果某个旧分支还残留，构建后直接 `dpkg-deb -c` 检查产物。
   源树里按绝对路径（`/usr/lib/...`）书写，便于阅读；debhelper 打包时会把
   它们规范化为相对链接（例如 `../../aarch64-linux-gnu/libGFX_hisi.so.0.8.0`），
   解析结果与绝对路径一致，这是正常现象。⚠ 不要把它们指向开发机的
   `~/hisi-override`（那是本机调试残留，打包会带坏）。`libwayland-egl.so.1`
   直接指 libGFX_hisi（UOS 的 libwayland-egl 就是 libGFX_hisi 的副本，md5 一致），
   不要额外打一个 3.9MB 的重复文件。

2. **绝对不要把 `libgbm.so.1` 重定向给 hisi 用在 Xwayland 上**。hisi libgbm 缺
   `gbm_bo_create_with_modifiers2` / `gbm_bo_get_fd_for_plane`，Xwayland 会因
   undefined symbol 崩溃。`xwayland-mesa` wrapper（unset LD_PRELOAD / LD_LIBRARY_PATH
   后再 exec Xwayland）是这个坑的官方解法，**不要去掉 `WLR_XWAYLAND`**
   （flakewm 使用的 wlroots 仍读这个变量；3.0.6-gxde15 起已回归原版
   wlroots，原先对 wlroots 的改动内化到合成器自身，但环境变量入口保留）。

3. **`WLR_EGL_NO_MODIFIERS=1` / `KYWC_EGL_NO_MODIFIERS=1` 不能省**，否则 hisi
   拒绝仅含 `{INVALID}` 的 modifier 列表，初始化失败。flakewm 自己读
   `KYWC_EGL_NO_MODIFIERS`（`src/render/opengl/egl.c`），它使用的 wlroots 读
   `WLR_EGL_NO_MODIFIERS`，两个都要设。

4. **`WLR_BACKENDS=drm,libinput` 要显式设置**，并 **unset
   `WAYLAND_DISPLAY` / `WAYLAND_SOCKET` / `DISPLAY`**。flakewm 的
   `ky_backend_autocreate()` 只要看到这三个变量之一就会走
   `wlr_backend_autocreate()` 的嵌套分支；在登录会话里它们可能是残留的。
   同时 **不要 export `DISPLAY=:0`**：flakewm 会等 Xwayland ready 后再
   `setenv("DISPLAY", ...)` 并把它写进 dbus 激活环境，预先导出反而可能让
   启动早期的 X11 客户端连到还不存在的 display。

5. **启动前清理 `/tmp/.X*-lock` / `/tmp/.X11-unix/X*`**，否则 Xwayland 可能
   挑 `:1`，旧流程里 DISPLAY 会对不上（现在 flakewm 用 `-displayfd` 并自己
   设置，但保留清理可避免残留 socket 干扰）。

6. **内核版本是硬前提**：必须是 `5.10.97-38-9000c` 系列。旧内核下 hvgr rsv-add
   永远 EPERM/EINVAL，用户态再怎么改都无解。不要在非 9000c 内核上折腾本包。

7. **命名必须同步**：flakewm 检测的路径 `/usr/bin/startflakewm_9000c`
   （`gxde-flake-session` 的 `data/scripts/startflakewm`）与本包安装路径必须
   一字不差；旧合成器检测的 `/usr/bin/startgxde_wlcom_9000c`
   （`gxde-wlcom` 的 `data/startgxde_wlcom`）同样保持。改名时两处一起改，
   并同步 `debian/control` 的版本依赖描述。

8. **不要回退到「整包携带 UOS libwayland 1.21」的方案**。1.0.21 已验证：
   系统 1.26 + shim 的 refcount 实现即可让 hisi `libGFX_hisi`（BIND_NOW）
   正常加载，`QSG_INFO` 实测 `RENDERER: Maleoon 910`。旧的
   `libhisi_wl_shim.so` 外部 refcount 表仍不可用。

9. **shim 是构建时编译的**：`libhisi_gbm_shim.so` 由 `debian/rules` 从
   `hisi_gbm_shim.c` 编译生成。改动 shim 源码后必须重新 `./build.sh`，不要手工
   拷贝旧的 `.so` 进 `src/`。

10. **调试残留**：`~/hisi-override` 下的 `hisi_rsv_probe`、`master_holder`、
    `hvgr_shim.so`、`libhisi_wl_shim.so` 等是历史调试工具，9000c 内核上都不需要，
    不要把它们带进生产包。

11. **这套设备的 DRM UAPI 非 mainline**（例如 `SET_MASTER=DRM_IO(0x1e)`，mainline
    是 `DRM_IO(0x41)`；MODE 相关 ioctl 整体偏移到 `0xA0+`）。写内核/驱动相关测试时
    不要照搬 mainline 的 ioctl 号。

12. **flakewm 的 hisi 支持在上游，不要在本包重复实现**：`src/util/quirks.c` 的
    `hisi` / `hisi-dpu` 条目、`src/render/opengl/egl.c` 的 9000c gbm modifier
    顺序 workaround 都属于 flakewm 本身。本包只负责启动环境、系统 libwayland
    1.26 下的 3 个 UOS 符号兼容、gbm/shim 和 Xwayland 兜底。

13. **本机手工验证流程**（真实设备，会结束当前会话）：
    ```bash
    # 文本终端 Ctrl+Alt+F3 登录后（会切换 VT，先保存工作）
    sudo systemctl stop gxdm
    /usr/bin/startflakewm_9000c
    # 另开终端（Ctrl+Alt+F4 登录）查：
    glmark2-es2-wayland --gl-api=gles 2>&1 | grep -E 'GL_RENDERER|FPS'
    # GL_RENDERER 应为 Maleoon 910，而非 llvmpipe
    wayland-info | grep -E 'linux_dmabuf|wl_drm'   # 应有 zwp_linux_dmabuf_v1（wayland-info 来自 wayland-utils）
    # 测完恢复
    sudo systemctl start gxdm
    ```
    注意：现在跑在 9000c 桌面上时 DRM master 被当前合成器占着，直接再跑一个
    flakewm 会卡在 libseat「Device or resource busy」，属于正常现象，必须先停
    显示管理器/当前会话。

14. **IDE 编辑陷阱**：如果 `.c` 源文件在 IDE 里处于打开状态，通过其他方式编辑磁盘
    文件可能被编辑器缓冲覆盖。改 shim 源码后务必确认磁盘上的内容（`objdump -s` /
    `cat`）与预期一致，再构建。

15. **只有 firefox / obs 保留 `/usr/local/bin` 劫持**。会话级
    `LD_LIBRARY_PATH=server-egl` + `LD_PRELOAD=libhisi_gbm_shim.so` 对所有桌面
    进程生效，但这两个应用需要桌面 GL，而 hisi libEGL 只支持 OpenGL ES：
    - obs-studio：OBS 需要桌面 OpenGL 3.3，hisi libEGL 只支持 OpenGL ES，
      `eglBindAPI(EGL_OPENGL_API)` 失败导致视频初始化失败 → `/usr/local/bin/obs`
    - firefox：hisi libEGL 无法 bind 桌面 GL，WebGL 上下文创建失败
      （`FEATURE_FAILURE_EGL` / `FEATURE_FAILURE_WEBGL_EXHAUSTED_DRIVERS`）
      → `/usr/local/bin/firefox`。它只 unset `LD_LIBRARY_PATH`、保留
      `LD_PRELOAD`；注意 1.0.21 起 shim 已删除 `libmozwayland` 的
      `wl_surface_interface` 补丁，旧注释里“保留 shim 是因为这个补丁”的理由
      已不成立，目前保留只是不改变既有行为，是否还需要 shim 未单独回归。
    1.0.23 删除了 dedit / gxde-editor / gxde-movie 的劫持：实测三者在 hisi
    会话下可直接启动，gxde-movie 用 `dbus-run-session` + 测试视频验证过播放。
    处理方式与 `xwayland-mesa` 相同：装一个 `/usr/local/bin/<app>` 脚本
    （`unset LD_PRELOAD; unset LD_LIBRARY_PATH; exec /usr/bin/<app> "$@"`，
    需要时再禁用 Vulkan ICD；firefox 例外，只剥离 `LD_LIBRARY_PATH`）。
    `.desktop` 的 `Exec=<app> %U` 是裸命令名，按 PATH 解析，`/usr/local/bin`
    优先于 `/usr/bin`，故无需改桌面文件。新增此类劫持时记住同步 changelog。

16. **`debian/postinst` 只迁移 gxdm 的 `[Last] Session`**，不要顺手改
    `/etc/gxdm.conf` 或给包加 gxdm 硬依赖：本包在未装显示管理器的环境下
    也允许安装，postinst 检测到 `/usr/bin/gxdm` 不存在时会跳过。

17. **（历史）UOS libwayland 1.21 的 `NEEDED: libffi.so.6` 改写**：
    1.0.19~1.0.20 曾需要把 1.21 库的 libffi NEEDED 从 `.so.6` 改成 `.so.8`，
    避免 libffi 3.2 抢 GI 的符号导致 GTK / Python-GI 段错误。1.0.21 起会话里
    不再有 UOS 1.21，`debian/rules` 里对应的改写块已删除；这条只留作历史记录。
    判断是否还在旧方案：`grep libwayland-client /proc/<pid>/maps` 若出现
    `libwayland-client.so.0.21.0` 就说明没有升级到 1.0.21。

18. **flakewm 登录后黑屏 = TLPM 布局混装，不是合成器本身崩了**（2026-11-29 踩过）。
    flakewm 启动时按 DTK 库探测 treeland personalization 的线协议布局（0.5.8 带
    `get_wallpaper_context`，0.5.9 没有），**一次只能服务一种**；探测到混装时它会
    按 0.5.8 服务并打日志：
    `DTK libraries disagree, 2 of 4 still reference the wallpaper context. Serving 0.5.8`
    → 0.5.9 的 DTK6 客户端起不来，桌面没有壁纸和任务栏 = 黑屏。
    判断链：
    - `sudo journalctl -b | grep -A2 'DTK libraries disagree'`（gxdm-helper-start-wayland
      会转发 flakewm 的日志，但**只转发 greeter 的**，用户会话的 flakewm 输出不落盘）
    - startdde 日志里 `/usr/bin/gxde-dock` / `/usr/bin/gxde-desktop-panel`
      `failed: exit status 255`，且 `systemd-coredump` 里没有 flakewm 的 core
      （说明合成器没崩，是桌面程序起不来）
    - 混装检查：
      `strings -a /usr/lib/aarch64-linux-gnu/libdtkgui.so.*   | grep -c treeland_personalization_wallpaper_context_v1`
      → >0 表示 DTK5 还是 0.5.8；=0 表示也已按 0.5.9 重编；
      `strings -a /usr/lib/aarch64-linux-gnu/libdtk6gui.so.*  | grep -c treeland_personalization_wallpaper_context_v1`
      → 0 表示 DTK6 已经是 0.5.9。
    处理：`startflakewm_9000c` 按与 flakewm 相同的标记探测：
    全部 0.5.9 / 全部 0.5.8 → 开启广播；混装 → 关闭广播（可进桌面但无模糊/
    圆角）。也可用 `FLAKEWM_PERSONALIZATION=058|059`（启动器通过
    `GXDE_9000C_TLPM=058|059` 设置）强制选一边，而不是直接关广播。
    本机（libdtkgui 6.7.44 + libdtk6gui 6.0.48）均已是 0.5.9，探测结果 059；
    重启后已确认 `treeland_personalization_manager_v1` 正常广播。
    flakewm 只在**启动时**决定布局，改完必须重新登录会话。

19. **为什么不用 gl4es / Zink 去掉最后两个劫持**（2026-12-04 实测）：
    - gl4es 只实现到 GL 2.1（`glxinfo` 报 `2.1 gl4es wrapper 1.1.7`，GLES2
      backend），OBS 要 GL 3.3；而且它是 libGL/GLX 层，Firefox 原生 Wayland
      走 EGL，不经过它。hisi EGL 下 gl4es GLX 直接 `Unable to initialize EGL`。
    - Zink 是“桌面 GL on Vulkan”的正路，但本机 Maleoon 910（Vulkan 1.2.250）
      的扩展列表里没有 `VK_KHR_dynamic_rendering` 等 Mesa 26 Zink 需要的特性，
      `MESA_LOADER_DRIVER_OVERRIDE=zink eglinfo -B` 报
      `ZINK: failed to choose pdev`，回落到 llvmpipe。
    - 所以目前 Firefox/OBS 的 `/usr/local/bin` 劫持（剥离 hisi 环境、走系统
      Mesa/llvmpipe）仍是唯一可用方案；等 libhvgr 补上所需 Vulkan 扩展后，
      Zink 才有可能用一套环境替换掉这两个脚本。
    - 反向实现一个 GL 3.3→GLES 3.2 翻译层（类似 ANGLE 的反向）不在本包范围内。

20. **`xdg-desktop-portal-gxde` 为什么单独给一个 drop-in**（2026-12-05 踩过）：
    - portal 的 ScreenCast 后端
      `libxdg-desktop-portal-gxde-wayland.so` 用
      `drmDevice->nodes[DRM_NODE_RENDER]`（renderD128）做
      `gbm_create_device()` + `gbm_bo_create()` 产出 PipeWire dmabuf。
      实测（本机）：Mesa libgbm 在 render 节点上分配直接 EPERM（dumb buffer
      只允许 primary 节点，且这块 GPU 没有 Mesa DRI 驱动、Zink 选不到 pdev），
      hisi libgbm 能正常分配单平面线性 BO。所以 portal 必须跑 hisi gbm。
    - 但它还**链接期**引用了 `gbm_device_get_format_modifier_plane_count`
      （`AbstractPipeWireStream::countDmabufModifiers()`），hisi libgbm 没有
      这个符号，而 portal 的 .so 和主程序都是 `BIND_NOW`：会话里带
      `LD_LIBRARY_PATH=server-egl` 手动启动时，ld.so 在加载阶段就
      `undefined symbol` 退出（1.0.24 起由 shim 补上）。
    - 也就是说“手动启动 = 缺符号退出”“systemd 启动 = 能起但录屏建 BO 失败”
      是同一个问题的两面。1.0.24 起由 drop-in 把 unit 环境固定成 hisi 栈。
    - 回退：删掉该 drop-in（或注释两行 Environment=）后
      `systemctl --user daemon-reload && systemctl --user restart
      xdg-desktop-portal-gxde`，portal 回到 Mesa 栈，能启动但 ScreenCast 不可用。
    - 审计方法（以后加新的 GPU 客户端时照做）：找出链接 `libgbm.so.1` /
      `libEGL.so.1` 的二进制，把它们未定义的 `gbm_*` / `egl*` 符号与
      `libGFX_hisi` + shim 的导出符号做差集；`BIND_NOW` 的二进制只要差集
      非空就起不来。
