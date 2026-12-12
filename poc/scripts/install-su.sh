#!/system/bin/sh
# install-su.sh - make `su` a real command in $PATH on SH-51A (S3290).
#
# root.sh gives you root for one process and starts the daemon, but it cannot
# put a file into /system/bin: / is ext4 mounted ro and dm-verity would fail on
# the next boot anyway.  So this uses an overlayfs mount over /system with the
# upper layer in /data/adb/ovl/upper.  Only the file we add is visible on top;
# everything else passes straight through to the real /system.
#
# Properties:
#   - nothing on disk is modified, the real /system partition is untouched
#   - the mount and the permissive state both vanish on reboot, consistently
#   - adb shell and every process in the shell mount namespace see /system/bin/su
#     (zygote/apps live in their own namespace, so they reach the daemon through
#      the abstract socket instead -- that is what a manager app would do)
#
# Usage: ./install-su.sh     (after root.sh has run at least once)
set -u

DIR=$(cd "$(dirname "$0")" && pwd)
SU=$DIR/su
OVL=/data/adb/ovl
UP=$OVL/upper

[ -x "$SU" ] || { echo "install-su: no su binary at $SU" >&2; exit 1; }

if ! "$SU" -c true >/dev/null 2>&1; then
  echo "install-su: no root daemon yet, starting it via root.sh -d"
  "$DIR/root.sh" -d || exit 1
fi

"$SU" -c "mkdir -p $UP/bin $OVL/work" || exit 1
"$SU" -c "cp $SU $UP/bin/su && chmod 0755 $UP/bin/su" || exit 1

# Drop any overlay left over from an earlier run that does not have our su
# (lazy, because the shell we are talking through is itself running from it).
i=0
while [ "$i" -lt 3 ] && [ ! -x /system/bin/su ] && \
      grep -q ' /system ' /proc/self/mountinfo 2>/dev/null; do
  "$SU" -c "umount -l /system" >/dev/null 2>&1
  i=$((i + 1))
done

if [ ! -x /system/bin/su ]; then
  "$SU" -c "mount -t overlay overlay -o lowerdir=/system,upperdir=$UP,workdir=$OVL/work /system" || {
    echo "install-su: overlay mount failed" >&2
    exit 1
  }
fi

if [ -x /system/bin/su ]; then
  echo "su installed: $(ls -l /system/bin/su)"
else
  echo "install-su: /system/bin/su is still missing" >&2
  exit 1
fi
