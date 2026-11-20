"""Encode and select complete Z500 router configurations, independent of storage."""
from dataclasses import dataclass
from hashlib import sha256
from struct import Struct


PATHS = (
    'etc/z5netifd-config/network',
    'etc/z5dnsmasq.conf',
    'etc/z5nat.nft',
)
_HEADER = Struct('>8sIQ3I')
_MAGIC = b'Z5CFGv1\0'
_MAX_FILE = 16384
_DIGEST_SIZE = 32
MAX_RECORD = _HEADER.size + len(PATHS) * _MAX_FILE + _DIGEST_SIZE


@dataclass(frozen=True)
class Config:
    generation: int
    files: dict[str, bytes]


def encode(config: Config) -> bytes:
    if (not 0 < config.generation < 2**64 or set(config.files) != set(PATHS)
            or any(not 0 < len(data) <= _MAX_FILE or b'\0' in data
                   for data in config.files.values())):
        raise ValueError('Invalid generation, config path or file size')
    files = [config.files[path] for path in PATHS]
    length = _HEADER.size + sum(map(len, files)) + _DIGEST_SIZE
    body = _HEADER.pack(_MAGIC, length, config.generation, *map(len, files)) + b''.join(files)
    return body + sha256(body).digest()


def decode(record: bytes) -> Config:
    if not _HEADER.size + _DIGEST_SIZE <= len(record) <= MAX_RECORD:
        raise ValueError('Invalid record length')
    magic, length, generation, *sizes = _HEADER.unpack_from(record)
    if (magic != _MAGIC or not generation or length != len(record)
            or any(not 0 < size <= _MAX_FILE for size in sizes)
            or _HEADER.size + sum(sizes) + _DIGEST_SIZE != length):
        raise ValueError('Invalid config header')
    if sha256(record[:-_DIGEST_SIZE]).digest() != record[-_DIGEST_SIZE:]:
        raise ValueError('Invalid config digest')
    files = {}
    offset = _HEADER.size
    for name, size in zip(PATHS, sizes):
        data = record[offset:offset + size]
        if b'\0' in data:
            raise ValueError('Config file contains a NUL byte')
        files[name] = data
        offset += size
    return Config(generation, files)


def select(bank_a: bytes | None, bank_b: bytes | None) -> tuple[str, Config] | None:
    """Choose a complete generation or return None for firmware defaults."""
    valid = []
    for bank, raw in (('a', bank_a), ('b', bank_b)):
        if raw is None:
            continue
        try:
            valid.append((bank, decode(raw)))
        except ValueError:
            continue
    if len(valid) == 2 and valid[0][1].generation == valid[1][1].generation:
        return valid[0] if valid[0][1] == valid[1][1] else None
    return max(valid, key=lambda pair: pair[1].generation, default=None)
