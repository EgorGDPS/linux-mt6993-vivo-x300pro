#!/usr/bin/env bash
set -euo pipefail

# Build a minimal self-contained postmarketOS (Alpine edge + pmos aarch64)
# initramfs staging directory at $OUT_DIR suitable for CONFIG_INITRAMFS_SOURCE.
#
# All payload files live under /pmos_init and /pmos/* so vendor_boot_a's
# /init, /sbin/mainline_init, and /bin/busybox overlay cannot collide with them.

OUT_DIR="${1:-/tmp/pmos_initramfs}"
CACHE_DIR="${CACHE_DIR:-/tmp/pmos_cache}"
PMOS_BOOT_MODE="${PMOS_BOOT_MODE:-ramfs}" # ramfs or userdata
ROOTFS_TAR="${ROOTFS_TAR:-}"

if [ -z "$ROOTFS_TAR" ]; then
    if [ "$PMOS_BOOT_MODE" = "userdata" ]; then
        ROOTFS_TAR="/tmp/pmos_rootfs.tar.gz"
    else
        ROOTFS_TAR="$OUT_DIR/pmos/rootfs.tar.gz"
    fi
fi

ALPINE_MIRROR="${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine/edge}"
PMOS_MIRROR="${PMOS_MIRROR:-https://mirror.postmarketos.org/postmarketos/master}"

mkdir -p "$CACHE_DIR"
rm -rf "$OUT_DIR"
mkdir -p "$OUT_DIR/pmos/bin" "$OUT_DIR/newroot"

WORK_DIR="$(mktemp -d)"
trap 'rm -rf "$WORK_DIR"' EXIT
ROOTFS="$WORK_DIR/rootfs"
mkdir -p "$ROOTFS"

fetch_cached() {
    local url="$1"
    local dst="$2"
    if [ ! -s "$dst" ]; then
        echo "Downloading $(basename "$dst")..."
        curl -fsSL "$url" -o "$dst.tmp"
        mv "$dst.tmp" "$dst"
    fi
}

# 1. Host apk.static (x86_64) & target busybox.static (aarch64)
if [ ! -x "$CACHE_DIR/apk.static" ]; then
    fetch_cached "$ALPINE_MIRROR/main/x86_64/APKINDEX.tar.gz" "$CACHE_DIR/x86_64_APKINDEX.tar.gz"
    APK_STATIC_VER=$(tar -xzf "$CACHE_DIR/x86_64_APKINDEX.tar.gz" APKINDEX -O | \
        awk -F: '/^P:apk-tools-static$/{f=1} f&&/^V:/{if (!v) v=$2; f=0} END{print v}')
    fetch_cached "$ALPINE_MIRROR/main/x86_64/apk-tools-static-${APK_STATIC_VER}.apk" "$CACHE_DIR/apk-tools-static.apk"
    tar -xzf "$CACHE_DIR/apk-tools-static.apk" -C "$WORK_DIR" sbin/apk.static 2>/dev/null || \
        tar -xzf "$CACHE_DIR/apk-tools-static.apk" -C "$WORK_DIR" sbin/apk.static
    cp "$WORK_DIR/sbin/apk.static" "$CACHE_DIR/apk.static"
    chmod 0755 "$CACHE_DIR/apk.static"
fi

if [ ! -x "$CACHE_DIR/busybox.static" ]; then
    fetch_cached "$ALPINE_MIRROR/main/aarch64/APKINDEX.tar.gz" "$CACHE_DIR/aarch64_APKINDEX.tar.gz"
    BB_STATIC_VER=$(tar -xzf "$CACHE_DIR/aarch64_APKINDEX.tar.gz" APKINDEX -O | \
        awk -F: '/^P:busybox-static$/{f=1} f&&/^V:/{if (!v) v=$2; f=0} END{print v}')
    fetch_cached "$ALPINE_MIRROR/main/aarch64/busybox-static-${BB_STATIC_VER}.apk" "$CACHE_DIR/busybox-static.apk"
    mkdir -p "$WORK_DIR/bb"
    tar -xzf "$CACHE_DIR/busybox-static.apk" -C "$WORK_DIR/bb" 2>/dev/null || \
        tar -xzf "$CACHE_DIR/busybox-static.apk" -C "$WORK_DIR/bb"
    cp "$WORK_DIR/bb/bin/busybox.static" "$CACHE_DIR/busybox.static"
    chmod 0755 "$CACHE_DIR/busybox.static"
