"""Read-only replay: the OLD 72123-byte WaitN block record's compact representation.

This script does not modify the old capture, does not re-run the original program and
is NOT a new original-program capture.  It reads the already-committed
``docs/evidence/runtime/code-boot-wait-n-block/report.json`` (old schema) and shows
what the schema-versioned deduplicated representation would serialize to, using the
OLD stored ACTUAL ``boundary_final`` values (not a reconstruction from post) to
build the compact readback.  The old record itself is left byte-identical.
"""
from __future__ import annotations

import argparse
import copy
import json
from pathlib import Path

import wait_n_block_record as record_bound

REPO_ROOT = Path(__file__).resolve().parents[2]
OLD_CAPTURE = REPO_ROOT / 'docs/evidence/runtime/code-boot-wait-n-block/report.json'


def replay(path):
    report = json.loads(Path(path).read_text())
    record = report['wait_n_block']['transactions'][0]
    old_bytes = record_bound.record_bytes(record)
    old_final = record['boundary_final']
    post = record['boundary_post']
    observer = (record.get('observers') or [{}])[0]
    instructions = observer.get('instructions') or [{}]
    compact = copy.deepcopy(record)
    compact['record_schema'] = record_bound.RECORD_SCHEMA
    compact['boundary_final'] = record_bound.final_readback(
        old_final, post, appended_index=0, hook_count=instructions[-1].get('hook_count'))
    expanded = record_bound.expand_final(compact)
    return {
        'source_capture': str(path),
        'old_record_schema': 'pre_change (no record_schema field)',
        'old_record_bytes': old_bytes,
        'old_boundary_final_bytes': record_bound.record_bytes(old_final),
        'compact_boundary_final_bytes': record_bound.record_bytes(compact['boundary_final']),
        'compact_future_record_bytes': record_bound.record_bytes(compact),
        'cap_bytes': record_bound.MAX_RECORD_BYTES,
        'expanded_final_equals_old_actual_final': (expanded['ok']
                                                   and expanded['final'] == old_final),
        'old_record_unchanged': record_bound.record_bytes(record) == old_bytes,
    }


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('capture', nargs='?', default=OLD_CAPTURE)
    args = parser.parse_args(argv)
    print(json.dumps(replay(args.capture), indent=2, sort_keys=True))
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
