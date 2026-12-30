if [ -e /dev/hvgr0 ]; then
    export KWIN_DRM_USE_MODIFIERS="${KWIN_DRM_USE_MODIFIERS:-0}"
    export QSG_RHI_BACKEND="${QSG_RHI_BACKEND:-opengl}"
    export XWAYLAND_NO_GLAMOR="${XWAYLAND_NO_GLAMOR:-1}"
    if [ ! -d /sys/module/charlotte_dpu_drm ]; then
        _maleoon_kmaj="$(uname -r 2>/dev/null | cut -d. -f1)"
        case "$_maleoon_kmaj" in
            ''|*[!0-9]*) ;;
            *)
                if [ "$_maleoon_kmaj" -lt 6 ]; then
                    export WLR_EGL_NO_MODIFIERS=1
                    export KYWC_EGL_NO_MODIFIERS=1
                fi
                ;;
        esac
        unset _maleoon_kmaj
    fi
fi
