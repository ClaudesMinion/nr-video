#!/bin/bash
# Installs NR Video for this user. No root. --remove takes it out again (settings in ~/.config/nr-video stay).
set -eu
: "${HOME:?}"
SRC="$(cd "$(dirname "$0")/.." && pwd)"
ID=nmppoanodaepbokehaagfpggckimfplh
DIR="$HOME/.local/lib/nr-video"; APPS="$HOME/.local/share/applications"; ICONS="$HOME/.local/share/icons/hicolor/scalable/apps"
HOSTS=("$HOME/.config/google-chrome" "$HOME/.config/chromium" "$HOME/.config/BraveSoftware/Brave-Browser" "$HOME/.config/microsoft-edge" "$HOME/.config/vivaldi")
if [ "${1:-}" = --remove ]; then
    rm -f -- "${APPS:?}/nr-video.desktop" "${APPS:?}/nr-video-engine.desktop" "${ICONS:?}/nr-video.svg" "${HOME:?}/.local/bin/nr-video"
    for h in "${HOSTS[@]}"; do rm -f -- "${h:?}/NativeMessagingHosts/org.nrvideo.host.json"; done
    for f in nr-video nr-video-engine nr-video-host libamdnr_vk.so.0 layer/libnrv-catch.so layer/nrv-catch.json extension/manifest.json extension/background.js extension/content.js; do rm -f -- "${DIR:?}/${f:?}"; done
    rmdir "$DIR/layer" "$DIR/extension" "$DIR" 2>/dev/null || true
    kbuildsycoca6 >/dev/null 2>&1 || true
    echo "NR Video is removed. Take the helper out of the browser on its extensions page."
    exit
fi
cmake -S "$SRC" -B "$SRC/build" -G Ninja >/dev/null
ninja -C "$SRC/build" nr-video nr-video-engine nr-video-host
mkdir -p "$DIR/extension" "$DIR/layer" "$APPS" "$ICONS" "$HOME/.local/bin"
for f in nr-video nr-video-engine nr-video-host libamdnr_vk.so.0; do install -m755 "$SRC/build/$f" "$DIR/$f"; done
install -m755 "$SRC/build/layer/libnrv-catch.so" "$DIR/layer/"
install -m644 "$SRC/build/layer/nrv-catch.json" "$DIR/layer/"
install -m644 "$SRC"/extension/* "$DIR/extension/"
install -m644 "$SRC/icons/nr-video.svg" "$ICONS/"
ln -sf "$DIR/nr-video" "$HOME/.local/bin/nr-video"
cat > "$APPS/nr-video.desktop" <<D
[Desktop Entry]
Type=Application
Name=NR Video
Comment=FSR 4 and neural rendering for videos in browsers and media players
Exec=$DIR/nr-video
Icon=nr-video
Categories=AudioVideo;Video;
D
# KWin lets only programs with such an entry capture windows
cat > "$APPS/nr-video-engine.desktop" <<D
[Desktop Entry]
Type=Application
Name=NR Video engine
Exec=$DIR/nr-video-engine
NoDisplay=true
X-KDE-Wayland-Interfaces=zkde_screencast_unstable_v1
D
for h in "${HOSTS[@]}"; do
    [ -d "$h" ] || continue
    mkdir -p "$h/NativeMessagingHosts"
    cat > "$h/NativeMessagingHosts/org.nrvideo.host.json" <<J
{"name": "org.nrvideo.host", "description": "NR Video helper", "path": "$DIR/nr-video-host", "type": "stdio", "allowed_origins": ["chrome-extension://$ID/"]}
J
done
kbuildsycoca6 >/dev/null 2>&1 || true
echo "Installed. Start NR Video from the application menu."
echo "For browsers: open chrome://extensions, turn on Developer mode, choose Load unpacked, and pick $DIR/extension"
