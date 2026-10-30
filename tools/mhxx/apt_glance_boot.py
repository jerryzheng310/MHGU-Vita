"""Undispatched Glance transaction for a stopped current ARM engine.

No CLI/Runner registration, guest execution, allocation, pending consumption or
wake. Source translation order is prefix32 -> payload4096 -> final target4.
This host staging/rollback boundary does NOT assert native IPC atomicity.
"""
from __future__ import annotations

import copy
import hashlib
import json
from dataclasses import fields

import apt_glance_3ds as model
import apt_mutex_boot
import exclusive_boot
import kernel_3ds
import thread_boot
import threading_3ds
from unicorn import arm_const as arm
from unicorn.unicorn import UcContext

PROVENANCE = 'APT GlanceParameter36B translated reply; null MOVE; static output is non-TLS'
COUNTERS = ('backend_requests', 'backend_replies', 'session_replies', 'peer_serviced', 'kernel_answered')
# After a REAL opaque context restore the backend exclusive monitor is unknown:
# this is the conservative distrust reason (same helper as every other context load).
GUARD_REASON = 'glance_rollback_context_restore_unverified'


def architecture_snapshot(uc):
    """Project ARM11/VFPv2 full snapshot plus SPSR; all reads are live."""
    record = thread_boot.snapshot(uc)
    record['spsr'] = uc.reg_read(arm.UC_ARM_REG_SPSR)
    return record


def _hash(data):
    return hashlib.sha256(data).hexdigest()


def _sig(value):
    if value is None or type(value) in (str, int, bool, float):
        return (type(value).__name__, value)
    if type(value) is bytes:
        return ('bytes', value.hex())
    if type(value) is tuple:
        return ('tuple', tuple(_sig(v) for v in value))
    return ('identity', id(value))


class _Graph:
    """Bounded strong undo graph; restores existing containers IN PLACE.

    Opaque Unicorn contexts are retained, never cloned into service objects.
    Success uses explicit scheduler projections, not whole manager records.
    """
    def __init__(self, root):
        self.nodes = []
        seen = set()
        def visit(value):
            if id(value) in seen:
                return
            seen.add(id(value))
            if len(seen) > 16384:
                raise RuntimeError('glance graph bound exceeded')
            if isinstance(value, (tuple, frozenset)):
                for item in value:
                    visit(item)
                return
            if type(value) is dict:
                kind, state = 'dict', tuple(value.items())
                children = tuple(x for pair in state for x in pair)
            elif type(value) in (list, set):
                kind, state = type(value).__name__, tuple(value)
                children = state
            elif type(value) is bytearray:
                kind, state, children = 'bytearray', bytes(value), ()
            elif (value.__class__.__module__.endswith('_3ds')
                  or isinstance(value, kernel_3ds.Kernel3DS)) and hasattr(value, '__dict__'):
                kind, state = 'object', vars(value)
                children = (state,)
            else:
                return
            self.nodes.append((value, kind, state))
            for child in children:
                visit(child)
        visit(root)
        self.original = self.fingerprint()

    def fingerprint(self, omit=None, skip=()):
        omit = omit or {}
        result = []
        for obj, kind, _ in self.nodes:
            if id(obj) in skip:
                continue
            if kind == 'dict':
                value = tuple((_sig(k), _sig(v)) for k, v in obj.items() if k not in omit.get(id(obj), ()))
            elif kind == 'object':
                value = ('dict_identity', id(vars(obj)))
            elif kind == 'bytearray':
                value = bytes(obj).hex()
            elif kind == 'set':
                value = sorted((_sig(v) for v in obj), key=repr)
            else:
                value = tuple(_sig(v) for v in obj)
            result.append((id(obj), kind, value))
        return _hash(json.dumps(result, sort_keys=True).encode())

    def restore(self):
        errors = []
        for obj, kind, state in reversed(self.nodes):
            try:
                if kind == 'object':
                    if vars(obj) is not state:
                        obj.__dict__ = state
                elif kind in ('dict', 'set'):
                    obj.clear()
                    obj.update(state)
                else:
                    obj[:] = state
            except Exception as error:  # noqa: BLE001 - continue recovering independent nodes
                errors.append(str(error))
        return errors


def _counter_targets(p):
    return ((p.backend, 'requests_received'), (p.backend, 'replies_sent'),
            (p.session, 'replies_sent'), (p.session.server_session, 'requests_serviced'),
            (p.kernel, 'sync_requests_answered'))


