#!/usr/bin/env bash
set -euo pipefail
cd -- "$(dirname -- "$0")/.."
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
unset APPDIR LIBDIR BINDIR
export HOME="$tmp" PREFIX="$tmp/prefix" XDG_DATA_HOME="$tmp/data"
export WECHAT_DESKTOP="$tmp/wechat.desktop" WECHAT_REAL_BIN="$tmp/client app"
cat >"$WECHAT_DESKTOP" <<'DESKTOP'
[Desktop Entry]
Type=Application
Name=Test
Exec=/not-installed %U
DESKTOP
cat >"$WECHAT_REAL_BIN" <<'CLIENT'
#!/usr/bin/env bash
if [[ ${1:-} == --print-profile ]]; then printf '%s\n' "${FONTCONFIG_FILE:-}"; exit; fi
printf '%s\n' "$@"
CLIENT
chmod +x "$WECHAT_REAL_BIN"
desktop="$XDG_DATA_HOME/applications/wechat.desktop"
mkdir -p "$(dirname "$desktop")"
echo unrelated >"$desktop"
if ./install.sh 2>/dev/null; then exit 1; fi
grep -qx unrelated "$desktop"
rm "$desktop"
./install.sh
if ./install.sh --fontconfig "$tmp/missing" 2>/dev/null; then exit 1; fi
printf '%s\n' '<fontconfig><include>/etc/fonts/fonts.conf</include></fontconfig>' >"$tmp/test profile"
./install.sh --fontconfig "$tmp/test profile"
profile="$PREFIX/lib/wechat-wayland-screenshare/medium.conf"
cmp "$tmp/test profile" "$profile"
libdir=${profile%/*}
if [[ $(fc-match -f '%{family[0]}|%{color}' 'Noto Color Emoji') == 'Noto Color Emoji|True' ]]; then
    before=$(fc-match -f '%{file}' 'Noto Color Emoji')
    for run in 1 2; do
        ./install.sh --emoji-fallback --fontconfig "$tmp/test profile"
        [[ $("$PREFIX/bin/wechat" --print-profile) == "$libdir/emoji.conf" ]]
        [[ -L $libdir/wechat-emoji/color.ttf && $libdir/wechat-emoji/color.ttf -ef $before ]]
        [[ $(FONTCONFIG_FILE="$libdir/emoji.conf" fc-match -f '%{family[0]}' 'WeChat Color Emoji') == 'WeChat Color Emoji' ]]
        [[ -z $(FONTCONFIG_FILE="$libdir/emoji.conf" fc-list ':family=Noto Color Emoji') ]]
    done
    [[ $(fc-match -f '%{file}' 'Noto Color Emoji') == "$before" ]]
    unlink "$libdir/wechat-emoji/color.ttf"
    [[ $("$PREFIX/bin/wechat" --print-profile) == "$profile" ]]
    printf 'local file\n' >"$libdir/wechat-emoji/color.ttf"
    if ./install.sh --emoji-fallback 2>/dev/null; then exit 1; fi
    grep -qx 'local file' "$libdir/wechat-emoji/color.ttf"
    unlink "$libdir/wechat-emoji/color.ttf"
    ./install.sh --emoji-fallback
    [[ ! -e $profile ]]
    ./uninstall.sh
    [[ ! -e $libdir && -f $before ]]
else
    if ./install.sh --emoji-fallback; then exit 1; fi
    cmp "$tmp/test profile" "$profile"
fi
./install.sh
[[ ! -e $profile && ! -e $libdir/emoji.conf && ! -e $libdir/wechat-emoji ]]
launcher="$PREFIX/bin/wechat"
grep -Fq "$launcher" "$desktop"
[[ $(XDG_SESSION_TYPE=x11 "$launcher" "a b") == 'a b' ]]
[[ $(XDG_SESSION_TYPE=wayland DISPLAY=:0 "$launcher" "a b" c) == $'a b\nc' ]]
./uninstall.sh
./uninstall.sh
[[ ! -e $launcher && ! -e $desktop && -f $WECHAT_REAL_BIN ]]
