"""Verify a Z500 uImage or preview a second-slot update on a build host."""

import argparse
from hashlib import sha256
import io
import json
from pathlib import Path
import subprocess
import tarfile
from tempfile import TemporaryDirectory

from z500_nand_slot_layout import ERASE, KERNEL_BYTES, SLOTS, le32
from z500_native_update_layout import PAGE_BYTES, second_slot_update, verify_standalone


IMAGE_NAMES = {
    'v11': b'Z500 NATIVE V11',
    'v11-ubi-quiesce': b'Z500 V11 UBI QUIESCE',
    'v11-universal': b'Z500 OPENWRT UNIVERSAL',
    'first-install-ubi-quiesce': b'Z500 FIRST INSTALL UBI QUIESCE',
    'first-install-lan': b'Z500 FIRST INSTALL LAN',
}
TAR_BOARD = 'zte,zxhn-z500'
TAR_DIRECTORY = f'sysupgrade-{TAR_BOARD}'
TAR_CONTROL = f'BOARD={TAR_BOARD}\n'.encode('ascii')
TAR_MAX_BYTES = KERNEL_BYTES + 32768
FWTOOL_METADATA_MAX_BYTES = 4096
FWTOOL_INFO_OVERHEAD = 24  # Eight-byte header and 16-byte trailer.
FWTOOL_MAX_BYTES = TAR_MAX_BYTES + FWTOOL_METADATA_MAX_BYTES + FWTOOL_INFO_OVERHEAD
USIGN_SIG_MAX_BYTES = 512
SIGNED_FWTOOL_MAX_BYTES = FWTOOL_MAX_BYTES + USIGN_SIG_MAX_BYTES + FWTOOL_INFO_OVERHEAD


