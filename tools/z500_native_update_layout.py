"""Derive a Z500 second-slot update from checked standalone image bytes."""

from hashlib import sha256
import struct
import zlib

from z500_nand_slot_layout import ERASE, KERNEL_BYTES, kernel_stream, le32, version_valid


PAGE_BYTES = 2048
STANDALONE = bytes((5, 2, 1, 0))
LOAD_AND_ENTRY = struct.pack('>II', 0x42000000, 0x00050042)


def verify_standalone(image):
    """Check the image format used by the already installed Z500 adapter."""
    if len(image) < 64:
        raise ValueError('Truncated uImage header')
    magic, header_crc, _, payload_bytes = struct.unpack_from('>4I', image)
    data_crc, = struct.unpack_from('>I', image, 24)
    if magic != 0x27051956 or payload_bytes != len(image) - 64:
        raise ValueError('Expected one exact legacy uImage')
    if image[16:24] != LOAD_AND_ENTRY or image[28:32] != STANDALONE:
        raise ValueError('Incompatible Z500 native standalone image')
    if zlib.crc32(image[:4] + bytes(4) + image[8:64]) != header_crc or zlib.crc32(image[64:]) != data_crc:
        raise ValueError('Invalid uImage CRC')


def second_slot_update(slot, version_block, image, image_digest, source_sequence, target_sequence):
    """Return the padded kernel, full version block and number of kernel pages."""
    if len(slot) != KERNEL_BYTES or len(version_block) != ERASE:
        raise ValueError('Expected the complete slot and version block')
    previous = version_block[:512]
    if (not version_valid(previous) or zlib.crc32(previous[:508]) != le32(previous, 0x1fc)
            or version_block[512:] != b'\xff' * (ERASE - 512)):
        raise ValueError('Invalid previous version block')
    if le32(previous, 0x1f4) != source_sequence or not 0 < source_sequence < target_sequence < 0xffffffff:
        raise ValueError('Expected the recorded source and a strictly newer version')
    previous_size = le32(previous, 0x34)
    if not 64 <= previous_size <= KERNEL_BYTES - 32:
        raise ValueError('Previous image exceeds its slot')
    old_image = slot[32:32 + previous_size]
    verify_standalone(old_image)
    if zlib.crc32(old_image) != le32(previous, 0x3c):
        raise ValueError('Previous image and version CRC disagree')
    if sha256(image).hexdigest() != image_digest:
        raise ValueError('Candidate does not match the recorded build digest')
    verify_standalone(image)
    kernel = kernel_stream(slot[:32], image)

    header = bytearray(previous)
    for offset, value in ((0x34, len(image)), (0x3c, zlib.crc32(image)), (0x40, 0), (0x1f4, target_sequence)):
        struct.pack_into('<I', header, offset, value)
    struct.pack_into('<I', header, 0xa4, zlib.crc32(header[:164]))
    struct.pack_into('<I', header, 0x1fc, zlib.crc32(header[:508]))
    if not version_valid(header):
        raise ValueError('New version header failed its own validation')
    pages = (32 + len(image) + PAGE_BYTES - 1) // PAGE_BYTES
    return kernel, bytes(header) + version_block[512:], pages