def _allowed(p):
    omit = {}
    for obj, attr in _counter_targets(p):
        omit.setdefault(id(vars(obj)), set()).add(attr)
    # Only the current reply provenance changes. Manager scalars are separately
    # checked by the scheduler projection; no whole manager-dict equality gate.
    skip = (id(p.thread.kernel_written), id(p.thread.kernel_writes), id(vars(p.kernel.thread_manager)))
    return omit, skip


def _record_hash(obj):
    return None if obj is None else _hash(json.dumps(obj.as_record(), sort_keys=True).encode())


def boundary(uc, p, graph):
    """Fresh actual pre/post observation. JSON only; no tokens/UC/context objects."""
    k, ts, m = p.kernel, p.thread, p.kernel.thread_manager
    omit, skip = _allowed(p)
    blocked = {}
    for tid, wait in m.waits.items():
        wait_backings = threading_3ds.wait_backings(wait)
        blocked[str(tid)] = {'wait_identity': id(wait), 'thread_identity': id(wait.thread),
            'wait_kind': getattr(wait, 'wait_kind', 'single_backing'),
            'backing_identity': id(wait_backings[0]) if len(wait_backings) == 1 else None,
            'backing_identities': [id(backing) for backing in wait_backings],
            'context_identity': id(wait.context),
            'published_context_identity': id(m.contexts.get(tid)),
            'context_sha256': _hash(bytes(wait.context)), 'record_sha256': _record_hash(wait),
            'tls_sha256': _hash(bytes(uc.mem_read(wait.thread.slot_base, wait.thread.slot_size))),
            'guest_mask': bytes(wait.thread.initialized).hex(),
            'kernel_mask': bytes(wait.thread.kernel_written).hex()}
    opaque = {}
    for thread in m.threads.values():
        data = bytearray(uc.mem_read(thread.slot_base, thread.slot_size))
        if thread is ts:
            data[0x80:0xA4] = bytes(36)
        opaque[str(thread.thread_id)] = _hash(bytes(data))
    pages = {}
    for address in sorted({t.page_start for t in m.threads.values()}):
        data = bytearray(uc.mem_read(address, 0x1000))
        if address == ts.page_start:
            offset = p.reply.address - address
            data[offset:offset + 36] = bytes(36)
        pages[hex(address)] = _hash(bytes(data))
    return {'cpu': architecture_snapshot(uc), 'reply_hex': bytes(uc.mem_read(p.reply.address, 36)).hex(),
        'payload_sha256': _hash(bytes(uc.mem_read(p.target_address, model.SIZE))),
        'table_hex': bytes(uc.mem_read(p.table_address, 8)).hex(),
        'guest_mask': bytes(ts.initialized).hex(), 'kernel_mask': bytes(ts.kernel_written).hex(),
        'kernel_writes': copy.deepcopy(ts.kernel_writes),
        'counters': [getattr(obj, attr) for obj, attr in _counter_targets(p)],
        'stable': {'protected_graph_sha256': graph.fingerprint(omit, skip),
            'pending_identity': id(p.slot.pending), 'service_state': _sig(model.service_state(p.slot)),
            'event_identities': [id(p.slot.notification_event), id(p.slot.parameter_event)],
            'namespace_identity': id(k.handles.objects),
            'namespace': [(h, id(obj), obj.type, obj.closed) for h, obj in k.handles.objects.items()],
            'scheduler': {'current_id': m.current_id, 'current_identity': id(k.thread_state),
                'threads': [(tid, id(t)) for tid, t in m.threads.items()],
                'status': dict(m.status), 'priorities': dict(m.priorities),
                'nominal_priorities': dict(m.nominal_priorities),
                'exclusive_generation': m.exclusive_generation, 'exclusive': copy.deepcopy(m.exclusive),
                'exclusive_pending': copy.deepcopy(m.exclusive_pending),
                'contexts': [(tid, id(c), _hash(bytes(c))) for tid, c in m.contexts.items()]},
            'blocked': blocked, 'nonreply_tls_sha256': opaque, 'nonreply_pages_sha256': pages,
            'resources_sha256': _record_hash(k.resource_limit_state),
            'physical_sha256': _record_hash(k.application_physical_pool),
            'vma_sha256': _record_hash(k.memory_map), 'mutex_sha256': _record_hash(k.mutex_registry),
            'apt_mutex_sha256': _record_hash(p.backend.lock), 'clock_sha256': _record_hash(k.clock_state)}}


