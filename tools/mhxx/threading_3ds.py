"""Single-core contexts with optional one-way notification wait; no general scheduler.

Source: Azahar thread.cpp ResetThreadContext/SwitchContext/CreateThread,
svc.cpp:1273-1331; resource_limit.cpp:179 Thread max0x20/Priority0x18.
The default implementation cap2 and optional same-page cap8 are distinct
from the Application Thread resource32; neither enables a general scheduler.
"""
from __future__ import annotations

from typing import TYPE_CHECKING

if TYPE_CHECKING:
    from kernel_3ds import ThreadState

REAL_POLICIES = ('create-preempt-core0', 'create-preempt-core0-page8')
POLICIES = ('none', *REAL_POLICIES)


def wait_backings(wait):
    """Strong backings a wait state actually holds: single or multi-object, no alias."""
    backings = getattr(wait, 'backings', None)
    if backings is not None:
        return tuple(backings)
    backing = getattr(wait, 'backing', None)
    return (backing,) if backing is not None else ()


def wait_member_index(wait, backing):
    """Real member index when this wait holds the backing, else None (never a guess)."""
    method = getattr(wait, 'member_index', None)
    if callable(method):
        try:
            return method(backing)
        except Exception:  # noqa: BLE001 - unknown wait shapes must not crash a report
            return None
    return 0 if getattr(wait, 'backing', None) is backing else None


