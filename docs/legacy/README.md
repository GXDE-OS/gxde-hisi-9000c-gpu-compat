# 1.0.x / 1.1.0 旧架构文档（历史存档）

本目录下的文档描述 **2.0.0 之前**基于 `LD_PRELOAD` shim 与 UOS
`libwayland 1.21` 的兼容层。2.0.0 整体迁移到零注入的
GLVND / Mesa GBM / 私有 `DT_NEEDED` 垫片架构；其中 UOS `libwayland 1.21`
与旧工具链仍已永久移除。

2.1.0 为了临时规避 issue #3，在 `uname -r` 含 `9000c` 的内核上恢复了
核心 v1 文件：`startflakewm_9000c`、`startgxde_wlcom_9000c`、`server-egl`、
`libhisi_gbm_shim.so` 与 `xwayland-mesa`。这些路径只用于 9000c 内核的
临时回退，主线 6.18 仍走 2.0 零注入架构；移除条件见 [../../TODO.md](../../TODO.md)。

现行架构请见 [../architecture.md](../architecture.md)。
