"""Offline metadata for one exact OEM-specific standalone RAM candidate.

No writer, device I/O, generic standalone-image admission or flash authority.
The ordinary Linux type-2 constructor is deliberately left unchanged.
"""
import hashlib
import struct
import zlib
import z500_nand_slot_layout as original

ERASE=original.ERASE
KERNEL_BYTES=original.KERNEL_BYTES
SLOTS=original.SLOTS
version_valid=original.version_valid
le32=original.le32
kernel_stream=original.kernel_stream
EXACT_IMAGE_SHA256='33b7e9282bd729fc40f47cbcc0cd1e97d475a666c44363683a1d919f3bc60f36'

def candidate_header(previous,image,sequence):
    if hashlib.sha256(image).hexdigest()!=EXACT_IMAGE_SHA256:
        raise ValueError('Only the exact standalone a2 image is admitted')
    if image[28:32]!=bytes([5,2,1,0]) or struct.unpack_from('>I',image,20)[0]!=0x00050042:
        raise ValueError('Expected this OEM double-REV standalone entry')
    if not version_valid(previous) or not 0<sequence<0xffffffff or sequence<=le32(previous,0x1f4):
        raise ValueError('Valid previous version and strictly newer sequence required')
    if len(image)+32>KERNEL_BYTES or struct.unpack_from('>I',image,12)[0]+64!=len(image):
        raise ValueError('One exact bounded uImage is required')
    h=bytearray(image[:64]);h[4:8]=bytes(4)
    if zlib.crc32(h)!=struct.unpack_from('>I',image,4)[0] or zlib.crc32(image[64:])!=struct.unpack_from('>I',image,24)[0]:
        raise ValueError('uImage CRC mismatch')
    result=bytearray(previous)
    for offset,value in [(0x34,len(image)),(0x3c,zlib.crc32(image)),(0x40,0),(0x1f4,sequence)]:
        struct.pack_into('<I',result,offset,value)
    struct.pack_into('<I',result,0xa4,zlib.crc32(result[:164]))
    struct.pack_into('<I',result,0x1fc,zlib.crc32(result[:508]))
    assert version_valid(result)
    return bytes(result)
