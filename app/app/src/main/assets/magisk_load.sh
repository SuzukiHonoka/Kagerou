#!/system/bin/sh
# magisk_load.sh - Run as root (the exploit's --root-write child):
# sync the SELinux status page, patch live sepolicy for Magisk v31.1,
# transition into u:r:magisk:s0, mount RAM-only MAGISKTMP (/debug_ramdisk)
# and /system/bin overlayfs, and launch magiskd for root control only.
#
# Strict constraints:
#   - No partition writes, no boot patching, no kernel modules.
#   - All runtime mounts are RAM-only (tmpfs + overlayfs) and vanish on reboot.
#   - Persists only /data/adb/magisk/ and /data/adb/magisk.db (Superuser allowlist).
set -u

DIR=$(cd "$(dirname "$0")" && pwd)
MAGISKBIN=/data/adb/magisk
MAGISKTMP=/debug_ramdisk

# Avoid SIGPIPE if the exploit parent closes stdout early.
trap '' PIPE

if [ "${1:-}" != "--as-magisk" ]; then
  # Phase 1 (u:r:kernel:s0): sync status page, stage /data/adb/magisk, load live sepolicy.
  if [ -x "$DIR/r5g.bin" ]; then
    "$DIR/r5g.bin" --status-page 2>&1 || true
  fi

  mkdir -p "$MAGISKBIN" /data/adb/modules
  chmod 0700 /data/adb
  chmod 0755 "$MAGISKBIN"

  cp -f "$DIR/magisk" "$MAGISKBIN/magisk"
  cp -f "$DIR/magiskpolicy" "$MAGISKBIN/magiskpolicy"
  cp -f "$DIR/busybox" "$MAGISKBIN/busybox"
  cp -f "$DIR/util_functions.sh" "$MAGISKBIN/util_functions.sh"
  chmod 0755 "$MAGISKBIN/magisk" "$MAGISKBIN/magiskpolicy" "$MAGISKBIN/busybox"
  chmod 0644 "$MAGISKBIN/util_functions.sh"

  # Safety-blocked stubs so Magisk Manager env_check passes while boot flashing is blocked.
  for f in magiskboot magiskinit boot_patch.sh; do
    printf '#!/system/bin/sh\necho "BLOCKED: locked bootloader / no EDL" >&2\nexit 1\n' > "$MAGISKBIN/$f"
    chmod 0755 "$MAGISKBIN/$f"
  done

  if "$MAGISKBIN/magiskpolicy" --live --magisk >/dev/null 2>&1; then
    echo "magiskpolicy applied"
  else
    "$MAGISKBIN/magiskpolicy" --live --magisk 2>&1 || true
  fi

  # Transition into permissive u:r:magisk:s0 BEFORE mounting overlayfs so
  # overlayfs captures u:r:magisk:s0 as creator_cred (not u:r:kernel:s0).
  if [ -x "$DIR/ctxrun" ]; then
    exec "$DIR/ctxrun" u:r:magisk:s0 /system/bin/sh "$0" --as-magisk
  fi
fi

# Phase 2 (u:r:magisk:s0): RAM mounts + magiskd startup.
if grep -q ' /debug_ramdisk .*context=' /proc/self/mountinfo 2>/dev/null; then
  grep -q ' /system/bin .*overlay' /proc/self/mountinfo 2>/dev/null && umount -l /system/bin || true
  umount -l /debug_ramdisk || true
fi

if ! grep -q ' /debug_ramdisk .*tmpfs' /proc/self/mountinfo 2>/dev/null; then
  mount -t tmpfs -o mode=0755 tmpfs "$MAGISKTMP"
fi
chmod 0755 "$MAGISKTMP"
chcon u:object_r:tmpfs:s0 "$MAGISKTMP" 2>/dev/null || true

mkdir -p \
  "$MAGISKTMP/.magisk/busybox" \
  "$MAGISKTMP/.magisk/device" \
  "$MAGISKTMP/.magisk/block" \
  "$MAGISKTMP/.magisk/modules" \
  "$MAGISKTMP/.magisk/preinit" \
  "$MAGISKTMP/.magisk/pts" \
  "$MAGISKTMP/.magisk/rootdir" \
  "$MAGISKTMP/.magisk/worker" \
  "$MAGISKTMP/.ovl/upper" \
  "$MAGISKTMP/.ovl/work"

cp -f "$MAGISKBIN/magisk" "$MAGISKTMP/magisk"
cp -f "$MAGISKBIN/magiskpolicy" "$MAGISKTMP/magiskpolicy"
cp -f "$MAGISKBIN/busybox" "$MAGISKTMP/.magisk/busybox/busybox"
chmod 0755 "$MAGISKTMP/magisk" "$MAGISKTMP/magiskpolicy" "$MAGISKTMP/.magisk/busybox/busybox"