def _same_plan(old, fresh):
    identities = ('kernel', 'session', 'backend', 'slot', 'pending', 'thread', 'uc', 'snapshot')
    for field in fields(model.GlancePlan):
        a, b = getattr(old, field.name), getattr(fresh, field.name)
        if field.name in identities:
            if a is not b:
                return False
        elif field.name == 'expected_identities':
            if len(a) != len(b) or any(x is not y for x, y in zip(a, b, strict=True)):
                return False
        elif a != b:
            return False
    return True


def _checkpoint(phase):
    """Private bounded fault-injection seam; production performs no action."""


def _restore_cpu(uc, context, before):
    errors = []
    try:
        uc.context_restore(context)
    except Exception as error:  # noqa: BLE001
        errors.append('context: ' + str(error))
    # Always attempt CPACR and BOTH TLS registers, even after context/graph failure.
    for crn, crm, key in ((1, 2, 'cpacr'), (13, 3, 'tpidruro'), (13, 2, 'tpidrurw')):
        try:
            uc.cpr_write(15, 0, crn, 0, crm, 0, False, before[key])
        except Exception as error:  # noqa: BLE001
            errors.append(key + ': ' + str(error))
    try:
        # Opaque UcContext bytes include unstable host header pointers even for
        # consecutive unchanged saves. Verify the actual project full ARM arch,
        # not equality of that host allocation representation.
        if architecture_snapshot(uc) != before:
            errors.append('full architecture mismatch')
    except Exception as error:  # noqa: BLE001
        errors.append('CPU verification: ' + str(error))
    return errors


def _revoke_guard(manager, thread_id):
    """Conservatively distrust the backend exclusive monitor after a context restore.

    Uses the project's OWN ``exclusive_boot.context_loaded`` convention: the
    next native STREX is refused until a fresh in-context LDREX/CLREX + next-hook
    witness proves the monitor again. No backend ClearExclusiveState is claimed
    (``backend_monitor_clear_verified`` stays False).

    MUST run AFTER ``graph.restore()``: restoring a previously TRUSTED monitor
    record and then distrusting it is the only honest order, so a rollback can
    never leave a stale trusted monitor behind.
    """
    if manager is None:
        return None
    exclusive_boot.context_loaded(manager, thread_id, GUARD_REASON)
    return copy.deepcopy(manager.exclusive)


def _graph_matches(graph, manager, guard):
    """Strict strong-graph fingerprint, allowing only the guard revocation.

    The strict fingerprint hashes the ThreadManager attribute dict, whose
    ``exclusive``/``exclusive_pending`` REFERENCES now point at the revoked
    record. Project exactly those two references back to the graph's own
    captured objects for the comparison, then restore the revocation.
    """
    if guard is None or manager is None:
        return graph.fingerprint() == graph.original
    captured = None
    for obj, kind, state in graph.nodes:
        if kind == 'dict' and obj is vars(manager):
            captured = dict(state)
            break
    if captured is None:
        return graph.fingerprint() == graph.original
    saved = (manager.exclusive, manager.exclusive_pending, manager.exclusive_generation)
    manager.exclusive = captured.get('exclusive')
    manager.exclusive_pending = captured.get('exclusive_pending')
    manager.exclusive_generation = captured.get('exclusive_generation')
    try:
        return graph.fingerprint() == graph.original
    finally:
        (manager.exclusive, manager.exclusive_pending,
         manager.exclusive_generation) = saved


def _boundary_matches(pre, post, guard):
    """Fresh recovery boundary equality, allowing ONLY the guard revocation."""
    if guard is None:
        return post == pre
    sched = post['stable']['scheduler']
    pre_sched = pre['stable']['scheduler']
    if (sched['exclusive'] != guard or sched['exclusive_pending'] is not None
            or sched['exclusive_generation'] != pre_sched['exclusive_generation'] + 1
            or guard.get('trusted') is not False
            or guard.get('backend_monitor_clear_verified') is not False
            or guard.get('reason') != GUARD_REASON):
        return False
    projected = copy.deepcopy(post)
    projected['stable']['scheduler']['exclusive'] = pre_sched['exclusive']
    projected['stable']['scheduler']['exclusive_generation'] = pre_sched['exclusive_generation']
    projected['stable']['scheduler']['exclusive_pending'] = pre_sched['exclusive_pending']
    return projected == pre


