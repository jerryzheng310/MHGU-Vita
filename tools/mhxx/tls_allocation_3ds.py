"""Shared low-level TLS allocation writer, NOT a reservation/publication API.

Caller must own a fresh, unpublished candidate and the stopped engine, and must
already enlist raw bytes/masks in its rollback boundary. No errors are swallowed
and this helper never provides a fallback, token, thread identity or main TLS.
"""
import hashlib

SOURCE = ('Azahar 01623d2fb707317410225c0eced82e3e0c84edc1 '
          'process.cpp:508-514, memory.h:245; host compatibility assumption, not hardware')
SOURCE_FILE_SHA256 = '6934bd7e851bce04993a82b17f6b133fead7002c8f4cd23fe7a7dc9d06ffc65a'
SIZE = 0x200
POLICIES = ('none', 'azahar-zero-slot')


def provenance(address):
    return {'address': hex(address), 'size': SIZE, 'reason': SOURCE,
            'pc': None, 'newly_marked_bytes': SIZE}


def write_zero_slot(uc, candidate, *, phase='child'):
    """Actually write/read back one slot, THEN mark exact kernel provenance.

    Ownership validation and rollback belong to the caller; never call this on
    an arbitrary published ThreadState merely because its bytes are unknown.
    """
    if phase not in ('main', 'child'):
        raise RuntimeError('unknown_tls_allocation_phase')
    c = candidate
    if (c.slot_size != SIZE or c.slot_base % SIZE
            or len(c.initialized) != SIZE or len(c.kernel_written) != SIZE
            or any(c.initialized) or any(c.kernel_written) or c.kernel_writes):
        raise RuntimeError('candidate_already_known_or_invalid')
    guest, kernel_mask, writes = c.initialized, c.kernel_written, c.kernel_writes
    uc.mem_write(c.slot_base, bytes(SIZE))
    actual = bytes(uc.mem_read(c.slot_base, SIZE))  # fresh backend read, not the write input
    if actual != bytes(SIZE):
        raise RuntimeError('zero_readback_mismatch')
    if c.record_kernel_write(c.slot_base, SIZE, SOURCE) != SIZE:
        raise RuntimeError('kernel_mark_mismatch')
    if (c.initialized is not guest or c.kernel_written is not kernel_mask or c.kernel_writes is not writes
            or bytes(c.initialized) != bytes(SIZE) or bytes(c.kernel_written) != b'\1' * SIZE
            or c.kernel_writes != [provenance(c.slot_base)]):
        raise RuntimeError('mask_readback_mismatch')
    return {'policy': 'azahar-zero-slot', 'source': SOURCE,
            'allocation_kind': 'main_initial' if phase == 'main' else 'child_creation',
            'source_function': 'Process::AllocateThreadLocalStorage',
            'source_file_sha256': SOURCE_FILE_SHA256, 'address': c.slot_base, 'size': SIZE,
            'write_completed': True, 'readback_verified': True,
            'after_sha256': hashlib.sha256(actual).hexdigest(),
            'zero_sha256': hashlib.sha256(bytes(SIZE)).hexdigest(),
            'guest_written_bytes': 0, 'kernel_written_bytes': SIZE,
            **({'before_first_guest': True} if phase == 'main' else {'before_child_entry': True})}
