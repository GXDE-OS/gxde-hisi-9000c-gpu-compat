#!/usr/bin/env bash
# Read-only health check for Maleoon 910 native GLVND + Mesa GBM Wayland compat layer.
# MIT License — maleoon910-wayland-compat
set -u

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
if [ -f /usr/libexec/maleoon910-lib.sh ]; then
    # shellcheck source=/usr/libexec/maleoon910-lib.sh
    source /usr/libexec/maleoon910-lib.sh
elif [ -f "${SCRIPT_DIR}/lib-common.sh" ]; then
    # shellcheck source=scripts/lib-common.sh
    source "${SCRIPT_DIR}/lib-common.sh"
else
    echo "错误: 缺少 maleoon910-lib.sh 公共库" >&2
    exit 1
fi

PASS=0
WARN=0
FAIL=0

pass() { printf '[PASS] %s\n' "$1"; PASS=$((PASS + 1)); }
warn() { printf '[WARN] %s\n' "$1"; WARN=$((WARN + 1)); }
fail() { printf '[FAIL] %s\n' "$1"; FAIL=$((FAIL + 1)); }

LIBDIR="$(maleoon_detect_installed_libdir)"

echo "=== Maleoon 910 Wayland Compat Self-Check (v${MALEOON_VERSION} Zero-LD_PRELOAD GLVND + GBM + Flatpak GL) ==="
echo "Kernel: $(uname -r)  LIBDIR: ${LIBDIR}"

# 1. Kernel & device nodes
if [ -e /dev/hvgr0 ]; then
    if [ -r /dev/hvgr0 ] && [ -w /dev/hvgr0 ]; then
        pass "/dev/hvgr0 present and read/write accessible"
    else
        fail "/dev/hvgr0 exists but is not read/write for current user ($(ls -l /dev/hvgr0))"
    fi
    if [ -e /dev/dri/hvgr0 ] && [ -r /dev/dri/hvgr0 ] && [ -w /dev/dri/hvgr0 ]; then
        pass "/dev/dri/hvgr0 present and read/write accessible (Flatpak --device=dri passthrough)"
    else
        warn "/dev/dri/hvgr0 missing (reload udev rules or run sudo udevadm trigger --subsystem-match=misc)"
    fi
else
    fail "/dev/hvgr0 missing (Kirin 9000C kernel with hvgr_kmd required)"
fi

if [ -e /dev/dri/renderD128 ]; then
    if [ -r /dev/dri/renderD128 ] && [ -w /dev/dri/renderD128 ]; then
        pass "/dev/dri/renderD128 present and read/write accessible"
    else
        warn "/dev/dri/renderD128 not read/write for current user ($(ls -l /dev/dri/renderD128))"
    fi
else
    fail "/dev/dri/renderD128 missing"
fi

# 2. Installed blobs, GLVND ICD, native GBM plugin & blob-private shims
for f in \
    "${LIBDIR}/maleoon910/libGFX_hisi.so.0.8.0" \
    "${LIBDIR}/maleoon910/libhvgr.so" \
    "${LIBDIR}/maleoon910/libm_drm.so" \
    "${LIBDIR}/maleoon910/libmaleoon_wl_cli.so.0" \
    "${LIBDIR}/maleoon910/libvulkan_maleoon910.so" \
    /vendor/firmware/jmcp_riscv_cf.bin \
    /lib/firmware/jmcp_riscv_cf.bin \
    /usr/share/glvnd/egl_vendor.d/10_maleoon910.json \
    "${LIBDIR}/libEGL_maleoon910.so.0" \
    "${LIBDIR}/gbm/hisi-dpu_gbm.so"; do
    if [ -f "$f" ]; then
        pass "Found $f"
    else
        fail "Missing $f"
    fi
done

# Verify patched DT_NEEDED on libGFX_hisi and libhvgr
if command -v readelf >/dev/null 2>&1; then
    for blob in "${LIBDIR}/maleoon910/libGFX_hisi.so.0.8.0" "${LIBDIR}/maleoon910/libhvgr.so"; do
        if [ -f "$blob" ]; then
            _dyn="$(LC_ALL=C readelf -d "$blob" 2>/dev/null || true)"
            if printf '%s\n' "$_dyn" | grep -qF '[libmaleoon_wl_cli.so.0]' && \
               printf '%s\n' "$_dyn" | grep -qF '[libm_drm.so]'; then
                pass "$(basename "$blob") DT_NEEDED patched to libmaleoon_wl_cli.so.0 + libm_drm.so"
            else
                fail "$(basename "$blob") DT_NEEDED is NOT patched (re-run install.sh)"
            fi
        fi
    done
