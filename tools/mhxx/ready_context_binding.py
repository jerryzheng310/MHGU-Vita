"""Sealed provenance for the one Ready CPU context this host actually saved.

This is host-only bookkeeping for the single fixed publication path: the mutex
release transfer in ``apt_release_3ds._commit_model`` stores
``staged['owner_context']`` -- the *actual* UcContext that
``apt_release_context.stage`` saved from the live SVC14 trap (R0=0, PC=trap+4) --
as ``m.contexts[main]`` and marks main ``Ready``.  A creation archive, a copied
register dictionary, the first transition's saved parent context or a new
``uc.context_save()`` are NOT this object and are refused.

Nothing here blocks, wakes, schedules, writes a guest register, produces a
Result or consumes an event.  ``_Binding.as_record`` returns primitives only; the
opaque Unicorn context bytes are used solely as same-object tamper detection and
are never evidence that a different context with equal values is equivalent.
"""
from __future__ import annotations

import hashlib
import json
from copy import deepcopy
from types import MappingProxyType
from typing import Any
from weakref import WeakKeyDictionary

from unicorn import arm_const as arm
from unicorn.unicorn import Uc, UcContext

import kernel_3ds
import threading_3ds

SOURCE = 'apt_mutex_release_transfer'
PC_POLICY = ('host compatibility: the staged SVC14 trap PC + 4; hardware PC '
             'behaviour is not established by this host')
SPSR_SOURCE = 'staged UcContext.reg_read(SPSR) of the actual owner_staged readback'
TPIDR_SOURCE = 'actual owner_staged readback captured while the staged context was live'
ARCHITECTURE_KEYS = ('gpr', 'd0_d15', 'fpscr', 'fpexc', 'fpsid', 'cpacr',
                     'tpidruro', 'tpidrurw')
GPR_KEYS = tuple(f'r{i}' for i in range(13)) + ('sp', 'lr', 'pc', 'cpsr')
MAX_PUBLICATIONS = 0x7FFFFFFF
BINDING_SCOPE = ('sealed to this Kernel/ThreadManager/ThreadState/Uc and to the actual '
                 'staged UcContext object; not a cross-context equivalence proof')


class _Store:
    """Per-manager container; its identity is preserved by rollback."""
    __slots__ = ('bindings', 'epochs', 'generation')

    def __init__(self):
        self.bindings: dict = {}
        self.epochs: dict = {}
        self.generation = 0


_stores: WeakKeyDictionary = WeakKeyDictionary()


def _freeze(value) -> Any:
    if isinstance(value, dict):
        return MappingProxyType({key: _freeze(item) for key, item in value.items()})
    if isinstance(value, (list, tuple)):
        return tuple(_freeze(item) for item in value)
    return value


def _plain(value) -> Any:
    if hasattr(value, 'items'):
        return {key: _plain(item) for key, item in value.items()}
    if isinstance(value, tuple):
        return [_plain(item) for item in value]
    return value


def _digest(value):
    encoded = json.dumps(_plain(value), sort_keys=True).encode()
    return hashlib.sha256(encoded).hexdigest()


class _Binding:
    __slots__ = (
        'architecture',
        'architecture_sha256',
        'context',
        'context_bytes',
        'context_sha256',
        'cpacr',
        'epoch',
        'kernel',
        'manager',
        'pid',
        'slot_base',
        'slot_index',
        'spsr',
        'status_at_bind',
        'thread',
        'tpidruro',
        'tpidrurw',
        'uc',
    )

    def __init__(self, kernel, uc, manager, thread, context, architecture, epoch):
        self.kernel = kernel
        self.uc = uc
        self.manager = manager
        self.thread = thread
        self.context = context
        self.architecture = _freeze(deepcopy(architecture))
        self.architecture_sha256 = _digest(self.architecture)
        self.context_sha256 = hashlib.sha256(bytes(context)).hexdigest()
        self.context_bytes = len(bytes(context))
        self.epoch = epoch
        self.slot_base = thread.slot_base
        self.slot_index = thread.slot_index
        self.pid = kernel.process_identity.pid
        self.spsr = architecture['spsr']
        self.cpacr = architecture['cpacr']
        self.tpidruro = architecture['tpidruro']
        self.tpidrurw = architecture['tpidrurw']
        self.status_at_bind = 'Ready'

    def as_record(self):
        """Primitive-only view; no Uc, ThreadState, manager or stage token."""
        return {
            'source': SOURCE,
            'epoch': self.epoch,
            'status_at_bind': self.status_at_bind,
            'thread_id': self.thread.thread_id,
            'thread_id_kind': 'host kernel ThreadState id, not a guest handle',
            'slot_base': self.slot_base,
            'slot_index': self.slot_index,
            'pid': self.pid,
            'pc': self.architecture['gpr']['pc'],
            'r0': self.architecture['gpr']['r0'],
            'spsr': self.spsr,
            'spsr_source': SPSR_SOURCE,
            'cpacr': self.cpacr,
            'tpidruro': self.tpidruro,
            'tpidrurw': self.tpidrurw,
            'tpidr_source': TPIDR_SOURCE,
            'architecture': _plain(self.architecture),
            'architecture_sha256': self.architecture_sha256,
            'context_bytes': self.context_bytes,
            'context_sha256': self.context_sha256,
            'opaque_context_scope': 'same-object tamper detection only; not equivalence evidence',
            'pc_policy': PC_POLICY,
            'binding_scope': BINDING_SCOPE,
        }