ln -sf magisk "$MAGISKTMP/su"
ln -sf magisk "$MAGISKTMP/resetprop"
ln -sf magiskpolicy "$MAGISKTMP/supolicy"

"$MAGISKTMP/.magisk/busybox/busybox" --install -s "$MAGISKTMP/.magisk/busybox" >/dev/null 2>&1 || true

# Harmless dummy block nodes (major 0 minor 0) so Magisk Manager env_check passes.
[ -b "$MAGISKTMP/.magisk/device/preinit" ] || mknod "$MAGISKTMP/.magisk/device/preinit" b 0 0
[ -b "$MAGISKTMP/.magisk/block/preinit" ]  || mknod "$MAGISKTMP/.magisk/block/preinit" b 0 0

printf 'KEEPVERITY=true\nKEEPFORCEENCRYPT=true\n' > "$MAGISKTMP/.magisk/config"

chmod 0755 "$MAGISKTMP/.magisk" "$MAGISKTMP/.magisk/device" "$MAGISKTMP/.magisk/busybox" "$MAGISKTMP/.magisk/pts"

# Private devpts for interactive su PTYs (e.g. Termux).
if ! grep -q ' /debug_ramdisk/.magisk/pts .*devpts' /proc/self/mountinfo 2>/dev/null; then
  mount -t devpts -o newinstance,mode=0600,ptmxmode=0666 devpts "$MAGISKTMP/.magisk/pts"
fi

chcon -h u:object_r:magisk_file:s0 \
  "$MAGISKTMP/magisk" \
  "$MAGISKTMP/su" \
  "$MAGISKTMP/resetprop" \
  "$MAGISKTMP/magiskpolicy" \
  "$MAGISKTMP/supolicy" \
  "$MAGISKTMP/.magisk" \
  "$MAGISKTMP/.magisk/device" \
  "$MAGISKTMP/.magisk/busybox" \
  "$MAGISKTMP/.magisk/busybox/busybox" 2>/dev/null || true

# Expose su & magisk on /system/bin via RAM-only overlayfs (propagates via shared:1 -> master:1).
chmod 0755 "$MAGISKTMP/.ovl" "$MAGISKTMP/.ovl/upper" "$MAGISKTMP/.ovl/work"
chcon u:object_r:system_file:s0 "$MAGISKTMP/.ovl/upper" 2>/dev/null || true
ln -sf /debug_ramdisk/magisk "$MAGISKTMP/.ovl/upper/su"
ln -sf /debug_ramdisk/magisk "$MAGISKTMP/.ovl/upper/magisk"
chcon -h u:object_r:magisk_file:s0 "$MAGISKTMP/.ovl/upper/su" "$MAGISKTMP/.ovl/upper/magisk" 2>/dev/null || true

if ! grep -q ' /system/bin .*overlay' /proc/self/mountinfo 2>/dev/null; then
  mount -t overlay overlay -o lowerdir=/system/bin,upperdir="$MAGISKTMP/.ovl/upper",workdir="$MAGISKTMP/.ovl/work" /system/bin
fi

chcon -R u:object_r:adb_data_file:s0 /data/adb 2>/dev/null || true
chcon u:object_r:magisk_file:s0 "$MAGISKBIN/magisk" "$MAGISKBIN/magiskpolicy" "$MAGISKBIN/busybox" 2>/dev/null || true

# Start magiskd (already running in u:r:magisk:s0).
if ! "$MAGISKTMP/magisk" -v >/dev/null 2>&1; then
  "$MAGISKTMP/magisk" --daemon
  i=0
  while [ "$i" -lt 25 ]; do
    "$MAGISKTMP/magisk" -v >/dev/null 2>&1 && break
    sleep 0.2
    i=$((i + 1))
  done
  "$MAGISKTMP/magisk" --post-fs-data >/dev/null 2>&1 || true
  "$MAGISKTMP/magisk" --service >/dev/null 2>&1 || true
  "$MAGISKTMP/magisk" --boot-complete >/dev/null 2>&1 || true
fi

if [ "${MAGISK_ENFORCE:-1}" = "1" ]; then
  echo 1 > /sys/fs/selinux/enforce 2>/dev/null || true
fi

VER=$("$MAGISKTMP/magisk" -v 2>&1 || true)
echo "magiskd ver=$VER"
echo "selinux=$(getenforce 2>&1 || true)"
if [ -n "$VER" ] && echo "$VER" | grep -q "MAGISK"; then
  echo "magiskd ready"
else
  echo "magiskd failed"
fi
