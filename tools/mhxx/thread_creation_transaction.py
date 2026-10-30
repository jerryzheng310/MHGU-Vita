"""Stopped-engine CreateThread recovery, retaining containers and strong identities.

TLS allocation is internal opt-in, never a CLI or main-thread initialization.
A reserved candidate is private until publication; its opaque bytes and masks
are recoverable by this same boundary.
No guest instruction may execute between capture and commit/rollback.
"""
import hashlib
from collections import deque

import tls_allocation_3ds as tls


class Graph:
    """Snapshot only explicitly rooted objects; never deepcopy a kernel identity."""

    def __init__(self, *roots):
        self.nodes = {}
        for root in roots:
            self.capture(root)

    def capture(self, value):
        if id(value) in self.nodes:
            return
        if isinstance(value, dict):
            saved = list(value.items())
            children = [v for pair in saved for v in pair]
        elif isinstance(value, (list, deque, set)):
            saved = list(value)
            children = saved
        elif isinstance(value, bytearray):
            saved = bytes(value)
            children = []
        elif isinstance(value, tuple):
            for child in value:
                self.capture(child)
            return
        else:
            return  # ThreadState/UcContext/backing are strong, opaque references
        self.nodes[id(value)] = (value, saved)
        for child in children:
            self.capture(child)

    def restore(self):
        for value, saved in self.nodes.values():
            if isinstance(value, dict):
                dict.clear(value)
                dict.update(value, saved)
            elif isinstance(value, (deque, set)):
                value.clear()
                value.extend(saved) if isinstance(value, deque) else value.update(saved)
            else:
                value[:] = saved
        self.verify()

    def verify(self, deltas=None):
        for value, original in self.nodes.values():
            saved = original if deltas is None else deltas.get(id(value), original)
            if isinstance(value, bytearray):
                same = bytes(value) == saved
            elif isinstance(value, dict):
                actual = list(value.items())
                same = len(actual) == len(saved) and all(
                    k is sk and v is sv for (k, v), (sk, sv) in zip(actual, saved, strict=True))
            elif isinstance(value, set):
                same = {id(v) for v in value} == {id(v) for v in saved}
            else:
                same = len(value) == len(saved) and all(a is b for a, b in zip(value, saved, strict=True))
            if not same:
                raise RuntimeError('creation object graph restoration mismatch')


def checkpoint(transaction, stage):
    """Internal fault-test seam; called only while the engine is stopped."""
    transaction.stage = stage