def _architecture(staged, context):
    """Freeze the real owner_staged readback plus the staged context's own SPSR."""
    staged_arch = staged.get('owner_staged')
    if (not isinstance(staged_arch, dict) or set(staged_arch) != set(ARCHITECTURE_KEYS)
            or not isinstance(staged_arch.get('gpr'), dict)
            or set(staged_arch['gpr']) != set(GPR_KEYS)
            or not isinstance(staged_arch.get('d0_d15'), (list, tuple))
            or len(staged_arch['d0_d15']) != 16):
        return None
    for key in ('fpscr', 'fpexc', 'fpsid', 'cpacr', 'tpidruro', 'tpidrurw'):
        if type(staged_arch[key]) is not int:
            return None
    if any(type(value) is not int for value in staged_arch['gpr'].values()):
        return None
    try:
        spsr = context.reg_read(arm.UC_ARM_REG_SPSR)
        readback = (context.reg_read(arm.UC_ARM_REG_PC), context.reg_read(arm.UC_ARM_REG_R0),
                    context.reg_read(arm.UC_ARM_REG_SP))
    except Exception:  # noqa: BLE001 - an unreadable staged context cannot be sealed
        return None
    gpr = staged_arch['gpr']
    if readback != (gpr['pc'], gpr['r0'], gpr['sp']):
        return None
    architecture = deepcopy(staged_arch)
    architecture['spsr'] = spsr
    return architecture


def publish(kernel, uc, manager, thread, staged):
    """Register the binding at the fixed transfer publication point only.

    This runs while the model marks main ``Ready`` but before any recovery step
    moves ``current_id`` to the waiter, so the live scheduler pointer is not part
    of the binding evidence; a consumer must still validate the scheduler itself.
    """
    def no(reason):
        return {'ok': False, 'reason': reason}

    if (not isinstance(kernel, kernel_3ds.Kernel3DS) or not isinstance(uc, Uc)
            or not isinstance(manager, threading_3ds.ThreadManager)
            or not isinstance(thread, kernel_3ds.ThreadState)):
        return no('invalid_identity')
    if (kernel.thread_manager is not manager or not manager.owns(thread)
            or manager.threads.get(thread.thread_id) is not thread):
        return no('python_owner_mismatch')
    if not isinstance(staged, dict) or staged.get('ok') is not True:
        return no('invalid_stage')
    context = staged.get('owner_context')
    if not isinstance(context, UcContext) or context is not staged.get('owner_context'):
        return no('invalid_staged_context')
    if manager.contexts.get(thread.thread_id) is not context:
        return no('staged_context_not_published')
    if manager.status.get(thread.thread_id) != 'Ready':
        return no('thread_not_ready')
    if kernel.process_identity is None or type(kernel.process_identity.pid) is not int:
        return no('missing_process_identity')
    if (context is manager.creation_context_archives.get(thread.thread_id)
            or context is manager.creation_context_archives_by_child.get(thread.thread_id)):
        return no('creation_archive_is_not_staged')
    architecture = _architecture(staged, context)
    if architecture is None:
        return no('staged_architecture_unreadable')
    if architecture['tpidruro'] != thread.slot_base:
        return no('staged_tls_mismatch')
    store = _stores.get(manager)
    previous = None
    if store is not None:
        if store.generation >= MAX_PUBLICATIONS:
            return no('generation_exhausted')
        previous = (store.bindings.get(thread.thread_id), store.epochs.get(thread.thread_id),
                    store.generation)
    else:
        store = _stores[manager] = _Store()
    epoch = store.generation
    binding = _Binding(kernel, uc, manager, thread, context, architecture, epoch)
    store.bindings[thread.thread_id] = binding
    store.epochs[thread.thread_id] = epoch
    store.generation = epoch + 1
    checked = lookup(kernel, uc, manager, thread)
    if not checked.get('ok'):
        if previous is None:
            del _stores[manager]
        else:
            _restore_one(store, thread.thread_id, previous)
        return no('binding_self_check_failed')
    return {'ok': True, 'binding': binding, 'record': binding.as_record()}


def _restore_one(store, tid, previous):
    binding, epoch, generation = previous
    if binding is None:
        store.bindings.pop(tid, None)
        store.epochs.pop(tid, None)
    else:
        store.bindings[tid] = binding
        store.epochs[tid] = epoch
    store.generation = generation


