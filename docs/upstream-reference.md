# 与上游参考仓库的关系

1.1.0 的 EGL 兼容逻辑和验证/审计脚本参考了
[meanlint/maleoon910-wayland-compat](https://github.com/meanlint/maleoon910-wayland-compat)
（MIT License）。那份仓库面向 Fedora + KDE Plasma 6，本仓库面向 GXDE +
flakewm，两者服务端栈不同，所以只借鉴了能对上的部分。

## 关键差异：服务端谁在跑 hisi EGL

| | 参考仓库 | 本仓库（GXDE） |
|---|---|---|
| 合成器 | KWin（Mesa 服务端 EGL） | flakewm（hisi 服务端 EGL） |
| `maleoon_buffer_sharing` | 驱动不会注册（没有 `eglBindWaylandDisplayWL`） | 驱动在合成器里注册 v5 |
| 客户端零拷贝 | 需要 `maleoon_wl_bridge.c` 翻译成 `zwp_linux_dmabuf_v1` | 驱动原生协议，直接可用 |
| 桌面环境 | KDE Plasma / SDDM / KWin | GXDE / gxdm / flakewm |
| 驱动来源 | 用户从原厂分区提取（仓库不含闭源 blob） | `hw-maleoon-910` 包提供 |

实测确认：当前会话的 registry 里有 `maleoon_buffer_sharing v5`，而
`maleoon_buffer_sharing` 字符串只在 `libGFX_hisi.so` / `libhvgr.so` 里，
flakewm 二进制里没有。说明该 global 是驱动服务端 EGL 注册的，不是合成器
代码写的——这就是不需要协议桥的原因。验证命令：`gxde-hisi-9000c-verify`
（或 `wayland-globals | grep maleoon`）。

## 模块对照

| 参考仓库 | 本仓库的处理 |
|---|---|
| `src/maleoon_egl_shim.c` | **借鉴**：`eglGetProcAddress` 分发、X11/XCB 拒绝、EGL 1.5 sync、`eglCreateContext` 重试、`eglChooseConfig` minimal 兜底、`EGLAttrib`→`EGLint` 转换 |
| `src/maleoon_gbm_shim.c` | **借鉴**：`gbm_format_get_name`、modifier 列表修正思路；并修正 `gbm_bo_create_with_modifiers2` 的 ABI |
| `src/maleoon_gles2_shim.c` | **不采用**：扩展列表膨胀 + `texture2D` 注入。flakewm 自己的 shader 是 GLSL ES 1.00（`varying` + `texture2D`，无 `#version`），实测可编译；全局改 shader 源码会改变行号、影响报错定位 |
| `src/maleoon_wl_bridge.c` | **不需要**（见上）。只有合成器服务端改用 Mesa 时才需要移植 |
| 外部 refcount 表 + deferred destroy | **不采用**：1.0.18 之前在本仓库试过，客户端段错误；现在直接操作真实 `struct wl_proxy` 字段并做原子/布局检查 |
| `scripts/extract-blobs.sh` | **不适用**：GXDE 用 `hw-maleoon-910` 提供驱动，且不应分发闭源库 |
| KWin/Plasma/RPM/udev 配置 | **不适用**：`KWIN_*`、`XWAYLAND_NO_GLAMOR` 等变量在 GXDE 里不生效；`WLR_EGL_NO_MODIFIERS` / `KYWC_EGL_NO_MODIFIERS` 已覆盖 modifier 问题 |
| `MALEOON_WL_DEBUG` | 借鉴为 `HISI_SHIM_DEBUG` |
| `scripts/install.sh` / `verify` 思路 | 借鉴为 `gxde-hisi-9000c-verify` + `tools/audit-symbols.sh`（Debian 打包不需要 install.sh） |

## 许可证

参考仓库是 MIT；本仓库是 GPL-3+。MIT 与 GPL 兼容，借鉴的代码片段在本仓库
按 GPL-3+ 分发，`debian/copyright` 和 `hisi_gbm_shim.c` 头部都保留了出处与
MIT 归属。反过来，不能把本仓库的 GPL 代码直接搬回 MIT 仓库。

## 什么时候需要重新评估

如果出现以下任一情况，重新看参考仓库的 `maleoon_wl_bridge.c`：

1. `gxde-hisi-9000c-verify` 报 `maleoon_buffer_sharing v5` 缺失；
2. flakewm 的服务端 EGL 不再加载 `libGFX_hisi`（`/proc/<pid>/maps` 里没有）；
3. 合成器换到 Mesa/其他不使用 hisi `eglBindWaylandDisplayWL` 的后端。

在此之前，引入协议桥只会多一层 LD_PRELOAD 和对象生命周期风险。