class ThreadManager:
    def __init__(self, main: ThreadState, priority: int, implementation_capacity: int = 2):
        if type(implementation_capacity) is not int or not 1 <= implementation_capacity <= 8:
            raise ValueError('implementation capacity must be between 1 and 8')
        self.primary = main
        self.threads = {main.thread_id: main}
        self.priorities = {main.thread_id: priority}
        self.nominal_priorities = {main.thread_id: priority}
        self.mutex_reschedules: list[dict] = []
        self.status = {main.thread_id: 'Running'}
        self.contexts: dict = {}
        self.creation_context_archives: dict = {}  # legacy latest archive by parent
        self.creation_context_archives_by_child: dict = {}  # immutable per-creation epoch
        self.last_observed_mrc = None
        self.call_candidates_by_thread: dict = {}
        self.caller_events_by_thread: dict = {}
        self.waits: dict = {}
        self.backing_waiters: dict = {}
        self.wait_transitions: list[dict] = []
        self.resume_calls: list[dict] = []
        self.exclusive_generation = 0
        self.exclusive: dict = {'trusted': False, 'backend_monitor_clear_verified': False,
                                'reason': 'guard armed on context load; no general exclusive semantics claimed'}
        self.exclusive_pending: dict | None = None
        self.exclusive_events: list[dict] = []
        self.current_id = main.thread_id
        self.system_maximum = 32
        self.implementation_capacity = implementation_capacity
        self.transitions: list[dict] = []
        self.entries_observed: dict[int, dict] = {}
        self.mrc_observations: list[dict] = []
        self.mrc_sample_counts: dict[int, int] = {}
        self.mrc_suppressed: dict[int, int] = {}
        self.tls_write_observations: dict[int, list[dict]] = {}

    def owns(self, thread):
        return thread is not None and self.threads.get(thread.thread_id) is thread

    def tls_owner(self, address, size):
        return next((ts for ts in self.threads.values()
                     if ts.slot_base <= address and address + size <= ts.slot_end()), None)

    def validate(self, kernel, inputs):
        def no(reason):
            return {'ok': False, 'reason': reason, 'inputs': inputs,
                    'detail': 'CreateThread subset refused; no Result/object/TID/TLS/resource created'}
        if kernel.thread_state is not self.primary or len(self.threads) >= self.implementation_capacity:
            return no('secondary_capacity_or_caller')
        if (self.current_id != self.primary.thread_id or self.status.get(self.current_id) != 'Running'
                or set(self.status) != set(self.threads)
                or any(self.status[tid] != 'WaitSynchAny' for tid in self.threads if tid != self.current_id)):
            return no('unsupported_thread_ownership_or_status')
        if kernel.threading == 'create-preempt-core0-page8':
            from thread_wait_3ds import WaitState
            for tid, thread in self.threads.items():
                if tid == self.current_id:
                    continue
                wait = self.waits.get(tid)
                if (not isinstance(wait, WaitState) or wait.thread is not thread or self.contexts.get(tid) is not wait.context
                        or self.backing_waiters.get(wait.backing, {}).get(tid) is not wait):
                    return no('unsupported_unverified_blocked_thread')
        from kernel_3ds import ThreadState
        slots = set()
        for tid, thread in self.threads.items():
            if (not isinstance(thread, ThreadState) or type(tid) is not int or thread.thread_id != tid
                    or type(thread.slot_index) is not int or not 0 <= thread.slot_index < 8
                    or thread.slot_size != 0x200 or thread.page_start != self.primary.page_start
                    or thread.slot_base != self.primary.page_start + thread.slot_index * 0x200
                    or thread.slot_index in slots):
                return no('invalid_tls_slot_ownership')
            slots.add(thread.slot_index)
        if self.threads.get(self.primary.thread_id) is not self.primary or self.primary.slot_index != 0:
            return no('invalid_tls_slot_ownership')
        slot = next((i for i in range(1, 8) if i not in slots), None)
        if slot is None:
            return no('tls_page_slots_exhausted')
        if len(self.threads) >= self.system_maximum:
            return no('thread_resource_limit')
        ps, handles = kernel.process_state, kernel.handles
        if ps is None or handles is None or kernel.thread_id_allocator is None:
            return no('missing_thread_context')
        if any(type(inputs.get(k)) is not int for k in ('priority', 'entry', 'arg', 'stack', 'processor')):
            return no('missing_or_noncanonical_input')
        priority, entry, stack, processor = (inputs[k] for k in ('priority', 'entry', 'stack', 'processor'))
        current_priority = self.priorities.get(self.primary.thread_id)
        if type(current_priority) is not int or not 24 <= priority < current_priority <= 63:
            return no('unsupported_priority_not_strict_preemption')
        if ps.ideal_processor != 0 or ps.affinity_mask != 1 or processor not in (0, 0xFFFFFFFE):
            return no('unsupported_core_or_affinity')
        if not 0 < entry < 2**32 or entry & 3:
            return no('unsupported_entry_alignment_or_thumb')
        if not 8 <= stack < 2**32 or stack & 7:
            return no('unsupported_stack_alignment')
        mm = kernel.memory_map
        if mm is None:
            return no('missing_memory_map')
        code, sp = mm.resolve(entry), mm.resolve(stack - 8)
        if not code['ok'] or code['is_free_gap'] or not code['perm'] & 4 or entry + 4 > code['base'] + code['size']:
            return no('entry_not_executable')
        if not sp['ok'] or sp['is_free_gap'] or sp['perm'] & 3 != 3 or stack > sp['base'] + sp['size']:
            return no('stack_pointer_not_mapped_rw')
        if (handles.open_count >= handles.capacity or not 0 < handles._next_handle <= 0xFFFFFFFF
                or handles._next_handle in handles.objects
                or handles._next_handle in (0xFFFF8000, 0xFFFF8001)):
            return no('thread_handle_capacity')
        if (not 0 < kernel.thread_id_allocator._next <= 0xFFFFFFFF
                or kernel.thread_id_allocator._next in self.threads):
            return no('thread_id_exhausted')
        return {'ok': True, 'priority': priority, 'entry': entry, 'arg': inputs['arg'], 'stack': stack,
                'processor': processor, 'resolved_core': 0,
                'tls_base': self.primary.page_start + slot * 0x200, 'slot_index': slot,
                'thread_id': kernel.thread_id_allocator._next, 'next_handle': handles._next_handle}

    def thread_record(self, ts):
        return {**ts.as_record(), 'allocated_slots_on_page': [t.slot_index for t in self.threads.values()],
                'unallocated_slots_on_page': 8 - len(self.threads),
                'ownership_note': 'each allocated slot has independent guest/kernel-known masks; page mapping grants no other slot'}

    def as_record(self, kernel):
        policy = getattr(kernel, 'threading', 'none')
        if policy not in REAL_POLICIES or self.implementation_capacity != (8 if policy.endswith('-page8') else 2):
            policy = 'internal-capacity-model-not-a-runtime-policy'
        return {'policy': policy,
                'launch_metadata': kernel.process_state.as_record()['thread_launch_metadata'],
                'current_thread_id': self.current_id,
                'primary_thread_id': self.primary.thread_id, 'single_core': 0,
                'nominal_priorities': dict(self.nominal_priorities), 'mutex_reschedule_decisions': self.mutex_reschedules,
                'resource': {'type': 2, 'name': 'Thread', 'category': 0, 'current': len(self.threads),
                             'maximum': self.system_maximum, 'seeded_main': 1,
                             'implementation_capacity': self.implementation_capacity,
                             'source': 'resource_limit.cpp:179 Application Thread0x20; count objects not guestrefs/App bytes'},
                'threads': [{'state': self.thread_record(ts), 'status': self.status[tid], 'priority': self.priorities[tid],
                             'strong_owner': 'Kernel ThreadManager',
                             'guest_handles': [r.handle for r in kernel.handles.objects.values()
                                               if not r.closed and getattr(r, 'backing', None) is ts]}
                            for tid, ts in self.threads.items()],
                'transitions': self.transitions, 'entries_observed': list(self.entries_observed.values()),
                'waits': [wait.as_record() for wait in self.waits.values()],
                'waiter_relations': [{'backing': backing.as_record(),
                                      'waiting_thread_ids': list(waiters),
                                      'wait_kinds': sorted({getattr(w, 'wait_kind', 'single_backing')
                                                            for w in waiters.values()}),
                                      'member_indices': {tid: wait_member_index(w, backing)
                                                         for tid, w in waiters.items()},
                                      'same_backing_by_identity': all(
                                          wait_member_index(w, backing) is not None
                                          for w in waiters.values())}
                                     for backing, waiters in self.backing_waiters.items()],
                'wait_transitions': self.wait_transitions, 'parent_resume_calls': self.resume_calls,
                'exclusive_monitor': {**self.exclusive, 'generation': self.exclusive_generation,
                                      'events': self.exclusive_events,
                                      'scope': 'unconditional ARM word LDREX with native read/completion or CLREX; conditional variants unsupported'},
                'native_mrc_observations': self.mrc_observations,
                'native_mrc_sampling': {'limit_per_thread': 16, 'total_limit': self.implementation_capacity * 16,
                                        'sampled_by_thread': dict(self.mrc_sample_counts),
                                        'suppressed_by_thread': dict(self.mrc_suppressed)},
                'native_tls_write_samples': self.tls_write_observations, 'tls_write_sample_limit_per_owner': 16,
                'limits': ('single page, strict primary preemption only; optional first-epoch notification block; '
                           'no general waits/multicore/time slicing/exit/signal/thread termination')}
