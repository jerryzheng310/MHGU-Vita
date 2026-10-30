"""Main allocation boundary for the explicit host TLS profile, never lazy reads.

Binding is minted at THIS Runner's real TLS mapping. It is private, one-shot and
never serialized. Legal launch-time services are not evidence of guest execution.
"""
import copy
import hashlib

import kernel_3ds
import thread_boot
import threading_3ds
import tls_allocation_3ds as tls
from thread_creation_transaction import Graph


def validate_configuration(kernel, cpu):
    if (not isinstance(kernel, kernel_3ds.Kernel3DS) or kernel.threading not in threading_3ds.REAL_POLICIES
            or not isinstance(kernel.thread_manager, threading_3ds.ThreadManager)
            or not isinstance(kernel.thread_state, kernel_3ds.ThreadState)
            or kernel.thread_state is not kernel.thread_manager.primary
            or kernel.thread_context != 'kernel-tls' or cpu != 'arm11mpcore'):
        raise ValueError('--tls-init azahar-zero-slot requires real threading, allocated kernel-tls and arm11mpcore')


class MainAllocation:
    def __init__(self, runner, uc):
        self.runner, self.uc, self.kernel = runner, uc, runner.kernel
        self.manager, self.main = runner.kernel.thread_manager, runner.kernel.thread_state
        self.address, self.size = self.main.slot_base, self.main.slot_size
        self.state = 'mapped'

    def validate(self):
        r, k, m, ts, uc = self.runner, self.kernel, self.manager, self.main, self.uc
        validate_configuration(k, r.cpu)
        if (r.uc is not uc or r.kernel is not k or k.thread_manager is not m
                or k.thread_state is not ts or m.primary is not ts
                or getattr(r, '_main_tls_allocation', None) is not self
                or getattr(ts, '_main_tls_allocation', None) is not self
                or self.state != 'mapped' or type(r.count) is not int or r.count != 0 or r.stopped
                or r.events or r.ring or r.handled_svcs
                or any(value is not None for name, value in vars(r).items()
                       if name.startswith(('pending_', '_pending_')))
                or m.current_id != ts.thread_id or m.threads != {ts.thread_id: ts}
                or m.status != {ts.thread_id: 'Running'} or ts.slot_index != 0 or ts.slot_size != tls.SIZE
                or ts.slot_base != ts.page_start
                or ts.slot_base != self.address or ts.slot_size != self.size or ts.slot_base % tls.SIZE
                or any(getattr(m, name) for name in ('contexts', 'creation_context_archives',
                       'creation_context_archives_by_child', 'transitions', 'waits', 'backing_waiters',
                       'entries_observed', 'mrc_observations', 'tls_write_observations'))
                or k.thread_id_allocator is None or k.thread_id_allocator.issued != [ts.thread_id]
                or k.thread_id_allocator.start != ts.thread_id or k.thread_id_allocator._next != ts.thread_id + 1
                or len(ts.initialized) != tls.SIZE or len(ts.kernel_written) != tls.SIZE
                or any(ts.initialized) or any(ts.kernel_written) or ts.kernel_writes
                or ts.held_mutexes or ts.pending_mutexes
                or not any(lo <= ts.slot_base and ts.slot_end() <= hi + 1 and perm & 3 == 3
                           for lo, hi, perm in uc.mem_regions())
                or uc.cpr_read(15, 0, 13, 0, 3, 0, False) != ts.slot_base):
            raise RuntimeError('stale_or_foreign_main_tls_allocation')


def bind_main_allocation(runner, uc):
    """Called once at actual successful TLS map + TPIDRURO setup, before guest."""
    validate_configuration(runner.kernel, runner.cpu)
    ts = runner.kernel.thread_state
    if (runner.uc is not uc or getattr(runner, '_main_tls_allocation', None) is not None
            or getattr(ts, '_main_tls_allocation', None) is not None):
        raise RuntimeError('duplicate_or_foreign_main_tls_mapping')
    binding = MainAllocation(runner, uc)
    runner._main_tls_allocation = binding
    ts._main_tls_allocation = binding


def checkpoint(binding, stage):
    """Stopped-startup fault seam; no guest is permitted during this boundary."""


def make_record(binding, actual, before):
    return {**copy.deepcopy(actual), 'before_sha256': hashlib.sha256(before).hexdigest(),
            'thread_id': binding.main.thread_id, 'allocation_epoch': 'initial-main',
            'observation_count': 0}


def _terminal(runner, reason, detail):
    outcome = {'ok': False, 'reason': reason, 'terminal': True, **detail}
    runner.stop(reason, outcome)
    return outcome


