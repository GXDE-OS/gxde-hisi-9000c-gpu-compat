# 1.0.x / 1.1.0 旧架构文档（历史存档）

本目录下的文档描述 **2.0.0 之前**基于 `LD_PRELOAD` shim 与 UOS
`libwayland 1.21` 的兼容层。2.0.0 已整体迁移到零注入的
GLVND / Mesa GBM / 私有 `DT_NEEDED` 垫片架构，这些文档中的启动器、
`libhisi_gbm_shim.so`、`server-egl` 等路径均已移除，**不再适用于当前代码**，
仅作历史参考保留。

现行架构请见 [../architecture.md](../architecture.md)。
