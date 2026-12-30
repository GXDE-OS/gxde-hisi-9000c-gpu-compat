# gxde-hisi-9000c-gpu-compat

麒麟 9000C（HiSilicon Maleoon 910 + `hisi-dpu`）在 GXDE OS 下的 Wayland 图形兼容层，同时兼容原厂 `5.10.97-38-9000c` 内核与主线 Linux 6.18（`linux-mainline-hisi-9000c`）内核。

> **2.1.0 临时说明**：在 `uname -r` 含 `9000c` 的内核上临时恢复 v1 兼容层与会话注入（`server-egl`、`libhisi_gbm_shim.so`、`startflakewm_9000c`、`startgxde_wlcom_9000c`、`xwayland-mesa`），用于临时恢复 [issue #3](https://github.com/GXDE-OS/gxde-hisi-9000c-gpu-compat/issues/3) 中的 GXDM 与 Qt Quick 透明窗口路径。Venera 的桌面 GL 请求仍需单独处理（v1 shim 同样拒绝桌面 GL profile），详见 issue #3。主线 6.18 继续使用 2.0 的零注入 GLVND 栈；移除 v1 的前置条件见 [TODO.md](TODO.md)。

从 `2.0.0` 起，本包平移并整合了 [maleoon910-wayland-compat](https://github.com/meixu0/maleoon910-wayland-compat) 的架构：通过标准 **GLVND EGL Vendor ICD**、**Mesa GBM 后端插件**、**闭源私有 `DT_NEEDED` 隔离垫片**、**隔离 Vulkan 1.2 引导库** 与 **Flatpak GL 扩展**，让 FlakeWM（`flakewm`）、`gxde-wlcom`、KDE Plasma 6（`kwin_wayland`）、GNOME、Qt6 / QtWebEngine、Chromium / Electron、原生 Firefox 与 Flatpak 应用直接启用 Maleoon 910 硬件加速。

- **双路径**：主线 6.18 保持 2.0 零注入（不设置 `LD_PRELOAD` / `LD_LIBRARY_PATH`，宿主链接系统原版 `libwayland` 与 Mesa/GLVND）；原厂 5.10.97-38-9000c 内核暂时使用 v1 会话注入。UOS `libwayland 1.21` 没有恢复。
- **包体 100% 开源**：仓库与生成的 `.deb` 不包含华为闭源二进制。安装及 `hw-maleoon-910` / `hw-osal` 更新时，`postinst` 与 `dpkg` triggers 会从系统已安装的 `hw-maleoon-910`、`hw-osal` 原子派生私有副本到 `/usr/lib/aarch64-linux-gnu/maleoon910/`，仅对私有副本执行原地等长 `DT_NEEDED` 修补，不改动原厂包文件。
- **双内核自动适配**：
  - 6.18 主线内核：自动启用 `hvgr_kmd` 真异步 `dma_fence` 同步与原生 DRM modifier 路径。
  - 5.10 原厂内核：自动降级为同步安全路径，在 `hisi-dpu_gbm.so` 清洗 `DRM_FORMAT_MOD_INVALID`，并由 `90-maleoon910-510-env`（systemd user-environment-generator）与 `/etc/profile.d/kwin-hisi-drm.sh` 仅在 5.10 下设置 `WLR_EGL_NO_MODIFIERS=1` 与 `KYWC_EGL_NO_MODIFIERS=1`。

## 核心组件

| 组件 | 安装路径 | 作用 |
| :--- | :--- | :--- |
| GLVND EGL Vendor ICD | `/usr/share/glvnd/egl_vendor.d/10_maleoon910.json` → `/usr/lib/aarch64-linux-gnu/libEGL_maleoon910.so.0` | 仅接管 Wayland 与 Maleoon GBM；X11 / Surfaceless / 独显设备 / Xwayland 自动回落 `50_mesa.json`；剥离旧式 `EGL_WL_bind_wayland_display` 并补齐 GLVND stub 以兼容 `flakewm` / `gxde-wlcom` |
| Mesa GBM 后端 | `/usr/lib/aarch64-linux-gnu/gbm/hisi-dpu_gbm.so` | 实现 Mesa GBM ABI v1，系统 `libgbm.so.1` 打开 `hisi-dpu` 节点时自动加载；清洗 `INVALID` modifier 并修正 linear `GBM_BO_IMPORT_FD_MODIFIER` |
| 闭源私有垫片 | `/usr/lib/aarch64-linux-gnu/maleoon910/{libmaleoon_wl_cli.so.0,libm_drm.so}` | 通过 `maleoon910-elf-patch` 仅绑定到私有副本 `libGFX_hisi.so.0.8.0` / `libhvgr.so`，配合 `RTLD_LOCAL \| RTLD_DEEPBIND` 完成 `maleoon_buffer_sharing ↔ zwp_linux_dmabuf_v1` 翻译与 render-node / `/dev/dri/hvgr0` 重定向 |
| Vulkan 1.2 引导库 | `/etc/vulkan/icd.d/maleoon_vulkan.json` → `libvulkan_maleoon910.so` | 通过 `dpkg-divert` 接管 `hw-maleoon-910` 的原始 ICD JSON，以 `RTLD_LOCAL \| RTLD_DEEPBIND` 隔离加载私有 `libhvgr.so` |
| 5.10 / KWin / Flatpak 辅助 | `90-maleoon910-510-env`、`90-maleoon910-kwin-margin`、`maleoon910-sync-flatpak-gl`、`99-hvgr-maleoon.rules` | 仅在 5.10 启用 modifier 规避与 KWin 6.4+ 裕量，支持 KWin ≤ 6.3 AMS 垫片，并自动维护 `org.freedesktop.Platform.GL.host//1.4` 扩展与 `/dev/dri/hvgr0` 硬链接 |
| 9000c v1 回退运行时 | `/usr/lib/gxde-hisi-9000c-gpu-compat/{server-egl,libhisi_gbm_shim.so,xwayland-mesa}`、`/usr/bin/startflakewm_9000c`、`/usr/bin/startgxde_wlcom_9000c` | 仅 `uname -r` 含 `9000c` 时由 `/usr/bin/startflakewm` / `/usr/bin/startgxde_wlcom` 自动 exec，恢复 v1 的 hisi libEGL/gbm/GLESv2 与 LD_PRELOAD shim 注入；主线 6.18 不启用 |
| 应用例外脚本 | `/usr/local/bin/obs`、`/usr/local/bin/gxde-movie` | 2.0 零注入会话中 `obs` 通过 `__EGL_VENDOR_LIBRARY_FILENAMES=50_mesa.json` 使用桌面 OpenGL 3.3，v1 注入会话中则剥离注入回到 Mesa；`gxde-movie` 禁用 Vulkan ICD 探测避免 5.10 下 `libmpv` 异常 |

更多架构原理见 [docs/architecture.md](docs/architecture.md)。

## 构建与安装

```bash
# 依赖: debhelper, gcc, make, libdrm2, libwayland-client0, libgbm-dev, libegl-dev
./build.sh
# 在上级目录生成 gxde-hisi-9000c-gpu-compat_2.1.0_arm64.deb
sudo apt install ../gxde-hisi-9000c-gpu-compat_2.1.0_arm64.deb
```

本包声明 `Conflicts` / `Replaces` / `Provides: maleoon910-wayland-compat`，可直接平滑替换旧版 `gxde-hisi-9000c-gpu-compat` 或独立安装的 `maleoon910-wayland-compat`。

安装后 `postinst` 会：
1. 从 `hw-maleoon-910` / `hw-osal` 派生并修补 `/usr/lib/aarch64-linux-gnu/maleoon910/` 下的私有闭源副本。
2. 通过 `dpkg-divert` 接管 `/etc/vulkan/icd.d/maleoon_vulkan.json`，并在 `/lib/firmware/jmcp_riscv_cf.bin` 未被内核包提供时从 `/vendor/firmware/jmcp_riscv_cf.bin` 自动同步。
3. 重载 udev 规则与 ldconfig、配置 KWin 兼容（若安装）、同步 Flatpak GL 扩展（若安装）。
4. 在安装了 `gxdm` 且存在 `gxde-flakewm.desktop` 时，保留将未设置或旧默认会话迁移至 `gxde-flakewm.desktop` 的逻辑。

## 验证与排错

```bash
maleoon910-verify
eglinfo -p wayland -B | grep -E "vendor|renderer|version"
eglinfo -p gbm -B | grep -E "vendor|renderer|version"
eglinfo -p surfaceless -B | grep -E "vendor|renderer|version"
```

- **9000c 内核的 v1 回退需要重新登录/重启后生效**：flakewm 的 EGL 路径是在
  启动时确定的。若当前会话仍以 2.0 路径启动，合成器不会暴露
  `maleoon_buffer_sharing`，此时单独给某个进程设置 v1 的
  `LD_LIBRARY_PATH` / `LD_PRELOAD` 会报
  `Display does not have maleoon_buffer_sharing`。安装 2.1.0 后请注销或重启，
  并确认会话实际执行了 `/usr/bin/startflakewm_9000c`。
- 单应用按需回落 Mesa（如需要桌面 OpenGL 的程序）：
  ```bash
  __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json <命令>
  ```
- 开启调试日志：
  ```bash
  MALEOON_WL_DEBUG=1 <命令>
  ```
