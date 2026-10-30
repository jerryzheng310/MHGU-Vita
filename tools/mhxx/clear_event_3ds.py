"""Read-only, fail-closed preparation for the narrow ClearEvent subset.

This does not execute the SVC; callers must revalidate before any commit.
"""
from dataclasses import dataclass

from unicorn import arm_const as arm
from unicorn.unicorn import UcError

import apt_init_3ds
import event_3ds
import event_wait_retention
import kernel_3ds


@dataclass(frozen=True)
class ClearEventPlan:
    handle: int
    ref: object
    backing: object
    signaled: bool
    table: object


def prepare(runner, uc):
    """Resolve only a live event actually owned by this kernel's namespace."""
    def no(reason):
        return {'ok': False, 'reason': reason}

    kernel = runner.kernel
    if (not isinstance(kernel, kernel_3ds.Kernel3DS)
            or not isinstance(kernel.handles, kernel_3ds.HandleTable)
            or kernel.process_identity is None or kernel.event_registry is None):
        return no('missing_kernel_ownership')
    try:
        handle = uc.reg_read(arm.UC_ARM_REG_R0)
        ref = kernel.handles.lookup(handle)
        if ref is None or ref.handle != handle or ref.closed is not False:
            return no('invalid_handle')
        backing = getattr(ref, 'backing', None)
        if isinstance(ref, apt_init_3ds.ServiceEventRef) and ref.type == 'ServiceEventRef':
            entry = kernel.service_registry.get('APT:A')
            backend = entry.transport.server_backend if entry is not None else None
            if (not isinstance(backend, kernel_3ds.APTServerService)
                    or not isinstance(backend.application, apt_init_3ds.ApplicationFirst)
                    or ref.owner_pid != kernel.process_identity.pid
                    or not isinstance(backing, apt_init_3ds.ServiceEventBacking)
                    or not (backing is backend.application.notification_event
                            or backing is backend.application.parameter_event)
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
        if (backing.destroyed is not False or type(backing.guest_refs) is not int
                or backing.guest_refs <= 0 or type(backing.signaled) is not bool):
            return no('invalid_event_state')
        if event_wait_retention.retained(backing):
            return no('active_group_wait_retains_backing')
        return {'ok': True, 'plan': ClearEventPlan(handle, ref, backing,
                                                   backing.signaled, kernel.handles)}
    except (UcError, AttributeError, TypeError):
        return no('preflight_error')
