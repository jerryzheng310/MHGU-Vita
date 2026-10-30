"""Narrow APT:A command 0x55 model: SetScreenCapturePostPermission, input 0 only.

Source of the transaction (pinned reference, NOT this repo's code):

* ``apt_a.cpp:88`` registers ``{0x0055, &APT_A::SetScreenCapturePostPermission}``.
* ``apt.cpp:1157-1167``: ``auto permission = rp.Pop<u32>();`` then
  ``apt->screen_capture_post_permission = static_cast<ScreencapPostPermission>(
  permission & 0xF);`` and ``MakeBuilder(1, 0); rb.Push(ResultSuccess);`` --
  no buffer, no handle, no event, no wake, no clock, no scheduler effect.
* ``recon_apt_h.h:1096-1097``: the field is a private ``class Module`` member
  (``ScreencapPostPermission screen_capture_post_permission =
  ScreencapPostPermission::CleanThePermission; // TODO(JamePeng): verify the
  initial value``). One value per APT module, shared by every per-session
  ``APTInterface`` (``recon_apt_h.h:1075`` holds only ``std::shared_ptr<Module>
  apt``). It is NOT per-session state and NOT ApplicationFirst/applet state.

The model deliberately does not seed the field: the Azahar initializer is an
emulator default carrying a "verify the initial value" TODO, not a hardware
observation, so the initial value is UNKNOWN (``None``) until a verified
command-0x55 commit assigns it. That assignment is absolute, so the committed
result never depends on the previous unknown value.

Only the actual input ``u32 == 0`` is modelled. Every other value, an
unknown/partial request byte, a shape/owner mismatch or a non-zero stored
permission fails closed with no reply and no shared-state write.

Strong bindings
---------------
:func:`prepare` also stages PRIVATE references to the actual live objects this
request is allowed to touch (Kernel3DS, handle namespace, service registry,
APT:A entry/transport/backend, ClientSession + ServerSession, process record,
ThreadManager, the current ThreadState and its TLS slot geometry, every peer
thread/wait/context with its real group refs/backings/reverse containers, and
the manager container identities). No original object is ever serialized. A
same-valued clone (a copied kernel, a replaced handle map, a re-created backend
or slot, a copied peer context) is a DIFFERENT boundary and must be rejected by
:func:`root_mismatches`, never silently rebound under the old plan.
"""
from __future__ import annotations

import struct

import apt_lock_3ds

POLICIES = ('none', 'set-zero')

COMMAND_ID = 0x55
REQUEST_HEADER = 0x00550040        # translate=0 | normal=1 | command=0x0055
REPLY_HEADER = 0x00550040          # MakeBuilder(1, 0) reply header, same bitfield
RESULT_SUCCESS = 0
DECLARED_SPAN = 8                  # 4B header + 1 normal word, no translate words
SUPPORTED_INPUT = 0                # apt.cpp:1159 Pop<u32>(); only 0 is modelled
COMMAND_BUFFER_OFFSET = 0x80
FIELD_NAME = 'screen_capture_post_permission'
KIND = 'apt_screen_capture_set_zero'

ROOT_IDENTITY_KEYS = (
    'kernel', 'manager', 'thread', 'primary', 'handles', 'handles_objects',
    'named_ports', 'service_registry', 'entry', 'transport', 'backend',
    'session', 'server_session', 'process', 'process_record', 'semaphore',
    'uc', 'runner')
ROOT_VALUE_KEYS = ('thread_values', 'backend_values', 'handles_counters')