def lookup(kernel, uc, manager, thread):
    """Read-only lookup; refuses missing, replaced, foreign, stale or archive contexts.

    ``current_id`` is deliberately not consulted: at the publication point the old
    owner can still be the current thread.  A caller that needs the live schedule
    (the WaitN block preparation) validates it separately.
    """
    def no(reason):
        return {'ok': False, 'reason': reason}

    if (not isinstance(kernel, kernel_3ds.Kernel3DS) or not isinstance(uc, Uc)
            or not isinstance(manager, threading_3ds.ThreadManager)):
        return no('invalid_identity')
    if not isinstance(thread, kernel_3ds.ThreadState) or not manager.owns(thread):
        return no('binding_thread_mismatch')
    store = _stores.get(manager)
    binding = None if store is None else store.bindings.get(thread.thread_id)
    if binding is None:
        return no('missing_ready_context_binding')
    if binding.kernel is not kernel or binding.manager is not manager:
        return no('binding_kernel_or_manager_mismatch')
    if binding.thread is not thread:
        return no('binding_thread_mismatch')
    if binding.uc is not uc:
        return no('binding_uc_mismatch')
    if store is None or store.epochs.get(thread.thread_id) != binding.epoch:
        return no('binding_epoch_stale')
    if manager.contexts.get(thread.thread_id) is not binding.context:
        return no('ready_context_replaced')
    if manager.status.get(thread.thread_id) != 'Ready':
        return no('ready_context_not_ready')
    if binding.slot_base != thread.slot_base or binding.slot_index != thread.slot_index:
        return no('ready_context_tls_mismatch')
    if kernel.process_identity is None or binding.pid != kernel.process_identity.pid:
        return no('ready_context_pid_mismatch')
    if (binding.context is manager.creation_context_archives.get(thread.thread_id)
            or binding.context is manager.creation_context_archives_by_child.get(thread.thread_id)):
        return no('ready_context_is_creation_archive')
    if binding.context_sha256 != hashlib.sha256(bytes(binding.context)).hexdigest():
        return no('ready_context_modified')
    return {'ok': True, 'binding': binding}


def consume(kernel, uc, manager, thread, binding, context):
    """Deactivate a sealed binding after its Ready context was really loaded.

    The caller must already have restored ``binding.context`` into this UC and
    verified the full architecture; this function only removes the binding from the
    store so it can never be used as an active ``Ready`` source again.  It is
    protected by the same ``checkpoint``/``rollback`` pair as the transaction.
    """
    def no(reason):
        return {'ok': False, 'reason': reason}

    if (not isinstance(kernel, kernel_3ds.Kernel3DS) or not isinstance(uc, Uc)
            or not isinstance(manager, threading_3ds.ThreadManager)
            or not isinstance(thread, kernel_3ds.ThreadState)
            or not isinstance(binding, _Binding) or not isinstance(context, UcContext)):
        return no('invalid_identity')
    store = _stores.get(manager)
    if store is None or store.bindings.get(thread.thread_id) is not binding:
        return no('missing_ready_context_binding')
    if (binding.kernel is not kernel or binding.manager is not manager
            or binding.thread is not thread or binding.uc is not uc):
        return no('binding_identity_mismatch')
    if store.epochs.get(thread.thread_id) != binding.epoch:
        return no('binding_epoch_stale')
    if context is not binding.context or manager.contexts.get(thread.thread_id) is not context:
        return no('ready_context_replaced')
    if kernel.process_identity is None or binding.pid != kernel.process_identity.pid:
        return no('ready_context_pid_mismatch')
    if binding.context_sha256 != hashlib.sha256(bytes(context)).hexdigest():
        return no('ready_context_modified')
    record = binding.as_record()
    del store.bindings[thread.thread_id]
    del store.epochs[thread.thread_id]
    return {'ok': True, 'consumed': True, 'record': record, 'epoch': binding.epoch,
            'status_after_consume': 'inactive',
            'lookup_after_consume': lookup(kernel, uc, manager, thread)['reason']}


def checkpoint(manager):
    """Capture the store identity/contents/counter before a model transaction."""
    store = _stores.get(manager)
    return {'manager': manager, 'store': store,
            'bindings': dict(store.bindings) if store is not None else {},
            'epochs': dict(store.epochs) if store is not None else {},
            'generation': store.generation if store is not None else 0,
            'existed': store is not None}


def rollback(state):
    """Restore the checkpointed store in place and attest it; never invent a binding."""
    manager, store = state['manager'], state['store']
    if store is None:
        _stores.pop(manager, None)
        return manager not in _stores
    if _stores.get(manager) is not store:
        return False
    store.bindings.clear()
    store.bindings.update(state['bindings'])
    store.epochs.clear()
    store.epochs.update(state['epochs'])
    store.generation = state['generation']
    return (store.bindings == state['bindings'] and store.epochs == state['epochs']
            and store.generation == state['generation'])


def _debug_store(manager):
    """Test-only view of the live container identity; not part of the evidence record."""
    return _stores.get(manager)
