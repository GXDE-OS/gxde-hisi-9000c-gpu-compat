# gxde-hisi-9000c-gpu-compat

麒麟 9000c（HiSilicon Maleoon 910）GPU 在 GXDE 下的硬件加速兼容层。

自 GXDE 25.6 起默认合成器由 `gxde-wlcom` 换成 **flakewm**，本包的主入口
相应改为 `startflakewm_9000c`：由 flakewm 的 GXDE 会话脚本
`/usr/bin/startflakewm` 检测到 9000c 内核且存在
`/usr/bin/startflakewm_9000c` 时跳转到本包提供的硬件加速会话启动器，
未安装本包则继续默认（hisi 驱动不可用时的软件渲染）流程。

旧合成器 `gxde-wlcom` 的启动器 `startgxde_wlcom_9000c` 仍保留，
只有系统里还装着 `gxde-wlcom` 并选择旧会话时才会用到。

> 适用范围：运行麒麟 `5.10.97-38-9000c` 系列内核的麒麟 9000c 设备。

---

## 背景：为什么还需要这个包

麒麟 9000c 的 GPU（Maleoon 910）只有闭源驱动，且同时存在两套：

| 驱动 | 提供 | 位置 |
|---|---|---|
| `libGFX_hisi.so.0.8.0` | EGL / gbm / GLESv2 / wayland-egl（统一客户端+服务端） | `/usr/lib/aarch64-linux-gnu/`（由 `hw-maleoon-910` 提供） |
| `libhvgr.so` | Vulkan（官方 ICD） | `/etc/vulkan/icd.d/maleoon_vulkan.json` 指向 |

这两套驱动都不是为 Debian/GXDE 生态写的，用户态仍有几个硬缺口：

- hisi 驱动是按 UOS 的 **libwayland 1.21** 编译的，引用
  `wl_proxy_ref` / `wl_proxy_unref` / `wl_proxy_get_refcount`；Debian 的
  libwayland 1.23 没有这些符号。hisi libEGL 又带 `BIND_NOW`，符号必须
  在加载时全部解析，所以 hisi 环境必须使用本包携带的 UOS 1.21 库。
- hisi **不导出标准 `eglGetPlatformDisplay`**，只有 `eglGetPlatformDisplayEXT`
  （通过 `eglGetProcAddress` 获取），且 `eglGetDisplay(gbm_device)` 直接
  `EGL_BAD_DISPLAY`。flakewm 的服务端 EGL 恰好直接走
  `eglGetPlatformDisplayEXT`（`src/render/opengl/egl.c`，由 epoxy 解析），
  所以 9000c 上 flakewm 可以真正用 hisi 服务端渲染——这是 25.6 能切换的
  前提之一。
- hisi libgbm 缺 `gbm_bo_create_with_modifiers2` /
  `gbm_bo_get_fd_for_plane`，并且对 modifier 列表有坑，Xwayland/glamor 和
  各种客户端需要 shim 兜底。
- hisi 是 **EGL 1.4**，没有标准 EGL 1.5 的
  `eglCreatePlatformWindowSurface` / `eglCreatePlatformPixmapSurface`。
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
   Debian 1.23 没有的 `wl_proxy_ref` / `wl_proxy_unref` / `wl_proxy_get_refcount`。
   最初做了符号补丁 `libhisi_wl_shim.so`（`LD_PRELOAD` 拦截这三个符号）——驱动能
   加载了，但**假 refcount 外部表导致客户端段错误**，方案废弃。正确做法就是本包
   直接把 UOS 1.21 的 `libwayland-client/cursor` 库带进来，让 hisi 环境用真库。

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

5. **客户端兼容补丁（本包的核心内容）**：即便服务端跑通，桌面上还有两类客户端
   问题需要 `libhisi_gbm_shim.so` 处理：
   - Qt6 绑 `wl_compositor` v6，而 UOS 1.21 的 `wl_surface_interface` 是 v5
     表，合成器下发 v6 事件时 libwayland 报
     `interface 'wl_surface' has no event 2`。通过 **数据符号拦截**重新导出
     `wl_surface_interface`（version=6、补上 `preferred_buffer_scale` /
     `preferred_buffer_transform` 两个事件）。flakewm 的 `wl_compositor`
     仍是 v6，所以这个补丁继续需要。
   - Qt5 wayland-egl 插件直接链接标准 `eglGetPlatformDisplay`，hisi 只有
     `eglGetPlatformDisplayEXT`（需 `eglGetProcAddress`），shim 负责转发。
   - Xwayland/glamor 需要的 `gbm_bo_create_with_modifiers2` /
     `gbm_bo_get_fd_for_plane` 由 shim 转发到旧版接口；hisi gbm 的 modifier
     顺序坑也在这里修（详见 shim 注释）。
   - **`wl_proxy_get_queue`**：flakewm 链接的 wayland 1.23 客户端库导出这个
     符号，UOS 1.21 没有。flakewm 没有开 `BIND_NOW`，正常 DRM 会话不会走到
     nested 后端里引用它的代码，所以不补也能启动；但 shim 会进入所有客户端，
     补上可避免 nested 会话 / 新版客户端在调用时因未定义符号崩溃。