class ScreenCapturePlan:
    """One validated command-0x55 request bound to the ACTUAL live objects.

    The plan is private state: it holds real objects, geometry tuples and frozen
    primitive values (never serialized into the report). The deferred engine
    transaction commits it only after ``prepare``/root/boundary verification.
    """

    def __init__(self, kernel, backend, session, snapshot, address, old_value,
                 bindings) -> None:
        self.kernel = kernel
        self.backend = backend
        self.session = session
        self.server_session = getattr(session, 'server_session', None)
        self.transport = bindings.get('transport')
        self.manager = bindings.get('manager')
        self.thread = bindings.get('thread')
        self.handles = bindings.get('handles')
        self.process = bindings.get('process')
        self.snapshot = snapshot
        self.address = address
        self.slot_base = self.thread.slot_base if self.thread is not None else None
        self.slot_index = self.thread.slot_index if self.thread is not None else None
        self.slot_size = self.thread.slot_size if self.thread is not None else None
        self.slot_end = self.thread.slot_end() if self.thread is not None else None
        self.masks = bindings.get('thread_values', (None, None, None))[1:]
        self.request_bytes = struct.pack('<II', REQUEST_HEADER, SUPPORTED_INPUT)
        self.old_value = old_value
        self.new_value = SUPPORTED_INPUT
        self.declared_span = DECLARED_SPAN
        self.payload = struct.pack('<II', REPLY_HEADER, RESULT_SUCCESS)
        self.bindings = bindings
        # Frozen at the read-only request stage (deferred transaction binds them).
        self.trap_pc = None
        self.trap_raw = None
        self.trap_next_raw = None
        self.architecture = None
        self.frozen_lr = None
        self.frozen_sp = None
        self.committed = False

    def reply_record(self) -> dict:
        return {'address': hex(self.address), 'byte_length': len(self.payload),
                'payload_hex': self.payload.hex(),
                'wire_words': [hex(REPLY_HEADER), hex(RESULT_SUCCESS)],
                'header': hex(REPLY_HEADER), 'normal_params_words': 1,
                'translate_params_words': 0,
                'service_result': RESULT_SUCCESS,
                'service_result_name': 'ResultSuccess',
                'source': ('Azahar apt.cpp:1157-1167 SetScreenCapturePostPermission '
                           'MakeBuilder(1,0); Push(ResultSuccess)'),
                'written_to_guest_memory': True}


def request_words(snapshot) -> tuple[int, int] | None:
    """The two actual request words of a complete command-0x55 packet."""
    if (snapshot is None or not snapshot.header.known
            or snapshot.header.value != REQUEST_HEADER
            or snapshot.header.section != 'header' or snapshot.header.index != 0
            or snapshot.header.address != snapshot.command_buffer
            or len(snapshot.normal_words) != 1 or snapshot.translate_words):
        return None
    word = snapshot.normal_words[0]
    if (not word.known or type(word.value) is not int or word.section != 'normal'
            or word.index != 0 or word.address != snapshot.command_buffer + 4):
        return None
    return snapshot.header.value, word.value


def roots(kernel, session, uc=None, runner=None) -> dict:
    """Live strong root/binding view; actual objects only, NEVER serialized.

    A same-valued clone (``copy.copy(kernel)``, a new equal handle map, a copied
    backend that still exposes the same field, a peer saved context re-created
    with the same bytes, or a graph container replaced by an equal dict) is a
    DIFFERENT boundary and must be refused as ``stale_plan``.
    """
    # Local import: wait_n_block_3ds imports kernel_3ds (which imports this
    # module), so a module-import-time reference would create a cycle.
    import wait_n_block_3ds
    manager = kernel.thread_manager
    handles = kernel.handles
    entry = kernel.service_registry.get('APT:A')
    transport = getattr(entry, 'transport', None)
    backend_obj = getattr(transport, 'server_backend', None)
    service = kernel.srv_service()
    registry = service.notification_registry if service is not None else None
    process = kernel.process_identity
    process_record = (registry.records.get(process.pid)
                      if registry is not None and process is not None else None)
    semaphore = getattr(process_record, 'semaphore', None) if process_record is not None else None
    thread = kernel.thread_state
    peers: dict = {}
    containers = None
    if manager is not None:
        for tid, peer_thread in manager.threads.items():
            if type(tid) is not int:
                raise ValueError('ThreadManager.threads key is not an integer tid')
            wait = manager.waits.get(tid)
            peer = {'thread': peer_thread, 'wait': wait,
                    'context': manager.contexts.get(tid),
                    'refs': (), 'backings': (), 'reverse': (),
                    'held': tuple(sorted(id(item) for item in peer_thread.held_mutexes)),
                    'pending': tuple(sorted(id(item) for item in peer_thread.pending_mutexes)),
                    'slot': (peer_thread.slot_base, peer_thread.slot_index,
                             peer_thread.slot_size)}
            if isinstance(wait, wait_n_block_3ds.GroupEventWaitState):
                peer['refs'] = tuple(wait.refs)
                peer['backings'] = tuple(wait.backings)
                peer['reverse'] = tuple((item, manager.backing_waiters.get(item))
                                        for item in wait.backings)
            elif wait is not None:
                item = getattr(wait, 'backing', None)
                peer['backings'] = (item,)
                peer['reverse'] = ((item, manager.backing_waiters.get(item)),)
            peers[tid] = peer
        containers = {'threads': manager.threads, 'status': manager.status,
                      'priorities': manager.priorities,
                      'nominal_priorities': manager.nominal_priorities,
                      'waits': manager.waits, 'contexts': manager.contexts,
                      'backing_waiters': manager.backing_waiters}
    handles_counters = (None if handles is None else
                        (handles.created, handles.closed, handles._next_handle))
    thread_values = (None if thread is None else
                     (thread.slot_base, thread.slot_index, thread.slot_size,
                      bytes(thread.initialized), bytes(thread.kernel_written)))
    backend_values = (None if backend_obj is None else
                      (backend_obj.screen_capture_post_permission,
                       backend_obj.screen_capture_commits,
                       backend_obj.screen_capture_call_limit,
                       tuple(backend_obj.commands_implemented),
                       tuple(sorted(backend_obj.known_command_labels.items()))))
    return {
        'kernel': kernel, 'manager': manager, 'thread': thread,
        'primary': (manager.primary if manager is not None else None),
        'handles': handles, 'handles_objects': (handles.objects if handles is not None else None),
        'handles_counters': handles_counters,
        'named_ports': kernel.named_ports, 'service_registry': kernel.service_registry,
        'entry': entry, 'transport': transport, 'backend': backend_obj,
        'session': session, 'server_session': getattr(session, 'server_session', None),
        'process': process, 'process_record': process_record, 'semaphore': semaphore,
        'containers': containers, 'peers': peers,
        'thread_values': thread_values, 'backend_values': backend_values,
        'uc': uc, 'runner': runner,
    }


