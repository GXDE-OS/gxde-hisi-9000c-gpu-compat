#!/bin/sh
# Optional convenience helper for launching Qt6/Wayland apps on Maleoon 910.
# As of v2.0.0, zero LD_PRELOAD is required on any Wayland compositor
# (KDE Plasma, GNOME, Sway, Hyprland, Labwc) or inside Flatpak.
# MIT License — maleoon910-wayland-compat
if [ "$#" -eq 0 ]; then
    echo "用法: $(basename "$0") <command> [args...]" >&2
    exit 1
fi
if [ -e /dev/hvgr0 ]; then
    export QSG_RHI_BACKEND="${QSG_RHI_BACKEND:-opengl}"
fi
exec "$@"
