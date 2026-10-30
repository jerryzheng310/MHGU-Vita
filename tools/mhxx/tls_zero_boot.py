"""Standalone reversible reservation experiment; NOT a Runner publication API.

Only the low-level writer is shared with the internal creation transaction.

Caller must keep Unicorn stopped and be its sole writer for the entire reservation.
A receipt is not permission to run a guest or publish the candidate. This module
has no thread-exit model; issued IDs missing from the live graph fail closed.
"""
from __future__ import annotations

import copy
import hashlib

from unicorn import UC_PROT_READ, UC_PROT_WRITE

import kernel_3ds
import tls_allocation_3ds
from tls_allocation_3ds import SIZE, SOURCE


class TLSZeroError(RuntimeError):
    pass


def _sha(data):
    return hashlib.sha256(data).hexdigest()


_FIELDS = ('_tls_zero_candidate', '_tls_zero_reservation', '_tls_zero_binding',
           '_tls_zero_burned_slots', '_tls_zero_checkpoint')


def _graph(kernel):
    """Identity-sensitive snapshot of creation-relevant live model state."""
    m, a, h = kernel.thread_manager, kernel.thread_id_allocator, kernel.handles
    if m is None or a is None or h is None:
        raise TLSZeroError('missing_creation_state')
    issued = tuple(a.issued)
    if (len(set(issued)) != len(issued) or set(issued) != set(m.threads)
            or not issued or issued[0] != m.primary.thread_id
            or issued != tuple(range(a.start, a._next))):
        raise TLSZeroError('unverified_thread_history')
    for tid, thread in m.threads.items():
        if tid != m.primary.thread_id:
            transitions = [t for t in m.transitions if t.get('to_thread_id') == tid]
            if (len(transitions) != 1 or tid not in m.creation_context_archives_by_child
                    or transitions[0].get('plan', {}).get('thread_id') != tid
                    or transitions[0]['plan'].get('slot_index') != thread.slot_index
                    or transitions[0]['plan'].get('tls_base') != thread.slot_base):
                raise TLSZeroError('unverified_child_creation')
    # Every published blocked wait must be anchored by object identity in both
    # directions: a rebinding of wait.backing mirrored in backing_waiters keeps
    # value-based checks green, so the snapshot carries the backing identity and
    # the reverse map's container/entry identities instead of trusting them.
    from thread_wait_3ds import WaitState
    waits = []
    for tid, wait in m.waits.items():
        if not isinstance(wait, WaitState):
            raise TLSZeroError('unverified_blocked_wait_binding')
        thread, context = m.threads.get(tid), m.contexts.get(tid)
        waiters = m.backing_waiters.get(wait.backing)
        if (thread is None or context is None or wait.backing is None
                or wait.thread is not thread or wait.context is not context
                or not isinstance(waiters, dict) or len(waiters) != 1
                or waiters.get(tid) is not wait):
            raise TLSZeroError('unverified_blocked_wait_binding')
        waits.append((tid, id(wait), id(wait.context), id(wait.thread), id(wait.backing)))
    backing_maps = []
    for backing, waiters in m.backing_waiters.items():
        if (not isinstance(waiters, dict) or not waiters
                or any(wait is not m.waits.get(tid) or wait.backing is not backing
                       or wait.thread is not m.threads.get(tid)
                       or m.contexts.get(tid) is not wait.context
                       for tid, wait in waiters.items())):
            raise TLSZeroError('unverified_backing_waiter_map')
        backing_maps.append((id(backing), id(waiters),
                              tuple((tid, id(wait)) for tid, wait in waiters.items())))
    return (id(kernel.thread_state), id(m), m.current_id, tuple(a.issued), a._next,
            tuple((tid, id(t), t.thread_id, t.slot_index, t.slot_base, t.slot_size)
                  for tid, t in m.threads.items()),
            tuple(m.status.items()), tuple(m.priorities.items()), tuple(m.nominal_priorities.items()),
            tuple((tid, id(ctx)) for tid, ctx in m.contexts.items()),
            tuple((tid, id(ctx)) for tid, ctx in m.creation_context_archives_by_child.items()),
            tuple(waits), tuple(backing_maps),
            tuple((handle, id(obj), obj.closed, id(getattr(obj, 'backing', None)))
                  for handle, obj in h.objects.items()),
            h._next_handle, h.created, h.closed)


