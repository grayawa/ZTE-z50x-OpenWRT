"""Pure offline Z500 slot metadata construction. No I/O to a device.

This module is not a flash writer or a sysupgrade image format. Callers must
bind current full erase-block reads and a reviewed bounded writer separately.
"""
import struct
import zlib

ERASE = 0x20000
KERNEL_BYTES = 0x380000
SLOTS = ((0x700000, 0xA80000, 0x16E0000),
         (0x2000000, 0x2380000, 0x2FE0000))
VERSION_MAGIC = bytes.fromhex('333333336666666699999999cccccccc')
KERNEL_MAGIC = bytes.fromhex('33333333cccccccc88888888dddddddd')

def le32(data, offset):
    return struct.unpack_from('<I', data, offset)[0]

def version_valid(header):
    """Finite local rules; not an emulation of the complete OEM scanner."""
    return (len(header) == 512 and le32(header, 4) == 0
            and header[0xF4:0x104] == VERSION_MAGIC
            and zlib.crc32(header[:164]) == le32(header, 164))

def candidate_header(previous, image, sequence):
    if not version_valid(previous):
        raise ValueError('The exact OEM version header is required')
    if not 0 < sequence < 0xFFFFFFFF or sequence <= le32(previous, 0x1F4):
        raise ValueError('A strictly newer nonwrapping sequence is required')
    if len(image) < 64 or len(image) + 32 > KERNEL_BYTES:
        raise ValueError('Image exceeds the fixed Z500 kernel component')
    header = bytearray(image[:64])
    magic, expected_hcrc, _, size = struct.unpack_from('>4I', header)
    if magic != 0x27051956 or size + 64 != len(image):
        raise ValueError('Expected one exact legacy uImage')
    struct.pack_into('>I', header, 4, 0)
    if zlib.crc32(header) != expected_hcrc:
        raise ValueError('uImage header CRC mismatch')
    if zlib.crc32(image[64:]) != struct.unpack_from('>I', image, 24)[0]:
        raise ValueError('uImage data CRC mismatch')
    if image[28:32] != bytes([5, 2, 2, 0]):
        raise ValueError('Expected Linux ARM kernel with no outer compression')
    result = bytearray(previous)
    for offset, value in [(0x34, len(image)), (0x3C, zlib.crc32(image)),
                          (0x40, 0), (0x1F4, sequence)]:
        struct.pack_into('<I', result, offset, value)
    struct.pack_into('<I', result, 0xA4, zlib.crc32(result[:164]))
    struct.pack_into('<I', result, 0x1FC, zlib.crc32(result[:508]))
    assert version_valid(result)
    return bytes(result)

def kernel_stream(previous_prefix, image):
    if len(previous_prefix) != 32 or previous_prefix[:16] != KERNEL_MAGIC:
        raise ValueError('Exact existing 32-byte vendor prefix is required')
    stream = previous_prefix + image
    if len(stream) > KERNEL_BYTES:
        raise ValueError('Kernel slot overflow')
    return stream + b'\xff' * (-len(stream) % ERASE)
