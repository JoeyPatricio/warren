#!/bin/bash
# Usage: tests/reboot.sh <build dir> <kernel with built-in virtio PCI, block and ext4>
# Boot the installed units on a disposable disk. No network or host mounts.
set -euo pipefail
build=$(realpath "$1")
kernel=$(realpath "$2")
cd "$(dirname "$0")/.."
dir=$(mktemp -d)
trap 'rm -rf "$dir"' EXIT
root=$dir/root
units=$root/etc/systemd/system
mkdir -p "$root"/{dev,proc,sys,run,tmp,home/test,var/lib,etc/warren,usr/local/bin} \
  "$units/multi-user.target.wants"
ln -s usr/bin "$root/bin"
ln -s usr/lib "$root/lib"
ln -s usr/lib "$root/lib64"
touch "$root/etc/machine-id"
cp /usr/lib/os-release "$root/etc/"
printf 'root:x:0:0::/root:/bin/sh\nwarren:x:500:500::/:/bin/sh\ntest:x:501:501::/home/test:/bin/sh\n' >"$root/etc/passwd"
printf 'root:x:0:\nwarren:x:500:\ntest:x:501:\n' >"$root/etc/group"
cp "$build"/{hutch/hutch,worker/warren-worker,thump/thump} "$root/usr/local/bin/"
bins=(/usr/lib/{libmount.so.1,libkmod.so.2}
      /usr/lib/systemd/{systemd,systemd-executor,systemd-shutdown}
      /usr/bin/{sh,sleep,grep,systemctl,sync,echo})
cp -L --parents "${bins[@]}" "$root"
ldd "${bins[@]}" "$root"/usr/local/bin/* |
  awk '/=> \// {print $3} /^[[:space:]]*\// && /ld-linux/ {print $1}' |
  sort -u | xargs -r cp -L --parents -t "$root"
cp /usr/lib/systemd/system/*.target deploy/*.service "$units/"
ln -sf multi-user.target "$units/default.target"
ln -s ../hutch.service "$units/multi-user.target.wants/"
ln -s ../warren-worker@.service "$units/multi-user.target.wants/warren-worker@test.service"
echo HUTCH_TOKEN=test >"$root/etc/warren/hutch.env"
echo WOL_ADDR=00:00:00:00:00:00 >>"$root/etc/warren/hutch.env"
printf 'HUTCH_TOKEN=test\nHUTCH_ADDR=127.0.0.1\n' >"$root/etc/warren/worker.env"
touch "$root/etc/warren/scripts"
cat >"$units/check.service" <<'UNIT'
[Unit]
After=hutch.service warren-worker@test.service
FailureAction=poweroff-force
[Service]
EnvironmentFile=/etc/warren/worker.env
ExecStart=/bin/sh -e /check
StandardOutput=tty
UNIT
ln -s ../check.service "$units/multi-user.target.wants/"
cat >"$root/check" <<'GUEST'
read boot </proc/sys/kernel/random/boot_id
echo "Testing boot $boot"
until thump status 2>/dev/null | grep -q '^Workstation: awake'; do sleep 0.2; done
if [ ! -f /before ]; then
  running=$(thump submit -- sh -c 'read boot </proc/sys/kernel/random/boot_id
    echo "$boot"
    if [ "$boot" = "$1" ]; then sleep 300; fi' sh "$boot")
  queued=$(thump submit -- echo queued)
  until [ "$(thump logs "$running")" = "$boot" ]; do sleep 0.2; done
  thump status "$queued" | grep -q '^State *queued$'
  echo "$boot $running $queued" >/before
  sync
  systemctl reboot -ff
else
  read previous running queued </before
  [ "$boot" != "$previous" ]
  until thump status "$queued" | grep -q '^State *done$'; do sleep 0.2; done
  thump status "$running" | grep -q '^State *done$'
  [ "$(thump logs "$running")" = "$boot" ]
  [ "$(thump logs "$queued")" = queued ]
  echo 'PASS reboot recovery'
  systemctl poweroff -ff
fi
GUEST
mkfs.ext4 -q -d "$root" -E root_owner=0:0 -F "$dir/disk" 256M
timeout 90 qemu-system-x86_64 -machine accel=kvm:tcg -m 512 -nic none \
  -display none -serial stdio -kernel "$kernel" \
  -append 'root=/dev/vda rw init=/usr/lib/systemd/systemd console=ttyS0 quiet systemd.log_level=err systemd.log_target=console' \
  -drive "file=$dir/disk,format=raw,if=virtio" | tee "$dir/output"
grep -q '^PASS reboot recovery' "$dir/output"