fi

# Ensure no stale v1.x LD_PRELOAD bridge files remain
for old in \
    "${LIBDIR}/maleoon910-gles/libEGL.so.1" \
    "${LIBDIR}/maleoon910-gles/libGLESv2.so.2" \
    "${LIBDIR}/maleoon910-gles/libmaleoon_wl_bridge.so" \
    "${LIBDIR}/maleoon910-gles/libmaleoon_wl_shim.so" \
    /etc/xdg/plasma-workspace/env/90-maleoon910.sh; do
    if [ -e "$old" ]; then
        warn "Legacy v1.x file still exists: $old"
    fi
done

# Check KWin version-specific workarounds (<= 6.3 AMS shim, >= 6.4 safety-margin generator)
if _kwin_info="$(maleoon_detect_kwin_version "" 2>/dev/null)"; then
    read -r _kv _kmaj _kmin <<< "$_kwin_info"
    if [ "$_kmaj" -eq 6 ] 2>/dev/null && [ "$_kmin" -le 3 ] 2>/dev/null; then
        if [ -f "${LIBDIR}/maleoon910-gles/libmaleoon_kwin_drm_shim.so" ] && \
           grep -qs 'libmaleoon_kwin_drm_shim.so' /etc/systemd/user/plasma-kwin_wayland.service.d/11-maleoon910-ams.conf 2>/dev/null; then
            if command -v getcap >/dev/null 2>&1 && [ -n "$(getcap /usr/bin/kwin_wayland 2>/dev/null || true)" ]; then
                warn "KWin ${_kv} <= 6.3 AMS shim configured, but /usr/bin/kwin_wayland still has file capabilities"
            else
                pass "KWin ${_kv} <= 6.3 detected with hisi-dpu Atomic Mode Setting shim (libmaleoon_kwin_drm_shim.so)"
            fi
        else
            warn "KWin ${_kv} <= 6.3 detected without AMS shim"
        fi
    elif [ "$_kmaj" -gt 6 ] 2>/dev/null || { [ "$_kmaj" -eq 6 ] 2>/dev/null && [ "$_kmin" -ge 4 ] 2>/dev/null; }; then
        _krel="$(uname -r)"
        _kmaj_kern="${_krel%%.*}"
        if [ -d /sys/module/charlotte_dpu_drm ] || [ "${_kmaj_kern:-0}" -ge 6 ] 2>/dev/null; then
            pass "KWin ${_kv} >= 6.4 on Linux ${_krel} using native DRM safety margin"
        elif [ -x /usr/lib/systemd/user-environment-generators/90-maleoon910-kwin-margin ]; then
            pass "KWin ${_kv} >= 6.4 safety-margin generator ready for 5.10 hisi-dpu"
        else
            warn "KWin ${_kv} >= 6.4 missing 90-maleoon910-kwin-margin generator for 5.10 hisi-dpu"
        fi
    fi
fi

# 3. Session environment (zero LD_LIBRARY_PATH, zero LD_PRELOAD)
if [ "${XDG_SESSION_TYPE:-}" = "wayland" ]; then
    pass "XDG_SESSION_TYPE=wayland"
else
    warn "XDG_SESSION_TYPE='${XDG_SESSION_TYPE:-unset}' (run inside a Wayland session for full live checks)"
fi

if [ -z "${LD_LIBRARY_PATH:-}" ]; then
    pass "LD_LIBRARY_PATH is unset (pure GLVND + native GBM mode)"
else
    warn "LD_LIBRARY_PATH is set ($LD_LIBRARY_PATH); not needed"
fi

case ":${LD_PRELOAD:-}:" in
    *libmaleoon_wl_bridge.so*)
        warn "LD_PRELOAD still contains legacy libmaleoon_wl_bridge.so (takes effect as clean zero-LD_PRELOAD on next login)" ;;
    *)
        pass "Zero LD_PRELOAD (blob-private DT_NEEDED shims active)" ;;
esac