fi

# 2. Bootstrap lean postmarketOS + Alpine edge aarch64 rootfs (~35 MiB raw / ~12 MiB .tar.gz)
echo "Installing lean postmarketOS + Alpine packages into rootfs..."
"$CACHE_DIR/apk.static" \
    --usermode \
    --arch aarch64 \
    --root "$ROOTFS" \
    --initdb \
    --allow-untrusted \
    --no-scripts \
    -X "$PMOS_MIRROR" \
    -X "$ALPINE_MIRROR/main" \
    -X "$ALPINE_MIRROR/community" \
    add --no-cache \
    alpine-baselayout \
    alpine-keys \
    alpine-conf \
    busybox \
    busybox-openrc \
    openrc \
    openrc-user-pam \
    linux-pam \
    eudev \
    eudev-openrc \
    udev-init-scripts-openrc \
    musl-utils \
    mount \
    umount \
    blkid \
    util-linux-login \
    sudo \
    openssh-server \
    openssh-server-pam \
    openssh-server-common-openrc \
    unudhcpd \
    unudhcpd-openrc \
    postmarketos-baselayout \
    postmarketos-release \
    postmarketos-keys \
    apk-tools \
    ca-certificates \
    curl \
    iproute2 \
    e2fsprogs \
    f2fs-tools \
    nano \
    htop \
    bash \
    fastfetch

# 3. Configure identity, APK repos, and DNS
cat << 'EOF' > "$ROOTFS/etc/os-release"
PRETTY_NAME="postmarketOS edge"
NAME="postmarketOS"
VERSION_ID="edge"
VERSION="edge"
ID="postmarketos"
ID_LIKE="alpine"
HOME_URL="https://postmarketos.org/"
SUPPORT_URL="https://postmarketos.org/issues"
BUG_REPORT_URL="https://gitlab.postmarketos.org/postmarketOS/pmaports/-/issues"
LOGO="postmarketos-logo"
ANSI_COLOR="0;32"
EOF

cat << 'EOF' > "$ROOTFS/etc/issue"
Welcome to postmarketOS edge on vivo X300 Pro (vivo-pd2502)
Kernel \r on an \m (\l)

EOF

echo "vivo-pd2502" > "$ROOTFS/etc/hostname"
cat << 'EOF' > "$ROOTFS/etc/hosts"
127.0.0.1	localhost vivo-pd2502
::1		localhost vivo-pd2502
EOF

cat << 'EOF' > "$ROOTFS/etc/deviceinfo"
deviceinfo_format_version="0"
deviceinfo_name="vivo X300 Pro"
deviceinfo_manufacturer="vivo"
deviceinfo_codename="vivo-pd2502"
deviceinfo_arch="aarch64"
deviceinfo_usb_idVendor="0x18D1"
deviceinfo_usb_idProduct="0x4EE7"
EOF

cat << EOF > "$ROOTFS/etc/apk/repositories"
$ALPINE_MIRROR/main
$ALPINE_MIRROR/community
$PMOS_MIRROR
EOF
touch "$ROOTFS/etc/apk/interactive"

cat << 'EOF' > "$ROOTFS/etc/resolv.conf"
nameserver 1.1.1.1
nameserver 8.8.8.8
EOF

# 4. Users & credentials (root:root, user:147147) + klogd service account
ROOT_HASH="$(openssl passwd -6 root)"
USER_HASH="$(openssl passwd -6 147147)"

