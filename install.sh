#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
set -euo pipefail
profile=
if [[ ${1:-} == --fontconfig && $# == 2 ]]; then
    profile=$(realpath -e -- "$2")
fi
cd -- "$(dirname -- "$0")"

prefix=${PREFIX:-"$HOME/.local"}
bindir=${BINDIR:-"$prefix/bin"}
libdir=${LIBDIR:-"$prefix/lib"}/wechat-wayland-screenshare
appdir=${APPDIR:-"${XDG_DATA_HOME:-$prefix/share}/applications"}
launcher=$bindir/wechat
desktop=$appdir/wechat.desktop
marker='# Installed by wechat-wayland-screenshare'
managed=("$launcher" "$desktop")
managed+=("$bindir/wechat-share-bridge")
for path in "${managed[@]}" "$libdir/.owner"; do
    if [[ -L "$path" ]] || { [[ -e "$path" ]] && ! grep -Fqx "$marker" "$path"; }; then
        echo "Refusing to replace unmanaged file: $path" >&2
        exit 1
    fi
done
if [[ -L "$libdir" || ( -e "$libdir" && ! -f "$libdir/.owner" ) ]]; then
    echo "Refusing to modify unmanaged directory: $libdir" >&2
    exit 1
fi

if [[ ${1:-} == --remove ]]; then
    rm -f -- "${managed[@]}"
    if [[ -d "$libdir" ]]; then
        rm -f -- "$libdir/libwechat_share_hook.so" "$libdir/wechat-share-bridge" "$libdir/medium.conf" "$libdir/.owner"
        rmdir -- "$libdir"
    fi
    exit 0
fi
wechat_bin=${WECHAT_REAL_BIN:-/opt/wechat/wechat}
if [[ ! -x "$wechat_bin" || ! -f "$wechat_bin" || "$wechat_bin" -ef "$launcher" ]]; then
    echo "Set WECHAT_REAL_BIN to the application executable." >&2
    exit 1
fi
# The dynamic loader treats both whitespace and colons as separators.
if [[ "$libdir" =~ [[:space:]:] ]]; then
    echo "Use a LIBDIR without spaces or colons for LD_PRELOAD." >&2
    exit 1
fi
for path in "$launcher" "$desktop" "$libdir" "$wechat_bin"; do
    if [[ "$path" != /* || "$path" =~ [[:cntrl:]] ]]; then
        echo "Expected an absolute path: $path" >&2
        exit 1
    fi
done
case ${1:-} in
    --medium)
        [[ $# == 1 ]] || exit 2
        profile=$PWD/examples/medium.conf
        if [[ $(FONTCONFIG_FILE="$profile" fc-match -f '%{family[0]} %{style[0]}' 'Noto Sans CJK SC') != 'Noto Sans CJK SC Medium' ]]; then
            echo 'Install Noto Sans CJK SC Medium or omit --medium.' >&2
            exit 1
        fi ;;
    --fontconfig)
        if [[ -z ${profile:-} || ! -f $profile || ! -r $profile ]]; then
            echo 'Expected a readable fontconfig file.' >&2
            exit 1
        fi
        FONTCONFIG_FILE="$profile" fc-match sans-serif >/dev/null ;;
    '') ;;
    *) echo 'Usage: ./install.sh [--medium | --fontconfig FILE]' >&2; exit 1 ;;
esac
make all
stage=$(mktemp -d)
trap 'rm -rf -- "$stage"' EXIT
write_launcher() {
    printf '%s\n' '#!/usr/bin/env bash' "$marker" 'set -eu'
    printf 'libdir=%q\n' "$libdir"
}
{
    write_launcher
    printf 'app=%q\n' "$wechat_bin"
    cat <<'LAUNCH'
if [[ -r "$libdir/medium.conf" ]]; then
    export FONTCONFIG_FILE="$libdir/medium.conf"
fi
if [[ ${XDG_SESSION_TYPE:-} == wayland && -n ${DISPLAY:-} ]]; then
    export WECHAT_SAVED_PRELOAD="${LD_PRELOAD:-}"
    export LD_PRELOAD="$libdir/libwechat_share_hook.so${LD_PRELOAD:+:$LD_PRELOAD}"
fi
exec "$app" "$@"
LAUNCH
} >"$stage/wechat"

# Keep the vendor's localized names, actions and icon. Only redirect the main Exec.
vendor=${WECHAT_DESKTOP:-/usr/share/applications/wechat.desktop}
if [[ ! -f "$vendor" ]]; then
    echo "Set WECHAT_DESKTOP to the package's .desktop file." >&2
    exit 1
fi
cp "$vendor" "$stage/wechat.desktop"
chmod u+w "$stage/wechat.desktop"
desktop-file-edit --set-key=Exec --set-value="\"${launcher//%/%%}\" %U" "$stage/wechat.desktop"
printf '\n%s\n' "$marker" >>"$stage/wechat.desktop"
desktop-file-validate "$stage/wechat.desktop"

mkdir -p "$libdir" "$bindir" "$appdir"
echo "$marker" >"$libdir/.owner"
install -m755 build/libwechat_share_hook.so "$libdir/"
install -m755 build/wechat-share-bridge "$libdir/"
if [[ -n ${profile:-} ]]; then
    install -m644 "$profile" "$libdir/medium.conf"
else
    rm -f "$libdir/medium.conf"
fi
{
    write_launcher
        cat <<'LAUNCH'
exec "$libdir/wechat-share-bridge" "$@"
LAUNCH
} >"$stage/wechat-share-bridge"
install -m755 "$stage/wechat-share-bridge" "$bindir/"
install -m755 "$stage/wechat" "$launcher"
install -m644 "$stage/wechat.desktop" "$desktop"
printf 'Installed %s. Quit the running client before relaunching.\n' "$launcher"
