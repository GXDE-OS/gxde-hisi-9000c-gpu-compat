# gxde-hisi-9000c-gpu-compat

麒麟 9000C（HiSilicon Maleoon 910 + `hisi-dpu`）在 GXDE OS 下的零注入 Wayland 图形兼容层，同时兼容原厂 `5.10.97-38-9000c` 内核与主线 Linux 6.18（`linux-mainline-hisi-9000c`）内核。

从 `2.0.0` 起，本包平移并整合了 [maleoon910-wayland-compat](https://github.com/meixu0/maleoon910-wayland-compat) 的架构：通过标准 **GLVND EGL Vendor ICD**、**Mesa GBM 后端插件**、**闭源私有 `DT_NEEDED` 隔离垫片**、**隔离 Vulkan 1.2 引导库** 与 **Flatpak GL 扩展**，让 FlakeWM（`flakewm`）、`gxde-wlcom`、KDE Plasma 6（`kwin_wayland`）、GNOME、Qt6 / QtWebEngine、Chromium / Electron、原生 Firefox 与 Flatpak 应用直接启用 Maleoon 910 硬件加速。

- **零注入**：不再提供 `startflakewm_9000c`、`startgxde_wlcom_9000c`、`libhisi_gbm_shim.so` 或 UOS `libwayland 1.21`；5.10 与 6.18 下桌面均不设置 `LD_PRELOAD` / `LD_LIBRARY_PATH`，宿主进程全程链接系统原版 `libwayland` 与 Mesa/GLVND。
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
| 应用例外脚本 | `/usr/local/bin/obs`、`/usr/local/bin/gxde-movie` | 零 `LD_PRELOAD`：`obs` 仅通过 `__EGL_VENDOR_LIBRARY_FILENAMES=50_mesa.json` 使用桌面 OpenGL 3.3；`gxde-movie` 仅禁用 Vulkan ICD 探测避免 5.10 下 `libmpv` 异常 |

更多架构原理见 [docs/architecture.md](docs/architecture.md)。

## 构建与安装

```bash
# 依赖: debhelper, gcc, make, libdrm2, libwayland-client0
./build.sh
# 在上级目录生成 gxde-hisi-9000c-gpu-compat_2.0.0_arm64.deb
sudo apt install ../gxde-hisi-9000c-gpu-compat_2.0.0_arm64.deb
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

- 单应用按需回落 Mesa（如需要桌面 OpenGL 的程序）：
  ```bash
  __EGL_VENDOR_LIBRARY_FILENAMES=/usr/share/glvnd/egl_vendor.d/50_mesa.json <命令>
  ```
- 开启调试日志：
  ```bash
  MALEOON_WL_DEBUG=1 <命令>
  ```
