#!/system/bin/sh
# start-magisk.sh - Bootless RAM-only Magisk v31.1 root-control bootstrap for SH-51A (S3290)
#
# Strict constraints:
#   - NO partition writes, NO boot patching, NO flashing, NO bootloader changes.
#   - All runtime mounts live in RAM (tmpfs on /debug_ramdisk + overlayfs on /system/bin).
#   - Persists only /data/adb/magisk/ binaries and /data/adb/magisk.db (Superuser allowlist).
#   - Modules / Zygisk / boot-patching scripts are deliberately disabled.
#
# Usage (from adb shell or Shizuku):
#   /data/local/tmp/start-magisk.sh              # start live Magisk & restore SELinux Enforcing (default)
#   /data/local/tmp/start-magisk.sh --permissive # leave SELinux in Permissive mode
set -u

SELF=$(cd "$(dirname "$0")" && pwd)/$(basename "$0")
TMPDIR=/data/local/tmp
SU_BOOT=$TMPDIR/su
ROOTSH=$TMPDIR/root.sh
CTXRUN=$TMPDIR/ctxrun
MAGISKBIN=/data/adb/magisk
MAGISKTMP=/debug_ramdisk

STAGE=outer
ENFORCE=1
for arg in "$@"; do
  case "$arg" in
    --inner) STAGE=inner ;;
    --as-magisk) STAGE=magisk ;;
    --enforce) ENFORCE=1 ;;
    --permissive) ENFORCE=0 ;;
  esac
done

EXTRA=""
[ "$ENFORCE" = "0" ] && EXTRA="--permissive"

# Stage 1 (non-root shell / Shizuku): ensure sud is up, then re-exec as uid 0
if [ "$STAGE" = "outer" ]; then
  if ! "$SU_BOOT" -c true >/dev/null 2>&1; then
    echo "[*] sud not running; acquiring per-boot root via root.sh -d ..."
    [ -x "$ROOTSH" ] || { echo "[!] missing $ROOTSH" >&2; exit 1; }
    "$ROOTSH" -d || { echo "[!] root.sh -d failed" >&2; exit 1; }
  fi
  exec "$SU_BOOT" -c "'$SELF' --inner $EXTRA"
fi

set -e

# Stage 2 (u:r:kernel:s0): load live sepolicy, then transition into permissive u:r:magisk:s0
# BEFORE mounting overlayfs so overlayfs captures u:r:magisk:s0 as creator_cred.
if [ "$STAGE" = "inner" ]; then
  for bin in magisk magiskpolicy busybox util_functions.sh; do
    if [ ! -f "$MAGISKBIN/$bin" ]; then
      echo "[!] missing $MAGISKBIN/$bin" >&2
      exit 1
    fi
  done

  "$MAGISKBIN/magiskpolicy" --live --magisk >/dev/null 2>&1 || "$MAGISKBIN/magiskpolicy" --live --magisk

  if [ -x "$CTXRUN" ]; then
    exec "$CTXRUN" u:r:magisk:s0 /system/bin/sh "$SELF" --as-magisk $EXTRA
  fi
fi

# Stage 3 (u:r:magisk:s0 inside PID 1's shared mount namespace)
if grep -q ' /debug_ramdisk .*context=' /proc/self/mountinfo 2>/dev/null; then
  grep -q ' /system/bin .*overlay' /proc/self/mountinfo 2>/dev/null && umount -l /system/bin || true
  umount -l /debug_ramdisk || true
fi

if ! grep -q ' /debug_ramdisk .*tmpfs' /proc/self/mountinfo 2>/dev/null; then
  mount -t tmpfs -o mode=0755 tmpfs "$MAGISKTMP"
fi
chmod 0755 "$MAGISKTMP"
chcon u:object_r:tmpfs:s0 "$MAGISKTMP" || true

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

# Harmless dummy block nodes (major 0 minor 0) so Magisk Manager env_check passes without touching real partitions
[ -b "$MAGISKTMP/.magisk/device/preinit" ] || mknod "$MAGISKTMP/.magisk/device/preinit" b 0 0
[ -b "$MAGISKTMP/.magisk/block/preinit" ]  || mknod "$MAGISKTMP/.magisk/block/preinit" b 0 0

printf 'KEEPVERITY=true\nKEEPFORCEENCRYPT=true\n' > "$MAGISKTMP/.magisk/config"

chmod 0755 "$MAGISKTMP/.magisk" "$MAGISKTMP/.magisk/device" "$MAGISKTMP/.magisk/busybox" "$MAGISKTMP/.magisk/pts"

# Private devpts for interactive su PTYs (required by terminal apps like Termux)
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
  "$MAGISKTMP/.magisk/busybox/busybox" || true

# Expose su & magisk in /system/bin via RAM-only overlayfs (propagates via shared:1 -> master:1 to zygote64 & all apps)
chmod 0755 "$MAGISKTMP/.ovl" "$MAGISKTMP/.ovl/upper" "$MAGISKTMP/.ovl/work"
chcon u:object_r:system_file:s0 "$MAGISKTMP/.ovl/upper" || true
ln -sf /debug_ramdisk/magisk "$MAGISKTMP/.ovl/upper/su"
ln -sf /debug_ramdisk/magisk "$MAGISKTMP/.ovl/upper/magisk"
chcon -h u:object_r:magisk_file:s0 "$MAGISKTMP/.ovl/upper/su" "$MAGISKTMP/.ovl/upper/magisk" || true

if ! grep -q ' /system/bin .*overlay' /proc/self/mountinfo 2>/dev/null; then
  mount -t overlay overlay -o lowerdir=/system/bin,upperdir="$MAGISKTMP/.ovl/upper",workdir="$MAGISKTMP/.ovl/work" /system/bin
fi

chmod 0700 /data/adb
chmod 0755 "$MAGISKBIN"
mkdir -p /data/adb/modules
chcon -R u:object_r:adb_data_file:s0 /data/adb || true
chcon u:object_r:magisk_file:s0 "$MAGISKBIN/magisk" "$MAGISKBIN/magiskpolicy" "$MAGISKBIN/busybox" || true

# Start magiskd (already in u:r:magisk:s0)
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

echo "[+] magisk version: $("$MAGISKTMP/magisk" -v 2>&1)"
echo "[+] magisk path:    $("$MAGISKTMP/magisk" --path 2>&1)"
echo "[+] su in PATH:     $(ls -l /system/bin/su 2>&1)"
echo "[+] ptmx:           $(ls -l "$MAGISKTMP/.magisk/pts/ptmx" 2>&1)"
echo "[+] socket:         $(ls -lZ "$MAGISKTMP/.magisk/device/socket" 2>&1)"

if [ "$ENFORCE" = "1" ]; then
  echo 1 > /sys/fs/selinux/enforce
  echo "[+] SELinux:        $(getenforce)"
fi