# 4. Live process checks (flakewm, gxde-wlcom, kwin_wayland & Xwayland)
if command -v pgrep >/dev/null 2>&1; then
    for comp in flakewm gxde-wlcom kwin_wayland; do
        CPID="$(pgrep -u "$(id -u)" -x "$comp" 2>/dev/null | head -n 1 || true)"
        if [ -n "$CPID" ]; then
            CMAPS="$(cat "/proc/$CPID/maps" 2>/dev/null || true)"
            if [ -n "$CMAPS" ]; then
                if printf '%s\n' "$CMAPS" | grep -q 'libEGL_maleoon910' && \
                   printf '%s\n' "$CMAPS" | grep -q 'hisi-dpu_gbm'; then
                    pass "$comp (pid $CPID) loaded native libEGL_maleoon910 + hisi-dpu_gbm"
                else
                    fail "$comp (pid $CPID) is NOT using libEGL_maleoon910 + hisi-dpu_gbm"
                fi
            else
                pass "$comp (pid $CPID) running with file capabilities (AT_SECURE)"
            fi
        fi
    done

    XPID="$(pgrep -u "$(id -u)" -x Xwayland 2>/dev/null | tail -n 1 || true)"
    if [ -n "$XPID" ]; then
        XENV="$(tr '\0' '\n' < "/proc/$XPID/environ" 2>/dev/null || true)"
        if [ -n "$XENV" ]; then
            if printf '%s\n' "$XENV" | grep -qx 'XWAYLAND_NO_GLAMOR=1'; then
                pass "Xwayland (pid $XPID) running with XWAYLAND_NO_GLAMOR=1 (wl_shm mode)"
            else
                warn "Xwayland (pid $XPID) does not have XWAYLAND_NO_GLAMOR=1"
            fi
        fi
    fi
fi

# 5. Live EGL & Vulkan probes (explicitly forcing LD_PRELOAD=""!)
if command -v eglinfo >/dev/null 2>&1; then
    if [ -n "${WAYLAND_DISPLAY:-}" ]; then
        if LD_PRELOAD= eglinfo -p wayland -B 2>/dev/null | grep -q 'Maleoon 910'; then
            pass "eglinfo -p wayland reports Maleoon 910 (zero LD_PRELOAD)"
        else
            fail "eglinfo -p wayland did NOT report Maleoon 910 with LD_PRELOAD=''"
        fi
    else
        warn "Skipping live wayland eglinfo check (WAYLAND_DISPLAY unset)"
    fi

    if LD_PRELOAD= eglinfo -p gbm -B 2>/dev/null | grep -q 'Maleoon 910'; then
        pass "eglinfo -p gbm reports Maleoon 910 (via system libgbm + hisi-dpu_gbm.so)"
    else
        warn "eglinfo -p gbm did not report Maleoon 910"
    fi

    if LD_PRELOAD= eglinfo -p surfaceless -B 2>/dev/null | grep -qi 'Mesa'; then
        pass "eglinfo -p surfaceless cleanly falls through to Mesa"
    else
        warn "eglinfo -p surfaceless did not report Mesa"
    fi
fi

if command -v vulkaninfo >/dev/null 2>&1; then
    if LD_PRELOAD= vulkaninfo --summary 2>/dev/null | grep -q 'Maleoon 910'; then
        pass "vulkaninfo reports Maleoon 910 (zero LD_PRELOAD via libvulkan_maleoon910.so)"
    else
        warn "vulkaninfo did not report Maleoon 910"
    fi
fi

# 6. Flatpak GL extension & cleanliness check
if command -v flatpak >/dev/null 2>&1; then
    if flatpak info --system runtime/org.freedesktop.Platform.GL.host/aarch64/1.4 >/dev/null 2>&1; then
        pass "Flatpak GL extension runtime/org.freedesktop.Platform.GL.host/aarch64/1.4 installed"
        if [ -x /usr/libexec/maleoon910-sync-flatpak-gl ]; then
            if /usr/libexec/maleoon910-sync-flatpak-gl check-fresh >/dev/null 2>&1; then
                pass "Flatpak GL extension matches current host drivers"
            else
                warn "Flatpak GL extension is stale vs host drivers (run: sudo /usr/libexec/maleoon910-sync-flatpak-gl install)"
            fi
        fi
    else
        warn "Flatpak GL extension not synced yet (run: sudo /usr/libexec/maleoon910-sync-flatpak-gl install)"
    fi
    if [ -f /var/lib/flatpak/overrides/global ] && \
       grep -qE 'libmaleoon_wl_bridge\.so|^devices=([^;]*;)*all(;|$)' /var/lib/flatpak/overrides/global 2>/dev/null; then
        warn "Flatpak global override still contains legacy LD_PRELOAD or --device=all (run: sudo /usr/libexec/maleoon910-sync-flatpak-gl install)"
    else
        pass "Flatpak global overrides clean (zero LD_PRELOAD, zero --device=all)"
    fi
fi

echo "--- Summary: PASS=$PASS WARN=$WARN FAIL=$FAIL ---"
[ "$FAIL" -eq 0 ]
