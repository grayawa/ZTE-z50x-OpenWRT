#!/usr/bin/env python3
"""Inspect, export and prepare a Z500 V5 raw configuration update offline."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'experiments/z500-minboot/config-ubi-banks-a1'))
from record import Config, MAX_RECORD, PATHS, decode, encode, select


PAGE = 2048
PAGES_PER_BLOCK = 64
BLOCK_BYTES = PAGE * PAGES_PER_BLOCK
DATA_PAGE, COMMIT_PAGE = 2, 27
DATA_OFFSET, COMMIT_OFFSET = DATA_PAGE * PAGE, COMMIT_PAGE * PAGE
ERASED = b'\xff'
BANKS = {'a': 446, 'b': 447}
COMMIT = struct.Struct('>8sIQ32s')
MAX_GENERATION = (1 << 64) - 1


def digest(data):
    return hashlib.sha256(data).hexdigest()


def read_bank(bank):
    """Decode the main-area view using the boot reader's commit rules."""
    if len(bank) != BLOCK_BYTES:
        raise ValueError('A bank must contain exactly 131072 bytes')
    page = bank[COMMIT_OFFSET:COMMIT_OFFSET + PAGE]
    magic, length, generation, expected = COMMIT.unpack_from(page)
    if (magic != b'Z5CFGEND' or not 64 <= length <= MAX_RECORD
            or page[COMMIT.size:] != ERASED * (PAGE - COMMIT.size)):
        return None
    record = bank[DATA_OFFSET:DATA_OFFSET + length]
    if hashlib.sha256(record).digest() != expected:
        return None
    try:
        config = decode(record)
    except ValueError:
        return None
    return record if config.generation == generation else None


def split_capture(capture):
    if len(capture) != len(BANKS) * BLOCK_BYTES:
        raise ValueError('Use the complete 262144-byte main-area capture of /dev/mtd1')
    return {name: capture[index * BLOCK_BYTES:(index + 1) * BLOCK_BYTES]
            for index, name in enumerate(BANKS)}


def inspect(capture):
    banks = split_capture(capture)
    records = {name: read_bank(data) for name, data in banks.items()}
    selected = select(records['a'], records['b'])
    entries = {}
    for name, raw in records.items():
        config = decode(raw) if raw is not None else None
        entries[name] = dict(block=BANKS[name], main_sha256=digest(banks[name]),
                             generation=config.generation if config else None,
                             file_sha256={path: digest(data) for path, data in config.files.items()} if config else None)
    return dict(bytes=len(capture), capture_sha256=digest(capture), banks=entries,
                selected_bank=selected[0] if selected else None,
                generation=selected[1].generation if selected else None)


def make_plan(capture, candidates):
    banks = split_capture(capture)
    a, b = (read_bank(banks[name]) for name in BANKS)
    prior = select(a, b)
    if prior is None:
        raise ValueError('A committed, unambiguous fallback configuration is required')
    active, config = prior
    if config.generation == MAX_GENERATION:
        raise ValueError('Config generation space is exhausted')
    generation = config.generation + 1
    record = encode(Config(generation, candidates))
    if candidates == config.files:
        raise ValueError('Candidate files are identical to the current configuration')
    if len(record) > PAGE:
        raise ValueError(f'Encoded configuration is {len(record)} bytes and exceeds the verified 2048-byte writer')

    target = 'b' if active == 'a' else 'a'
    data_page = record.ljust(PAGE, ERASED)
    commit_page = COMMIT.pack(b'Z5CFGEND', len(record), generation, hashlib.sha256(record).digest()).ljust(PAGE, ERASED)
    bank = (ERASED * DATA_OFFSET + data_page + ERASED * (COMMIT_OFFSET - DATA_OFFSET - PAGE)
            + commit_page + ERASED * (BLOCK_BYTES - COMMIT_OFFSET - PAGE))
    payload = data_page + commit_page
    after = {**banks, target: bank}
    with_data = bank[:COMMIT_OFFSET] + ERASED * (BLOCK_BYTES - COMMIT_OFFSET)
    plan = dict(schema=1, source_capture_sha256=digest(capture), active_bank=active,
                active_generation=config.generation, active_bank_sha256=digest(banks[active]),
                target_bank=target, target_block=BANKS[target], target_before_sha256=digest(banks[target]),
                generation=generation, program_pages=[DATA_PAGE, COMMIT_PAGE], erase_limit=1, program_limit=2,
                changed_files=[path for path in PATHS if candidates[path] != config.files[path]],
                files_sha256={path: digest(candidates[path]) for path in PATHS},
                record_bytes=len(record), record_sha256=digest(record), payload_sha256=digest(payload),
                target_main_sha256=digest(bank), target_data_only_sha256=digest(with_data),
                expected_capture_sha256=digest(b''.join(after.values())))
    return plan, bank, payload