def bind_runtime(plan, uc, runner) -> dict:
    """Attach the live UC/runner roots to a read-only plan; never serialized."""
    bindings = plan.bindings
    if not isinstance(bindings, dict):
        raise TypeError('plan has no strong root bindings')
    bindings['uc'] = uc
    bindings['runner'] = runner
    return bindings


def _identity_tuple(left, right, nested=False) -> bool:
    if not isinstance(left, tuple) or not isinstance(right, tuple) or len(left) != len(right):
        return False
    if not nested:
        return all(item is other for item, other in zip(left, right, strict=True))
    return all(isinstance(a, tuple) and isinstance(b, tuple) and len(a) == len(b)
               and all(x is y for x, y in zip(a, b, strict=True))
               for a, b in zip(left, right, strict=True))


def root_mismatches(staged, live, values=True) -> list:
    """Identity/value mismatches between two :func:`roots` views; clones count.

    ``values=False`` compares only the identity graph (used after the transaction
    legitimately changed the frozen primitive values it owns); the value keys are
    still verified by the independent boundary snapshots.
    """
    if not isinstance(staged, dict) or not isinstance(live, dict):
        return ['missing_roots']
    failures = []
    if values:
        for key in ROOT_VALUE_KEYS:
            if staged.get(key) != live.get(key):
                failures.append(key)
    for key in ROOT_IDENTITY_KEYS:
        if staged.get(key) is not live.get(key):
            failures.append(key)
    staged_containers, live_containers = staged.get('containers'), live.get('containers')
    if not isinstance(staged_containers, dict) or not isinstance(live_containers, dict):
        failures.append('containers')
    else:
        for name, container in staged_containers.items():
            if live_containers.get(name) is not container:
                failures.append('containers.' + name)
    staged_peers, live_peers = staged.get('peers'), live.get('peers')
    if not isinstance(staged_peers, dict) or not isinstance(live_peers, dict):
        failures.append('peers')
    elif set(staged_peers) != set(live_peers):
        failures.append('peers.set')
    else:
        for tid, peer in staged_peers.items():
            other = live_peers[tid]
            for name in ('thread', 'wait'):
                if peer.get(name) is not other.get(name):
                    failures.append(f'peers.{tid}.{name}')
            # The CURRENT thread's saved-context archive is host bookkeeping
            # (thread_boot.record stores it at a stopped run's end); the real
            # peer-context strong binding is for BLOCKED peers, whose context is
            # the actual wait context and must stay identical.
            current = peer.get('thread') is staged.get('thread')
            if not current and peer.get('context') is not other.get('context'):
                failures.append(f'peers.{tid}.context')
            for name in ('refs', 'backings'):
                if not _identity_tuple(peer.get(name), other.get(name)):
                    failures.append(f'peers.{tid}.{name}')
            if not _identity_tuple(peer.get('reverse'), other.get('reverse'), nested=True):
                failures.append(f'peers.{tid}.reverse')
            for name in ('held', 'pending', 'slot'):
                if peer.get(name) != other.get(name):
                    failures.append(f'peers.{tid}.{name}')
    return failures