class Creation:
    RUNNER_FIELDS = ('primary_thread_context_snapshot', 'call_candidates', 'events')

    def __init__(self, runner, uc, plan):
        self.runner, self.uc, self.kernel, self.plan = runner, uc, runner.kernel, dict(plan)
        self.manager = self.kernel.thread_manager
        self.handles = self.kernel.handles
        self.allocator = self.kernel.thread_id_allocator
        self.parent = self.kernel.thread_state
        self.parent_id = self.manager.current_id
        self.stage = 'capture'
        self.original = None
        self.architecture: dict | None = None
        self.cpu_touched = False
        self.committed = False
        self.closed = False
        self.candidate = None
        self.slot_before = None
        self.tls_policy = 'none'
        self.tls_record = None
        self.tls_attempted = False
        self.tls_deltas = {}
        self.runner_fields = {name: getattr(runner, name) for name in self.RUNNER_FIELDS}
        roots = [self.manager.__dict__, self.handles.__dict__, self.allocator.__dict__,
                 runner.watch_scope.__dict__, self.runner_fields]
        # Allocation/publishing must not mutate a previous ref, blocked thread,
        # wait or semaphore. Retain and verify their actual object dictionaries.
        protected = [t.__dict__ for t in self.manager.threads.values()]
        protected += [obj.__dict__ for obj in self.handles.objects.values()]
        for wait in self.manager.waits.values():
            protected.extend((wait.__dict__, wait.backing.__dict__))
        protected.extend((self.manager.waits, self.manager.backing_waiters))
        self.wait_maps = (self.manager.waits, self.manager.backing_waiters)
        self.protected = Graph(*protected)
        self.graph = Graph(*roots, *protected)
        self.maps = {name: dict(getattr(self.manager, name)) for name in
                     ('threads', 'status', 'contexts', 'creation_context_archives',
                      'creation_context_archives_by_child', 'priorities', 'nominal_priorities')}
        self.map_identities = {name: getattr(self.manager, name) for name in self.maps}
        self.handle_objects = self.handles.objects
        self.issued = self.allocator.issued
        self.old_handles = dict(self.handles.objects)
        self.old_issued = list(self.allocator.issued)
        self.old_next = self.allocator._next
        self.old_handle_counts = (self.handles.created, self.handles.closed, self.handles._next_handle)
        self.page_before = bytes(uc.mem_read(self.parent.page_start, 0x1000))

    def reserve_candidate(self, candidate):
        """Exclusive unpublished cut, using this transaction's SAME candidate.

        No standalone prototype reservation or second candidate/token is made.
        Raw slot bytes and provenance are enlisted before initialization starts.
        """
        inputs = {key: self.plan[key] for key in ('priority', 'entry', 'arg', 'stack', 'processor')}
        if (self.candidate is not None or self.committed or self.closed
                or self.manager.validate(self.kernel, inputs) != self.plan
                or self.manager.owns(candidate)
                or candidate.thread_id != self.plan['thread_id']
                or candidate.slot_index != self.plan['slot_index']
                or candidate.slot_base != self.plan['tls_base']
                or any(candidate.slot_base < t.slot_end() and t.slot_base < candidate.slot_end()
                       for t in self.manager.threads.values())):
            raise RuntimeError('candidate slot not exclusively reserved')
        self.candidate = candidate
        self.slot_before = bytes(self.uc.mem_read(candidate.slot_base, candidate.slot_size))
        self.graph.capture(candidate.__dict__)
        self.candidate_graph = Graph(candidate.__dict__)
        checkpoint(self, 'candidate_reserved')

    def initialize_tls(self, policy):
        """Internal explicit opt-in; no fallback and no published/reused slot writes."""
        if policy not in ('none', 'azahar-zero-slot'):
            raise RuntimeError('unknown_child_tls_allocation_policy')
        c, m, a = self.candidate, self.manager, self.allocator
        before = self.slot_before
        inputs = {key: self.plan[key] for key in ('priority', 'entry', 'arg', 'stack', 'processor')}
        if (c is None or before is None or self.tls_attempted or self.committed or self.closed or m.owns(c)
                or self.kernel.thread_state is not self.parent or m.current_id != self.parent_id
                or m.validate(self.kernel, inputs) != self.plan):
            raise RuntimeError('invalid_or_repeated_child_tls_initialization')
        self.candidate_graph.verify()
        self.protected.verify()
        self.tls_attempted = True
        self.tls_policy = policy
        if policy == 'none':
            return
        if (tuple(a.issued) != tuple(range(a.start, a._next)) or set(a.issued) != set(m.threads)
                or any(t.get('plan', {}).get('slot_index') == c.slot_index for t in m.transitions)
                or any(getattr(m, name, None) is not None for name in
                       ('_tls_zero_candidate', '_tls_zero_reservation', '_tls_zero_binding', '_tls_zero_checkpoint'))
                or getattr(m, '_tls_zero_burned_slots', None)):
            raise RuntimeError('unverified_or_reserved_tls_slot_history')
        checkpoint(self, 'tls_zero_begin')
        self.tls_record = tls.write_zero_slot(self.uc, c)
        self.tls_record['before_sha256'] = hashlib.sha256(before).hexdigest()
        # Only these two container contents may differ; their original identities
        # and every other candidate field remain in the original graph witness.
        self.tls_deltas = {id(c.kernel_written): b'\1' * tls.SIZE,
                           id(c.kernel_writes): [c.kernel_writes[0]]}
        self.candidate_graph.capture(c.kernel_writes[0])
        self.tls_record_graph = Graph(self.tls_record)
        checkpoint(self, 'tls_zero_completed')

    def verify_publication(self, child, ref, parent_context, child_context, architecture):
        m, k, a, h = self.manager, self.kernel, self.allocator, self.handles
        tid, parent = child.thread_id, self.parent_id
        expected = {
            'threads': {**self.maps['threads'], tid: child},
            'status': {**self.maps['status'], parent: 'Ready', tid: 'Running'},
            'contexts': {**self.maps['contexts'], parent: parent_context, tid: child_context},
            'creation_context_archives': {**self.maps['creation_context_archives'], parent: parent_context},
            'creation_context_archives_by_child': {**self.maps['creation_context_archives_by_child'], tid: parent_context},
            'priorities': {**self.maps['priorities'], tid: self.plan['priority']},
            'nominal_priorities': {**self.maps['nominal_priorities'], tid: self.plan['priority']}}
        for name, wanted in expected.items():
            actual = getattr(m, name)
            scalar = name in ('status', 'priorities', 'nominal_priorities')
            if (actual is not self.map_identities[name] or actual.keys() != wanted.keys()
                    or any((actual[key] != value if scalar else actual[key] is not value)
                           for key, value in wanted.items())):
                raise RuntimeError('creation publication mismatch: ' + name)
        if (child is not self.candidate or child.slot_base != self.plan['tls_base']
                or child.slot_index != self.plan['slot_index'] or child.slot_size != 0x200
                or k.thread_manager is not m or k.handles is not h or k.thread_id_allocator is not a
                or k.thread_state is not child or m.current_id != tid
                or ref.backing is not child or ref.closed or ref.handle != self.plan['next_handle']
                or h.objects is not self.handle_objects or a.issued is not self.issued
                or h.objects.keys() != {*self.old_handles, ref.handle}
                or any(h.objects[key] is not value for key, value in {**self.old_handles, ref.handle: ref}.items())
                or (h.created, h.closed, h._next_handle) !=
                   (self.old_handle_counts[0] + 1, self.old_handle_counts[1], self.old_handle_counts[2] + 1)
                or a.issued != [*self.old_issued, tid] or a._next != self.old_next + 1
                or tid != self.plan['thread_id']):
            raise RuntimeError('creation owner/handle/TID graph mismatch')
        if m.waits is not self.wait_maps[0] or m.backing_waiters is not self.wait_maps[1]:
            raise RuntimeError('creation replaced existing wait-map containers')
        self.protected.verify()
        self.candidate_graph.verify(self.tls_deltas)
        expected_page = self.page_before
        if self.tls_policy == 'azahar-zero-slot':
            offset = self.plan['tls_base'] - self.parent.page_start
            expected_page = self.page_before[:offset] + bytes(tls.SIZE) + self.page_before[offset + tls.SIZE:]
            self.tls_record_graph.verify()
            if (child.kernel_writes != [tls.provenance(child.slot_base)]
                    or m.transitions[-1].get('tls_allocation') != self.tls_record):
                raise RuntimeError('creation TLS allocation provenance/report mismatch')
        elif self.tls_policy != 'none' or self.tls_record is not None:
            raise RuntimeError('creation TLS allocation policy mismatch')
        if bytes(self.uc.mem_read(self.parent.page_start, 0x1000)) != expected_page:
            raise RuntimeError('creation unexpectedly modified opaque TLS')
        from thread_boot import snapshot
        if snapshot(self.uc) != architecture:
            raise RuntimeError('committing child architecture readback mismatch')

    def rollback(self):
        """Restore in place, then independently verify graph, bytes and live CPU."""
        if self.committed or self.closed:
            raise RuntimeError('creation transaction is no longer reversible')
        self.closed = True  # one-shot, including unconfirmed terminal recovery
        errors = []
        try:
            self.graph.restore()
        except Exception as error:  # noqa: BLE001 - still attempt live CPU recovery
            errors.append(str(error))
        self.kernel.thread_state = self.parent
        self.kernel.thread_manager, self.kernel.handles = self.manager, self.handles
        self.kernel.thread_id_allocator = self.allocator
        for name, value in self.runner_fields.items():
            setattr(self.runner, name, value)
        try:
            if (self.candidate is not None and self.slot_before is not None
                    and bytes(self.uc.mem_read(self.candidate.slot_base, self.candidate.slot_size)) != self.slot_before):
                self.uc.mem_write(self.candidate.slot_base, self.slot_before)
        except Exception as error:  # noqa: BLE001 - memory failure must not prevent CPU recovery
            errors.append(str(error))
        try:
            if self.original is not None:
                self.uc.context_restore(self.original)
            elif self.cpu_touched:
                raise RuntimeError('no recovery context after CPU mutation')
        except Exception as error:  # noqa: BLE001 - verification below remains mandatory
            errors.append(str(error))
        from thread_boot import snapshot
        try:
            if self.architecture is None or snapshot(self.uc) != self.architecture:
                raise RuntimeError('parent architecture recovery unconfirmed')
            self.graph.verify()
            if (self.kernel.thread_state is not self.parent
                    or any(getattr(self.runner, name) is not value for name, value in self.runner_fields.items())
                    or bytes(self.uc.mem_read(self.parent.page_start, 0x1000)) != self.page_before):
                raise RuntimeError('creation recovery identity/TLS mismatch')
        except Exception as error:  # noqa: BLE001 - retain all recovery failure evidence
            errors.append(str(error))
        if errors:
            raise RuntimeError('; '.join(errors))
