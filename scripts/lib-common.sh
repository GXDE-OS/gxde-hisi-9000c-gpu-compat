# Shared shell helpers for maleoon910-wayland-compat.
# Sourced by repository scripts (install.sh, uninstall.sh, build-deb.sh,
# verify.sh, sync-flatpak-gl.sh) and installed to /usr/libexec/maleoon910-lib.sh.
# MIT License — maleoon910-wayland-compat

MALEOON_VERSION="2.0.0"

# Detect target distro library directory (for build / install).
maleoon_detect_target_libdir() {
    local target="${1:-}" explicit="${2:-}"
    target="${target%/}"
    if [ -n "$explicit" ]; then
        printf '%s\n' "${explicit%/}"
        return 0
    fi
    if [ -d "${target}/usr/lib/aarch64-linux-gnu/gbm" ] || [ -e "${target}/usr/lib/aarch64-linux-gnu/libgbm.so.1" ]; then
        printf '/usr/lib/aarch64-linux-gnu\n'
    elif [ -d "${target}/usr/lib64" ]; then
        printf '/usr/lib64\n'
    else
        printf '/usr/lib\n'
    fi
}

# Detect installed Maleoon library directory on the live host (for verify / sync).
maleoon_detect_installed_libdir() {
    local explicit="${1:-${MALEOON_LIBDIR:-}}"
    if [ -n "$explicit" ]; then
        printf '%s\n' "${explicit%/}"
        return 0
    fi
    local d
    for d in /usr/lib64 /usr/lib/aarch64-linux-gnu /usr/lib; do
        if [ -f "${d}/libEGL_maleoon910.so.0" ] || [ -f "${d}/maleoon910/libGFX_hisi.so.0.8.0" ]; then
            printf '%s\n' "$d"
            return 0
        fi
    done
    maleoon_detect_target_libdir "" ""
}

# Print "<full_version> <major> <minor>" for installed libkwin.so.X.Y.*, or return 1.
maleoon_detect_kwin_version() {
    local target="${1:-}" lib ver maj rest min
    target="${target%/}"
    for lib in \
        "${target}/usr/lib/aarch64-linux-gnu"/libkwin.so.[0-9]*.[0-9]* \
        "${target}/usr/lib64"/libkwin.so.[0-9]*.[0-9]* \
        "${target}/usr/lib"/libkwin.so.[0-9]*.[0-9]*; do
        if [ -f "$lib" ] && [ ! -L "$lib" ]; then
            ver="${lib##*libkwin.so.}"
            maj="${ver%%.*}"
            rest="${ver#*.}"
            min="${rest%%.*}"
            printf '%s %s %s\n' "$ver" "$maj" "$min"
            return 0
        fi
    done
    return 1
}

# Return 0 iff KWin <= 6.3 is installed under target (needs libmaleoon_kwin_drm_shim.so).
maleoon_kwin_needs_ams_shim() {
    local info maj min
    info="$(maleoon_detect_kwin_version "${1:-}" 2>/dev/null || true)"
    [ -n "$info" ] || return 1
    # shellcheck disable=SC2086
    set -- $info
    maj="${2:-}"
    min="${3:-}"
    [ "$maj" -eq 6 ] 2>/dev/null && [ "$min" -le 3 ] 2>/dev/null
}

# Return 0 iff a path is owned by another dpkg package (e.g. Kylin's hw-maleoon-910).
maleoon_dpkg_owned_by_other() {
    local path="$1" target="${2:-}" adm out=""
    target="${target%/}"
    adm="${target}/var/lib/dpkg"
    if command -v dpkg-query >/dev/null 2>&1 && [ -f "${adm}/status" ]; then
        if [ -n "$target" ]; then
            out="$(dpkg-query --admindir="$adm" -S "$path" 2>/dev/null || true)"
        else
            out="$(dpkg-query -S "$path" 2>/dev/null || true)"
        fi
    fi
    [ -n "$out" ] || return 1
    printf '%s\n' "$out" | awk -F: '{print $1}' | tr ',' '\n' | sed 's/^[[:space:]]*//;s/[[:space:]]*$//' \
        | grep -vqE '^(gxde-hisi-9000c-gpu-compat(:arm64)?|maleoon910-wayland-compat(:arm64)?|)$'
}

# Restore kwin_wayland cap_sys_nice+ep when no file capabilities are set.
maleoon_restore_kwin_cap() {
    local target="${1:-}" bin
    target="${target%/}"
    bin="${target}/usr/bin/kwin_wayland"
    if [ -x "$bin" ] && command -v setcap >/dev/null 2>&1; then
        if [ -z "$(getcap "$bin" 2>/dev/null || true)" ]; then
            setcap cap_sys_nice+ep "$bin" 2>/dev/null || true
        fi
    fi
}