if ! grep -q '^klogd:' "$ROOTFS/etc/passwd"; then
    echo "klogd:x:101:101:klogd:/dev/null:/sbin/nologin" >> "$ROOTFS/etc/passwd"
fi
if ! grep -q '^klogd:' "$ROOTFS/etc/group"; then
    echo "klogd:x:101:" >> "$ROOTFS/etc/group"
fi
if ! grep -q '^klogd:' "$ROOTFS/etc/shadow"; then
    echo "klogd:!::0:::::" >> "$ROOTFS/etc/shadow"
fi

if ! grep -q '^user:' "$ROOTFS/etc/passwd"; then
    echo "user:x:1000:1000:postmarketOS user:/home/user:/bin/bash" >> "$ROOTFS/etc/passwd"
fi
if ! grep -q '^user:' "$ROOTFS/etc/group"; then
    echo "user:x:1000:" >> "$ROOTFS/etc/group"
fi
sed -i -E "s|^root:[^:]*:|root:${ROOT_HASH}:|" "$ROOTFS/etc/shadow"
if grep -q '^user:' "$ROOTFS/etc/shadow"; then
    sed -i -E "s|^user:[^:]*:|user:${USER_HASH}:|" "$ROOTFS/etc/shadow"
else
    echo "user:${USER_HASH}:0:0:99999:7:::" >> "$ROOTFS/etc/shadow"
fi

# Add user to wheel, audio, video, input, dialout, netdev, render
for grp in wheel audio video input dialout netdev render; do
    if grep -q "^${grp}:" "$ROOTFS/etc/group"; then
        sed -i -E "/^${grp}:/ { /user/! s/:$/:user/; /user/! s/([^:])$/\1,user/; }" "$ROOTFS/etc/group"
    fi
done

mkdir -p "$ROOTFS/home/user" "$ROOTFS/etc/sudoers.d"
echo "%wheel ALL=(ALL:ALL) ALL" > "$ROOTFS/etc/sudoers.d/wheel"
chmod 0440 "$ROOTFS/etc/sudoers.d/wheel"

# 5. SSH server keys & config
rm -f "$ROOTFS"/etc/ssh/ssh_host_*
ssh-keygen -q -t ed25519 -N '' -f "$ROOTFS/etc/ssh/ssh_host_ed25519_key"
ssh-keygen -q -t ecdsa   -N '' -f "$ROOTFS/etc/ssh/ssh_host_ecdsa_key"
ssh-keygen -q -t rsa     -N '' -f "$ROOTFS/etc/ssh/ssh_host_rsa_key"

cat << 'EOF' > "$ROOTFS/etc/ssh/sshd_config.d/00-pmos-bringup.conf"
PermitRootLogin yes
PasswordAuthentication yes
KbdInteractiveAuthentication yes
UsePAM yes
EOF

if grep -q '^sshd_disable_keygen=' "$ROOTFS/etc/conf.d/sshd" 2>/dev/null; then
    sed -i 's|^sshd_disable_keygen=.*|sshd_disable_keygen="yes"|' "$ROOTFS/etc/conf.d/sshd"
else
    echo 'sshd_disable_keygen="yes"' >> "$ROOTFS/etc/conf.d/sshd"
fi
echo 'rc_need="usb-gadget"' >> "$ROOTFS/etc/conf.d/sshd"

# 6. Enable ttyGS0 serial console alongside tty1..tty6
if ! grep -q '^ttyGS0::' "$ROOTFS/etc/inittab"; then
    sed -i 's|^#ttyS0::respawn:.*|ttyGS0::respawn:/sbin/getty -L 115200 ttyGS0 vt100|' "$ROOTFS/etc/inittab"
fi

# 7. USB Composite Gadget service (ACM ttyGS0 + NCM usb0 @ 172.16.42.1/24)
cat << 'EOF' > "$ROOTFS/etc/init.d/usb-gadget"
#!/sbin/openrc-run

description="Configure MT6993 USB Composite Gadget (ACM ttyGS0 + NCM usb0)"

