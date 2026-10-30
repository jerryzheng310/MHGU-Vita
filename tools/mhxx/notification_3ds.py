"""Explicit PM-launch/sm34 compatibility metadata and service-owned semaphore.

No PM/SM CPU execution, grant-all/FSREG patch, numeric SM PID, application
semaphore allocation, notification delivery, waits or public semaphore SVC.
"""
from __future__ import annotations

SOURCE_RECORDS = {'L_srv.c': {'sha256': 'e6737358b405cc86da91a9071bd009b30f2dda5e86e9cd833cde450c70ffdd4e',
             'path': '/tmp/srv2/L_srv.c',
             'lines': '33-40'},
 'L_notifications.c': {'sha256': '709ef3a073787b11b206dfbf78a5dddf3f1b5c1ee2f350965d2837d87c530f1a',
                       'path': '/tmp/srv2/L_notifications.c',
                       'lines': '50-66'},
 'L_processes.c': {'sha256': '840ca369552dd053d6976f3086939b6cedf1860dabdd600caf3ece8d79723da5',
                   'path': '/tmp/srv2/L_processes.c',
                   'lines': '25-46'},
 'L_processes.h': {'sha256': 'd2edef17aa29b1935761cfd34eb9ae199487fe347e84beab1389ed8f03e592ad',
                   'path': '/tmp/srv2/L_processes.h',
                   'lines': '14-32'},
 'L_list.c': {'sha256': 'dd2338dc44456668a1718c4ca10fd40b642048e72bdcec3c778d0a363aaef226',
              'path': '/tmp/srv2/L_list.c',
              'lines': '89-101'},
 'PM_launch.c': {'sha256': '50a7965586378bf963e81857098a94cc1c5c3d742de22a7f4210e96d0faea652',
                 'path': '/tmp/srv2/PM_launch.c',
                 'lines': '73-81,273,487'},
 'L_srv_pm.c': {'sha256': '699497bbb97762da0eda8119232c57085b9c39ec92207233f7674fff9c97d7c0',
                'path': '/tmp/srv2/L_srv_pm.c',
                'lines': '48-52'},
 'L_common.h': {'sha256': '34afd4fb9e1b04e36adb26d4940827976c91e93070095dc4a6cd3a5f89e08862',
                'path': '/tmp/srv2/L_common.h',
                'lines': '14-16'},
 'lct_ipc.h': {'sha256': '2dbf65651bef591b4fd35d41a8859793a6870f7d3fc264a25d274ea24e4e6d36',
               'path': '/tmp/srv2/lct_ipc.h',
               'lines': 'SharedHandles and MoveHandles descriptors'},
 'lct_srv.c': {'sha256': '1dc6b94b9b1065e0b085b65bc201c8a235abf3b46c9fc0d6695f06f1ede96b5e',
               'path': '/tmp/srv2/lct_srv.c',
               'lines': 'SRV_EnableNotification'},
 'U_srvpm.c': {'sha256': '2ee5b5d1ac87d4dae5d5d4c477d164fe02778b26a8fecaa630833149986cd6e7',
               'path': '/tmp/srv2/U_srvpm.c',
               'lines': '82-93'}}

ACL_OFFSET = 0x250
ACL_BYTES = 34 * 8
LAUNCH_POLICY = 'host-launch-sm34'
ENABLE_HEADER = 0x20000
REPLY_HEADER = 0x20042
SHARED_HANDLE_DESCRIPTOR = 0  # libctru IPC_Desc_SharedHandles(1), not Move0x10


def parse_acl(raw: bytes | None, policy: str | None) -> dict:
    if policy != LAUNCH_POLICY:
        raise ValueError('explicit host-launch-sm34 policy required; firmware version unknown')
    if raw is None or len(raw) != ACL_BYTES:
        raise ValueError('requires complete real exheader ACL250..360 (34 eight-byte slots)')
    slots = [raw[i:i + 8] for i in range(0, ACL_BYTES, 8)]
    count = next((i for i, slot in enumerate(slots) if slot == bytes(8)), 34)
    return {'offset': ACL_OFFSET, 'maximum_slots': 34, 'raw_hex': raw.hex(),
            'raw_slots_hex': [s.hex() for s in slots], 'prefix_count': count,
            'registered_bytes': count * 8, 'registered_raw_hex': raw[:count * 8].hex(),
            'names': [s.rstrip(b'\0').decode('ascii', errors='backslashreplace') for s in slots[:count]],
            'zero_sentinel_slot': count if count < 34 else None,
            'policy': policy, 'firmware_version': None,
            'rule': 'PM launch.c:73-81 first all-zero u64 sentinel, at most34; no ASCII scanning',
            'permissions': 'original raw ACL retained; no grant-all and no ACL-external service implemented'}


