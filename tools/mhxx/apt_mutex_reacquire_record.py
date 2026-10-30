"""Bounded operation record for the unlocked-contended APT service-mutex reacquire.

One **operation record** is appended per committed reacquire.  At most
``OPERATION_CAPACITY`` (8) complete records are kept by one run, and every
complete record must serialize to **strictly less** than ``MAX_RECORD_BYTES``
(64KiB).  The accepted multi-event WaitN round proved that a second full
boundary copy for the *fresh final read* pushes a real capture record over that
cap (72123 bytes), so the final read here is stored deduplicated:

* ``boundary_final`` is an ``apt_mutex_reacquire_final_readback/1`` structure:
  the provenance of the **actual** fresh read taken after the record append, a
  strict ``boundary_post`` base reference, the exact delta
  (``observations.records`` +1), the canonical SHA256 of every actual fresh
  part, the canonical SHA256 of the whole actual fresh boundary and the full
  actual CPU architecture of that read.
* ``expand_final`` reconstructs the exact final snapshot from ``boundary_post``
  plus the delta and rejects any tampered post/delta/part-digest/whole-digest or
  a ``final_cpu`` that disagrees with the reconstructed CPU part.
* ``observer_refusal`` is the bounded detail of a **post-commit** refusal to grow
  the record any further: the transaction really committed, the record stays
  complete-but-unwitnessed, and no rollback is invented.

Nothing here imports a Kernel, a UC or a record producer: every check can be
recomputed from the serialized values with ``json`` + ``hashlib`` alone.
"""
from __future__ import annotations

import copy
import hashlib
import json

RECORD_SCHEMA = 'apt_mutex_reacquire_record/1'
FINAL_READBACK_SCHEMA = 'apt_mutex_reacquire_final_readback/1'
OBSERVER_REFUSAL_SCHEMA = 'apt_mutex_reacquire_observer_capacity_refusal/1'
MAX_RECORD_BYTES = 64 * 1024
#: Proven headroom kept free in every committed record so a post-commit observer
#: growth refusal (bounded to a small detail + flag deltas) can always be
#: recorded without pushing the committed record over the 64KiB cap.
OBSERVER_HEADROOM_BYTES = 512
OPERATION_CAPACITY = 8
FINAL_PARTS = ('stable', 'scheduler', 'observations', 'cpu_architecture')
#: The only delta ever allowed on top of ``boundary_post``: the appended record.
_FINAL_DELTA_KEYS = {'observations': {'records'}}
OBSERVER_CAPACITY_POLICY = 'prospective_serialization_before_each_observer_append'


def canonical_bytes(value):
    """Canonical JSON bytes used for every digest in the record."""
    return json.dumps(value, sort_keys=True, separators=(',', ':'),
                      ensure_ascii=True).encode('ascii')


def canonical_sha256(value):
    return hashlib.sha256(canonical_bytes(value)).hexdigest()


def record_bytes(record):
    """The cap measure: the bytes of the record exactly as it is serialized."""
    return len(json.dumps(record).encode())


def within_bound(record):
    return record_bytes(record) < MAX_RECORD_BYTES


def within_commit_bound(record):
    """Commit gate: under the cap AND leaving the observer refusal headroom."""
    return record_bytes(record) + OBSERVER_HEADROOM_BYTES < MAX_RECORD_BYTES


#: The error text appended to an ALREADY committed record is bounded as a JSON
#: BYTE budget, not a character count: ``json.dumps(text).encode()`` (including
#: its JSON quotes and every escape) must stay <= 400 bytes.  400 CJK characters
#: alone serialize to ~2400 bytes (``\uXXXX`` each), which would break both the
#: 512-byte observer headroom and the 64KiB record cap.
ERROR_JSON_BYTES = 400
#: Proven upper bound on the structural growth of adding that bounded text to a
#: committed record: the ``"identity_failure"`` key + JSON quotes/comma (~22 B)
#: and the witness-flag value delta (<= 11 B) stay far below this 64 B constant.
ERROR_METADATA_OVERHEAD_BYTES = 64
UNPRINTABLE_ERROR = 'error_text_unavailable'


def json_text_bytes(text):
    """Serialized size of one JSON string value (its quotes and escapes included)."""
    return len(json.dumps(text).encode())


def bounded_text(text):
    """Truncate so that ``json.dumps(text).encode() <= ERROR_JSON_BYTES`` (400).

    A character count is NOT a bound (CJK/escaped text inflates ~6x); the
    ellipsis is included in the byte budget.
    """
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


def bounded_error(error):
    """Bounded JSON error text; an error whose ``__str__`` raises stays bounded."""
    try:
        text = str(error)
    except Exception:  # noqa: BLE001 - never leak the new exception text
        return UNPRINTABLE_ERROR
    return bounded_text(text)


def error_metadata_fits(record, text):
    """Prospective check before appending bounded error metadata to a committed record."""
    return (record_bytes(record) + json_text_bytes(text) + ERROR_METADATA_OVERHEAD_BYTES
            < MAX_RECORD_BYTES)



def final_readback(final, post, *, appended_index, hook_count=None):
    """Compact, schema-versioned proof of an ACTUAL fresh post-append final read.

    ``final`` must be the live snapshot re-read after the record append; every
    digest below is taken from these actual values, never from a reconstructed
    expectation.  ``post`` only supplies the base reference; the +1 record delta
    is asserted by the caller and re-checked by ``expand_final``.
    """
    _require_parts(final)
    _require_parts(post)
    return {
        'schema': FINAL_READBACK_SCHEMA,
        'mode': 'boundary_post_reference_plus_explicit_delta',
        'provenance': {
            'stage': 'linearization',
            'read_source': ('fresh live Kernel3DS ThreadManager/UC read by '
                            'apt_mutex_reacquire_boot.apply_transition after the '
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


def _require_parts(snapshot):
    if not isinstance(snapshot, dict):
        raise TypeError('boundary snapshot is not a dict')
    for name in FINAL_PARTS:
        if name not in snapshot:
            raise KeyError('boundary snapshot is missing ' + name)


def _reject(reason):
    return {'ok': False, 'final': None, 'reason': reason}


def expand_final(record):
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


def verify_operation(record):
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
                 'container_identities_verified', 'observer_capacity_policy_verified')),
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
    return {'ok': all(checks.values()), 'checks': checks, 'reason': expanded['reason'],
            'bytes': record_bytes(record) if isinstance(record, dict) else None}


def observer_refusal(*, stage, latched_bytes, projected_bytes):
    """Bounded detail for a post-commit observer growth refusal (never a rollback)."""
    return {
        'schema': OBSERVER_REFUSAL_SCHEMA,
        'stage': stage,
        'cap_bytes': MAX_RECORD_BYTES,
        'record_bytes_before_refusal': latched_bytes,
        'projected_bytes_with_append': projected_bytes,
        'appended': False,
        'record_complete': False,
        'native_execution_witness': 'incomplete_not_witnessed',
        'reason': 'prospective observer serialization would exceed the 64KiB cap',
    }