depend() {
	need devfs sysfs
	after sysfs devfs procfs
	before bootmisc unudhcpd.usb0 sshd
}

start() {
	ebegin "Starting USB composite gadget (ACM + NCM)"
	mount -t configfs none /sys/kernel/config 2>/dev/null || true

	local udc
	udc=$(ls /sys/class/udc 2>/dev/null | head -n 1)
	if [ -z "$udc" ]; then
		eend 1 "No UDC found in /sys/class/udc"
		return 1
	fi

	local g=/sys/kernel/config/usb_gadget/g1
	if [ ! -e "$g/UDC" ] || [ -z "$(cat "$g/UDC" 2>/dev/null)" ]; then
		mkdir -p "$g/strings/0x409" "$g/configs/c.1/strings/0x409"
		echo 0x18d1 > "$g/idVendor"
		echo 0x4ee7 > "$g/idProduct"
		echo "vivo" > "$g/strings/0x409/manufacturer"
		echo "X300 Pro postmarketOS" > "$g/strings/0x409/product"
		echo "MT6993" > "$g/strings/0x409/serialnumber"
		echo "ACM+NCM" > "$g/configs/c.1/strings/0x409/configuration"

		mkdir -p "$g/functions/acm.usb0"
		ln -s "$g/functions/acm.usb0" "$g/configs/c.1/" 2>/dev/null || true

		if mkdir -p "$g/functions/ncm.usb0" 2>/dev/null; then
			echo "02:69:93:00:00:01" > "$g/functions/ncm.usb0/dev_addr" 2>/dev/null || true
			echo "02:69:93:00:00:02" > "$g/functions/ncm.usb0/host_addr" 2>/dev/null || true
			ln -s "$g/functions/ncm.usb0" "$g/configs/c.1/" 2>/dev/null || true
		fi

		if ! echo "$udc" > "$g/UDC" 2>/dev/null; then
			ewarn "Composite ACM+NCM bind failed; falling back to ACM-only"
			rm -f "$g/configs/c.1/ncm.usb0"
			echo "ACM" > "$g/configs/c.1/strings/0x409/configuration"
			echo "$udc" > "$g/UDC"
		fi
	fi

	sleep 1
	local iface="" netp
	for netp in /sys/class/net/usb0 /sys/class/net/en*; do
		if [ -e "$netp" ]; then
			iface="${netp##*/}"
			break
		fi
	done
	if [ -n "$iface" ]; then
		if [ "$iface" != "usb0" ]; then
			ip link set "$iface" down 2>/dev/null || true
			ip link set "$iface" name usb0 2>/dev/null || true
		fi
		[ -e /sys/class/net/usb0 ] && iface=usb0
		ip link set "$iface" up 2>/dev/null || true
		ip addr replace 172.16.42.1/24 dev "$iface" 2>/dev/null || true
	fi

	eend 0
}
EOF
chmod 0755 "$ROOTFS/etc/init.d/usb-gadget"

ln -sf unudhcpd "$ROOTFS/etc/init.d/unudhcpd.usb0"
cat << 'EOF' > "$ROOTFS/etc/conf.d/unudhcpd.usb0"
UNUDHCPD_SERVER="172.16.42.1"
UNUDHCPD_CLIENT="172.16.42.2"
EOF

# 8. OLED tty1 welcome banner via local.d
mkdir -p "$ROOTFS/etc/local.d"
cat << 'EOF' > "$ROOTFS/etc/local.d/10-motd-tty1.start"
#!/bin/sh
if [ -c /dev/tty1 ]; then
	{
		printf '\033[H\033[J'
		if command -v fastfetch >/dev/null 2>&1; then
			fastfetch --pipe false 2>/dev/null || true
		fi
		echo "--------------------------------------------------"
		echo " USB Serial : /dev/ttyGS0 (115200 8N1)"
		echo " USB Network: usb0 -> 172.16.42.1/24 (SSH enabled)"
		echo " Credentials: root/root  |  user/147147"
		echo "--------------------------------------------------"
	} > /dev/tty1 2>/dev/null || true
