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
./install.sh
[[ ! -e $profile ]]
launcher="$PREFIX/bin/wechat"
grep -Fq "$launcher" "$desktop"
[[ $(XDG_SESSION_TYPE=x11 "$launcher" "a b") == 'a b' ]]
[[ $(XDG_SESSION_TYPE=wayland DISPLAY=:0 "$launcher" "a b" c) == $'a b\nc' ]]
./uninstall.sh
./uninstall.sh
[[ ! -e $launcher && ! -e $desktop && -f $WECHAT_REAL_BIN ]]
