#!/usr/bin/env bash
# Sync host Maleoon 910 GLVND/GBM/Vulkan drivers into the standard Flatpak GL
# extension runtime/org.freedesktop.Platform.GL.host/aarch64/1.4.
# As of v2.0.0, zero LD_PRELOAD or --device=all overrides are required!
# MIT License — maleoon910-wayland-compat
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
if [ -f /usr/libexec/maleoon910-lib.sh ]; then
    # shellcheck source=/usr/libexec/maleoon910-lib.sh
    source /usr/libexec/maleoon910-lib.sh
elif [ -f "${SCRIPT_DIR}/lib-common.sh" ]; then
    # shellcheck source=scripts/lib-common.sh
    source "${SCRIPT_DIR}/lib-common.sh"
fi

EXT_ID="org.freedesktop.Platform.GL.host"
EXT_BRANCH="1.4"
ARCH="aarch64"
EXT_REF="runtime/${EXT_ID}/${ARCH}/${EXT_BRANCH}"
LEGACY_BRIDGE_PATH="/usr/lib/aarch64-linux-gnu/GL/host/lib/libmaleoon_wl_bridge.so"
STATE_DIR="${MALEOON_STATE_DIR:-/var/lib/maleoon910-wayland-compat}"
STAMP_FILE="${STATE_DIR}/flatpak-gl.stamp"
FP_SYS_DIR="${FLATPAK_SYSTEM_DIR:-/var/lib/flatpak}"
SCHEMA_VERSION="2.0.0"

ACTION="install"
FORCE=0
RPM_HOOK=0
ENABLE_DEVICE_ALL=0
LIBDIR_ARG="${MALEOON_LIBDIR:-}"
APP_IDS=()
WORK_DIR=""

cleanup_work() {
    if [ -n "$WORK_DIR" ]; then
        rm -rf "$WORK_DIR"
    fi
}
trap cleanup_work EXIT

usage() {
    cat <<EOF
用法: $(basename "$0") [install|uninstall|status|check-fresh] [选项]
  install               将宿主机 Maleoon 910 驱动同步为 Flatpak 扩展 ${EXT_REF}（默认动作）
  uninstall             卸载 ${EXT_REF} 并清理遗留的系统级 Flatpak override
  status                查看当前 Flatpak GL 扩展、指纹同步状态与 override 配置
  check-fresh           静默校验宿主机驱动指纹与已同步标记是否一致（0=最新，1=过期或未同步）
选项:
  --libdir <dir>        指定宿主机库目录（默认自动探测 /usr/lib64 或 /usr/lib/aarch64-linux-gnu）
  --force               忽略版本指纹与 chroot 检测，强制重新同步
  --device-all          额外写入 --device=all（默认不再需要，已通过 /dev/dri/hvgr0 硬链接配合标准 --device=dri 透传）
  --no-device-all       显式关闭 --device=all（默认行为）
  --app <app-id>        仅清理指定 Flatpak 应用的遗留 override
  --rpm-hook            供 RPM/DEB/systemd 钩子调用（离线/未装 flatpak 时安全跳过并返回 0）
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        install|sync) ACTION="install"; shift ;;
        uninstall|remove) ACTION="uninstall"; shift ;;
        status) ACTION="status"; shift ;;
        check-fresh) ACTION="check-fresh"; shift ;;
        --libdir) LIBDIR_ARG="$2"; shift 2 ;;
        --force) FORCE=1; shift ;;
        --device-all) ENABLE_DEVICE_ALL=1; shift ;;
        --no-device-all|--no-global-override) ENABLE_DEVICE_ALL=0; shift ;;
        --app) APP_IDS+=("$2"); shift 2 ;;
        --rpm-hook) RPM_HOOK=1; shift ;;
        -h|--help) usage; exit 0 ;;
        *) echo "未知参数: $1" >&2; usage >&2; exit 1 ;;
    esac
done

if declare -F maleoon_detect_installed_libdir >/dev/null 2>&1; then
    LIBDIR="$(maleoon_detect_installed_libdir "$LIBDIR_ARG")"
else
    LIBDIR="${LIBDIR_ARG:-/usr/lib64}"
fi