fi
EOF
chmod 0755 "$ROOTFS/etc/local.d/10-motd-tty1.start"

# 9. Seed swclock timestamp + OpenRC runlevels (skip hwclock/zram)
mkdir -p "$ROOTFS/var/lib/misc" "$ROOTFS/run/openrc"
touch "$ROOTFS/var/lib/misc/openrc-shutdowntime" "$ROOTFS/run/openrc/shutdowntime"

for lvl in sysinit boot default nonetwork shutdown; do
    mkdir -p "$ROOTFS/etc/runlevels/$lvl"
done

for svc in sysfs devfs procfs cgroups dmesg usb-gadget; do
    [ -e "$ROOTFS/etc/init.d/$svc" ] && ln -sf "/etc/init.d/$svc" "$ROOTFS/etc/runlevels/sysinit/$svc"
done
for svc in swclock root fsck localmount sysctl bootmisc hostname loopback udev udev-trigger unudhcpd.usb0; do
    if [ -e "$ROOTFS/etc/init.d/$svc" ] || [ -L "$ROOTFS/etc/init.d/$svc" ]; then
        ln -sf "/etc/init.d/$svc" "$ROOTFS/etc/runlevels/boot/$svc"
    fi
done
for svc in sshd local; do
    [ -e "$ROOTFS/etc/init.d/$svc" ] && ln -sf "/etc/init.d/$svc" "$ROOTFS/etc/runlevels/default/$svc"
done
for svc in killprocs mount-ro savecache; do
    [ -e "$ROOTFS/etc/init.d/$svc" ] && ln -sf "/etc/init.d/$svc" "$ROOTFS/etc/runlevels/shutdown/$svc"
done

# 10. Pack rootfs.tar.xz with genuine root/shadow/setuid ownership via fakeroot
echo "Packing compressed rootfs archive via fakeroot..."
mkdir -p "$(dirname "$ROOTFS_TAR")"
tar_out="$ROOTFS_TAR"
fakeroot sh -c '
    cd "$1"
    chown -R 0:0 .
    chown 0:42 etc/shadow
    chmod 0640 etc/shadow
    [ -e usr/bin/sudo ] && chmod 4755 usr/bin/sudo
    [ -e bin/su ] && chmod 4755 bin/su
    [ -e bin/bbsuid ] && chmod 4755 bin/bbsuid
    chmod 0750 etc/sudoers.d
    chmod 0440 etc/sudoers etc/sudoers.d/wheel
    chmod 0700 root
    chmod 0600 etc/ssh/ssh_host_*_key
    chmod 0644 etc/ssh/ssh_host_*_key.pub
    chown -R 1000:1000 home/user
    mkdir -p proc sys dev run tmp mnt
    chmod 1777 tmp
    tar --format=gnu --numeric-owner -cf - . | gzip -6 > "$2"
' _ "$ROOTFS" "$tar_out"

# 11. Install standalone pre-init payload into $OUT_DIR (/pmos_init + /pmos/*)
cp "$CACHE_DIR/busybox.static" "$OUT_DIR/pmos/bin/busybox"
chmod 0755 "$OUT_DIR/pmos/bin/busybox"

if [ "$PMOS_BOOT_MODE" = "userdata" ]; then
cat << 'EOF' > "$OUT_DIR/pmos_init"
#!/pmos/bin/busybox sh
BB=/pmos/bin/busybox
export PATH=/pmos/bin:/bin:/sbin

$BB mkdir -p /proc /sys /dev /sys/fs/pstore /newroot
$BB mount -t proc proc /proc 2>/dev/null || true
$BB mount -t sysfs sysfs /sys 2>/dev/null || true
$BB mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
$BB mount -t pstore pstore /sys/fs/pstore 2>/dev/null || true

log() {
    echo "pmos_init: $*" > /dev/kmsg 2>/dev/null || true
    echo "pmos_init: $*" > /dev/pmsg0 2>/dev/null || true
    echo ">>> $*" > /dev/tty0 2>/dev/null || true
    echo ">>> $*" >> /tmp_pmos_init.log
}

