# 维护注意事项

> 从 README 拆出。这些是 9000c 上实测过的结论，改 shim/启动器/打包前
> 请先读一遍。1.1.0 新增的条目在 21 之后。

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

21. **`gbm_bo_create_with_modifiers2` 的 ABI 必须跟 `<gbm.h>` 一致**（1.1.0 修）。
    上游原型是 `(gbm, w, h, format, modifiers, count, flags)`，flags 在最后；
    1.0.25 及更早误写成 `(..., flags, modifiers, count)`。它没在旧版本暴露，
    是因为 Xwayland 走 Mesa wrapper、portal 只调 `gbm_bo_create`；任何在
    hisi 会话里直接链接该符号的客户端都会把 count 当指针解引用。现在 shim
    直接 `#include <gbm.h>` / `<EGL/egl.h>`，不要再手写这些原型——同类漂移
    在编译期就能发现。

22. **`eglGetProcAddress` 必须继续拦截**。hisi 是 EGL 1.4，GPA 对
    `eglCreateImage` / `eglCreateSync` / `eglCreatePlatformWindowSurface` /
    `eglGetPlatformDisplay` 这类核心 1.5 名字返回 NULL（只有 EXT/KHR 名字
    可用）。删掉拦截，GTK4/epoxy、Chromium、SDL 这类经 GPA 解析的组件会
    再次加载失败。以后新增 1.5 入口时，记得同时更新 `eglGetProcAddress`
    的分发表。

23. **X11/XCB Display 拒绝是有意行为**。hisi 驱动没有任何 X11 支持（二进制
    里没有 X11/xcb/DRI2/DRI3 字符串，也不 import `XOpenDisplay`）。会话级
    `LD_LIBRARY_PATH=server-egl` 会让 X11 客户端把 `Display*` 交给 hisi，
    行为未定义。正确做法是让调用方拿到 `EGL_NO_DISPLAY` 后回退 Mesa/GLX；
    不要为了“让某个 X11 应用能用”去掉拒绝。确实需要桌面 GL 的应用继续用
    `/usr/local/bin` 劫持（firefox/obs 的先例）。
    注意拒绝只在 **真实 hisi libEGL** 上生效（实现里用 `dladdr` + realpath
    判断 EGL provider 是不是 `libGFX_hisi`）；firefox wrapper 这类把
    `libEGL` 换回 Mesa 但仍保留 `LD_PRELOAD` 的进程不会被误伤。

24. **调试开关是 `HISI_SHIM_DEBUG=1`**，默认完全静默。日志前缀
    `[hisi-shim]`，覆盖 modifier 改写、EGL 回退、X11 拒绝、context/config
    兜底。不要把调试输出改成默认开启：Xwayland/Chromium 的每帧 buffer
    分配会刷屏。

25. **`gxde-hisi-9000c-verify` 必须能报出 `maleoon_buffer_sharing v5`**。
    这个 global 不是 flakewm 本身实现的，而是 hisi 服务端 EGL 在合成器
    进程里注册的（`libGFX_hisi` 里有协议名，flakewm 二进制里没有）。哪天
    合成器服务端换成 Mesa，这个 global 会消失，客户端会静默退回
    `wl_shm`/软件路径——这时才需要参考仓库的私有协议桥。verify 脚本就是
    用来提前发现这件事的。

26. **加新的 GPU 客户端后跑符号审计**：
    `SHIM=$PWD/src/usr/lib/gxde-hisi-9000c-gpu-compat/libhisi_gbm_shim.so tools/audit-symbols.sh`
    （或直接扫 `/usr/bin`）。它找出 NEEDED `libgbm`/`libEGL` 但未定义符号
    不在 driver+shim 导出集里的二进制。BIND_NOW 的二进制差集非空就会在
    ld.so 阶段直接退出。

27. **不要照搬参考仓库的私有协议桥/外部 refcount 表**。前者只在“合成器
    服务端用 Mesa、客户端只认 `maleoon_buffer_sharing`”时需要；后者我们在
    1.0.18 之前试过，客户端段错误。可复用的是它的 EGL 层（GPA 拦截、X11
    拒绝、sync、context 兜底）和工程化（verify/调试开关），见
    [upstream-reference.md](upstream-reference.md)。

28. **1.1.0 起构建依赖变了**：需要 `libgbm-dev`、`libegl-dev`、
    `libwayland-dev`（shim 和 verify 辅助程序要真实头文件）。`debian/rules`
    走顶层 `Makefile`，打包时会跑 `make check`；CI 也会在 push/PR 上跑
    构建、shellcheck 和 `bash -n`。

29. **`startgxde_wlcom_9000c` 已标记 deprecated**，计划 1.2.0 移除。如果
    系统里已经没有 `gxde-wlcom`，不要再去修这个脚本；把精力放在
    `startflakewm_9000c` 上。