def _restore_fields(manager, checkpoint):
    for name, (present, value) in checkpoint['fields'].items():
        if present:
            setattr(manager, name, value)
        elif hasattr(manager, name):
            delattr(manager, name)
    if any((hasattr(manager, name) != present or
            (present and getattr(manager, name) is not value))
           for name, (present, value) in checkpoint['fields'].items()):
        raise TLSZeroError('reservation_restore_mismatch')


class Reservation:
    """One-shot capability, bound to a real manager, kernel, candidate and engine."""

    def __init__(self, kernel, uc, inputs, plan, candidate, checkpoint):
        self.kernel, self.manager, self.uc = kernel, kernel.thread_manager, uc
        self.inputs, self.plan, self.candidate = dict(inputs), dict(plan), candidate
        self.checkpoint = checkpoint
        self.state = 'reserved'
        self.receipt = None

    def validate(self):
        k, m, c, uc = self.kernel, self.manager, self.candidate, self.uc
        if (m is None or k.thread_manager is not m or getattr(m, '_tls_zero_reservation', None) is not self
                or getattr(m, '_tls_zero_binding', None) != (self, k, uc, c)
                or getattr(m, '_tls_zero_candidate', None) is not c
                or getattr(m, '_tls_zero_checkpoint', None) is not self.checkpoint
                or _graph(k) != self.checkpoint['graph']
                or k.thread_state is not m.primary or m.current_id != m.primary.thread_id
                or m.status.get(m.current_id) != 'Running'
                or not isinstance(c, kernel_3ds.ThreadState) or m.owns(c)
                or m.validate(k, self.inputs) != self.plan or not self.plan.get('ok')
                or c.thread_id != self.plan['thread_id'] or c.slot_index != self.plan['slot_index']
                or c.slot_base != self.plan['tls_base'] or c.slot_size != SIZE
                or c.slot_base != m.primary.page_start + c.slot_index * SIZE
                or c.slot_index == 0 or c.slot_base % SIZE
                or any(c.slot_base < t.slot_end() and t.slot_base < c.slot_end() for t in m.threads.values())
                or not any(lo <= c.page_start and c.page_start + kernel_3ds.TLS_PAGE_SIZE <= hi + 1
                           and perm & (UC_PROT_READ | UC_PROT_WRITE) == (UC_PROT_READ | UC_PROT_WRITE)
                           for lo, hi, perm in uc.mem_regions())):
            raise TLSZeroError('invalid_or_stale_reservation')


def prepare_candidate(kernel, inputs, plan, uc):
    """Create one manager-bound candidate and snapshot all prototype fields."""
    m = kernel.thread_manager
    if (m is None or any(getattr(m, n, None) is not None for n in
                         ('_tls_zero_candidate', '_tls_zero_reservation', '_tls_zero_binding', '_tls_zero_checkpoint'))
            or getattr(m, '_tls_zero_burned_slots', None)
            or m.validate(kernel, inputs) != plan or not plan.get('ok')):
        raise TLSZeroError('candidate_unavailable')
    graph = _graph(kernel)
    fields = {name: (hasattr(m, name), getattr(m, name, None)) for name in _FIELDS}
    candidate = kernel_3ds.ThreadState(plan['tls_base'], plan['thread_id'], plan['slot_index'])
    checkpoint = {'kernel': kernel, 'uc': uc, 'candidate': candidate, 'inputs': dict(inputs), 'plan': dict(plan),
                  'graph': graph, 'fields': fields}
    m._tls_zero_checkpoint = checkpoint
    m._tls_zero_candidate = candidate
    return candidate


def cancel(kernel, candidate, reservation=None):
    """Cancel only this caller's still-unpublished candidate or unused reservation."""
    m = kernel.thread_manager
    checkpoint = getattr(m, '_tls_zero_checkpoint', None)
    active = getattr(m, '_tls_zero_reservation', None)
    if (m is None or checkpoint is None or checkpoint['kernel'] is not kernel
            or checkpoint['candidate'] is not candidate or getattr(m, '_tls_zero_candidate', None) is not candidate
            or _graph(kernel) != checkpoint['graph'] or active is not reservation):
        raise TLSZeroError('invalid_cancel')
    if reservation is not None:
        if reservation.state != 'reserved':
            raise TLSZeroError('invalid_cancel')
        reservation.validate()
    try:
        _restore_fields(m, checkpoint)
    except Exception as error:
        if reservation is not None:
            reservation.state = 'rollback_failed'
        raise TLSZeroError('tls_zero_rollback_failed') from error
    if reservation is not None:
        reservation.state = 'cancelled'


