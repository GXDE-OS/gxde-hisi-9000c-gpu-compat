# gxde-hisi-9000c-gpu-compat

麒麟 9000c（HiSilicon Maleoon 910）GPU 在 GXDE 下的硬件加速兼容层。

当前 GXDE 的默认合成器是 **flakewm**，本包的主入口是
`/usr/bin/startflakewm_9000c`：`/usr/bin/startflakewm` 检测到 9000c 内核且
存在该脚本时跳转到本包的 hisi 硬件加速会话；未安装本包则继续默认
（hisi 驱动不可用时的软件渲染）流程。旧合成器 `gxde-wlcom` 的
`startgxde_wlcom_9000c` 仍保留，但已 **deprecated**，计划 1.2.0 移除。

> 适用范围：运行麒麟 `5.10.97-38-9000c` 系列内核的麒麟 9000c 设备。
> 1.1.0 起构建需要 `libgbm-dev`、`libegl-dev`、`libwayland-dev`。

## 1.1.0 改了什么

- **修正 `gbm_bo_create_with_modifiers2` 的 ABI**（flags 应在最后）；旧代码
  会让直接链接该符号的客户端参数错位。
- **EGL 1.5 补洞**：拦截 `eglGetProcAddress`，补 `eglCreateSync` 等 5 个
  sync 入口，拒绝 X11/XCB Display，`eglCreateContext`/`eglChooseConfig`
  增加 GLES 兜底；显式桌面 GL 不再被 ES 偷偷冒充。
- **可观测性**：`HISI_SHIM_DEBUG=1` 打开 shim 调试日志（默认完全静默）。
- **自带验证**：`gxde-hisi-9000c-verify` 只读检查会话是否真的走 hisi 硬加速；
  `tools/audit-symbols.sh` 自动审计 `gbm_*`/`egl*` 符号缺口。
- **文档/工程化**：README 拆分到 `docs/`；顶层 `Makefile` 带硬化编译和
  `make check`；CI 在 push/PR 上跑构建、shellcheck 和自检。

完整条目见 [debian/changelog](debian/changelog)，与参考仓库的取舍见
[docs/upstream-reference.md](docs/upstream-reference.md)。

## 安装

### 从 GXDE 仓库

```bash
sudo apt update
sudo apt install gxde-hisi-9000c-gpu-compat
```

### 从源码构建 deb

```bash
sudo apt install debhelper gcc libgbm-dev libegl-dev libwayland-dev
./build.sh            # 等价于 dpkg-buildpackage -b -us -uc -d；产物在上级目录
sudo apt install ../gxde-hisi-9000c-gpu-compat_1.1.0_arm64.deb
```

安装/升级后重新登录（或重启），让 gxdm 进入 `gxde-flakewm` 会话。
`debian/postinst` 只迁移“未设置”或旧默认（gxde-wlcom/deepin/dde），
不会覆盖用户手动选择的其他会话。

## 验证

```bash
gxde-hisi-9000c-verify
```

期望看到的关键项：

```
PASS  kernel 5.10.97-38-9000c
PASS  /usr/lib/gxde-hisi-9000c-gpu-compat/libhisi_gbm_shim.so
PASS  合成器 (...) 加载了 libGFX_hisi（hisi 服务端 EGL）
PASS  maleoon_buffer_sharing v5（驱动服务端注册，客户端零拷贝路径）
PASS  Xwayland (...) 未加载 libGFX_hisi（Mesa/llvmpipe 路径）
```

出现 `FAIL` 时按 [docs/maintenance.md](docs/maintenance.md) 的排查链处理。
设置 `HISI_SHIM_DEBUG=1` 可以看到 shim 的每次 modifier 改写/EGL 回退
（前缀 `[hisi-shim]`）。手工兜底：

```bash
eglinfo -p wayland | grep -E 'vendor|renderer|version'   # 应为 Maleoon 910
```

## 包内容

```
/usr/bin/startflakewm_9000c                 # flakewm 硬件加速会话启动器（主入口）
/usr/bin/startgxde_wlcom_9000c              # 旧 gxde-wlcom 会话（deprecated）
/usr/bin/gxde-hisi-9000c-verify             # 只读会话自检
/usr/local/bin/{firefox,obs}                 # 应用级启动劫持（剥离 hisi 环境）
/usr/lib/gxde-hisi-9000c-gpu-compat/
├── libhisi_gbm_shim.so                     # LD_PRELOAD 兼容 shim
├── wayland-globals                         # 只读 registry 探针（verify 用）
├── xwayland-mesa                           # Xwayland 剥离 hisi 环境、走 Mesa
└── hisi_gbm_shim.c                         # shim 源码
/usr/lib/systemd/user/xdg-desktop-portal-gxde.service.d/hisi-9000c.conf
                                            # 给 portal 固定 hisi 栈（ScreenCast）
```

