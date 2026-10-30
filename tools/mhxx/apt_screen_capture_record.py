"""Bounded operation record for the APT:A SetScreenCapturePostPermission subset.

One **operation record** is appended per committed command-0x55 transaction. At
most ``OPERATION_CAPACITY`` (8) records are kept by one run and every complete
record must serialize to **strictly less** than ``MAX_RECORD_BYTES`` (64KiB).
The final read taken after the record append is stored deduplicated (the
``apt_screen_capture_final_readback/1`` form): a strict ``boundary_post``
reference, the exact appended-record delta, the canonical SHA256 of every actual
fresh part and the full actual CPU of that read. This service has its own source
and schema names; it does not impersonate the accepted WaitN/reacquire records.

Every error text appended to an ALREADY committed record is bounded as a JSON
BYTE budget (<= 400 bytes *including* quotes/escapes), and the record keeps
``OBSERVER_HEADROOM_BYTES`` (512) free so a post-commit refusal detail can always
be recorded without crossing the 64KiB cap.
"""
from __future__ import annotations

import copy
import hashlib
import json

RECORD_SCHEMA = 'apt_screen_capture_record/1'
FINAL_READBACK_SCHEMA = 'apt_screen_capture_final_readback/1'
OBSERVER_REFUSAL_SCHEMA = 'apt_screen_capture_observer_capacity_refusal/1'
MAX_RECORD_BYTES = 64 * 1024
OBSERVER_HEADROOM_BYTES = 512
OPERATION_CAPACITY = 8
FINAL_PARTS = ('stable', 'scheduler', 'observations', 'cpu_architecture')
#: The only delta ever allowed on top of ``boundary_post``: the appended record.
_FINAL_DELTA_KEYS = {'observations': {'records'}}
OBSERVER_CAPACITY_POLICY = 'prospective_serialization_before_each_observer_append'
ERROR_JSON_BYTES = 400
ERROR_METADATA_OVERHEAD_BYTES = 64
UNPRINTABLE_ERROR = 'error_text_unavailable'


def canonical_bytes(value) -> bytes:
    return json.dumps(value, sort_keys=True, separators=(',', ':'),
                      ensure_ascii=True).encode('ascii')


def canonical_sha256(value) -> str:
    return hashlib.sha256(canonical_bytes(value)).hexdigest()


def record_bytes(record) -> int:
    """The cap measure: the bytes of the record exactly as it is serialized."""
    return len(json.dumps(record).encode())


def within_bound(record) -> bool:
    return record_bytes(record) < MAX_RECORD_BYTES


def within_commit_bound(record) -> bool:
    """Commit gate: under the cap AND leaving the observer refusal headroom."""
    return record_bytes(record) + OBSERVER_HEADROOM_BYTES < MAX_RECORD_BYTES


def json_text_bytes(text: str) -> int:
    return len(json.dumps(text).encode())


def bounded_text(text) -> str:
    """Truncate so ``json.dumps(text).encode() <= ERROR_JSON_BYTES`` (400)."""
    try:
        if not isinstance(text, str):
            text = str(text)
    except Exception:  # noqa: BLE001 - unprintable text must not raise a new error
        return UNPRINTABLE_ERROR
    if json_text_bytes(text) <= ERROR_JSON_BYTES:
        return text
    suffix = '...'
    low, high = 0, len(text)
    while low < high:
        middle = (low + high + 1) // 2
        if json_text_bytes(text[:middle] + suffix) <= ERROR_JSON_BYTES:
            low = middle
        else:
            high = middle - 1
    return text[:low] + suffix


def bounded_error(error) -> str:
    """Bounded JSON error text; an error whose ``__str__`` raises stays bounded."""
    try:
        text = str(error)
    except Exception:  # noqa: BLE001 - never leak the new exception text
        return UNPRINTABLE_ERROR
    return bounded_text(text)


def error_metadata_fits(record, text: str) -> bool:
    """Prospective check before appending bounded error metadata to a committed record."""
    return (record_bytes(record) + json_text_bytes(text) + ERROR_METADATA_OVERHEAD_BYTES
            < MAX_RECORD_BYTES)


def _require_parts(snapshot) -> None:
    if not isinstance(snapshot, dict):
        raise TypeError('boundary snapshot is not a dict')
    for name in FINAL_PARTS:
        if name not in snapshot:
            raise KeyError('boundary snapshot is missing ' + name)


def final_readback(final, post, *, appended_index: int, hook_count=None) -> dict:
    """Compact, schema-versioned proof of an ACTUAL fresh post-append final read."""
    _require_parts(final)
    _require_parts(post)
    return {
        'schema': FINAL_READBACK_SCHEMA,
        'mode': 'boundary_post_reference_plus_explicit_delta',
        'provenance': {
            'stage': 'linearization',
            'read_source': ('fresh live Kernel3DS ThreadManager/UC read by '
                            'apt_screen_capture_boot.apply_transition after the '
                            'operation record append'),
            'read_after_record_append': True,
            'appended_index': appended_index,
            'record_count_at_read': final['observations'].get('records'),
            'guest_instructions_after_append': 0,
            'engine_stopped': True,
            'read_order': ['full_architecture_snapshot', 'boundary_snapshot'],
            'reconstructed_from_post': False,
            'hook_count_at_read': hook_count,
        },
        'base': 'boundary_post',
        'delta': {'observations': {'records': final['observations'].get('records')}},
        'parts_sha256': {name: canonical_sha256(final[name]) for name in FINAL_PARTS},
        'sha256': canonical_sha256(final),
        'final_cpu': copy.deepcopy(final['cpu_architecture']),
    }


