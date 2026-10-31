"""Bounded operation record for the APT:A GetTargetPlatform (0x101) subset.

One **operation record** is appended per committed command-0x101 transaction. At
most ``OPERATION_CAPACITY`` (8) records are kept by one run and every complete
record must serialize to **strictly less** than ``MAX_RECORD_BYTES`` (64KiB) with
``OBSERVER_HEADROOM_BYTES`` (512) still free for a post-commit refusal detail.

The generic primitives (canonical digests, the byte cap measure, the bounded
error text, the observer-capacity refusal) are the accepted ones from
:mod:`apt_screen_capture_record`; this module adds only the schema names and the
final-readback form of THIS service, and its ``provenance`` names the real
producer (:mod:`apt_target_platform_boot`). No value is ever copied from an
expectation to pose as an actual read.
"""
from __future__ import annotations

import copy

import apt_screen_capture_record as primitives

RECORD_SCHEMA = 'apt_target_platform_record/1'
FINAL_READBACK_SCHEMA = 'apt_target_platform_final_readback/1'
OBSERVER_REFUSAL_SCHEMA = 'apt_target_platform_observer_capacity_refusal/1'
MAX_RECORD_BYTES = primitives.MAX_RECORD_BYTES
OBSERVER_HEADROOM_BYTES = primitives.OBSERVER_HEADROOM_BYTES
OPERATION_CAPACITY = primitives.OPERATION_CAPACITY
ERROR_JSON_BYTES = primitives.ERROR_JSON_BYTES
FINAL_PARTS = primitives.FINAL_PARTS
canonical_bytes = primitives.canonical_bytes
canonical_sha256 = primitives.canonical_sha256
record_bytes = primitives.record_bytes
within_bound = primitives.within_bound
within_commit_bound = primitives.within_commit_bound
bounded_error = primitives.bounded_error
bounded_text = primitives.bounded_text
_FINAL_DELTA_KEYS = {'observations': {'records'}}


def expand_final(record) -> dict:
    """Rebuild and verify the actual fresh final snapshot from post + delta.

    The accepted screen-capture expansion validates ITS schema string, so this
    service carries its own copy of the same checks with its own schema.
    """
    try:
        post = record['boundary_post']
        readback = record['boundary_final']
        primitives._require_parts(post)
        if not isinstance(readback, dict):
            return {'ok': False, 'final': None, 'reason': 'final_readback_not_a_dict'}
        if readback.get('schema') != FINAL_READBACK_SCHEMA:
            return {'ok': False, 'final': None, 'reason': 'final_readback_schema_mismatch'}
        if readback.get('base') != 'boundary_post':
            return {'ok': False, 'final': None, 'reason': 'final_readback_base_mismatch'}
        delta = readback.get('delta')
        if not isinstance(delta, dict) or not delta or set(delta) - set(_FINAL_DELTA_KEYS):
            return {'ok': False, 'final': None, 'reason': 'final_readback_delta_keys'}
        final = copy.deepcopy(post)
        for part, fields in delta.items():
            if not isinstance(fields, dict) or not fields:
                return {'ok': False, 'final': None, 'reason': 'final_readback_delta_part_empty'}
            if not set(fields) <= _FINAL_DELTA_KEYS[part]:
                return {'ok': False, 'final': None,
                        'reason': 'final_readback_delta_field_unexpected'}
            if part not in final or not isinstance(final[part], dict):
                return {'ok': False, 'final': None,
                        'reason': 'final_readback_delta_part_missing'}
            for key, value in fields.items():
                if key not in final[part]:
                    return {'ok': False, 'final': None,
                            'reason': 'final_readback_delta_field_missing'}
                final[part][key] = value
        post_records = post['observations'].get('records')
        final_records = final['observations'].get('records')
        if not isinstance(post_records, int) or final_records != post_records + 1:
            return {'ok': False, 'final': None,
                    'reason': 'final_readback_record_delta_is_not_exactly_one'}
        provenance = readback.get('provenance')
        if not isinstance(provenance, dict) or provenance.get('read_after_record_append') is not True:
            return {'ok': False, 'final': None, 'reason': 'final_readback_not_a_post_append_read'}
        if provenance.get('record_count_at_read') != final_records:
            return {'ok': False, 'final': None, 'reason': 'final_readback_provenance_record_count'}
        if provenance.get('reconstructed_from_post') is not False:
            return {'ok': False, 'final': None, 'reason': 'final_readback_claims_reconstruction'}
        parts = readback.get('parts_sha256')
        if not isinstance(parts, dict) or set(parts) != set(FINAL_PARTS):
            return {'ok': False, 'final': None, 'reason': 'final_readback_part_digest_set'}
        for name in FINAL_PARTS:
            if parts[name] != canonical_sha256(final[name]):
                return {'ok': False, 'final': None,
                        'reason': 'final_readback_part_digest_' + name}
        if readback.get('sha256') != canonical_sha256(final):
            return {'ok': False, 'final': None, 'reason': 'final_readback_digest'}
        if readback.get('final_cpu') != final['cpu_architecture']:
            return {'ok': False, 'final': None, 'reason': 'final_readback_final_cpu'}
        return {'ok': True, 'final': final, 'reason': None}
    except (AttributeError, KeyError, TypeError, ValueError):
        return {'ok': False, 'final': None, 'reason': 'final_readback_malformed'}