源码树里的 `server-egl/` 是符号链接目录，指向系统的
`libGFX_hisi.so.0.8.0`；`libwayland` 不再随包注入，统一用系统 1.26。

## 常用环境变量

| 变量 | 作用 |
|---|---|
| `GXDE_9000C_TLPM`（`auto` / `off` / `058` / `059` / `on`） | TLPM（模糊/圆角/透明）布局覆盖；默认自动探测 |
| `HISI_SHIM_DEBUG=1` | 打开 shim 调试日志 |
| `FLAKEWM_DONOT_BROADCAST_TLPM=TRUE` | 关闭 TLPM 广播（启动器在 DTK 混装时自动设置） |
| `WLR_EGL_NO_MODIFIERS=1` / `KYWC_EGL_NO_MODIFIERS=1` | 跳过 hisi 不接受的 modifier 查询（启动器已设） |

## 排障

| 现象 | 先看 |
|---|---|
| 登录后黑屏、没有壁纸/任务栏 | TLPM 布局混装，见 [maintenance 18](docs/maintenance.md)；可用 `GXDE_9000C_TLPM=058` 或 `059` 强制 |
| 窗口没有模糊/圆角/终端不透明 | TLPM 没广播，见 [maintenance 18](docs/maintenance.md) |
| Qt 应用起不来/白屏 | `HISI_SHIM_DEBUG=1` 看 EGL 回退；[architecture](docs/architecture.md) 的 shim 能力表 |
| QtWebEngine 网页白屏 | 已设 `QTWEBENGINE_CHROMIUM_FLAGS=--disable-gpu-compositing`；hisi 的 dmabuf/Vulkan 纹理 Qt RHI 消费不了 |
| Firefox WebGL 不可用 / OBS 打不开 | hisi 只有 GLES，桌面 GL 走 Mesa；见 `/usr/local/bin` 劫持说明 |
| 录屏/共享失败 | `xdg-desktop-portal-gxde` drop-in 是否在；见 [maintenance 20](docs/maintenance.md) |
| X11 应用花屏 | Xwayland 必须走 Mesa（`xwayland-mesa`）；不要把 `libgbm.so.1` 重定向给 hisi |
| 掉回 llvmpipe / 软件渲染 | 跑 `gxde-hisi-9000c-verify`，重点看合成器 maps 和 `maleoon_buffer_sharing` |
| Chromium/Electron 刷 “modifier is 0” | 1x1 dmabuf 探针规则，见 changelog 1.0.10 |

更完整的“为什么是现在这样”见 [docs/history.md](docs/history.md) 和
[docs/maintenance.md](docs/maintenance.md)。

## 单应用绕过

个别应用如果不适合 hisi 环境（例如需要桌面 GL 或自带 EGL 探测），可以
只给这一个进程剥离会话环境：

```bash
LD_PRELOAD= LD_LIBRARY_PATH= some-app
```

需要同时禁用 Vulkan ICD 时再加：

```bash
VK_ICD_FILENAMES=/dev/null VK_DRIVER_FILES=/dev/null some-app
```

## 卸载 / 回退

```bash
sudo apt remove gxde-hisi-9000c-gpu-compat
```

包的 `/usr/local/bin` 劫持、portal drop-in、verify 工具会一起移除。
`debian/postinst` 改过的 gxdm `state.conf` 不会自动回滚（它只迁移旧默认，
避免覆盖用户选择）；需要时手动把 `[Last] Session` 改回
`gxde-wlcom.desktop` 或其它会话。

## 文档

- [docs/architecture.md](docs/architecture.md)：驱动栈、调用链、环境变量、TLPM、GXDM
- [docs/history.md](docs/history.md)：1.0.x 的实测踩坑记录
- [docs/maintenance.md](docs/maintenance.md)：维护注意事项（改代码前必读）
- [docs/upstream-reference.md](docs/upstream-reference.md)：与 maleoon910-wayland-compat 的取舍

## License

本仓库原创代码、脚本与文档采用 GPL-3+。`hisi_gbm_shim.c` 中部分 EGL 兼容
逻辑借鉴自 [maleoon910-wayland-compat](https://github.com/meanlint/maleoon910-wayland-compat)
（MIT），归属与许可证文本见 [debian/copyright](debian/copyright)。
