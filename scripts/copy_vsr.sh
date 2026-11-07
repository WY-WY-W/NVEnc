#!/bin/sh
# Shared by the DEB and RPM builders. Never publish a VSR binary alone.
set -eu
if [ -n "${NVENC_VSR_PACKAGE_ROOT:-}" ]; then
    test -f "$NVENC_VSR_PACKAGE_ROOT/usr/lib/nvencc/vsr/libnvidia-ngx-vsr.so.1.8.3"
    test -f "$NVENC_VSR_PACKAGE_ROOT/usr/lib/nvencc/vsr/libnvrtc.so"
    test -f "$NVENC_VSR_PACKAGE_ROOT/usr/lib/nvencc/vsr/libnvrtc-builtins.so"
    cp -a "$NVENC_VSR_PACKAGE_ROOT/usr" "$1/"
else
    binary=$(readlink -f "$2")
    version=$("$binary" --version) || {
        echo 'Cannot inspect NVEncC; provide its runtime libraries or a CUDA driver stub.' >&2; exit 1
    }
    if printf '%s\n' "$version" | grep -Eq 'ngx[[:space:]]*:[[:space:]]*yes'; then
        echo 'VSR requires a staged model: set NVENC_VSR_PACKAGE_ROOT (see Build.en.md).' >&2
        exit 1
    fi
fi
