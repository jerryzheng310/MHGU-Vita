"""Read-only preparation for a narrow three-event WaitSynchronizationN.

This is not an SVC implementation: the caller must revalidate the entire plan
and thread ownership immediately before committing an atomic CPU/model change.
No blocking, timeout handling, event acquisition, or guest write occurs here.
"""
import struct
from dataclasses import dataclass

import apt_init_3ds
import event_3ds
import kernel_3ds
import wait_n_diagnostic
from unicorn import arm_const as arm
from unicorn.unicorn import UcError


@dataclass(frozen=True)
class WaitNPlan:
    address: int
    handles: tuple[int, int, int]
    refs: tuple
    backings: tuple
    signaled: tuple[bool, bool, bool]
    winner: int


def prepare(runner, uc):
    """Return a provisional plan, or fail closed without modifying state."""
    def no(reason):
        return {'ok': False, 'reason': reason}

    kernel = runner.kernel
    if (not isinstance(kernel, kernel_3ds.Kernel3DS) or kernel.handles is None
            or kernel.process_identity is None or kernel.event_registry is None):
        return no('missing_kernel_ownership')
    entry = kernel.service_registry.get('APT:A')
    backend = entry.transport.server_backend if entry is not None else None
    if (not isinstance(backend, kernel_3ds.APTServerService)
            or not isinstance(backend.application, apt_init_3ds.ApplicationFirst)):
        return no('missing_apt_application')
    slot = backend.application
    try:
        low, address, count, wait_all, high = (uc.reg_read(reg) for reg in (
            arm.UC_ARM_REG_R0, arm.UC_ARM_REG_R1, arm.UC_ARM_REG_R2,
            arm.UC_ARM_REG_R3, arm.UC_ARM_REG_R4))
    except UcError:
        return no('register_read_failed')
    if count != 3 or wait_all != 0 or low != 0xFFFFFFFF or high != 0xFFFFFFFF:
        return no('unsupported_wait_arguments')
    data = wait_n_diagnostic.guarded_read(runner, uc, address, 12)
    if not data['ok']:
        return no(data['reason'])
    handles = struct.unpack('<III', bytes.fromhex(data['raw_hex']))
    refs, backings = [], []
    for handle in handles:
        ref = kernel.handles.lookup(handle)
        if ref is None or ref.handle != handle:
            return no('invalid_handle')
        backing = getattr(ref, 'backing', None)
        if isinstance(ref, apt_init_3ds.ServiceEventRef) and ref.type == 'ServiceEventRef':
            if (ref.owner_pid != kernel.process_identity.pid
                    or not isinstance(backing, apt_init_3ds.ServiceEventBacking)
                    or not (backing is slot.notification_event or backing is slot.parameter_event)
                    or backing.service_owned is not True):
                return no('foreign_service_event')
        elif isinstance(ref, event_3ds.EventRef) and ref.type == 'ApplicationEventRef':
            registry = kernel.event_registry
            if (not isinstance(backing, event_3ds.ApplicationEventBacking)
                    or backing.registry is not registry
                    or registry.live.get(backing.object_id) is not backing
                    or backing.reset_type != 'OneShot'):
                return no('foreign_application_event')
        else:
            return no('unsupported_handle_type')
        if (ref.closed is not False or backing.destroyed is not False
                or type(backing.guest_refs) is not int or backing.guest_refs <= 0
                or type(backing.signaled) is not bool):
            return no('invalid_event_state')
        if any(backing is prior for prior in backings):
            return no('duplicate_event')
        refs.append(ref)
        backings.append(backing)
    signaled = tuple(backing.signaled for backing in backings)
    if sum(signaled) != 1:
        return no('unsupported_ready_count')
    return {'ok': True, 'plan': WaitNPlan(address, handles, tuple(refs), tuple(backings),
                                          signaled, signaled.index(True))}
