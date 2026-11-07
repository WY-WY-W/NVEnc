#!/usr/bin/env python3
"""Bundle the native VSR model and NVEncC's existing NVRTC dependency."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--runtime', type=Path, required=True)
parser.add_argument('--licenses', type=Path, help='Model licence directory (default: RUNTIME/licenses)')
parser.add_argument('--nvrtc', type=Path, required=True,
                    help='Extracted NVIDIA cuda_nvrtc redistribution archive')
parser.add_argument('--binary', type=Path, required=True)
parser.add_argument('--output', type=Path, required=True)
args = parser.parse_args()
runtime = args.runtime.resolve()
model = runtime / 'libnvidia-ngx-vsr.so.1.8.3'
model_licenses = args.licenses or runtime / 'licenses'
if not model.is_file() or not model_licenses.is_dir():
    parser.error('Expected the VSR model and licences; run scripts/fetch_vsr.sh first')
checksums = []
target = args.output / 'usr/lib/nvencc/vsr'
# Drop libraries left by an earlier bundle when reusing the staging directory.
shutil.rmtree(target, ignore_errors=True)
shutil.rmtree(args.output / 'usr/lib/nvencc/vfx', ignore_errors=True)


def copy_library(source, destination):
    destination.parent.mkdir(parents=True, exist_ok=True)
    if source.is_symlink():
        destination.unlink(missing_ok=True)
        destination.symlink_to(source.readlink())
    else:
        shutil.copy2(source, destination)
    digest = hashlib.sha256()
    with source.open('rb') as handle:
        for chunk in iter(lambda: handle.read(1024 * 1024), b''):
            digest.update(chunk)
    checksums.append(f'{digest.hexdigest()}  {destination.relative_to(args.output)}\n')


copy_library(model, target / model.name)

# NVEncC's YUV/RGB conversion compiles kernels through NVRTC. This is required
# independently of the NGX model.
nvrtc = args.nvrtc / 'lib'
if not (nvrtc / 'libnvrtc.so').is_file() or not (nvrtc / 'libnvrtc-builtins.so').is_file():
    parser.error('NVRTC and its matching builtins library are required')
# NVEncC loads the standard compiler and builtins, not the alternate .alt pair.
for pattern in ('libnvrtc.so*', 'libnvrtc-builtins.so*'):
    for source in nvrtc.glob(pattern):
        copy_library(source, target / source.name)

licenses = args.output / 'usr/share/licenses/nvencc/vsr'
shutil.rmtree(args.output / 'usr/share/licenses/nvencc/vfx', ignore_errors=True)
shutil.rmtree(licenses, ignore_errors=True)
shutil.copytree(model_licenses, licenses)
shutil.copy2(args.nvrtc / 'LICENSE', licenses / 'CUDA-NVRTC-LICENSE')
(licenses / 'SHA256SUMS').write_text(''.join(sorted(checksums)))
(licenses / 'NOTICE').write_text(
    'NVEncC includes the native NVIDIA VSR model from nvidia-vfx 0.2.0.0\n'
    'and the NVIDIA CUDA NVRTC redistribution archive.\n'
    'These components remain under the accompanying NVIDIA and third-party\n'
    'licences; the NVEncC MIT licence does not apply to them.\n')
binary = args.output / 'usr/bin/nvencc'
binary.parent.mkdir(parents=True, exist_ok=True)
shutil.copy2(args.binary, binary)
# DT_RPATH also covers NVRTC's dynamically loaded matching builtins.
# Only patch our executable; keep the NVIDIA libraries unchanged.
subprocess.run(['patchelf', '--force-rpath', '--set-rpath',
                '$ORIGIN/../lib/nvencc/vsr', str(binary)], check=True)
print(f'Staged VSR model, NVRTC, licences, and {binary}')
