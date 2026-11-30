#!/usr/bin/env bash
# uninstall.sh — Cleanly remove wechat-wayland-screenshare
# SPDX-License-Identifier: MIT

set -euo pipefail

PREFIX="${PREFIX:-/usr/local}"
if [ -d /usr/lib64 ] && [ ! -L /usr/lib64 ]; then
    LIBDIR="${LIBDIR:-$PREFIX/lib64}"
else
    LIBDIR="${LIBDIR:-$PREFIX/lib}"
fi
BINDIR="${BINDIR:-$PREFIX/bin}"
APPDIR="${APPDIR:-$PREFIX/share/applications}"
WECHAT_REAL_BIN="${WECHAT_REAL_BIN:-/opt/wechat/wechat}"

echo "==> 正在卸载 wechat-wayland-screenshare..."
pkill -f "$BINDIR/wechat-share-bridge" 2>/dev/null || true
rm -f "${XDG_RUNTIME_DIR:-/run/user/$(id -u)}/wechat-share-bridge."* 2>/dev/null || true

sudo rm -f \
    "$LIBDIR/libwechat_share_hook.so" \
    "$BINDIR/wechat-share-bridge" \
    "$BINDIR/wechat" \
    "$APPDIR/wechat.desktop"

if [ -x "$WECHAT_REAL_BIN" ] && [ -L /usr/bin/wechat ]; then
    sudo ln -sf "$WECHAT_REAL_BIN" /usr/bin/wechat
fi

sudo update-desktop-database "$APPDIR" /usr/share/applications 2>/dev/null || true
command -v kbuildsycoca6 >/dev/null 2>&1 && kbuildsycoca6 --noincremental >/dev/null 2>&1 || true

echo "==> 卸载完成！重启微信后恢复原始状态。"