def prepare(kernel, session, snapshot) -> dict:
    """Validate shape, provenance, owner, typed prior state; no writes."""
    backend = apt_lock_3ds.owned_backend(kernel, session)
    if backend is None:
        return {'ok': False, 'reason': 'foreign_apt_session'}
    if backend.screen_capture_policy != 'set-zero':
        return {'ok': False, 'reason': 'apt_screen_capture_policy_disabled'}
    ts = kernel.thread_state
    if ts is None:
        return {'ok': False, 'reason': 'no_tls_thread_state'}
    if snapshot is None:
        return {'ok': False, 'reason': 'apt_screen_capture_request_shape_invalid',
                'detail': 'no IPC request snapshot'}
    if snapshot.span_limit < DECLARED_SPAN:
        return {'ok': False, 'reason': 'apt_screen_capture_request_shape_invalid',
                'detail': 'the declared span limit is shorter than the 8B request'}
    words = request_words(snapshot)
    if words is None:
        return {'ok': False, 'reason': 'apt_screen_capture_request_shape_invalid'}
    header, parameter = words
    address = snapshot.command_buffer
    if (address != ts.slot_base + COMMAND_BUFFER_OFFSET
            or address + DECLARED_SPAN > ts.slot_end()
            or kernel.tls_owner(address, DECLARED_SPAN) is not ts):
        return {'ok': False, 'reason': 'apt_screen_capture_command_buffer_not_current_tls'}
    # Every one of the 8 request bytes must be GUEST-initialized: the strict
    # reader's rule, not the guest|kernel union known mask and not engine zero.
    unknown = [address + i for i in range(DECLARED_SPAN)
               if not ts.initialized[address + i - ts.slot_base]]
    if unknown:
        return {'ok': False, 'reason': 'apt_screen_capture_request_not_fully_guest_known',
                'unknown_bytes': [hex(a) for a in unknown],
                'known_rule': ('guest TLS initialized mask per byte; kernel-written zero-slot '
                               'bytes and engine zeros are NOT accepted as request input')}
    if type(parameter) is not int or parameter != SUPPORTED_INPUT:
        return {'ok': False, 'reason': 'apt_screen_capture_parameter_not_supported',
                'parameter': parameter if type(parameter) is int else type(parameter).__name__,
                'detail': ('only the actual input u32==0 is modelled; source masks permission & 0xF, '
                           'but this round does not implement any non-zero value')}
    old = backend.screen_capture_post_permission
    # Typed malformed prior state: Python treats False == 0 and 0.0 == 0, and
    # hex() raises on a string. A bool/float/str/dict field is NOT the supported
    # integer state and must be refused, never silently accepted or crash.
    if old is not None and type(old) is not int:
        return {'ok': False, 'reason': 'apt_screen_capture_state_not_typed',
                'stored_type': type(old).__name__,
                'detail': ('the shared module field is neither None nor an int; only the '
                           'unknown state (None) or the exact integer 0 is supported')}
    if type(old) is int and old != SUPPORTED_INPUT:
        return {'ok': False, 'reason': 'apt_screen_capture_state_not_supported',
                'value': hex(old),
                'detail': ('the shared module field already holds a value this round did not '
                           'set; a non-zero/unsupported prior state is never overwritten '
                           'implicitly')}
    if backend.screen_capture_commits >= backend.screen_capture_call_limit:
        return {'ok': False, 'reason': 'apt_screen_capture_commit_limit'}
    bindings = roots(kernel, session)
    plan = ScreenCapturePlan(kernel, backend, session, snapshot, address, old, bindings)
    return {'ok': True, 'plan': plan, 'header': header, 'parameter': parameter}
