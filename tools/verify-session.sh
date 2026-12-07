#!/bin/bash
# gxde-hisi-9000c-verify — 检查 9000c 硬件加速会话是否真的成立。
#
# 只读：不启动合成器、不改任何配置。适合装完包、升级后、或怀疑“掉回
# 软件渲染”时跑一遍。退出码 0 表示没有 FAIL（WARN 不影响）。
#
# 覆盖：
#   1. 内核 / 会话类型
#   2. 本包与 shim 是否就位，会话环境是否注入
#   3. 合成器是否真的加载了 hisi 服务端 EGL
#   4. 驱动是否注册了 maleoon_buffer_sharing（客户端零拷贝的前提）
#   5. portal 是否在跑、Xwayland 是否走 Mesa
#   6. eglinfo 可用时顺带看 renderer

set -u

SHIM_DIR=${GXDE_VERIFY_SHIM_DIR:-/usr/lib/gxde-hisi-9000c-gpu-compat}
GLOBALS=${GXDE_VERIFY_GLOBALS:-$SHIM_DIR/wayland-globals}
FAIL=0
WARN=0

ok()   { printf 'PASS  %s\n' "$*"; }
warn() { printf 'WARN  %s\n' "$*"; WARN=$((WARN + 1)); }
bad()  { printf 'FAIL  %s\n' "$*"; FAIL=$((FAIL + 1)); }

have() { command -v "$1" >/dev/null 2>&1; }

echo "== 内核 / 会话 =="
case "$(uname -r)" in
    *9000c*) ok "kernel $(uname -r)" ;;
    *)       bad "kernel $(uname -r) 不是 9000c 系列（hisi 驱动不可用）" ;;
esac
if [ "${XDG_SESSION_TYPE:-}" = "wayland" ]; then
    ok "XDG_SESSION_TYPE=wayland"
else
    warn "XDG_SESSION_TYPE=${XDG_SESSION_TYPE:-未设置}（应在 Wayland 会话里跑）"
fi

echo
echo "== 包 / shim =="
if [ -f "$SHIM_DIR/libhisi_gbm_shim.so" ]; then
    ok "$SHIM_DIR/libhisi_gbm_shim.so"
else
    bad "缺少 $SHIM_DIR/libhisi_gbm_shim.so（包没装？）"
fi
case "${LD_LIBRARY_PATH:-}" in
    *gxde-hisi-9000c-gpu-compat/server-egl*) ok "会话 LD_LIBRARY_PATH 指向 hisi EGL/GBM" ;;
    *) warn "当前 shell 的 LD_LIBRARY_PATH 不含 server-egl（从桌面终端启动才继承）" ;;
esac
case "${LD_PRELOAD:-}" in
    *libhisi_gbm_shim.so*) ok "会话 LD_PRELOAD 含 libhisi_gbm_shim.so" ;;
    *) warn "当前 shell 的 LD_PRELOAD 不含 shim（从桌面终端启动才继承）" ;;
esac

echo
echo "== 合成器服务端 =="
comp=""
for name in flakewm gxde-wlcom; do
    if have pgrep; then
        pid=$(pgrep -x "$name" 2>/dev/null | head -n1 || true)
        if [ -n "$pid" ]; then
            comp=$pid
            break
        fi
    fi
done
if [ -n "$comp" ] && [ -r "/proc/$comp/maps" ]; then
    if grep -q 'libGFX_hisi' "/proc/$comp/maps" 2>/dev/null; then
        ok "合成器 (pid $comp) 加载了 libGFX_hisi（hisi 服务端 EGL）"
    else
        bad "合成器 (pid $comp) 没有加载 libGFX_hisi，正在走 Mesa/软件渲染"
    fi
else
    warn "看不到合成器进程（容器/权限限制？），跳过服务端检查"
fi

echo
echo "== Wayland globals =="
globals_out=""
if [ -x "$GLOBALS" ]; then
    globals_out=$("$GLOBALS" 2>/dev/null || true)
elif have wayland-info; then
    globals_out=$(wayland-info 2>/dev/null | sed -n \
        "s/^interface: '\([^']*\)', version: \([0-9]*\).*/\1\t\2/p" || true)
fi
if [ -n "$globals_out" ]; then
    if printf '%s\n' "$globals_out" | awk -F'\t' \
            '$1 == "maleoon_buffer_sharing" && $2 + 0 >= 5 { found = 1 } END { exit !found }'; then
        ok "maleoon_buffer_sharing v5（驱动服务端注册，客户端零拷贝路径）"
    else
        bad "globals 里没有 maleoon_buffer_sharing v5：客户端会退到 shm/软件路径"
    fi
    if printf '%s\n' "$globals_out" | grep -q '^zwp_linux_dmabuf_v1'; then
        ok "zwp_linux_dmabuf_v1（Mesa/Xwayland 侧标准 dmabuf）"
    else
        warn "globals 里没有 zwp_linux_dmabuf_v1"
    fi
    if printf '%s\n' "$globals_out" | grep -q '^wl_drm'; then
        ok "wl_drm（legacy 客户端兜底）"
    fi
else
    warn "无法枚举 globals（缺 wayland-globals/wayland-info，或不在会话里）"
fi

echo
echo "== portal / Xwayland =="
if have systemctl; then
    if timeout 5 systemctl --user is-active --quiet xdg-desktop-portal-gxde 2>/dev/null; then
        ok "xdg-desktop-portal-gxde 在运行"
    else
        warn "xdg-desktop-portal-gxde 未运行（录屏/共享会不可用）"
    fi
fi
xp=""
if have pgrep; then
    xp=$(pgrep -x Xwayland 2>/dev/null | head -n1 || true)
fi
if [ -n "$xp" ] && [ -r "/proc/$xp/maps" ]; then
    if grep -q 'libGFX_hisi' "/proc/$xp/maps" 2>/dev/null; then
        warn "Xwayland (pid $xp) 加载了 libGFX_hisi；按设计它应走 Mesa（花屏风险）"
    else
        ok "Xwayland (pid $xp) 未加载 libGFX_hisi（Mesa/llvmpipe 路径）"
    fi
else
    warn "看不到 Xwayland 进程，跳过检查"
fi

echo
echo "== EGL renderer（可选）=="
if have eglinfo; then
    out=$(timeout 15 eglinfo -p wayland 2>&1 || true)
    if printf '%s' "$out" | grep -q 'Maleoon 910'; then
        ok "eglinfo 报告 Maleoon 910"
    elif printf '%s' "$out" | grep -qi 'llvmpipe'; then
        bad "eglinfo 报告 llvmpipe（软件渲染）"
    else
        warn "eglinfo 未能给出 renderer（无 DRM master/沙箱环境下属正常）"
    fi
else
    warn "未安装 eglinfo，跳过 renderer 检查"
fi

echo
echo "== 结果: FAIL=$FAIL WARN=$WARN =="
if [ "$FAIL" -gt 0 ]; then
    echo "有 FAIL 项：请查看 docs/maintenance.md 的排查链，或附上本脚本输出。"
    exit 1
fi
exit 0
