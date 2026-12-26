#!/bin/sh
# Build the camera app for the PD2502 on the phone itself and install it to /usr/local:
#
#   ./build.sh            build, then install
#   ./build.sh build      only build
#   ./build.sh install    only install what is built (DESTDIR=/some/folder installs there)
#
# Three parts: libcamera (autofocus, exposure, zoom, night mode), PipeWire's plugin for GStreamer,
# and GNOME Snapshot. The packages of the distribution stay as they are.
# Run as root with internet. Builds in its own small Alpine system in $WORK, about 5 GB,
# which can be deleted afterwards.
set -eu
WORK=${WORK:-/root/camera-app-build}
D=${DESTDIR:-}
HERE=$(cd "$(dirname "$0")" && pwd)
LIBCAMERA=v0.8.0 PIPEWIRE=1.6.12 SNAPSHOT=51.0
PLUGINS=/usr/local/lib/gstreamer-1.0
[ "$(id -u)" = 0 ] || { echo "run this as root" >&2; exit 1; }

unmount() { for m in proc dev; do ! mountpoint -q "$WORK/$m" || umount "$WORK/$m"; done; }

build() {
	mkdir -p "$WORK/etc/apk/cache" "$WORK/proc" "$WORK/dev" "$WORK/src/patches"
	cp -r /etc/apk/keys "$WORK/etc/apk/"
	grep -v postmarketos /etc/apk/repositories > "$WORK/etc/apk/repositories"
	cp /etc/resolv.conf "$WORK/etc/"
	cp "$HERE"/*.patch "$WORK/src/patches/"
	trap unmount EXIT
	mountpoint -q "$WORK/proc" || mount -t proc proc "$WORK/proc"
	mountpoint -q "$WORK/dev" || mount --bind /dev "$WORK/dev"
	packages="alpine-base build-base git meson samurai coreutils linux-headers openssl gettext
		cargo clang-dev clang-libclang desktop-file-utils
		py3-jinja2 py3-pip py3-yaml yaml-dev eudev-dev gnutls-dev libevent-dev
		libjpeg-turbo-dev libyuv-dev libunwind-dev libpisp-dev mesa-dev
		glib-dev gstreamer-dev gst-plugins-base-dev gst-plugins-bad-dev pipewire-dev
		gtk4.0-dev libadwaita-dev lcms2-dev libseccomp-dev libglycin-dev libglycin-gtk4-dev"
	# Try again when a download hangs; the cache keeps what is there already
	for try in 1 2 3 4 5; do
		# shellcheck disable=SC2086
		! apk add --root "$WORK" --initdb --timeout 20 $packages || break
		[ $try != 5 ] || exit 1
	done

	cat > "$WORK/src/inside.sh" <<'EOF'
set -eu
cd /src
# Alpine's package of it lags behind new versions of Python
python3 -c 'import ply' 2>/dev/null || pip install -q --break-system-packages --root-user-action=ignore ply==3.11
get() {	# folder address tag patches: a clean, patched source every time
	[ -d "$1" ] || git clone -q -c advice.detachedHead=false --depth 1 --branch "$3" "$2" "$1"
	git -C "$1" checkout -q -f "$3"
	git -C "$1" clean -q -f -d -e /build
	dir=$1; shift 3
	for p in "$@"; do echo "$dir: $p"; git -C "$dir" apply "/src/patches/$p"; done
}
get libcamera https://git.libcamera.org/libcamera/libcamera.git "$LIBCAMERA" \
	0001-libcamera-software_isp-Allow-limiting-output-sizes.patch \
	0002-libcamera-Add-quad-Bayer-CFA-layout-support.patch libcamera-autofocus.patch
get pipewire https://gitlab.freedesktop.org/pipewire/pipewire.git "$PIPEWIRE" pipewiresrc-renegotiate.patch
get snapshot https://gitlab.gnome.org/GNOME/snapshot.git "$SNAPSHOT" snapshot-zoom.patch

rm -rf out; mkdir -p out/plugin
cd libcamera
[ -e build/build.ninja ] || meson setup build --prefix=/usr/local --libdir=lib \
	--sysconfdir=/usr/local/etc --localstatedir=/var --buildtype=debugoptimized \
	-Dpipelines=simple,uvcvideo -Dipas=softisp -Dv4l2=enabled -Dcam=enabled -Dqcam=disabled \
	-Dgstreamer=disabled -Dpycamera=disabled -Dlc-compliance=disabled -Ddocumentation=disabled \
	-Dtest=false -Dwerror=false
meson compile -C build
DESTDIR=/src/out/libcamera meson install --no-rebuild -C build > /dev/null

# Only the plugin, not all of PipeWire
cd ../pipewire/src
printf '#define PACKAGE "pipewire"\n#define PACKAGE_NAME "PipeWire"\n#define PACKAGE_VERSION "%s"\n' "$PIPEWIRE" > config.h
cc -O2 -fPIC -shared -D_GNU_SOURCE -DHAVE_GSTREAMER_DEVICE_PROVIDER=1 -DHAVE_GSTREAMER_SHM_ALLOCATOR=1 \
	-DHAVE_GSTREAMER_DMA_DRM=1 -I. -o /src/out/plugin/libgstpipewire.so gst/gstpipewire*.c \
	$(pkg-config --cflags --libs libpipewire-0.3 gstreamer-1.0 gstreamer-base-1.0 gstreamer-video-1.0 \
	gstreamer-audio-1.0 gstreamer-allocators-1.0) -lm

cd ../../snapshot
[ -e build/build.ninja ] || meson setup build --prefix=/usr/local --buildtype=release
meson compile -C build
DESTDIR=/src/out/snapshot meson install --no-rebuild -C build > /dev/null
touch /src/out/complete
EOF
	LIBCAMERA=$LIBCAMERA PIPEWIRE=$PIPEWIRE SNAPSHOT=$SNAPSHOT chroot "$WORK" /bin/sh /src/inside.sh
	unmount
	trap - EXIT
}

# Colour file with autofocus: from /etc, where ccm2yaml.py's files go, to /usr/local/etc
colours() {	# sensor settings
	from=$D/etc/libcamera/ipa/softisp/$1.yaml to=$D/usr/local/etc/libcamera/ipa/softisp/$1.yaml
	[ -e "$from" ] || from=$WORK/src/out/libcamera/usr/local/share/libcamera/ipa/softisp/$1.yaml
	[ -e "$from" ] || from=${from%/*}/uncalibrated.yaml
	if grep -qs '^  - Af:' "$to"; then echo "kept $to"; return; fi
	awk -v extra="$2" '{print} /^  - Agc:/{print "  - Af:"; if (extra) print extra}' "$from" > "$to"
}

install_app() {
	O=$WORK/src/out
	[ -e "$O/complete" ] || { echo "nothing built in $WORK" >&2; exit 1; }
	mkdir -p "$D/usr/local/etc/libcamera/ipa/softisp" "$D$PLUGINS"
	# tar puts new files in place of the old ones, as programs may be using those
	(cd "$O/libcamera/usr/local" && find lib bin/cam share/libcamera libexec \
		! -type d ! -path "lib/pkgconfig/*" 2>/dev/null) > "$O/files"
	tar -C "$O/libcamera/usr/local" -cf - -T "$O/files" | tar -C "$D/usr/local" -xf -
	tar -C "$O/snapshot/usr/local" -cf - . | tar -C "$D/usr/local" -xf -
	tar -C "$O/plugin" -cf - libgstpipewire.so | tar -C "$D$PLUGINS" -xf -
	[ ! -e "$D/etc/libcamera/configuration.yaml" ] ||
		cp "$D/etc/libcamera/configuration.yaml" "$D/usr/local/etc/libcamera/"
	colours s5kjn1 ""
	colours s5khp9 "      laser: true"
	colours imx09a "      min: 200
      max: 850
      laser: true"
	# Only the camera app uses the changed plugin
	sed -i "s|^Exec=.*snapshot|Exec=/usr/bin/env GST_PLUGIN_PATH=$PLUGINS /usr/local/bin/snapshot|" \
		"$D/usr/local/share/dbus-1/services/org.gnome.Snapshot.service" \
		"$D/usr/local/share/applications/org.gnome.Snapshot.desktop"
	glib-compile-schemas "$D/usr/local/share/glib-2.0/schemas"
	echo "Installed. Restart the phone to use it."
}

case ${1:-all} in
build) build ;;
install) install_app ;;
all) build; install_app ;;
*) sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 1 ;;
esac