def _recover(uc, p, graph, context, pre, pages):
    errors = []
    manager = p.kernel.thread_manager
    try:
        errors.extend(graph.restore())
    except Exception as error:  # noqa: BLE001 - graph errors must not skip CPU/memory recovery
        errors.append('graph: ' + str(error))
    buffers = [(p.target_address, p.expected_target_before), (p.reply.address, p.expected_reply_before), *pages]
    for address, data in buffers:
        try:
            uc.mem_write(address, data)
            if bytes(uc.mem_read(address, len(data))) != data:
                raise RuntimeError('memory restoration mismatch')
        except Exception as error:  # noqa: BLE001
            errors.append('memory: ' + str(error))
    errors.extend(_restore_cpu(uc, context, pre['cpu']))
    # Only AFTER the graph (and any trusted monitor record) was restored does the
    # real context restore invalidate the monitor trust; this order can never
    # re-trust a stale record. If this revocation itself raises, that is an
    # unconfirmed recovery like any other.
    guard = None
    try:
        guard = _revoke_guard(manager, p.thread.thread_id)
    except Exception as error:  # noqa: BLE001
        errors.append('guard: ' + str(error))
    try:
        if not _graph_matches(graph, manager, guard):
            errors.append('strong graph restoration mismatch')
        if not _boundary_matches(pre, boundary(uc, p, graph), guard):
            errors.append('fresh recovery boundary mismatch')
    except Exception as error:  # noqa: BLE001
        errors.append('recovery verification: ' + str(error))
    return errors, guard


