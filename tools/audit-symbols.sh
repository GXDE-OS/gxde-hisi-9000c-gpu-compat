#!/bin/bash
# audit-symbols.sh — 找出“链接了 libgbm/libEGL，但符号在 hisi 栈里没有”的
# 二进制。就是 README 维护注意事项里那条手工审计的自动化版本。
#
# 背景：会话级 LD_LIBRARY_PATH 把 libgbm.so.1 / libEGL.so.1 指向
# libGFX_hisi，会话里的程序如果链接了 hisi 没导出的 gbm_*/egl* 符号，
# 又带 BIND_NOW，就会在 ld.so 阶段直接 “undefined symbol” 退出。
#
# 用法:
#   tools/audit-symbols.sh                 # 扫默认路径
#   tools/audit-symbols.sh /usr/bin /usr/libexec
#   SHIM=/path/libhisi_gbm_shim.so tools/audit-symbols.sh
#
# 退出码 1 表示发现缺口（可直接用于 CI）。
set -u

DRIVER=${DRIVER:-}
SHIM=${SHIM:-/usr/lib/gxde-hisi-9000c-gpu-compat/libhisi_gbm_shim.so}
if [ $# -gt 0 ]; then
    SCAN_PATHS=("$@")
else
    SCAN_PATHS=(/usr/bin /usr/libexec /usr/lib/aarch64-linux-gnu)
fi

have() { command -v "$1" >/dev/null 2>&1; }
have readelf || { echo "audit: need readelf (binutils)" >&2; exit 2; }
have nm || { echo "audit: need nm (binutils)" >&2; exit 2; }

if [ -z "$DRIVER" ]; then
    for cand in /usr/lib/aarch64-linux-gnu/libGFX_hisi.so.0.8.0 \
                /usr/lib64/maleoon910/libGFX_hisi.so.0.8.0; do
        [ -f "$cand" ] && DRIVER=$cand && break
    done
fi
if [ -z "$DRIVER" ] || [ ! -f "$DRIVER" ]; then
    echo "audit: libGFX_hisi.so.0.8.0 not found (set DRIVER=...)" >&2
    exit 2
fi

tmp=$(mktemp -d "${TMPDIR:-/tmp}/hisi-audit.XXXXXX")
trap 'rm -rf "$tmp"' EXIT HUP INT TERM

# 驱动 + shim 的导出符号并集
nm -D --defined-only "$DRIVER" 2>/dev/null | awk '{print $3}' > "$tmp/exports"
if [ -f "$SHIM" ]; then
    nm -D --defined-only "$SHIM" 2>/dev/null | awk '{print $3}' >> "$tmp/exports"
else
    echo "audit: WARN shim not found ($SHIM), auditing driver exports only" >&2
fi
sed 's/@.*//' "$tmp/exports" | sort -u > "$tmp/exports.clean"

missing_total=0
scanned=0
files=0

for path in "${SCAN_PATHS[@]}"; do
    [ -e "$path" ] || continue
    while IFS= read -r -d '' f; do
        # 跳过驱动/shim 自身
        [ "$f" = "$DRIVER" ] && continue
        [ "$f" = "$SHIM" ] && continue
        readelf -h "$f" >/dev/null 2>&1 || continue
        files=$((files + 1))
        if ! readelf -d "$f" 2>/dev/null | grep -qE \
                'NEEDED.*(libgbm\.so|libEGL\.so|libwayland-egl\.so)'; then
            continue
        fi
        scanned=$((scanned + 1))
        readelf -Ws "$f" 2>/dev/null | awk '
            $7 == "UND" && $5 != "WEAK" {
                name = $8
                sub(/@.*/, "", name)
                if (name ~ /^(gbm_|egl|wl_proxy_ref$|wl_proxy_unref$|wl_proxy_get_refcount$)/)
                    print name
            }' | sort -u > "$tmp/undef"
        while IFS= read -r sym; do
            [ -n "$sym" ] || continue
            if ! grep -qx "$sym" "$tmp/exports.clean"; then
                printf 'MISSING %s: %s\n' "$f" "$sym"
                missing_total=$((missing_total + 1))
            fi
        done < "$tmp/undef"
    done < <(find "$path" -maxdepth 1 -type f -print0 2>/dev/null)
done

echo
echo "audit: scanned $scanned of $files ELF files"
echo "audit: $missing_total missing symbol(s)"
[ "$missing_total" -eq 0 ] || exit 1
exit 0