log "Waiting for UFS rootfs partition (PARTNAME=pmos_root, fallback userdata)..."
[ -s /sys/fs/pstore/console-ramoops-0 ] && $BB cp /sys/fs/pstore/console-ramoops-0 /pmos_last_ramoops.txt 2>/dev/null || true

PMOSDEV=""
UDDEV=""
i=0
while [ $i -lt 50 ]; do
    for ue in /sys/class/block/sd*/uevent; do
        [ -f "$ue" ] || continue
        if $BB grep -q '^PARTNAME=pmos_root$' "$ue" 2>/dev/null; then
            dn=$($BB sed -n 's/^DEVNAME=//p' "$ue" | $BB head -n 1)
            if [ -n "$dn" ] && [ -b "/dev/$dn" ]; then
                PMOSDEV="/dev/$dn"
                break 2
            fi
        elif [ -z "$UDDEV" ] && $BB grep -q '^PARTNAME=userdata$' "$ue" 2>/dev/null; then
            dn=$($BB sed -n 's/^DEVNAME=//p' "$ue" | $BB head -n 1)
            if [ -n "$dn" ] && [ -b "/dev/$dn" ]; then
                UDDEV="/dev/$dn"
            fi
        fi
    done
    if [ -n "$UDDEV" ] && [ $i -ge 2 ]; then
        break
    fi
    i=$((i + 1))
    $BB usleep 200000
done

UDDEV="${PMOSDEV:-$UDDEV}"

if [ -n "$UDDEV" ] && $BB mount -t ext4 -o rw,noatime "$UDDEV" /newroot 2>>/tmp_pmos_init.log; then
    $BB mkdir -p /newroot/proc /newroot/sys /newroot/dev /newroot/run /newroot/tmp /newroot/root
    $BB chmod 0755 /newroot
    $BB chmod 1777 /newroot/tmp
    [ -f /pmos_last_ramoops.txt ] && $BB mv /pmos_last_ramoops.txt /newroot/root/last_ramoops.txt 2>/dev/null || true
    $BB cp /tmp_pmos_init.log /newroot/root/pmos_init.log 2>/dev/null || true
    [ -c /newroot/dev/console ] || $BB mknod -m 600 /newroot/dev/console c 5 1 2>/dev/null || true
    [ -c /newroot/dev/null ] || $BB mknod -m 666 /newroot/dev/null c 1 3 2>/dev/null || true
    [ -c /newroot/dev/tty0 ] || $BB mknod -m 620 /newroot/dev/tty0 c 4 0 2>/dev/null || true
    [ -c /newroot/dev/tty1 ] || $BB mknod -m 620 /newroot/dev/tty1 c 4 1 2>/dev/null || true
    [ -e /newroot/sbin/init ] || $BB chroot /newroot /bin/busybox --install -s 2>>/tmp_pmos_init.log || true
    if $BB chroot /newroot /bin/sh -c 'test -x /sbin/init && /sbin/openrc --version >/dev/null 2>&1'; then
        $BB umount /sys/fs/pstore 2>/dev/null || true
        log "Switching root to postmarketOS on $UDDEV..."
        $BB mount --move /proc /newroot/proc 2>/dev/null || true
        $BB mount --move /sys /newroot/sys 2>/dev/null || true
        $BB mount --move /dev /newroot/dev 2>/dev/null || true
        exec $BB switch_root /newroot /sbin/init
    fi
    log "ERROR: chroot openrc/init pre-flight failed on $UDDEV"
else
    log "ERROR: userdata ($UDDEV) mount failed"
fi

log "Falling back to /sbin/mainline_init (see /tmp_pmos_init.log)"
$BB umount /sys/fs/pstore /newroot 2>/dev/null || true
$BB umount /dev /sys /proc 2>/dev/null || true
exec /sbin/mainline_init
EOF
else
cat << 'EOF' > "$OUT_DIR/pmos_init"
#!/pmos/bin/busybox sh
BB=/pmos/bin/busybox
export PATH=/pmos/bin:/bin:/sbin