def commit(runner, uc, plan, trap_pc):
    """Call synchronously AFTER stopping at the SVC hook; never execute guest.

    Pure prepare has counted nothing. This undispatched entry owns exactly five
    completion counters (+1 each); requests_seen/sync_requests_seen are untouched.
    Never call after a dispatch/refusal that already charged this same request.
    """
    def refuse(reason, **extra):
        return {'ok': False, 'reason': reason, 'terminal': True, 'committed': False,
                'reply_sent': False, 'guest_resumed': False, **extra}
    try:
        if (not isinstance(plan, model.GlancePlan) or runner.kernel is not plan.kernel or uc is not plan.uc
                or type(trap_pc) is not int or not 0 <= trap_pc <= 0xFFFFFFFB or trap_pc & 3):
            return refuse('apt_glance_invalid_input')
        fresh = model.prepare(runner.kernel, plan.session, plan.snapshot, uc)
        if not fresh['ok'] or not _same_plan(plan, fresh['plan']):
            return refuse('apt_glance_stale_plan')
        live = architecture_snapshot(uc)
        if (live['gpr']['pc'] != trap_pc or live['gpr']['r0'] != plan.session.handle
                or live['gpr']['cpsr'] & 0x20 or live['tpidruro'] != plan.thread.slot_base
                or bytes(uc.mem_read(trap_pc, 4)) != bytes.fromhex('320000ef')):
            return refuse('apt_glance_invalid_live_trap')
        graph = _Graph(plan.kernel)
        pre = boundary(uc, plan, graph)
        context = uc.context_save()
        if not isinstance(context, UcContext):
            return refuse('apt_glance_invalid_recovery_context')
        manager = plan.kernel.thread_manager
        if manager is None:
            return refuse('apt_glance_missing_manager')
        pages = [(a, bytes(uc.mem_read(a, 0x1000)))
                 for a in sorted({t.page_start for t in manager.threads.values()})]
        before_counters = pre['counters']
        if any(type(v) is not int or v < 0 for v in before_counters):
            return refuse('apt_glance_invalid_counters')
    except Exception as error:  # noqa: BLE001 - preflight never writes
        return refuse('apt_glance_preflight_failed', error=str(error))

    try:
        # hle_ipc.cpp:244-294: normals/descriptor prefix, THEN full static data.
        uc.mem_write(plan.reply.address, plan.reply.payload[:32])
        _checkpoint('prefix_written')
        if bytes(uc.mem_read(plan.reply.address, 32)) != plan.reply.payload[:32]:
            raise RuntimeError('prefix readback mismatch')
        uc.mem_write(plan.target_address, plan.static_payload)
        _checkpoint('payload_written')
        if bytes(uc.mem_read(plan.target_address, model.SIZE)) != plan.static_payload:
            raise RuntimeError('payload readback mismatch')
        # hle_ipc.cpp:296: final target pointer, not a server placeholder.
        uc.mem_write(plan.reply.address + 32, plan.reply.payload[32:])
        _checkpoint('tail_written')
        if (bytes(uc.mem_read(plan.reply.address, 36)) != plan.reply.payload
                or bytes(uc.mem_read(plan.target_address, model.SIZE)) != plan.static_payload):
            raise RuntimeError('complete output readback mismatch')
        _checkpoint('readbacks_verified')
        result = apt_mutex_boot.return_verified(uc, trap_pc)
        if not result.get('ok'):
            raise RuntimeError('SVC return not verified')
        expected_cpu = copy.deepcopy(pre['cpu'])
        expected_cpu['gpr'].update(r0=0, pc=trap_pc + 4)
        if architecture_snapshot(uc) != expected_cpu:
            raise RuntimeError('independent full return mismatch')
        _checkpoint('returned')
        ts = plan.thread
        old_mask = bytes.fromhex(pre['kernel_mask'])
        expected_mask = bytearray(old_mask)
        offset = plan.reply.address - ts.slot_base
        expected_mask[offset:offset + 36] = b'\1' * 36
        expected_writes = pre['kernel_writes'] + [{'address': hex(plan.reply.address), 'size': 36,
            'reason': PROVENANCE, 'pc': hex(trap_pc),
            'newly_marked_bytes': sum(not b for b in old_mask[offset:offset + 36])}]
        ts.record_kernel_write(plan.reply.address, 36, PROVENANCE, trap_pc)
        _checkpoint('provenance')
        for index, (obj, attr) in enumerate(_counter_targets(plan)):
            setattr(obj, attr, before_counters[index] + 1)
            _checkpoint(COUNTERS[index])
        post = boundary(uc, plan, graph)
        checks = {'stable_graph_and_peers': pre['stable'] == post['stable'],
            'CPU_exact_return': post['cpu'] == expected_cpu,
            'reply_exact': post['reply_hex'] == plan.reply.payload.hex(),
            'payload_exact': post['payload_sha256'] == _hash(plan.static_payload),
            'table_unchanged': post['table_hex'] == pre['table_hex'],
            'guest_mask_unchanged': post['guest_mask'] == pre['guest_mask'],
            'kernel_mask_exact': post['kernel_mask'] == bytes(expected_mask).hex(),
            'provenance_exact': post['kernel_writes'] == expected_writes,
            'counters_exact': post['counters'] == [v + 1 for v in before_counters]}
        if not all(checks.values()):
            raise RuntimeError('boundary invariant failed: ' + str(checks))
        record = {'ok': True, 'committed': True, 'reply_sent': True, 'guest_resumed': False,
            'transport_result': 0, 'actual_size': 0, 'null_handle': 0, 'handles_allocated': 0,
            'pre': pre, 'post': post, 'checks': checks, 'source': model.SOURCES,
            'write_order': ['reply_prefix32', 'static_payload4096', 'reply_target4'],
            'CPU_return_policy': 'explicit host compatibility R0=0/PC=saved ARM SVC+4; native SVC not executed',
            'counter_policy': 'undispatched pure prepare; five completion counters +1; no request-seen charge'}
        _checkpoint('metadata_ready')
        if len(json.dumps(record)) > 65536:
            raise RuntimeError('bounded Glance record exceeded')
        final_post = boundary(uc, plan, graph)
        if final_post != post:
            raise RuntimeError('metadata-time live boundary changed')
        record['post'] = final_post
        return record
    except Exception as error:  # noqa: BLE001 - every output/return/provenance/counter/metadata fault unwinds
        errors, guard = _recover(uc, plan, graph, context, pre, pages)
        unconfirmed = bool(errors)
        return {'ok': False, 'reason': 'apt_glance_rollback_failed' if unconfirmed else 'apt_glance_rolled_back',
            'terminal': True, 'committed': None if unconfirmed else False,
            # A write may already have been visible before the failed rollback: when
            # recovery is UNCONFIRMED this is unknown, never asserted False.
            'reply_sent': None if unconfirmed else False,
            'reply_visibility_unknown': unconfirmed,
            'guest_resumed': False, 'restoration_confirmed': not unconfirmed,
            'exclusive_guard': guard, 'error': str(error), 'restore_errors': errors}