def initialize_main(runner, uc):
    """Initialize at startup, or stop honestly; never downgrade to another policy."""
    policy = runner.tls_init
    if policy == 'none':
        return {'ok': True}
    binding = getattr(runner, '_main_tls_allocation', None)
    try:
        if policy != 'azahar-zero-slot' or not isinstance(binding, MainAllocation) or binding.uc is not uc:
            raise RuntimeError('unknown_policy_or_missing_main_allocation_binding')
        binding.validate()
    except Exception as error:  # noqa: BLE001 - refusals must not become guest execution
        if (isinstance(binding, MainAllocation) and binding.runner is runner and binding.uc is uc
                and getattr(binding.main, '_main_tls_allocation', None) is binding and binding.state == 'mapped'):
            binding.state = 'refused'
        return _terminal(runner, 'tls_initialization_refused',
                         {'error': str(error), 'transaction_committed': False, 'rollback_attempted': False})
    ts, k, m = binding.main, binding.kernel, binding.manager
    handles, allocator = k.handles, k.thread_id_allocator
    graph = None
    page = architecture = original = None
    before_report = runner.tls_initialization
    stage = 'recovery_capture'
    binding.state = 'initializing'  # all outcomes consume this allocation boundary
    try:
        graph = Graph(ts.__dict__, m.__dict__, handles.__dict__, allocator.__dict__, binding.__dict__,
                      before_report, *(obj.__dict__ for obj in handles.objects.values()))
        page = bytes(uc.mem_read(ts.page_start, kernel_3ds.TLS_PAGE_SIZE))
        architecture = thread_boot.snapshot(uc)
        original = uc.context_save()
        offset = ts.slot_base - ts.page_start
        before = page[offset:offset + tls.SIZE]
        stage = 'zero_write_readback_mark'
        checkpoint(binding, stage)
        actual = tls.write_zero_slot(uc, ts, phase='main')
        write_record = ts.kernel_writes[0]
        actual_graph = Graph(actual, write_record)
        stage = 'report_preparation'
        checkpoint(binding, stage)
        record = make_record(binding, actual, before)
        record_graph = Graph(record)
        report_items = list({**before_report, 'main': record}.items())
        runner.tls_initialization['main'] = record
        stage = 'report_published'
        checkpoint(binding, stage)
        graph.verify({id(ts.kernel_written): b'\1' * tls.SIZE,
                      id(ts.kernel_writes): [write_record], id(before_report): report_items})
        actual_graph.verify()
        record_graph.verify()
        if (runner.tls_initialization is not before_report or runner.uc is not uc or runner.kernel is not k
                or k.thread_state is not ts or k.thread_manager is not m
                or k.handles is not handles or k.thread_id_allocator is not allocator
                or runner._main_tls_allocation is not binding
                or ts.kernel_writes != [tls.provenance(binding.address)]
                or record != {**actual, 'before_sha256': hashlib.sha256(before).hexdigest(),
                              'thread_id': ts.thread_id, 'allocation_epoch': 'initial-main', 'observation_count': 0}
                or bytes(uc.mem_read(ts.page_start, kernel_3ds.TLS_PAGE_SIZE)) !=
                   page[:offset] + bytes(tls.SIZE) + page[offset + tls.SIZE:]
                or thread_boot.snapshot(uc) != architecture or runner.count != 0):
            raise RuntimeError('main_tls_allocation_commit_mismatch')
        binding.state = 'committed'  # all reporting + byte/graph/CPU readback finished
        return {'ok': True}
    except Exception as error:  # noqa: BLE001 - all write/report failures share real undo
        errors = []
        if graph is not None:
            try:
                graph.restore()
            except Exception as recovery:  # noqa: BLE001 - still attempt memory/CPU recovery
                errors.append(str(recovery))
        runner.tls_initialization = before_report
        runner.uc, runner.kernel, runner._main_tls_allocation = uc, k, binding
        k.thread_state, k.thread_manager = ts, m
        k.handles, k.thread_id_allocator = handles, allocator
        try:
            if page is None or original is None or architecture is None or graph is None:
                raise RuntimeError('main recovery capture unavailable')
            offset = binding.address - ts.page_start
            old = page[offset:offset + tls.SIZE]
            if bytes(uc.mem_read(binding.address, tls.SIZE)) != old:
                uc.mem_write(binding.address, old)
        except Exception as recovery:  # noqa: BLE001 - do not suppress other recovery attempts
            errors.append(str(recovery))
        try:
            if original is not None:
                uc.context_restore(original)
            if architecture is None or thread_boot.snapshot(uc) != architecture:
                raise RuntimeError('main CPU recovery unconfirmed')
        except Exception as recovery:  # noqa: BLE001 - restoration must be freshly attested
            errors.append(str(recovery))
        try:
            if graph is None or page is None:
                raise RuntimeError('main graph/page recovery unconfirmed')
            graph.verify()
            if (bytes(uc.mem_read(ts.page_start, kernel_3ds.TLS_PAGE_SIZE)) != page
                    or k.thread_state is not ts or k.thread_manager is not m
                    or k.handles is not handles or k.thread_id_allocator is not allocator
                    or runner.tls_initialization is not before_report or runner.uc is not uc
                    or runner.kernel is not k or runner._main_tls_allocation is not binding or runner.count != 0):
                raise RuntimeError('main graph/page recovery mismatch')
        except Exception as recovery:  # noqa: BLE001 - never invent a successful rollback
            errors.append(str(recovery))
        restored = not errors
        binding.state = 'rolled_back' if restored else 'rollback_failed'
        return _terminal(runner, 'tls_initialization_failed' if restored else 'tls_initialization_rollback_failed',
                         {'stage': stage, 'error': str(error), 'rollback_attempted': True,
                          'restoration_confirmed': restored, 'rollback_errors': errors,
                          'transaction_committed': False if restored else None})
