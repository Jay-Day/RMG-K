#!/usr/bin/env bash
set -ex

script_dir="$(dirname "$0")"
toplvl_dir="$(realpath "$script_dir/../../")"
bin_dir="$toplvl_dir/Bin/AppImage" # RMG should be installed here
lib_dir="/usr/lib64"
arch="$(uname -m)"


XVFB_RUN="xvfb-run -a --"
LIB4BIN_URL="https://raw.githubusercontent.com/VHSgunzo/sharun/refs/heads/main/lib4bin"
APPIMAGETOOL_URL="https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-$arch.AppImage"
RUNTIME_URL="https://github.com/AppImage/type2-runtime/releases/download/continuous/runtime-$arch"
SHARUN_URL="https://github.com/VHSgunzo/sharun/releases/latest/download/sharun-$arch"

export ARCH="$arch"
export APPIMAGE_EXTRACT_AND_RUN=1
export VERSION="$(git describe --tags --always --match "v*")"
export OUTPUT="$bin_dir/../RMG-K-Portable-Linux64-$VERSION.AppImage"
export LD_LIBRARY_PATH="$toplvl_dir/Build/AppImage/Source/RMG-Core" # hack
export SHARUN="$script_dir/sharun"

# without --fail, curl saves an HTTP error page as if it were the requested file
download() {
	curl -L --fail --retry 5 --retry-all-errors "$1" -o "$2"
}

if [[ ! -f "$script_dir/lib4bin" ]]
then
	download "$LIB4BIN_URL" "$script_dir/lib4bin"
	chmod +x "$script_dir/lib4bin"
fi

if [[ ! -f "$script_dir/appimagetool" ]]
then
	download "$APPIMAGETOOL_URL" "$script_dir/appimagetool"
	chmod +x "$script_dir/appimagetool"
fi

# appimagetool would download this itself without retrying, which can fail the build
if [[ ! -f "$script_dir/runtime" ]]
then
	download "$RUNTIME_URL" "$script_dir/runtime"
fi

if [[ ! -f "$script_dir/sharun" ]]
then
	download "$SHARUN_URL" "$script_dir/sharun"
	chmod +x "$script_dir/sharun"
fi

if [[ "x$DISPLAY" != "x" ]]
then
	XVFB_RUN=""
fi

if [[ -d "/usr/lib/$arch-linux-gnu/" ]]
then
	lib_dir="/usr/lib/$arch-linux-gnu/"
fi

cp "$bin_dir/usr/share/applications/com.github.Rosalie241.RMG.desktop" "$bin_dir"
cp "$bin_dir/usr/share/icons/hicolor/scalable/apps/com.github.Rosalie241.RMG.svg" "$bin_dir"
# .DirIcon must be a PNG, appimagetool rejects SVG
cp "$toplvl_dir/Source/RMG/UserInterface/Resource/RMG.png" "$bin_dir/com.github.Rosalie241.RMG.png"
qtpaths="$(command -v qtpaths6 || true)"
if [[ -z "$qtpaths" && -x /usr/lib/qt6/bin/qtpaths6 ]]
then
	qtpaths=/usr/lib/qt6/bin/qtpaths6
fi
if [[ -z "$qtpaths" ]]
then
	echo "qtpaths6 is required to locate qtbase_ja.qm" >&2
	exit 1
fi

qtbase_translation="$($qtpaths --query QT_INSTALL_TRANSLATIONS)/qtbase_ja.qm"
if [[ ! -f "$qtbase_translation" ]]
then
	echo "qtbase_ja.qm is required to build a Japanese-localized AppImage" >&2
	exit 1
fi
# the scripting console copies these into the user's Scripts folder
if ! ls "$bin_dir"/usr/share/RMG/DefaultScripts/*.js >/dev/null 2>&1
then
	echo "the default scripts are missing from the install, is SCRIPTING enabled?" >&2
	exit 1
fi
mkdir -p "$bin_dir/usr/share/RMG/Translations"
cp "$qtbase_translation" "$bin_dir/usr/share/RMG/Translations/"
ln -s com.github.Rosalie241.RMG.png "$bin_dir"/.DirIcon
mv "$bin_dir/usr/share" "$bin_dir/share"
mv "$bin_dir/usr" "$bin_dir/shared"

$XVFB_RUN "$script_dir/lib4bin" --dst-dir "$bin_dir" \
	--hard-links --strip --with-hooks \
	--strace-mode --with-sharun \
	"$bin_dir/shared/bin/RMG-K" \
	"$lib_dir"/libSDL* \
	"$lib_dir"/libspeexdsp* \
	"$lib_dir"/libhidapi-hidraw* \
	"$lib_dir"/libGL* \
	"$lib_dir"/libEGL* \
	"$lib_dir"/libvulkan* \
	"$lib_dir"/dri/* \
	"$lib_dir"/libssl.so* \
	"$lib_dir"/libQt6Core.so* \
	"$lib_dir"/libQt6Gui.so* \
	"$lib_dir"/libQt6Widgets.so* \
	"$lib_dir"/libQt6Network.so* \
	"$lib_dir"/libQt6WebSockets.so* \
	"$lib_dir"/libQt6DBus.so* \
	"$lib_dir"/libQt6Svg.so* \
	"$lib_dir"/libQt6SvgWidgets.so* \
	"$lib_dir"/qt6/plugins/iconengines/* \
	"$lib_dir"/qt6/plugins/imageformats/* \
	"$lib_dir"/qt6/plugins/platforms/* \
	"$lib_dir"/qt6/plugins/platformthemes/* \
	"$lib_dir"/qt6/plugins/styles/* \
	"$lib_dir"/qt6/plugins/xcbglintegrations/* \
	"$lib_dir"/qt6/plugins/tls/* \
	"$lib_dir"/qt6/plugins/wayland-*/* \
	"$lib_dir"/libasound* \
	"$lib_dir"/libpulse*

# Prepare sharun
"$bin_dir/sharun" -g
cp "$script_dir/AppRun" "$bin_dir"

# make appimage
"$script_dir/appimagetool" --runtime-file "$script_dir/runtime" --comp zstd \
	--mksquashfs-opt -Xcompression-level --mksquashfs-opt 22 \
	-n "$bin_dir" "$OUTPUT"

chmod +x "$OUTPUT"