is_offline_or_chroot() {
    if [ ! -r /proc/sys/kernel/random/boot_id ] || [ ! -e /dev/zero ]; then
        return 0
    fi
    if [ -r /proc/1/root ]; then
        local root_id init_root_id
        root_id="$(stat -L -c '%d:%i' / 2>/dev/null || true)"
        init_root_id="$(stat -L -c '%d:%i' /proc/1/root 2>/dev/null || true)"
        if [ -n "$root_id" ] && [ -n "$init_root_id" ] && [ "$root_id" != "$init_root_id" ]; then
            return 0
        fi
    fi
    return 1
}

compute_fingerprint() {
    {
        printf 'schema=%s libdir=%s\n' "$SCHEMA_VERSION" "$LIBDIR"
        sha256sum \
            "${LIBDIR}/libEGL_maleoon910.so.0" \
            "${LIBDIR}/gbm/hisi-dpu_gbm.so" \
            "${LIBDIR}/maleoon910/libm_drm.so" \
            "${LIBDIR}/maleoon910/libmaleoon_wl_cli.so.0" \
            "${LIBDIR}/maleoon910/libvulkan_maleoon910.so" \
            "${LIBDIR}/maleoon910/libGFX_hisi.so.0.8.0" \
            "${LIBDIR}/maleoon910/libhvgr.so"
    } | sha256sum | awk '{print $1}'
}