OBSERVER_CAPACITY_POLICY = primitives.OBSERVER_CAPACITY_POLICY


def final_readback(final, post, *, appended_index: int, hook_count=None) -> dict:
    """Compact proof of an ACTUAL fresh post-append final read of this run."""
    primitives._require_parts(final)
    primitives._require_parts(post)
    return {
        'schema': FINAL_READBACK_SCHEMA,
        'mode': 'boundary_post_reference_plus_explicit_delta',
        'provenance': {
            'stage': 'linearization',
            'read_source': ('fresh live Kernel3DS ThreadManager/UC read by '
                            'apt_target_platform_boot.apply_transition after the '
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


def verify_operation(record) -> dict:
    """Bounded self-audit of one operation record of THIS schema."""
    checks = {
        'record_schema': (isinstance(record, dict)
                          and record.get('record_schema') == RECORD_SCHEMA),
        'operation_index': (isinstance(record, dict)
                            and type(record.get('operation_index')) is int
                            and record['operation_index'] >= 0),
        'boundary_pre_present': isinstance(record, dict)
        and isinstance(record.get('boundary_pre'), dict),
        'boundary_post_present': isinstance(record, dict)
        and isinstance(record.get('boundary_post'), dict),
        'within_bound': False,
        'within_commit_bound': False,
        'final_cpu_present': isinstance(record, dict)
        and isinstance(record.get('final_cpu'), dict),
        'linearization_verified': isinstance(record, dict)
        and all((record.get('linearization') or {}).get(key) is True for key in
                ('post_record_boundary_verified', 'post_record_cpu_verified',
                 'container_identities_verified', 'strong_roots_verified',
                 'observer_capacity_policy_verified')),
        'final_expansion': False,
    }
    if isinstance(record, dict):
        checks['within_bound'] = within_bound(record)
        checks['within_commit_bound'] = within_commit_bound(record)
    expanded = expand_final(record) if isinstance(record, dict) else {'ok': False}
    checks['final_expansion'] = expanded.get('ok') is True
    return {'ok': all(checks.values()), 'checks': checks, 'expanded': expanded}


def observer_refusal(*, stage: str, latched_bytes: int, projected_bytes: int) -> dict:
    """Bounded detail of a post-commit refusal to grow the record any further."""
    refusal = primitives.observer_refusal(stage=stage, latched_bytes=latched_bytes,
                                         projected_bytes=projected_bytes)
    refusal['schema'] = OBSERVER_REFUSAL_SCHEMA
    return refusal


__all__ = [
    'ERROR_JSON_BYTES', 'FINAL_PARTS', 'FINAL_READBACK_SCHEMA', 'MAX_RECORD_BYTES',
    'OBSERVER_CAPACITY_POLICY', 'OBSERVER_HEADROOM_BYTES', 'OBSERVER_REFUSAL_SCHEMA',
    'OPERATION_CAPACITY', 'RECORD_SCHEMA', 'bounded_error', 'bounded_text',
    'canonical_bytes', 'canonical_sha256', 'expand_final', 'final_readback',
    'observer_refusal', 'record_bytes', 'verify_operation', 'within_bound',
    'within_commit_bound',
]
