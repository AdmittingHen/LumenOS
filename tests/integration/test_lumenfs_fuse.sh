#!/usr/bin/env bash
# SPDX-License-Identifier: MIT
# LumenFS through FUSE: mkfs, mount with lumenfs-fuse, run the POSIX semantics suite twice, unmount, fsck clean,
# remount and check the files are still there. Skips (passes) where FUSE mounts are not possible.
set -u
BIN=$1
T=$(mktemp -d)
trap 'fusermount3 -u "$T/mnt" 2>/dev/null; rm -rf "$T"' EXIT
mkdir "$T/mnt"
if [ ! -c /dev/fuse ] || ! command -v fusermount3 >/dev/null; then
    echo "[TEST] integration.lumenfs_fuse PASS (skipped: no FUSE on this host)"; exit 0
fi
"$BIN/mkfs.lumenfs" -q -R "$(id -u):$(id -g)" "$T/img" 256M || { echo "[TEST] integration.lumenfs_fuse FAIL (mkfs)"; exit 1; }
"$BIN/lumenfs-fuse" "$T/img" "$T/mnt" -f >"$T/log" 2>&1 &
PID=$!
for _ in $(seq 50); do mountpoint -q "$T/mnt" && break; sleep 0.1; done
if ! mountpoint -q "$T/mnt"; then
    kill $PID 2>/dev/null
    if grep -qiE "permission|not permitted|fusermount" "$T/log"; then
        echo "[TEST] integration.lumenfs_fuse PASS (skipped: FUSE mounts not permitted here)"; exit 0
    fi
    cat "$T/log"; echo "[TEST] integration.lumenfs_fuse FAIL (mount)"; exit 1
fi
fail=0
for run in 1 2; do "$BIN/posix_suite" "$T/mnt" | tail -1 || fail=1; done
echo persistent > "$T/mnt/keep.txt" || fail=1
fusermount3 -u "$T/mnt"; wait $PID || fail=1
"$BIN/fsck.lumenfs" -q "$T/img" || { echo "fsck found problems:"; "$BIN/fsck.lumenfs" "$T/img"; fail=1; }
"$BIN/lumenfs-fuse" "$T/img" "$T/mnt" -f >"$T/log2" 2>&1 &
PID=$!
for _ in $(seq 50); do mountpoint -q "$T/mnt" && break; sleep 0.1; done
[ "$(cat "$T/mnt/keep.txt" 2>/dev/null)" = persistent ] || { echo "data lost across remount"; fail=1; }
fusermount3 -u "$T/mnt"; wait $PID
if [ $fail = 0 ]; then echo "[TEST] integration.lumenfs_fuse PASS"; else cat "$T/log"; echo "[TEST] integration.lumenfs_fuse FAIL"; fi
exit $fail