class NotificationSemaphore:
    def __init__(self):
        self.object_id = 1  # service-local object identity, NOT a PID/guest handle
        self.count = 0
        self.maximum_count = 16
        self.service_owned = True
        self.guest_refs = 0

    def as_record(self):
        return {'type': 'NotificationSemaphoreBacking', 'object_id': self.object_id,
                'count': self.count, 'maximum_count': self.maximum_count,
                'signalled': self.count > 0, 'service_owned': self.service_owned,
                'owner_role': 'SM host backend ProcessData', 'owner_pid': None,
                'guest_refs': self.guest_refs, 'app_semaphore_object_charge': 0,
                'note': 'service-owned existing object, shared refs only; max16 tokens is not App object quota8'}


class SemaphoreRef:
    def __init__(self, backing: NotificationSemaphore, pc: int, count: int):
        self.type = 'SemaphoreRef'
        self.handle = 0
        self.backing: NotificationSemaphore | None = backing
        self.create_pc = pc
        self.create_insn_count = count
        self.closed = False

    def close(self):
        backing = self.backing
        assert not self.closed and backing is not None and backing.service_owned and backing.guest_refs > 0
        backing.guest_refs -= 1
        self.backing = None
        self.closed = True

    def as_record(self):
        return {'type': self.type, 'handle': self.handle, 'closed': self.closed,
                'create_pc': self.create_pc, 'create_insn_count': self.create_insn_count,
                'backing': self.backing.as_record() if self.backing is not None else None,
                'translation': 'shared/copy handle; service owner survives guest close'}


class ProcessData:
    def __init__(self, pid: int, acl: dict):
        self.pid = pid
        self.acl = acl
        self.semaphore = NotificationSemaphore()
        self.notification_enabled = False
        self.queue: tuple = ()
        self.received_index = 0
        self.pending_index = 0
        self.subscribed: tuple = ()

    def as_record(self):
        return {'pid': self.pid, 'acl': self.acl, 'notification_enabled': self.notification_enabled,
                'queue': list(self.queue), 'queue_count': len(self.queue),
                'received_index': self.received_index, 'pending_index': self.pending_index,
                'subscribed': list(self.subscribed), 'subscribed_count': len(self.subscribed),
                'notification_semaphore': self.semaphore.as_record()}


class ProcessRegistry:
    def __init__(self, policy: str):
        if policy != LAUNCH_POLICY:
            raise ValueError('unsupported PM-launch policy; no firmware inference')
        self.policy = policy
        self.records: dict[int, ProcessData] = {}
        self.launch_record: dict | None = None

    def register_launch(self, pid: int, raw_acl: bytes | None):
        if pid in self.records or not 0 < pid < 0xFFFFFFFF:
            raise ValueError('duplicate or invalid PM registration PID')
        acl = parse_acl(raw_acl, self.policy)
        record = ProcessData(pid, acl)
        self.records[pid] = record
        self.launch_record = record.as_record()
        return record

    def as_record(self):
        return {'policy': self.policy, 'firmware_version': None, 'source_records': SOURCE_RECORDS,
                'registration_phase': 'Kernel construction before guest thread allocation/first CPU instruction',
                'registration_kind': 'PM-launch compatibility metadata, NOT srv RegisterClient or executed PM IPC',
                'source': 'PM_launch.c:73-81 before svcRun:273/487; L_processes.c:25-35; L_list.c:89-101',
                'list_initialization': 'allocateNode false means insertion position; memset zeroes ProcessData except list header',
                'launch_snapshot': self.launch_record,
                'records': [r.as_record() for r in self.records.values()],
                'limits': 'no section0 privilege fallback, numeric SM PID, FSREG grant-all, service access or notification delivery'}


class EnablePlan:
    def __init__(self, record: ProcessData, address: int):
        self.record = record
        self.address = address
        self.committed = False

    def reply_words(self, guest_handle: int):
        return (REPLY_HEADER, 0, SHARED_HANDLE_DESCRIPTOR, guest_handle)