def verify_bundle(capture, directory):
    bank = (directory / 'target-bank.bin').read_bytes()
    raw = read_bank(bank)
    if raw is None:
        raise ValueError('The bundle has an invalid committed bank')
    plan, expected_bank, expected_payload = make_plan(capture, decode(raw).files)
    recorded = json.loads((directory / 'plan.json').read_text(encoding='utf-8'))
    if (bank != expected_bank or (directory / 'payload.bin').read_bytes() != expected_payload
            or json.dumps(recorded, sort_keys=True) != json.dumps(plan, sort_keys=True)):
        raise ValueError('The bundle differs from the plan recomputed against this capture')
    return plan, bank, expected_payload


def read_candidate(directory):
    root = directory.resolve(strict=True)
    files = {}
    for path in PATHS:
        candidate = (root / path).resolve(strict=True)
        if not candidate.is_relative_to(root) or not candidate.is_file():
            raise ValueError(f'Expected a configuration file inside the candidate directory at {path}')
        with candidate.open('rb') as stream:
            data = stream.read(PAGE + 1)
        if not data or len(data) > PAGE:
            raise ValueError(f'Invalid size for the one-page writer at {path}')
        files[path] = data
    return files


def export(capture, bank_name, directory):
    banks = split_capture(capture)
    records = {name: read_bank(data) for name, data in banks.items()}
    if bank_name == 'active':
        selected = select(records['a'], records['b'])
        if selected is None:
            raise ValueError('The capture has no unambiguous active bank')
        bank_name = selected[0]
    raw = records[bank_name]
    if raw is None:
        raise ValueError(f'Bank {bank_name.upper()} has no valid committed record')
    config = decode(raw)
    directory.mkdir(mode=0o700)
    for path, data in config.files.items():
        file = directory / path
        file.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        with file.open('xb') as output:
            output.write(data)
    return dict(bank=bank_name, generation=config.generation, exported_paths=list(PATHS))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest='command', required=True)
    for name in ('inspect', 'export', 'prepare', 'verify'):
        command = sub.add_parser(name)
        command.add_argument('capture', type=Path)
        if name != 'inspect':
            command.add_argument('directory', type=Path)
        if name == 'export':
            command.add_argument('--bank', choices=['active', *BANKS], default='active')
        if name == 'prepare':
            command.add_argument('--files', type=Path, required=True)
    args = parser.parse_args()
    try:
        with args.capture.open('rb') as stream:
            capture = stream.read(len(BANKS) * BLOCK_BYTES + 1)
        if args.command == 'inspect':
            report = inspect(capture)
        elif args.command == 'export':
            report = export(capture, args.bank, args.directory)
        elif args.command == 'prepare':
            report, bank, payload = make_plan(capture, read_candidate(args.files))
            args.directory.mkdir(mode=0o700)
            for name, data in (('target-bank.bin', bank), ('payload.bin', payload)):
                with (args.directory / name).open('xb') as output:
                    output.write(data)
            with (args.directory / 'plan.json').open('x', encoding='utf-8') as output:
                json.dump(report, output, indent=2)
                output.write('\n')
        else:
            report, _, _ = verify_bundle(capture, args.directory)
    except (OSError, ValueError) as error:
        parser.exit(2, f'{error}\n')
    print(json.dumps(report, indent=2))


if __name__ == '__main__':
    main()