cleanup_override_file() {
    local ov="$1"
    [ -f "$ov" ] || return 0

    local tmp
    tmp="$(mktemp)"
    awk -v bridge="$LEGACY_BRIDGE_PATH" '
        /^\[/ {
            if (sec != "" && buf != "") {
                printf "%s\n%s", sec, buf
            }
            sec = $0
            buf = ""
            next
        }
        $0 == ("LD_PRELOAD=" bridge) { next }
        /^devices=/ {
            val = substr($0, 9)
            n = split(val, parts, ";")
            out = ""
            for (i = 1; i <= n; i++) {
                if (parts[i] != "" && parts[i] != "all") {
                    out = out parts[i] ";"
                }
            }
            if (out != "") {
                buf = buf "devices=" out "\n"
            }
            next
        }
        /^[[:space:]]*$/ { next }
        { buf = buf $0 "\n" }
        END {
            if (sec != "" && buf != "") {
                printf "%s\n%s", sec, buf
            }
        }
    ' "$ov" > "$tmp"

    if [ -s "$tmp" ]; then
        mv "$tmp" "$ov"
        chmod 644 "$ov"
    else
        rm -f "$tmp" "$ov"
    fi
}

do_check_fresh() {
    [ -f "$STAMP_FILE" ] || exit 1
    local cur
    cur="$(compute_fingerprint 2>/dev/null || true)"
    [ -n "$cur" ] && [ "$(cat "$STAMP_FILE" 2>/dev/null || true)" = "$cur" ]
}

do_status() {
    echo "宿主机库目录 (LIBDIR): ${LIBDIR}"
    if ! command -v flatpak >/dev/null 2>&1; then
        echo "flatpak: 未安装"
        exit 0
    fi
    if flatpak info --system "$EXT_REF" >/dev/null 2>&1; then
        echo "Flatpak GL 扩展: 已安装 (${EXT_REF})"
    else
        echo "Flatpak GL 扩展: 未安装 (${EXT_REF})"
    fi
    if [ -f "$STAMP_FILE" ]; then
        local saved cur
        saved="$(cat "$STAMP_FILE" 2>/dev/null || true)"
        cur="$(compute_fingerprint 2>/dev/null || true)"
        if [ -n "$cur" ] && [ "$saved" = "$cur" ]; then
            echo "同步标记: ${saved} (最新)"
        else
            echo "同步标记: ${saved} (已过期，需重新同步)"
        fi
    else
        echo "同步标记: 未生成"
    fi
    if [ -f "${FP_SYS_DIR}/overrides/global" ]; then
        echo "--- ${FP_SYS_DIR}/overrides/global ---"
        cat "${FP_SYS_DIR}/overrides/global"
    else
        echo "系统级全局 Flatpak override: 无（v2.0+ 零 override）"
    fi
}

do_uninstall() {
    if [ "$(id -u)" -ne 0 ]; then
        echo "错误: 需要 root 权限运行卸载同步" >&2
        exit 1
    fi

    if [ "${#APP_IDS[@]}" -gt 0 ]; then
        local app
        for app in "${APP_IDS[@]}"; do
            cleanup_override_file "${FP_SYS_DIR}/overrides/${app}"
            echo "[maleoon910] 已清理应用级 Flatpak override: ${app}"
        done
        exit 0
    fi

    rm -f "$STAMP_FILE"
    cleanup_override_file "${FP_SYS_DIR}/overrides/global"

    if ! command -v flatpak >/dev/null 2>&1; then
        exit 0
    fi
    if [ "$FORCE" -eq 0 ] && is_offline_or_chroot; then
        echo "[maleoon910] 检测到离线/chroot 环境，已清理状态标记与 override（跳过 flatpak uninstall）。"
        exit 0
    fi
    if flatpak info --system "$EXT_REF" >/dev/null 2>&1; then
        flatpak uninstall --system -y --noninteractive "$EXT_REF" || true
    fi
}

do_install() {
    if [ "$(id -u)" -ne 0 ]; then
        echo "错误: 需要 root 权限运行同步" >&2
        exit 1
    fi

    if ! command -v flatpak >/dev/null 2>&1; then
        if [ "$RPM_HOOK" -eq 1 ]; then
            echo "[maleoon910] 未安装 flatpak，跳过 Flatpak GL 扩展同步（后续安装 flatpak 时将自动触发）。"
            exit 0
        fi
        echo "错误: 未安装 flatpak。" >&2
        exit 1
    fi

    if [ "$FORCE" -eq 0 ] && is_offline_or_chroot; then
        if [ "$RPM_HOOK" -eq 1 ]; then
            if [ -f "$STAMP_FILE" ] && [ "$(cat "$STAMP_FILE" 2>/dev/null || true)" = "$(compute_fingerprint 2>/dev/null || true)" ]; then
                echo "[maleoon910] 离线/chroot 环境中 Flatpak GL 扩展指纹未变化，保持现有同步状态。"
                exit 0
            fi
            rm -f "$STAMP_FILE"
            echo "[maleoon910] 检测到离线/chroot 安装环境，Flatpak GL 扩展将在首次开机进入系统后由 maleoon910-flatpak-gl.service 自动同步。"
            exit 0
        fi
        echo "错误: 检测到离线/chroot 环境；如确需强制执行请追加 --force。" >&2
        exit 1
    fi

    local req
    for req in \
        "${LIBDIR}/libEGL_maleoon910.so.0" \
        "${LIBDIR}/gbm/hisi-dpu_gbm.so" \
        "${LIBDIR}/maleoon910/libm_drm.so" \
        "${LIBDIR}/maleoon910/libmaleoon_wl_cli.so.0" \
        "${LIBDIR}/maleoon910/libvulkan_maleoon910.so" \
        "${LIBDIR}/maleoon910/libGFX_hisi.so.0.8.0" \
        "${LIBDIR}/maleoon910/libhvgr.so"; do
        if [ ! -f "$req" ]; then
            echo "错误: 缺少宿主机驱动文件 $req" >&2
            exit 1
        fi
    done

    local fp need_ext=1
    fp="$(compute_fingerprint)"
    if [ "$FORCE" -eq 0 ] && [ -f "$STAMP_FILE" ] && [ "$(cat "$STAMP_FILE" 2>/dev/null || true)" = "$fp" ]; then
        if flatpak info --system "$EXT_REF" >/dev/null 2>&1; then
            need_ext=0
        fi
    fi

    if [ "$need_ext" -eq 1 ]; then
        local ext_dir repo_dir bundle
        WORK_DIR="$(mktemp -d /tmp/maleoon910-flatpak-gl.XXXXXX)"
        ext_dir="${WORK_DIR}/ext"
        repo_dir="${WORK_DIR}/repo"
        bundle="${WORK_DIR}/maleoon910-gl-host.flatpak"

        mkdir -p \
            "${ext_dir}/files/lib/gbm" \
            "${ext_dir}/files/glvnd/egl_vendor.d" \
            "${ext_dir}/files/vulkan/icd.d" \
            "${repo_dir}"

        cat > "${ext_dir}/metadata" <<EOF
[Runtime]
name=${EXT_ID}
runtime=org.freedesktop.Platform/${ARCH}/${EXT_BRANCH}
sdk=org.freedesktop.Sdk/${ARCH}/${EXT_BRANCH}

[ExtensionOf]
ref=runtime/org.freedesktop.Platform/${ARCH}/${EXT_BRANCH}
EOF

        # Copies patched libGFX_hisi.so.0.8.0, libhvgr.so, libm_drm.so,
        # libmaleoon_wl_cli.so.0, libvulkan_maleoon910.so, compiler & secshared
        cp -a "${LIBDIR}/maleoon910/." "${ext_dir}/files/lib/"
        if [ ! -e "${ext_dir}/files/lib/libGFX_hisi.so.0" ]; then
            ln -s libGFX_hisi.so.0.8.0 "${ext_dir}/files/lib/libGFX_hisi.so.0"
        fi
        install -Dm755 "${LIBDIR}/libEGL_maleoon910.so.0" "${ext_dir}/files/lib/libEGL_maleoon910.so.0"
        install -Dm755 "${LIBDIR}/gbm/hisi-dpu_gbm.so" "${ext_dir}/files/lib/gbm/hisi-dpu_gbm.so"

        cat > "${ext_dir}/files/glvnd/egl_vendor.d/10_maleoon910.json" <<'EOF'
{
    "file_format_version" : "1.0.0",
    "ICD" : {
        "library_path" : "libEGL_maleoon910.so.0"
    }
}
EOF

        cat > "${ext_dir}/files/vulkan/icd.d/maleoon_vulkan.json" <<'EOF'
{
    "file_format_version" : "1.0.0",
    "ICD" : {
        "library_path" : "/usr/lib/aarch64-linux-gnu/GL/host/lib/libvulkan_maleoon910.so",
        "api_version" : "1.2.131"
    }
}
EOF

        echo "[maleoon910] 正在生成并安装标准 Flatpak GL 扩展 ${EXT_REF} (零 LD_PRELOAD)..."
        flatpak build-export --runtime --arch="${ARCH}" --no-update-summary \
            "${repo_dir}" "${ext_dir}" "${EXT_BRANCH}" >/dev/null
        flatpak build-bundle --runtime --arch="${ARCH}" \
            "${repo_dir}" "${bundle}" "${EXT_ID}" "${EXT_BRANCH}" >/dev/null

        if flatpak info --system "${EXT_REF}" >/dev/null 2>&1; then
            flatpak install --system -y --noninteractive --reinstall "${bundle}"
        else
            flatpak install --system -y --noninteractive "${bundle}"
        fi

        mkdir -p "$STATE_DIR"
        printf '%s\n' "$fp" > "$STAMP_FILE"
    fi

    if [ -e /dev/hvgr0 ] && [ ! -e /dev/dri/hvgr0 ]; then
        mkdir -p /dev/dri 2>/dev/null || true
        ln -f /dev/hvgr0 /dev/dri/hvgr0 2>/dev/null || true
    fi

    # Strip legacy v1.x LD_PRELOAD and --device=all overrides automatically!
    cleanup_override_file "${FP_SYS_DIR}/overrides/global"
    if [ "${#APP_IDS[@]}" -gt 0 ]; then
        local app
        for app in "${APP_IDS[@]}"; do
            cleanup_override_file "${FP_SYS_DIR}/overrides/${app}"
        done
    fi
    if [ "$ENABLE_DEVICE_ALL" -eq 1 ]; then
        flatpak override --system --device=all
    fi

    if [ "$need_ext" -eq 0 ]; then
        echo "[maleoon910] Flatpak GL 扩展 ${EXT_REF} 已是最新（零 override）。"
    else
        echo "[maleoon910] Flatpak GL 扩展 ${EXT_REF} 同步完成（零 LD_PRELOAD，零全局 override）。"
    fi
}

case "$ACTION" in
    install) do_install ;;
    uninstall) do_uninstall ;;
    status) do_status ;;
    check-fresh) do_check_fresh ;;
esac