# Configure KWin <= 6.3 AMS shim (or clean it & restore cap_sys_nice+ep on KWin >= 6.4).
maleoon_configure_kwin_ams() {
    local target="${1:-}" libdir="$2" bin
    target="${target%/}"
    bin="${target}/usr/bin/kwin_wayland"

    rm -f "${target}/etc/environment.d/91-kwin-hisi-drm-no-ams.conf" \
          "${target}/etc/systemd/user/plasma-kwin_wayland.service.d/11-maleoon910-no-ams.conf"

    if maleoon_kwin_needs_ams_shim "$target"; then
        mkdir -p "${target}/etc/systemd/user/plasma-kwin_wayland.service.d"
        cat > "${target}/etc/systemd/user/plasma-kwin_wayland.service.d/11-maleoon910-ams.conf" <<CONF
[Service]
# KWin <= 6.3 only: preload the tiny DRM capability shim for vendor 5.10
# hisi-dpu AMS support (self-stripped from LD_PRELOAD inside kwin_wayland).
Environment="LD_PRELOAD=${libdir}/maleoon910-gles/libmaleoon_kwin_drm_shim.so"
CONF
        if [ -x "$bin" ] && command -v setcap >/dev/null 2>&1; then
            setcap -r "$bin" 2>/dev/null || true
        fi
        return 0
    else
        rm -f "${target}/etc/systemd/user/plasma-kwin_wayland.service.d/11-maleoon910-ams.conf"
        rmdir "${target}/etc/systemd/user/plasma-kwin_wayland.service.d" 2>/dev/null || true
        maleoon_restore_kwin_cap "$target"
        return 1
    fi
}

# On uninstall/remove with KWin <= 6.3, preserve KWIN_DRM_NO_AMS=1 fallback so stock Mesa boots.
maleoon_write_kwin_no_ams_fallback() {
    local target="${1:-}" note="${2:---purge}"
    target="${target%/}"
    if maleoon_kwin_needs_ams_shim "$target"; then
        mkdir -p "${target}/etc/environment.d"
        cat > "${target}/etc/environment.d/91-kwin-hisi-drm-no-ams.conf" <<CONF
# Preserved on uninstall for KWin <= 6.3 on Kirin 9000C (hisi-dpu) so stock Mesa
# KDE Wayland still boots without libmaleoon_kwin_drm_shim.so (${note} removes it).
KWIN_DRM_NO_AMS=1
CONF
        return 0
    fi
    return 1
}

# Remove obsolete paths from earlier v1.x LD_PRELOAD layouts on upgrade/install.
maleoon_cleanup_legacy_paths() {
    local target="${1:-}" libdir="${2:-}"
    target="${target%/}"
    if [ -n "$libdir" ]; then
        rm -f "${target}${libdir}/maleoon910-gles/libEGL.so.1" \
              "${target}${libdir}/maleoon910-gles/libGLESv2.so.2" \
              "${target}${libdir}/maleoon910-gles/libgbm.so.1" \
              "${target}${libdir}/maleoon910-gles/libwayland-egl.so.1" \
              "${target}${libdir}/maleoon910-gles/libmaleoon_wl_shim.so" \
              "${target}${libdir}/maleoon910-gles/libmaleoon_wl_bridge.so"
        rm -rf "${target}${libdir}/maleoon910-gles/src"
    fi
    rm -f "${target}/usr/libexec/maleoon910-plasma-keyboard" \
          "${target}/usr/libexec/maleoon910-bin/plasma-keyboard" \
          "${target}/usr/libexec/maleoon910-kwin-ams/kwin_wayland" \
          "${target}/etc/xdg/plasma-workspace/env/90-maleoon910.sh" \
          "${target}/etc/xdg/plasma-workspace/shutdown/90-maleoon910-cleanup.sh" \
          "${target}/etc/systemd/user/plasma-kwin_wayland.service.d/10-maleoon910.conf" \
          "${target}/etc/systemd/user/plasma-login-kwin_wayland.service.d/10-maleoon910.conf" \
          "${target}/etc/systemd/user/plasma-login.service.d/10-maleoon910.conf" \
          "${target}/etc/systemd/user/plasma-wallpaper.service.d/10-maleoon910.conf"
    rmdir "${target}/usr/libexec/maleoon910-kwin-ams" \
          "${target}/usr/libexec/maleoon910-bin" \
          "${target}/etc/systemd/user/plasma-login-kwin_wayland.service.d" \
          "${target}/etc/systemd/user/plasma-login.service.d" \
          "${target}/etc/systemd/user/plasma-wallpaper.service.d" 2>/dev/null || true
}

# Rewrite /usr/lib64 placeholder in installed config files for multiarch LIBDIR.
maleoon_rewrite_libdir_configs() {
    local root="${1:-}" libdir="$2" cfg
    root="${root%/}"
    [ "$libdir" != "/usr/lib64" ] || return 0
    for cfg in \
        "${root}/etc/ld.so.conf.d/99-maleoon910.conf"; do
        [ -f "$cfg" ] && sed -i "s|/usr/lib64|${libdir}|g" "$cfg"
    done
}

# Pre-flight completeness check for repository config/script files before build/install.
maleoon_check_repo_files() {
    local repo_dir="$1" req
    for req in \
        config/glvnd/egl_vendor.d/10_maleoon910.json \
        config/environment.d/90-kwin-hisi-drm.conf \
        config/ld.so.conf.d/99-maleoon910.conf \
        config/profile.d/kwin-hisi-drm.sh \
        config/systemd-system/maleoon910-flatpak-gl.service \
        config/udev/rules.d/99-hvgr-maleoon.rules \
        config/vulkan/icd.d/maleoon_vulkan.json \
        scripts/lib-common.sh \
        scripts/maleoon910-run.sh \
        scripts/verify.sh \
        scripts/sync-flatpak-gl.sh; do
        if [ ! -f "${repo_dir}/${req}" ]; then
            echo "错误: 仓库缺少必需文件 ${req}" >&2
            exit 1
        fi
    done
}
