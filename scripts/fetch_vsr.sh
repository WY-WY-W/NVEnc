#!/bin/sh
# Extract the native VSR model and its licences; no Python package installation.
set -eu
destination=${1:-build/vsr-runtime}
temporary=$(mktemp -d)
trap 'rm -rf "$temporary"' EXIT HUP INT TERM
archive=${2:-"$temporary/vfx.whl"}
wheel=nvidia_vfx-0.2.0.0-cp312-abi3-manylinux_2_27_x86_64.manylinux_2_28_x86_64.whl
if [ ! -f "$archive" ]; then
    curl --fail --location --retry 3 "https://pypi.nvidia.com/nvidia-vfx/$wheel" -o "$archive"
fi
printf '%s  %s\n' 0252866a7b798a6f92c8543443d88f716e8c5bbc6a7ddd77a2754728dada9fa8 "$archive" | sha256sum --check
unzip -q "$archive" 'nvvfx/libs/libnvidia-ngx-vsr.so.1.8.3' \
    'nvidia_vfx-0.2.0.0.dist-info/licenses/packaging/*' -d "$temporary/extracted"
mkdir -p "$destination"
cp "$temporary/extracted/nvvfx/libs/libnvidia-ngx-vsr.so.1.8.3" "$destination/"
mkdir -p "$destination/licenses"
cp -a "$temporary/extracted/nvidia_vfx-0.2.0.0.dist-info/licenses/packaging/." "$destination/licenses/"