def reserve(kernel, uc, inputs, plan, candidate):
    """Reserve an unpublished candidate; failed validation leaves it cancellable."""
    m = kernel.thread_manager
    checkpoint = getattr(m, '_tls_zero_checkpoint', None)
    if (m is None or checkpoint is None or checkpoint['kernel'] is not kernel or checkpoint['uc'] is not uc
            or checkpoint['candidate'] is not candidate or checkpoint['inputs'] != inputs
            or checkpoint['plan'] != plan or getattr(m, '_tls_zero_reservation', None) is not None
            or getattr(m, '_tls_zero_candidate', None) is not candidate):
        raise TLSZeroError('reservation_unavailable')
    before = {name: (hasattr(m, name), getattr(m, name, None))
              for name in ('_tls_zero_reservation', '_tls_zero_binding')}
    r = Reservation(kernel, uc, inputs, plan, candidate, checkpoint)
    m._tls_zero_reservation = r
    m._tls_zero_binding = (r, kernel, uc, candidate)
    try:
        r.validate()
        c = r.candidate
        if (len(c.initialized) != SIZE or len(c.kernel_written) != SIZE
                or any(c.initialized) or any(c.kernel_written) or c.kernel_writes):
            raise TLSZeroError('candidate_already_known')
        return r
    except Exception:
        try:
            _restore_fields(m, {'fields': before})
        except Exception as error:
            raise TLSZeroError('tls_zero_rollback_failed') from error
        raise


class Receipt:
    def __init__(self, reservation, before, guest, kernel_mask, writes):
        self.reservation = reservation
        self.before = before
        self.guest_mask = guest
        self.kernel_mask = kernel_mask
        self.kernel_writes = writes
        self.source = SOURCE
        self.address = reservation.candidate.slot_base
        self.size = SIZE
        self.before_sha256 = _sha(before)
        self.zero_sha256 = _sha(bytes(SIZE))


def rollback(receipt):
    """Restore and verify the entire slot and provenance or fail terminally."""
    r = receipt.reservation
    try:
        if (r.receipt is not receipt or r.state not in ('zeroing', 'zeroed')
                or receipt.address != r.candidate.slot_base or receipt.size != SIZE
                or len(receipt.before) != SIZE or _sha(receipt.before) != receipt.before_sha256
                or len(receipt.guest_mask) != SIZE or len(receipt.kernel_mask) != SIZE):
            raise TLSZeroError('invalid_receipt')
        r.validate()  # Never overwrite a published or foreign owner's TLS.
        c = r.candidate
        r.uc.mem_write(receipt.address, receipt.before)
        c.initialized[:] = receipt.guest_mask
        c.kernel_written[:] = receipt.kernel_mask
        c.kernel_writes[:] = copy.deepcopy(receipt.kernel_writes)
        if (bytes(r.uc.mem_read(receipt.address, SIZE)) != receipt.before
                or bytes(c.initialized) != receipt.guest_mask
                or bytes(c.kernel_written) != receipt.kernel_mask
                or c.kernel_writes != receipt.kernel_writes):
            raise TLSZeroError('restore_mismatch')
        r.validate()
        _restore_fields(r.manager, r.checkpoint)
        r.state = 'rolled_back'
    except Exception as error:
        r.state = 'rollback_failed'
        raise TLSZeroError('tls_zero_rollback_failed') from error


def zero(reservation):
    """Temporarily zero one reserved slot; on any mutation failure, rollback."""
    r = reservation
    if r.state != 'reserved':
        raise TLSZeroError('reservation_not_fresh')
    r.validate()
    c = r.candidate
    if (len(c.initialized) != SIZE or len(c.kernel_written) != SIZE
            or any(c.initialized) or any(c.kernel_written) or c.kernel_writes):
        raise TLSZeroError('candidate_already_known')
    before = bytes(r.uc.mem_read(c.slot_base, SIZE))
    if len(before) != SIZE:
        raise TLSZeroError('slot_snapshot_failed')
    receipt = Receipt(r, before, bytes(c.initialized), bytes(c.kernel_written), copy.deepcopy(c.kernel_writes))
    r.receipt, r.state = receipt, 'zeroing'
    try:
        tls_allocation_3ds.write_zero_slot(r.uc, c)
        r.validate()
        r.state = 'zeroed'
        return receipt
    except Exception as error:
        rollback(receipt)
        raise TLSZeroError('tls_zero_failed_rolled_back') from error