def verify_image(image, expected_digest, *, variant='v11'):
    """Check the exact build digest, legacy header, CRCs, and slot fit."""
    verify_standalone(image)
    name = IMAGE_NAMES.get(variant)
    if name is None or image[32:64] != name.ljust(32, b'\0'):
        raise ValueError(f'Unexpected Z500 image name for {variant}')
    size_with_prefix = 32 + len(image)
    if size_with_prefix > KERNEL_BYTES:
        raise ValueError('Image and 32-byte NAND prefix exceed the second slot')
    digest = sha256(image).hexdigest()
    if digest != expected_digest.lower():
        raise ValueError('Image does not match the expected SHA-256')
    kernel_start, kernel_end, version = SLOTS[1]
    return {
        'image_bytes': len(image),
        'image_sha256': digest,
        'second_slot_kernel_blocks': [kernel_start // ERASE, kernel_end // ERASE - 1],
        'second_slot_version_block': version // ERASE,
        'kernel_pages_with_prefix': (size_with_prefix + PAGE_BYTES - 1) // PAGE_BYTES,
        'kernel_slot_free_bytes': KERNEL_BYTES - size_with_prefix,
    }


def _slot_preview(image, digest, previous_slot, previous_version, source_sequence, target_sequence):
    kernel, version, pages = second_slot_update(previous_slot, previous_version, image,
                                                digest, source_sequence, target_sequence)
    return {
        'source_sequence': source_sequence,
        'target_sequence': target_sequence,
        'kernel_slot_sha256': sha256(kernel).hexdigest(),
        'version_block_sha256': sha256(version).hexdigest(),
        'planned_erases': len(kernel) // ERASE + 1,
        'planned_page_programs': pages + 1,
        'version_page_last': True,
    }


def preview_v10_upgrade(image, expected_digest, previous_slot, previous_version):
    """Derive an offline preview for the verified V10-to-V11 path."""
    report = verify_image(image, expected_digest)
    report['v10_upgrade_preview'] = _slot_preview(image, report['image_sha256'], previous_slot,
                                                  previous_version, 10, 11)
    return report


def preview_upgrade(image, expected_digest, previous_slot, previous_version, target_sequence, *, variant):
    """Preview a data-preserving update from an exact archived slot and version block."""
    if variant in ('first-install-ubi-quiesce', 'first-install-lan'):
        raise ValueError('The first-install variant requires separately initialized data volumes')
    if len(previous_version) != ERASE:
        raise ValueError('Expected the complete second-slot version block')
    report = verify_image(image, expected_digest, variant=variant)
    source_sequence = le32(previous_version, 0x1f4)
    report['second_slot_upgrade_preview'] = _slot_preview(image, report['image_sha256'], previous_slot,
                                                          previous_version, source_sequence, target_sequence)
    return report


def read_upgrade_kernel(data):
    """Read the kernel-only OpenWrt tar layout without extracting any files."""
    if len(data) > TAR_MAX_BYTES or len(data) % 512:
        raise ValueError('Expected a bounded uncompressed sysupgrade tar')
    expected = {TAR_DIRECTORY, TAR_DIRECTORY + '/CONTROL', TAR_DIRECTORY + '/kernel'}
    payloads = {}
    offset = 0
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:') as archive:
        for member in archive:
            name = member.name.rstrip('/')
            if (name not in expected or name in payloads or member.offset != offset
                    or member.offset_data != offset + 512):
                raise ValueError('Unexpected or duplicate sysupgrade tar entry')
            if name == TAR_DIRECTORY:
                if not member.isdir() or member.size:
                    raise ValueError('Invalid sysupgrade board directory')
                payloads[name] = b''
            else:
                limit = len(TAR_CONTROL) if name.endswith('/CONTROL') else KERNEL_BYTES
                if (member.name != name or member.type not in (tarfile.REGTYPE, tarfile.AREGTYPE)
                        or not 0 < member.size <= limit):
                    raise ValueError('Invalid sysupgrade board data or kernel size')
                with archive.extractfile(member) as stream:
                    payloads[name] = stream.read()
            offset = member.offset_data + (member.size + 511) // 512 * 512
    if (payloads.keys() != expected or payloads[TAR_DIRECTORY + '/CONTROL'] != TAR_CONTROL
            or len(data) - offset < 1024 or any(data[offset:])):
        raise ValueError('Incomplete sysupgrade tar, wrong board, or unexpected trailer')
    return payloads[TAR_DIRECTORY + '/kernel']


def upgrade_metadata(variant, kernel_sha256):
    return {
        'metadata_version': '1.1',
        'compat_version': '1.0',
        'supported_devices': [TAR_BOARD],
        'z500_kernel': {'variant': variant, 'sha256': kernel_sha256.lower()},
    }


def run_fwtool(fwtool, arguments):
    result = subprocess.run([fwtool, '-q', *arguments], stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL, timeout=15)
    if result.returncode:
        raise ValueError('fwtool rejected the image metadata operation')


def _unique_metadata_fields(pairs):
    fields = dict(pairs)
    if len(fields) != len(pairs):
        raise ValueError('Duplicate sysupgrade metadata field')
    return fields


def run_usign(usign, arguments):
    result = subprocess.run([usign, *arguments], stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL, timeout=15)
    if result.returncode:
        raise ValueError('usign rejected the image signature')


def read_fwtool_kernel(data, fwtool, expected_digest, variant):
    """Verify and remove one OpenWrt metadata trailer from a temporary image copy."""
    if len(data) > FWTOOL_MAX_BYTES:
        raise ValueError('Z500 image exceeds the fwtool input bound')
    with TemporaryDirectory(prefix='z500-fwtool-') as folder:
        image = Path(folder) / 'image.bin'
        metadata = Path(folder) / 'metadata.json'
        image.write_bytes(data)
        run_fwtool(fwtool, ['-i', str(metadata), '-t', str(image)])
        info = metadata.read_bytes()
        archive = image.read_bytes()
    if (not 0 < len(info) <= FWTOOL_METADATA_MAX_BYTES
            or len(data) - len(archive) != len(info) + FWTOOL_INFO_OVERHEAD
            or not data.startswith(archive)):
        raise ValueError('Expected exactly one fwtool metadata record')
    try:
        fields = json.loads(info.decode('utf-8'), object_pairs_hook=_unique_metadata_fields)
    except RecursionError as error:
        raise ValueError('Invalid sysupgrade metadata nesting') from error
    if fields != upgrade_metadata(variant, expected_digest):
        raise ValueError('Unexpected Z500 board, compatibility version, or kernel identity in metadata')
    return read_upgrade_kernel(archive)


def read_signed_fwtool_kernel(data, fwtool, usign, public_key, expected_digest, variant):
    """Verify and strip one Ed25519 signature trailer before checking metadata and kernel."""
    if len(data) > SIGNED_FWTOOL_MAX_BYTES:
        raise ValueError('Signed Z500 image exceeds the bounded size')
    with TemporaryDirectory(prefix='z500-usign-') as folder:
        image = Path(folder) / 'image.bin'
        signature = Path(folder) / 'image.sig'
        image.write_bytes(data)
        run_fwtool(fwtool, ['-s', str(signature), '-t', str(image)])
        sig_bytes = signature.read_bytes()
        stripped = image.read_bytes()
        if (not 0 < len(sig_bytes) <= USIGN_SIG_MAX_BYTES
                or len(data) - len(stripped) != len(sig_bytes) + 16
                or not data.startswith(stripped)):
            raise ValueError('Expected exactly one fwtool signature record')
        run_usign(usign, ['-V', '-q', '-m', str(image), '-p', str(public_key), '-x', str(signature)])
    return read_fwtool_kernel(stripped, fwtool, expected_digest, variant)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image', type=Path)
    parser.add_argument('--sha256', required=True, help='expected SHA-256 from the build receipt')
    parser.add_argument('--variant', choices=IMAGE_NAMES, default='v11', help='expected build variant')
    parser.add_argument('--sysupgrade-tar', action='store_true', help='read a kernel-only OpenWrt tar before offline checks')
    parser.add_argument('--fwtool', help='fwtool executable for a sysupgrade tar with one metadata record')
    parser.add_argument('--usign', help='usign executable for verifying Ed25519 signature trailer')
    parser.add_argument('--public-key', type=Path, help='usign public key file')
    parser.add_argument('--v10-slot', type=Path, help='main-area dump of all 28 V10 second-slot kernel blocks')
    parser.add_argument('--v10-version-block', type=Path, help='main-area dump of V10 block 383')
    parser.add_argument('--current-slot', type=Path, help='main-area dump of all 28 current second-slot kernel blocks')
    parser.add_argument('--current-version-block', type=Path, help='main-area dump of current block 383')
    parser.add_argument('--target-sequence', type=int, help='new nonwrapping NAND boot sequence')
    args = parser.parse_args()
    if (args.v10_slot is None) != (args.v10_version_block is None):
        parser.error('Provide both --v10-slot and --v10-version-block for an upgrade preview')
    current_inputs = (args.current_slot, args.current_version_block, args.target_sequence)
    current_requested = any(value is not None for value in current_inputs)
    if current_requested and any(value is None for value in current_inputs):
        parser.error('Provide --current-slot, --current-version-block and --target-sequence together')
    if args.v10_slot is not None and (current_requested or args.variant != 'v11'):
        parser.error('The legacy --v10 options require the v11 variant and their own input pair')
    if args.sysupgrade_tar and args.variant.startswith('first-install-'):
        parser.error('The kernel-only sysupgrade tar requires an installed-system variant')
    if args.fwtool and not args.sysupgrade_tar:
        parser.error('--fwtool requires --sysupgrade-tar')
    if bool(args.usign) != bool(args.public_key):
        parser.error('--usign and --public-key must be provided together')
    if args.usign and not args.fwtool:
        parser.error('--usign requires --fwtool')
    try:
        with args.image.open('rb') as stream:
            if args.usign:
                image = read_signed_fwtool_kernel(
                    stream.read(SIGNED_FWTOOL_MAX_BYTES + 1), args.fwtool, args.usign,
                    args.public_key, args.sha256, args.variant,
                )
            elif args.fwtool:
                image = read_fwtool_kernel(stream.read(FWTOOL_MAX_BYTES + 1), args.fwtool,
                                           args.sha256, args.variant)
            elif args.sysupgrade_tar:
                image = read_upgrade_kernel(stream.read(TAR_MAX_BYTES + 1))
            else:
                image = stream.read(KERNEL_BYTES)
        if args.v10_slot is not None:
            with args.v10_slot.open('rb') as slot, args.v10_version_block.open('rb') as version:
                report = preview_v10_upgrade(image, args.sha256, slot.read(KERNEL_BYTES + 1), version.read(ERASE + 1))
        elif current_requested:
            with args.current_slot.open('rb') as slot, args.current_version_block.open('rb') as version:
                report = preview_upgrade(image, args.sha256, slot.read(KERNEL_BYTES + 1), version.read(ERASE + 1),
                                         args.target_sequence, variant=args.variant)
        else:
            report = verify_image(image, args.sha256, variant=args.variant)
        print(json.dumps(report, indent=2))
    except (OSError, ValueError, subprocess.TimeoutExpired, tarfile.TarError) as error:
        parser.exit(1, f'{error}\n')


if __name__ == '__main__':
    main()
