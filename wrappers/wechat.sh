#!/usr/bin/env bash
# Wayland VoIP Screen-Share Wrapper for WeChat Linux 4.x (xwechat)

HOOK_SO="@HOOK_SO_PATH@"
if [ -f "$HOOK_SO" ]; then
    export LD_PRELOAD="${HOOK_SO}${LD_PRELOAD:+:$LD_PRELOAD}"
fi

exec "@WECHAT_REAL_BIN@" "$@"
