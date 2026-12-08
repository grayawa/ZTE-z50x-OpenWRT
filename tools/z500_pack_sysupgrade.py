"""Package a verified Z500 installed-system kernel in OpenWrt's kernel-only tar layout."""

import argparse
from hashlib import sha256
import io
import json
from pathlib import Path
import subprocess
import tarfile
from tempfile import TemporaryDirectory

from z500_nand_slot_layout import KERNEL_BYTES
from z500_verify_native_v11 import (
    TAR_CONTROL, TAR_DIRECTORY, read_fwtool_kernel, read_signed_fwtool_kernel,
    read_upgrade_kernel, run_fwtool, run_usign, upgrade_metadata, verify_image,
)


VARIANTS = ('v11', 'v11-ubi-quiesce', 'v11-universal')


def pack_kernel(image, digest, variant):
    if variant not in VARIANTS:
        raise ValueError('A kernel-only sysupgrade bundle requires an installed-system variant')
    verify_image(image, digest, variant=variant)
    output = io.BytesIO()
    with tarfile.open(fileobj=output, mode='w:', format=tarfile.USTAR_FORMAT) as archive:
        directory = tarfile.TarInfo(TAR_DIRECTORY)
        directory.type = tarfile.DIRTYPE
        directory.mode = 0o755
        archive.addfile(directory)
        for name, data in (('CONTROL', TAR_CONTROL), ('kernel', image)):
            member = tarfile.TarInfo(f'{TAR_DIRECTORY}/{name}')
            member.mode = 0o644
            member.size = len(data)
            archive.addfile(member, io.BytesIO(data))
    bundle = output.getvalue()
    if read_upgrade_kernel(bundle) != image:
        raise ValueError('Packaged kernel differs from the validated input')
    return bundle


def append_metadata(bundle, fwtool, digest, variant):
    with TemporaryDirectory(prefix='z500-fwtool-') as folder:
        image = Path(folder) / 'image.bin'
        metadata = Path(folder) / 'metadata.json'
        image.write_bytes(bundle)
        metadata.write_bytes(json.dumps(upgrade_metadata(variant, digest)).encode('ascii') + b'\n')
        run_fwtool(fwtool, ['-I', str(metadata), str(image)])
        return image.read_bytes()


def append_signature(bundle, fwtool, usign, secret_key):
    with TemporaryDirectory(prefix='z500-usign-') as folder:
        image = Path(folder) / 'image.bin'
        signature = Path(folder) / 'image.sig'
        image.write_bytes(bundle)
        run_usign(usign, ['-S', '-m', str(image), '-s', str(secret_key), '-x', str(signature)])
        run_fwtool(fwtool, ['-S', str(signature), str(image)])
        return image.read_bytes()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('output', type=Path, help='new local tar file')
    parser.add_argument('--sha256', required=True, help='expected SHA-256 from the build receipt')
    parser.add_argument('--variant', choices=VARIANTS, required=True)
    parser.add_argument('--fwtool', help='fwtool executable used to append OpenWrt image metadata')
    parser.add_argument('--usign', help='usign executable used to append an Ed25519 signature trailer')
    parser.add_argument('--secret-key', type=Path, help='usign secret key file')
    parser.add_argument('--public-key', type=Path, help='optional usign public key to verify the signed bundle')
    args = parser.parse_args()
    if bool(args.usign) != bool(args.secret_key):
        parser.error('--usign and --secret-key must be provided together')
    if args.usign and not args.fwtool:
        parser.error('--usign requires --fwtool')
    if args.public_key and not args.usign:
        parser.error('--public-key requires --usign')
    try:
        with args.image.open('rb') as source:
            image = source.read(KERNEL_BYTES + 1)
        bundle = pack_kernel(image, args.sha256, args.variant)
        if args.fwtool:
            bundle = append_metadata(bundle, args.fwtool, args.sha256, args.variant)
            if args.usign:
                bundle = append_signature(bundle, args.fwtool, args.usign, args.secret_key)
                if args.public_key and read_signed_fwtool_kernel(
                    bundle, args.fwtool, args.usign, args.public_key, args.sha256, args.variant
                ) != image:
                    raise ValueError('Signed package differs from the validated kernel')
            elif read_fwtool_kernel(bundle, args.fwtool, args.sha256, args.variant) != image:
                raise ValueError('Metadata-bearing package differs from the validated kernel')
        with args.output.open('xb') as target:
            target.write(bundle)
        print(json.dumps({'bytes': len(bundle), 'sha256': sha256(bundle).hexdigest(),
                          'kernel_sha256': sha256(image).hexdigest(), 'signed': bool(args.usign)}))
    except (OSError, ValueError, subprocess.TimeoutExpired, tarfile.TarError) as error:
        parser.exit(1, f'{error}\n')


if __name__ == '__main__':
    main()