$BB mkdir -p /proc /sys /dev /sys/fs/pstore /newroot
$BB mount -t proc proc /proc 2>/dev/null || true
$BB mount -t sysfs sysfs /sys 2>/dev/null || true
$BB mount -t devtmpfs devtmpfs /dev 2>/dev/null || true
$BB mount -t pstore pstore /sys/fs/pstore 2>/dev/null || true

log() {
    echo "pmos_init: $*" > /dev/kmsg 2>/dev/null || true
    echo "pmos_init: $*" > /dev/pmsg0 2>/dev/null || true
    echo ">>> $*" > /dev/tty0 2>/dev/null || true
    echo ">>> $*" >> /tmp_pmos_init.log
}

log "Extracting postmarketOS rootfs into RAM (tmpfs)..."
[ -s /sys/fs/pstore/console-ramoops-0 ] && $BB cp /sys/fs/pstore/console-ramoops-0 /pmos_last_ramoops.txt 2>/dev/null || true

if $BB mount -t tmpfs -o mode=0755 tmpfs /newroot && \
   $BB tar -xzf /pmos/rootfs.tar.gz -C /newroot 2>>/tmp_pmos_init.log; then
    $BB rm -f /pmos/rootfs.tar.gz
    $BB mkdir -p /newroot/proc /newroot/sys /newroot/dev /newroot/run /newroot/tmp /newroot/root
    $BB chmod 0755 /newroot
    $BB chmod 1777 /newroot/tmp
    [ -f /pmos_last_ramoops.txt ] && $BB mv /pmos_last_ramoops.txt /newroot/root/last_ramoops.txt 2>/dev/null || true
    $BB cp /tmp_pmos_init.log /newroot/root/pmos_init.log 2>/dev/null || true
    [ -c /newroot/dev/console ] || $BB mknod -m 600 /newroot/dev/console c 5 1 2>/dev/null || true
    [ -c /newroot/dev/null ] || $BB mknod -m 666 /newroot/dev/null c 1 3 2>/dev/null || true
    [ -c /newroot/dev/tty0 ] || $BB mknod -m 620 /newroot/dev/tty0 c 4 0 2>/dev/null || true
    [ -c /newroot/dev/tty1 ] || $BB mknod -m 620 /newroot/dev/tty1 c 4 1 2>/dev/null || true
    $BB chroot /newroot /bin/busybox --install -s 2>>/tmp_pmos_init.log || true
    $BB chroot /newroot /bin/busybox-extras --install -s 2>>/tmp_pmos_init.log || true
    if $BB chroot /newroot /bin/sh -c 'test -x /sbin/init && /sbin/openrc --version >/dev/null 2>&1'; then
        $BB umount /sys/fs/pstore 2>/dev/null || true
        log "Switching root to postmarketOS OpenRC /sbin/init..."
        $BB mount --move /proc /newroot/proc 2>/dev/null || true
        $BB mount --move /sys /newroot/sys 2>/dev/null || true
        $BB mount --move /dev /newroot/dev 2>/dev/null || true
        exec $BB switch_root /newroot /sbin/init
    fi
    log "ERROR: chroot openrc/init pre-flight failed"
else
    log "ERROR: tmpfs mount or tar -xzf failed"
fi

log "Falling back to /sbin/mainline_init (see /tmp_pmos_init.log)"
$BB umount /sys/fs/pstore /newroot 2>/dev/null || true
$BB umount /dev /sys /proc 2>/dev/null || true
exec /sbin/mainline_init
EOF
fi
chmod 0755 "$OUT_DIR/pmos_init"

echo "Built postmarketOS initramfs staging directory ($PMOS_BOOT_MODE) at $OUT_DIR:"
ls -lh "$ROOTFS_TAR" "$OUT_DIR/pmos/bin/busybox" "$OUT_DIR/pmos_init"
