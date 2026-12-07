# 架构与原理

> 从 README 拆出。文中的“注意事项 N”指 [maintenance.md](maintenance.md)，
> 历史踩坑见 [history.md](history.md)，与上游参考仓库的取舍见
> [upstream-reference.md](upstream-reference.md)。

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


## 包内容与工作原理

安装后提供：

```
/usr/bin/startflakewm_9000c                     # flakewm 硬件加速会话启动器（主入口）
/usr/bin/startgxde_wlcom_9000c                  # gxde-wlcom 旧会话兼容启动器（deprecated，1.2.0 移除）
/usr/bin/gxde-hisi-9000c-verify                 # 只读会话自检（1.1.0，见注意事项 25）
/usr/local/bin/{firefox,obs}                     # 应用级启动劫持（剥离 hisi 环境，见注意事项 15）
/usr/lib/gxde-hisi-9000c-gpu-compat/
├── libhisi_gbm_shim.so                         # LD_PRELOAD 兼容 shim（构建时编译）
│                                               # GBM/EGL 1.5/X11 拒绝/UOS wl_proxy_*
├── wayland-globals                             # 只读 registry 探针（verify 用）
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



## 1.1.0 的 shim 能力

| 入口 | hisi 的缺口 | 不补的后果 |
|---|---|---|
| `gbm_bo_create_with_modifiers2` | 参数顺序在 1.0.25 写错（flags 应在最后） | 直接链接它的客户端参数错位、解引用非法指针 |
| `eglGetProcAddress` | 核心 1.5 名字返回 NULL | GTK4/epoxy、Chromium、SDL 等经 GPA 解析的组件拿不到 shim |
| `eglCreateSync` 等 5 个 | 只有 KHR 版本 | 新版 Qt/GTK/Chromium 直接链接核心名时加载失败 |
| `eglGetDisplay` / `eglGetPlatformDisplay` | 无 X11 支持 | X11 客户端把 `Display*` 交给 hisi，行为未定义 |
| `eglCreateContext` | 只支持 ES，且属性挑剔 | 请求 ES3 的应用拿不到上下文；显式桌面 GL 会被 ES 冒充 |
| `eglChooseConfig` | 桌面 GL 请求返回 0 个配置 | Qt Quick/QtWebEngine 窗口表面创建失败、白屏 |
| `gbm_format_get_name` | 未导出 | 直接链接它的 gbm 使用者加载期失败 |
| `wl_proxy_ref/unref/get_refcount` | 系统 libwayland 无此导出 | hisi libEGL 是 BIND_NOW，整进程加载失败 |

所有回退/改写都可以用 `HISI_SHIM_DEBUG=1` 观察，默认静默。

## 为什么不需要参考仓库的私有协议桥

参考仓库（maleoon910-wayland-compat）的核心是 `maleoon_wl_bridge.c`：把
客户端只认的 `maleoon_buffer_sharing` 翻译成标准 `zwp_linux_dmabuf_v1`，
因为 Fedora/KDE 的 KWin 用 Mesa 做服务端 EGL，不会注册华为私有协议。

GXDE 的组合不同：flakewm 自己就用 hisi 服务端 EGL 渲染，hisi 驱动在
`eglBindWaylandDisplayWL` 时会把自己的 `maleoon_buffer_sharing` global
注册到合成器的 `wl_display` 上。实测（9000c 本机，2026-12）：

- 合成器 registry 里有 `maleoon_buffer_sharing v5`、`zwp_linux_dmabuf_v1 v5`、
  `wl_drm v2`；
- `maleoon_buffer_sharing` 字符串只出现在 `libGFX_hisi.so` / `libhvgr.so`，
  flakewm 本体没有——说明这个 global 不是合成器代码注册的，而是驱动注册的。

所以客户端的零拷贝路径已经是驱动原生实现，不需要再在客户端做协议翻译。
只有将来合成器服务端改用 Mesa（不再调用 hisi 的 `eglBindWaylandDisplayWL`）
时，这个桥才会变成必需品；届时可以再评估移植参考仓库的
`maleoon_wl_bridge.c`（MIT）。
