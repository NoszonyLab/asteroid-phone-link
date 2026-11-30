#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# run.sh ASTEROIDOSSYNC KERNEL.deb WORKDIR, in an image with the build tools, a
# JDK, btvirt of BlueZ with btvirt.patch, dbus, kmod, cpio and busybox; leaves WORKDIR/{vmlinuz,initrd}
# for qemu-system-x86_64 -enable-kvm -m 2G -nographic -append console=ttyS0
set -e
here=$(cd "$(dirname "$0")" && pwd); sync=$1; deb=$2; work=$3
root=$work/root; rm -rf "$root"; mkdir -p "$root/usr/bin" "$root/usr/sbin" "$root/proc" "$root/sys" "$root/dev" "$root/run" "$root/tmp" "$root/etc" "$root/var" "$root/usr/lib"
ln -s usr/bin "$root/bin"; ln -s usr/sbin "$root/sbin"; ln -s usr/lib "$root/lib"; ln -s usr/lib64 "$root/lib64"; mkdir -p "$root/usr/lib64"
dpkg-deb -x "$deb" "$work/kernel"
cp "$work"/kernel/boot/vmlinuz-* "$work/vmlinuz"
cd "$work/kernel/lib/modules/"*; ver=$(basename "$PWD")
mkdir -p "$root/usr/lib/modules/$ver/kernel"
cp modules.builtin modules.order "$root/usr/lib/modules/$ver/"
for d in net/bluetooth net/6lowpan net/rfkill drivers/bluetooth drivers/net/tun.ko crypto lib arch/x86/crypto; do
    [ -e kernel/$d ] && mkdir -p "$root/usr/lib/modules/$ver/kernel/$(dirname $d)" && cp -r kernel/$d "$root/usr/lib/modules/$ver/kernel/$(dirname $d)/"
done
cp -r "$here/../../watch" "$work/watch" && make -s -C "$work/watch" phone-linkd phone-linkctl
gcc -O2 -Wall -o "$work/l2peer" "$here/l2peer.c"
javac -d "$root/classes" -sourcepath "$sync/app/src/main/java" "$here/../FakePhone.java"
jlink --add-modules java.base --strip-debug --no-header-files --no-man-pages --output "$root/jre"
cp "$work/watch/phone-linkd" "$work/watch/phone-linkctl" "$work/l2peer" "$root/usr/bin/"
for b in btvirt dbus-daemon ip; do cp "$(command -v $b)" "$root/usr/bin/"; done
cp "$(command -v depmod)" "$root/usr/sbin/depmod"; cp "$(command -v modprobe)" "$root/usr/sbin/modprobe"
cp /bin/busybox "$root/usr/bin/"
for a in sh mount mkdir ls cat grep sleep kill pidof poweroff uname tail echo cut sed ps ; do ln -sf busybox "$root/usr/bin/$a"; done
find "$root" -type f \( -perm -u+x -o -name "*.so*" \) -exec ldd {} \; 2>/dev/null | grep -oE '/[^ ]+\.so[^ ]*' | sort -u | while read -r l; do
    [ -e "$root$l" ] && continue; case $l in "$root"*) continue ;; esac; mkdir -p "$root$(dirname "$l")"; cp -L "$l" "$root$l"; done
echo root:x:0:0:root:/:/bin/sh > "$root/etc/passwd"; echo root:x:0: > "$root/etc/group"
cp "$here/init.sh" "$root/init"; chmod 755 "$root/init"
cd "$root" && find . | cpio -o -H newc --quiet | gzip -1 > "$work/initrd"
