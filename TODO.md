# TODO

## 移除 v1 兼容层前必须完成

2.1.0 为了临时缓解 [issue #3](https://github.com/GXDE-OS/gxde-hisi-9000c-gpu-compat/issues/3)，在
`uname -r` 含 `9000c` 的内核上恢复了 v1 兼容层与会话注入
（`server-egl`、`libhisi_gbm_shim.so`、`startflakewm_9000c`、
`startgxde_wlcom_9000c`、`xwayland-mesa`）。主线 6.18 继续走 2.0 的
GLVND / Mesa GBM / 私有 DT_NEEDED 零注入栈。v1 shim 同样拒绝桌面 GL
profile，因此这次回退不能修复 Venera 的桌面 GL 请求；该项仍需单独回退
Mesa 或做 Flutter/GLES 适配。

在彻底删除这些 v1 文件之前，需要：

- [ ] 处理 issue #3 中记录的 2.0 回归：GXDM 动画丢失、Venera 黑屏、Qt Quick
  半透明窗口不可见。
- [ ] **给 GXDM 增加 2.0 栈“是否可加速”的判定。** 当前 GXDM 仍只检查
  `/usr/lib/gxde-hisi-9000c-gpu-compat/server-egl/libEGL.so.1` 和
  `libhisi_gbm_shim.so`；找不到就设置 `QT_QUICK_BACKEND=software` 与
  `GXDM_GREETER_ANIMATIONS=0`，并禁用 greeter 动画。删除 v1 文件前必须让
  GXDM 能识别 2.0 栈（至少检查 GLVND EGL vendor JSON、
  `libEGL_maleoon910.so.0` 和 GBM 后端，必要时结合合成器日志验证实际硬件
  渲染器），可用时设置 `GXDM_HISI_9000C=1`、
  `GXDM_GREETER_ANIMATIONS=1`，且不要继续注入旧的
  `LD_PRELOAD`/`LD_LIBRARY_PATH`/`WLR_XWAYLAND`。
- [ ] 在 GXDM 改造完成并经过登录界面实机验证后，再从本包删除
  `startflakewm_9000c`、`startgxde_wlcom_9000c`、`server-egl`、
  `libhisi_gbm_shim.so` 与 `xwayland-mesa`，并同步清理 README、打包规则和
  CI 中的 v1 校验。