6. **命名与迁移**：会话启动器最初叫 `startgxde_wlcom_hisi9000c`，后按统一
   命名改为 `startgxde_wlcom_9000c`（gxde-wlcom 侧对应 `2.1.6-gxde5`）。
   flakewm 侧新增的检测块期望的路径是 **`/usr/bin/startflakewm_9000c`**
   （`data/scripts/startflakewm`，随 `gxde-flake-session (>= 3.0.6-gxde5)`
   提供）。两个名字必须和各自合成器的检测块一字不差。

---

## 包内容与工作原理

安装后提供：

```
/usr/bin/startflakewm_9000c                     # flakewm 硬件加速会话启动器（主入口）
/usr/bin/startgxde_wlcom_9000c                  # gxde-wlcom 旧会话兼容启动器（保留）
/usr/lib/gxde-hisi-9000c-gpu-compat/
├── libhisi_gbm_shim.so                         # LD_PRELOAD 兼容 shim（构建时编译）
├── libwayland-client.so.0.21.0                 # UOS libwayland 1.21（真实 refcount）
├── libwayland-cursor.so.0.21.0
├── xwayland-mesa                               # Xwayland 剥离 hisi 环境、走系统 Mesa
└── hisi_gbm_shim.c                             # shim 源码
```

调用链（新会话）：

