"""Verify fixed update captures against the hashes compiled into the RAM image."""
import hashlib

PAGE_BYTES = 2048
VIEW_BYTES = 2112
PAGES_PER_BLOCK = 64


def assess_capture(state, capture, binding, phase):
    if phase not in ('before', 'after'):
        raise ValueError('CAPTURE_PHASE')
    applied = phase == 'after'
    erases, programs = (25, 1504) if applied else (0, 0)
    pages = 33280 if applied else 7936
    expected = dict(
        schema=1, role='FIXED_NATIVE_KERNEL_UPDATE',
        payload_bytes=binding['payload_bytes'], payload_verified=1,
        preview_attempted=1, preview_ready=1, apply_attempted=int(applied),
        complete=int(applied), gate_closed=1, stage=10 if applied else 0,
        error=0, preview_error=0, apply_error=0, cleanup_error=0,
        erase_attempts=erases, erases_completed=erases,
        program_attempts=programs, programs_completed=programs,
        hw_erase_attempts=erases, hw_erases_completed=erases,
        hw_program_attempts=programs, hw_programs_completed=programs,
        read_calls=pages, read_pages=pages, corrected_target=0,
        capture_ready=1, capture_phase=2 if applied else 1,
        capture_bytes=binding['capture_bytes'],
        root_MTD_flags=0, root_write_backend=False, root_metadata_writes=0,
        kernel_first_block=256, kernel_blocks=24, version_block=383,
        max_erases=25, max_programs=1504,
    )
    for key, value in expected.items():
        if type(state.get(key)) is not type(value) or state[key] != value:
            raise ValueError('UPDATE_STATE_' + key)
    if len(capture) != binding['capture_bytes']:
        raise ValueError('CAPTURE_LENGTH')
    digest = hashlib.sha256(capture).hexdigest()
    if digest != state['capture_sha256']:
        raise ValueError('CAPTURE_KERNEL_SHA')
    for block in binding['blocks']:
        offset = block['snapshot_offset']
        if capture[offset + PAGE_BYTES] != 255:
            raise ValueError('BAD_MARKER_' + str(block['block']))
        main = b''.join(capture[pos:pos + PAGE_BYTES] for pos in
                        range(offset, offset + PAGES_PER_BLOCK * VIEW_BYTES, VIEW_BYTES))
        if hashlib.sha256(main).hexdigest() != block[phase + '_sha256']:
            raise ValueError('CAPTURE_BLOCK_' + str(block['block']))
    return dict(phase=phase, capture_sha256=digest, blocks=len(binding['blocks']),
                read_pages=pages, erases=erases, programs=programs,
                corrected_primary=state['corrected_primary'],
                corrected_root_and_metadata=state['corrected_root_and_metadata'])