def _reject(reason: str) -> dict:
    return {'ok': False, 'final': None, 'reason': reason}


def expand_final(record) -> dict:
    """Rebuild and verify the actual fresh final snapshot from post + delta."""
    try:
        post = record['boundary_post']
        readback = record['boundary_final']
        _require_parts(post)
        if not isinstance(readback, dict):
            return _reject('final_readback_not_a_dict')
        if readback.get('schema') != FINAL_READBACK_SCHEMA:
            return _reject('final_readback_schema_mismatch')
        if readback.get('base') != 'boundary_post':
            return _reject('final_readback_base_mismatch')
        delta = readback.get('delta')
        if not isinstance(delta, dict) or not delta or set(delta) - set(_FINAL_DELTA_KEYS):
            return _reject('final_readback_delta_keys')
        final = copy.deepcopy(post)
        for part, fields in delta.items():
            if not isinstance(fields, dict) or not fields:
                return _reject('final_readback_delta_part_empty')
            if not set(fields) <= _FINAL_DELTA_KEYS[part]:
                return _reject('final_readback_delta_field_unexpected')
            if part not in final or not isinstance(final[part], dict):
                return _reject('final_readback_delta_part_missing')
            for key, value in fields.items():
                if key not in final[part]:
                    return _reject('final_readback_delta_field_missing')
                final[part][key] = value
        post_records = post['observations'].get('records')
        final_records = final['observations'].get('records')
        if not isinstance(post_records, int) or final_records != post_records + 1:
            return _reject('final_readback_record_delta_is_not_exactly_one')
        provenance = readback.get('provenance')
        if not isinstance(provenance, dict) or provenance.get('read_after_record_append') is not True:
            return _reject('final_readback_not_a_post_append_read')
        if provenance.get('record_count_at_read') != final_records:
            return _reject('final_readback_provenance_record_count')
        if provenance.get('reconstructed_from_post') is not False:
            return _reject('final_readback_claims_reconstruction')
        parts = readback.get('parts_sha256')
        if not isinstance(parts, dict) or set(parts) != set(FINAL_PARTS):
            return _reject('final_readback_part_digest_set')
        for name in FINAL_PARTS:
            if parts[name] != canonical_sha256(final[name]):
                return _reject('final_readback_part_digest_' + name)
        if readback.get('sha256') != canonical_sha256(final):
            return _reject('final_readback_digest')
        if readback.get('final_cpu') != final['cpu_architecture']:
            return _reject('final_readback_final_cpu')
        return {'ok': True, 'final': final, 'reason': None}
    except (AttributeError, KeyError, TypeError, ValueError):
        return _reject('final_readback_malformed')


def verify_operation(record) -> dict:
    """Bounded self-audit: schema, single operation index, cap, parts, expansion."""
    checks = {
        'record_schema': isinstance(record, dict) and record.get('record_schema') == RECORD_SCHEMA,
        'operation_index': (isinstance(record, dict) and type(record.get('operation_index')) is int
                            and record['operation_index'] >= 0),
        'boundary_pre_present': isinstance(record, dict) and isinstance(record.get('boundary_pre'), dict),
        'boundary_post_present': isinstance(record, dict) and isinstance(record.get('boundary_post'), dict),
        'within_bound': False,
        'within_commit_bound': False,
        'final_cpu_present': isinstance(record, dict) and isinstance(record.get('final_cpu'), dict),
        'linearization_verified': isinstance(record, dict)
        and all((record.get('linearization') or {}).get(key) is True for key in
                ('post_record_boundary_verified', 'post_record_cpu_verified',
                 'container_identities_verified', 'strong_roots_verified',
                 'observer_capacity_policy_verified')),
        'final_expansion': False,
    }
    if checks['boundary_pre_present']:
        try:
            _require_parts(record['boundary_pre'])
        except (KeyError, TypeError):
            checks['boundary_pre_present'] = False
    if checks['boundary_post_present']:
        try:
            _require_parts(record['boundary_post'])
        except (KeyError, TypeError):
            checks['boundary_post_present'] = False
    if isinstance(record, dict):
        checks['within_bound'] = within_bound(record)
        checks['within_commit_bound'] = within_commit_bound(record)
    expanded = expand_final(record) if isinstance(record, dict) else _reject('not_a_dict')
    checks['final_expansion'] = expanded['ok']
    return {'ok': all(checks.values()), 'checks': checks, 'expanded': expanded}


def observer_refusal(*, stage: str, latched_bytes: int, projected_bytes: int) -> dict:
    """Bounded detail of a post-commit refusal to grow the record any further."""
    return {
        'schema': OBSERVER_REFUSAL_SCHEMA,
        'stage': stage,
        'reason': 'prospective record growth would cross the 64KiB cap',
        'appended': False,
        'record_complete': False,
        'latched_bytes': latched_bytes,
        'projected_bytes_with_append': projected_bytes,
        'cap_bytes': MAX_RECORD_BYTES,
        'observer_headroom_bytes': OBSERVER_HEADROOM_BYTES,
        'policy': OBSERVER_CAPACITY_POLICY,
        'transaction_committed': True,
    }