```
gxdm（默认会话已迁移到 gxde-flakewm.desktop）
  └─ /usr/bin/startflakewm                     # gxde-flake-session 提供
       └─ 检测: uname -r 含 "9000c" 且 /usr/bin/startflakewm_9000c 存在？
            ├─ 是 → export WLR_BACKENDS=drm,libinput
            │        exec /usr/bin/startflakewm_9000c
            └─ 否 → 原流程: exec /usr/bin/flakewm -s /usr/bin/startdde

startflakewm_9000c
  ├─ LD_LIBRARY_PATH=$HISI_DIR/server-egl      # hisi EGL/gbm/GLESv2 + UOS libwayland 1.21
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
| `GXWM_DONOT_BROADCAST_TLPM` | `ON` | — | flakewm 改名为 `FLAKEWM_DONOT_BROADCAST_TLPM` |
| `FLAKEWM_DONOT_BROADCAST_TLPM` | — | unset | 正常广播 treeland personalization；DTK 依赖此协议检测 Wayland 窗口效果 |
| `QT_QPA_PLATFORM` | unset | `wayland` | startflakewm 已设置，启动器兜底 |
| `DISPLAY` | 预先 `:0` | **不导出** | flakewm 在 Xwayland ready 后自己 `setenv` |
| `WAYLAND_DISPLAY` | 可能残留 | **unset** | 否则 flakewm 误选嵌套后端 |

9000C 启动器默认不设置 `FLAKEWM_DONOT_BROADCAST_TLPM`，因此 flakewm 会正常广播
`treeland_personalization_manager_v1`。DTK Wayland 分支用该 global 的存在状态作为
`hasBlurWindow()` / `hasNoTitlebar()` 能力依据；禁用它会令窗口模糊、圆角和自定义标题栏
能力报告为不可用。仅在 personalization 协议导致桌面无法启动时，才应临时设置
`FLAKEWM_DONOT_BROADCAST_TLPM=ON` 作为降级救援。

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

安装依赖：`flakewm (>= 3.0.6-gxde5)`、`gxde-flake-session (>= 3.0.6-gxde5)`
（提供 `/usr/bin/startflakewm` 与 9000c 跳转块）、`hw-maleoon-910`（提供 hisi
驱动）、`libwayland-client0`、`libwayland-cursor0`。

> 旧依赖 `gxde-wlcom` 已移除：flakewm 成为默认合成器后本包不再需要它；
> 若系统仍装有 gxde-wlcom，旧的 `startgxde_wlcom_9000c` 仍可继续工作。

---

## 维护注意事项（务必逐条看）

1. **`server-egl/` 已随包提供**，符号链接指向系统路径：
   - `libEGL.so[.1]` / `libgbm.so[.1]` / `libGLESv2.so[.2]` / `libwayland-egl.so[.1]`
     → `/usr/lib/aarch64-linux-gnu/libGFX_hisi.so.0.8.0`
   - `libwayland-client.so[.0]` / `libwayland-cursor.so[.0]`
     → `/usr/lib/gxde-hisi-9000c-gpu-compat/libwayland-client.so.0.21.0` 等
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
   （flakewm 的 vendored wlroots 仍然读这个变量）。

3. **`WLR_EGL_NO_MODIFIERS=1` / `KYWC_EGL_NO_MODIFIERS=1` 不能省**，否则 hisi
   拒绝仅含 `{INVALID}` 的 modifier 列表，初始化失败。flakewm 自己读
   `KYWC_EGL_NO_MODIFIERS`（`src/render/opengl/egl.c`），它 vendored 的 wlroots
   读 `WLR_EGL_NO_MODIFIERS`，两个都要设。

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

8. **`libhisi_wl_shim.so`（旧符号 shim）已废弃**，不要再回退到它：假 refcount 会
   让客户端段错误。libwayland 1.23 缺符号的问题今后一直靠 UOS 1.21 库解决。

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
    顺序 workaround 都属于 flakewm 本身。本包只负责启动环境、UOS libwayland、
    gbm/shim 和 Xwayland 兜底。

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

15. **个别应用与 hisi 环境不兼容 → 用 `/usr/local/bin` 劫持启动脚本剥离环境**。
    会话级 `LD_LIBRARY_PATH=server-egl` + `LD_PRELOAD=libhisi_gbm_shim.so`
    对所有桌面进程生效，但少数应用会因此崩溃或打不开：
    - gxde-movie：mpv hwdec 探测加载 libhvgr 段错误 → `/usr/local/bin/gxde-movie`
    - obs-studio：OBS 需要桌面 OpenGL 3.3，hisi libEGL 只支持 OpenGL ES，
      `eglBindAPI(EGL_OPENGL_API)` 失败导致视频初始化失败 → `/usr/local/bin/obs`
    - firefox：hisi libEGL 无法 bind 桌面 GL，WebGL 上下文创建失败
      （`FEATURE_FAILURE_EGL` / `FEATURE_FAILURE_WEBGL_EXHAUSTED_DRIVERS`）
      → `/usr/local/bin/firefox`。注意 firefox 只 unset `LD_LIBRARY_PATH`、
      保留 `LD_PRELOAD`，因为 shim 对 libmozwayland 的兼容处理仍然需要。
    处理方式与 `xwayland-mesa` 相同：装一个 `/usr/local/bin/<app>` 脚本
    （`unset LD_PRELOAD; unset LD_LIBRARY_PATH; exec /usr/bin/<app> "$@"`，
    需要时再禁用 Vulkan ICD；firefox 例外，只剥离 `LD_LIBRARY_PATH`）。
    `.desktop` 的 `Exec=<app> %U` 是裸命令名，按 PATH 解析，`/usr/local/bin`
    优先于 `/usr/bin`，故无需改桌面文件。新增此类劫持时记住同步 changelog。

16. **`debian/postinst` 只迁移 gxdm 的 `[Last] Session`**，不要顺手改
    `/etc/gxdm.conf` 或给包加 gxdm 硬依赖：本包在未装显示管理器的环境下
    也允许安装，postinst 检测到 `/usr/bin/gxdm` 不存在时会跳过。

17. **UOS libwayland 的 `NEEDED: libffi.so.6` 在打包时改写成 `libffi.so.8`**
    （见 `debian/rules` 的 `override_dh_install`），**不要“还原”成原始二进制**。
    UOS 1.21 的 libwayland 用 libffi 实现事件分发 trampoline，二进制里写死
    `libffi.so.6`（libffi 3.2）。它在 hisi 会话里是全进程的
    `libwayland-client.so.0`，于是 libffi 3.2 会先于 libffi 3.4
    （`libffi.so.8`，PyGObject / gjs / libgirepository 链接的那份）进入全局
    符号作用域，把 `ffi_prep_cif` / `ffi_call` / `ffi_type_*` 全部截走：
    GI 按 3.4 的 `ffi_cif` 布局调进 3.2 的 `ffi_call_SYSV` 后必然段错误，
    表现为**所有 GTK / Python-GI 应用打不开**（`wowtype-config`、各种
    gnome/gtk 设置工具，终端里只看到“段错误（核心已转储）”）。两个 soname
    等长，按字节改写后进程里只剩一份 libffi 3.4，wayland 的 ffi 分发和 GI
    共用同一实现（已用 `wl_display_roundtrip` 回调分发验证）。判断方法：
    `LD_PRELOAD=/lib/aarch64-linux-gnu/libffi.so.6 python3 -c "from gi.repository import GObject"`
    能稳定复现段错误；`grep libffi /proc/<pid>/maps` 同时出现 `.so.6` 和
    `.so.8` 就是中招了。**不要再改回依赖 `libffi6`**——全系统已无其它库
    引用它（`apt-cache rdepends libffi6` 只剩本包）。
