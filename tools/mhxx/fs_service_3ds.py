"""Typed ``fs:USER`` (filesystem) SM service: registration + session lifecycle ONLY.

Scope of this module is one SM service registration, the real ClientPort /
ServerSession pair behind it, and the REPLACEABLE interfaces a later round would
fill in.  This round implements NO FS business command: every request that
reaches the typed backend (``kernel.command_id`` ``0x0..0xFFFF``) is refused
fail-closed by :class:`FailClosedFsUserHandler` with reason
``fs_user_command_unimplemented``, no reply is written, no ``Result`` code is
invented and no filesystem state (initialize flag, SDK version, archive list,
RomFS mount, file handle, byte of I/O) is created or advanced.

What is KNOWN and therefore modeled (pinned, read-only sources):

  azahar ``01623d2fb707317410225c0eced82e3e0c84edc1``
    ``src/core/hle/service/fs/fs_user.cpp:1799-1800``
        ``FS_USER::FS_USER(Core::System& system)
              : ServiceFramework("fs:USER", 30), system(system), ...``
        -> the service name ``"fs:USER"`` and the explicit session limit 30.
           This 30 is the PORT capacity of the emulator's client port, NOT an
           application quota and NOT a claim about how many sessions this guest
           opens.

What is UNKNOWN and therefore never invented here:

  * the FS command ids/labels of the pinned handler table (they are NOT
    transcribed from memory: ``SOURCE_COMMAND_IDS``/``KNOWN_COMMAND_LABELS``
    stay empty),
  * ``FS_USER`` internal state (initialized flag, archive list, SDK version,
    RomFS mount, current archive/file handles),
  * any guest-visible ``Result`` code for an FS command,
  * any real filesystem/asset path: this round performs no file I/O at all.

The interfaces below are the future backend points.  They are declared with
exact signatures and OWNERSHIP (the ONE shared backend object constructed once at
kernel construction owns them), but they are deliberately unimplemented:
``FilesystemSessionBackend`` never maps a host path and never opens RomFS.
"""
from __future__ import annotations

from typing import TYPE_CHECKING, Any

import apt_mutex_reacquire_record as record_bound
import srv_ipc

if TYPE_CHECKING:
    from kernel_3ds import ClientSession, ServerSession

SERVICE_NAME = 'fs:USER'
#: Stored SM service name: 7 significant bytes plus one zero byte (the
#: ``names_equal`` rule reads ``stored[length] == 0`` for length 7).
STORED_NAME = b'fs:USER\0'
MAX_SESSIONS = 30
MAX_SESSIONS_SOURCE = ('azahar fs_user.cpp:1799-1800 '
                       'ServiceFramework("fs:USER", 30) - the 30 is the explicit '
                       'client-port session capacity of that source, not an '
                       'application quota and not an observed MHGU session count')
#: The name bytes of the real request this round's stop scene used: ``fs:USER``
#: followed by one *ignored* tail byte (declared length 7, flags 0).
REQUEST_NAME_LENGTH = 7
REQUEST_FLAGS = 0

SOURCES = (
    'azahar 01623d2fb707317410225c0eced82e3e0c84edc1 '
    'src/core/hle/service/fs/fs_user.cpp:1799-1800 '
    'FS_USER::FS_USER(Core::System&) : ServiceFramework("fs:USER", 30)',
    'azahar src/core/hle/service/service/service.cpp:135-139 '
    'InstallAsService -> RegisterService(port, name, max_sessions) + '
    'SetHleHandler(shared_from_this())  (one shared backend instance)',
    'azahar src/core/hle/kernel/client_port.cpp:29-33 active_sessions < '
    'max_sessions (ResultMaxConnectionsReached) and :48-51 ConnectionClosed() '
    '--active_sessions  (the capacity/would-block rule modeled here)',
    'azahar src/core/hle/service/fs/fs_user.cpp command handler table '
    '(ids deliberately NOT transcribed; not implemented here)',
    'libctru fsInit/fsExit client wording is NOT used as a claim: this round '
    'executes no fsInit and no guest fs:USER command',
)

REGISTRATION = {
    'kind': ('SM service registry entry answered by srv: command 5 '
             'GetServiceHandle; NOT a public kernel.named_ports entry, so '
             'svcConnectToPort cannot reach it and no ACL/session check of the '
             'srv route is bypassed'),
    'installed_by': ('explicit host/source policy --service-handles '
                     'apt-a-and-ndm-u-and-fs-user at kernel construction, before '
                     'any guest CPU instruction'),
    'emulator_install_site': ('azahar fs_user.cpp:1799-1800 constructor plus the '
                              'ONE InstallAsService site (service.cpp:135-139); '
                              'no guest RegisterService SVC runs in this round'),
    'backend_instances': 1,
    'backend_sharing': ('the single typed backend object is inherited by every '
                        'session (client_port.cpp:33); it is never rebuilt per '
                        'client'),
    'guest_srv_register_service_call': False,
    'hardware_availability_claimed': False,
    'sdk_version': None,
    'sdk_version_provenance': ('unknown/unsupported: no GetSdkVersion command is '
                              'answered and no value is seeded'),
    'max_sessions_source': MAX_SESSIONS_SOURCE,
    'module_id': None,
    'module_id_provenance': 'not claimed by this round (no fs module id is invented)',
}

#: The guest FS state is NOT modeled.  Every entry is an explicit unknown /
#: unsupported marker -- never ``False`` or ``0`` pretending to be observed.
SESSION_STATE = {
    'initialized': None,
    'initialized_provenance': ('unsupported in this round: no fs:USER Initialize '
                              'command is answered, so the guest FS state stays '
                              'unknown; None is not rewritten to False'),
    'archives': None,
    'romfs_mounted': None,
    'sdk_version': None,
    'file_io': None,
    'host_filesystem_mapped': False,
    'host_asset_paths_mapped': False,
}

BUSINESS_RPC = {
    'implemented_command_ids': [],
    'source_documented_command_ids': [],
    'source_command_ids_provenance': ('deliberately not transcribed: the pinned '
                                      'fs_user.cpp handler table is not copied '
                                      'from memory, so the ids stay unknown'),
    'refusal_reason': 'fs_user_command_unimplemented',
    'reply_sent_on_refusal': False,
    'result_code_fabricated': False,
    'policy': ('every command id 0x0..0xFFFF is refused before any state change; '
               'the handler seam may only RECORD that a request was received'),
}


class FsUserSessionRef:
    """The typed lifecycle handle the shared ``fs:USER`` backend hands out.

    One object per live ClientSession/ServerSession pair, created by the backend
    when the port hands it the server side and dropped when the client closes.
    It is intentionally NOT a copy of the ``ndm:u`` backend's field set: it has
    no daemon mask/status/interval and no NDM counters, only the FS session
    identity plus explicit unknown-state markers.
    """

    type = 'FsUserSessionRef'

    def __init__(self, server_session: ServerSession, port_name: str = SERVICE_NAME):
        self.server_session = server_session
        self.session_id = server_session.session_id
        self.port_name = port_name
        self.service_name = SERVICE_NAME
        # A fresh session has NOT been bound to a client by RegisterClient; the
        # server-side value is the real unbound PID (0xFFFFFFFF, Luma main.c:168).
        self.bound_pid = server_session.bound_pid
        # ClientSlot.program_id (azahar fs_user.h:45, ServiceFramework<FS_USER,
        # ClientSlot> at fs_user.h:57) is NOT bound by a GetServiceHandle: no
        # guest handle, PID or FSInitialize may supply it, so it stays unknown.
        self.program_id: int | None = None
        self.initialized: bool | None = None
        self.archives: list | None = None
        self.sdk_version: str | None = None

    @property
    def client_session(self) -> ClientSession | None:
        return self.server_session.client_session

    @property
    def handle(self) -> int:
        client = self.server_session.client_session
        return client.handle if client is not None else 0

    def as_record(self) -> dict:
        client = self.server_session.client_session
        return {
            'type': self.type,
            'service_name': self.service_name,
            'port_name': self.port_name,
            'server_session_id': self.session_id,
            'client_session_id': client.session_id if client is not None else None,
            'client_handle': self.handle,
            'bound_pid': hex(self.server_session.bound_pid),
            'bound': self.server_session.bound,
            'program_id': self.program_id,
            'initialized': self.initialized,
            'archives': self.archives,
            'sdk_version': self.sdk_version,
            'server_closed': bool(self.server_session.closed),
            'client_closed': bool(client.closed) if client is not None else None,
            'note': ('typed lifecycle reference only: no archive, RomFS mount, file '
                     'handle, byte of I/O or knownness flag is created by it'),
        }


class FilesystemSessionBackend:
    """The future FS backend seam (one object, owned by the shared backend).

    Declared now so the registration/lifecycle round has a stable injection
    point; NOTHING here is implemented this round.  Every method refuses with
    ``fs_user_backend_unimplemented`` and every record field is an explicit
    ``unsupported`` marker.  A future round implements Initialize / read-only
    archive / RomFS behind these signatures without changing the SM registry,
    the port capacity or the session lifecycle.
    """

    type = 'FilesystemSessionBackend'
    operations = ('initialize', 'open_readonly_archive', 'open_romfs')

    def initialize(self, ref: FsUserSessionRef, *args, **kwargs) -> dict:
        return self._unsupported('initialize', ref)

    def open_readonly_archive(self, ref: FsUserSessionRef, *args, **kwargs) -> dict:
        return self._unsupported('open_readonly_archive', ref)

    def open_romfs(self, ref: FsUserSessionRef, *args, **kwargs) -> dict:
        return self._unsupported('open_romfs', ref)

    def _unsupported(self, operation: str, ref: FsUserSessionRef | None) -> dict:
        return {'ok': False, 'reason': 'fs_user_backend_unimplemented',
                'operation': operation, 'session_id': getattr(ref, 'session_id', None),
                'implemented': False, 'host_filesystem_touched': False,
                'guest_state_changed': False, 'result_code_fabricated': False}

    def as_record(self) -> dict:
        return {'type': self.type, 'implemented_operations': [],
                'operations': list(self.operations),
                'host_filesystem_mapped': False, 'romfs_mounted': False,
                'note': ('future read-only archive/RomFS backend point; this round '
                         'maps no host path and performs no file I/O')}


class FsUserCommandHandler:
    """The replaceable FS business-RPC seam of the shared ``fs:USER`` backend.

    Exact contract (the kernel/code-boot path only calls these):

      ``commands_implemented: tuple[int, ...]``
          The command ids this handler can actually answer.  Empty means every
          command is refused; the generic srv fail-closed boundary is never
          bypassed.
      ``command_labels: tuple[tuple[int, str], ...]``
          Optional human labels for the ids above; never guessed from ids.
      ``prepare(snapshot) -> dict``
          READ-ONLY.  Must not write guest memory, allocate a handle, create a
          session or mutate backend state.  ``{'ok': True, ...}`` would be a plan
          a future round commits outside ``emu_start``; ``{'ok': False, 'reason':
          ...}`` is the fail-closed refusal.  A successful ``ok`` plan is NOT
          implemented by this round's default handler.
      ``as_record() -> dict``
          Data-only description of the handler for the report.

    Ownership: exactly ONE handler object is constructed by the kernel and owned
    by the ONE shared ``FsUserBackend``; sessions never rebuild it.
    """

    type = 'FsUserCommandHandler'
    service_name = SERVICE_NAME
    commands_implemented: tuple[int, ...] = ()
    command_labels: tuple[tuple[int, str], ...] = ()

    def prepare(self, snapshot: srv_ipc.RequestSnapshot | None) -> dict:
        raise NotImplementedError

    def as_record(self) -> dict:
        raise NotImplementedError


class FailClosedFsUserHandler(FsUserCommandHandler):
    """Default handler: refuse EVERY ``fs:USER`` command before any state change.

    The refusal is the value the caller records; no reply header, no ``Result``
    word and no guest byte are produced, and the received-request counter of the
    shared backend is the ONLY effect.
    """

    type = 'FailClosedFsUserHandler'
    commands_implemented = ()
    command_labels = ()

    def prepare(self, snapshot: srv_ipc.RequestSnapshot | None) -> dict:
        command = None
        if (snapshot is not None and snapshot.header.known
                and type(snapshot.header.value) is int):
            command = snapshot.header.value >> 16
        return {'ok': False, 'reason': 'fs_user_command_unimplemented',
                'detail': ('fs:USER business RPC is not modeled: registration + session '
                           'lifecycle only; no reply, Result code, initialized flag, '
                           'archive, RomFS mount or file I/O is fabricated'),
                'command_id': command, 'reply_sent': False,
                'result_code_fabricated': False, 'initialized': None,
                'guest_state_changed': False}

    def as_record(self) -> dict:
        return {'type': self.type, 'service_name': self.service_name,
                'commands_implemented': [], 'known_command_labels': {},
                'policy': ('refuses every fs:USER command before any state change; '
                           'no reply/Result/guest byte at all'),
                'session_state': dict(SESSION_STATE),
                'filesystem_backend': {'type': '_filesystem_session_backend_not_injected',
                                       'implemented_operations': []}}


def handler_for(handler: FsUserCommandHandler | None = None) -> FsUserCommandHandler:
    """The injected handler or the fail-closed default; never None."""
    return handler if handler is not None else FailClosedFsUserHandler()


# ---------------------------------------------------------------------------
# Client-registration seam: `InitializeWithSdkVersion` (command 0x861)
# ---------------------------------------------------------------------------
#
# Pinned source (azahar 01623d2fb707317410225c0eced82e3e0c84edc1):
#   src/core/hle/service/fs/fs_user.cpp:1092-1104
#       void FS_USER::InitializeWithSdkVersion(Interface* self) {
#           u32 version = rp.Pop<u32>();
#           u32 pid = rp.PopPID();
#           auto session_data = GetSessionData(ctx.Session());
#           session_data->program_id =
#               system.Kernel().GetProcessById(pid)->codeset->program_id;
#           LOG_WARNING(Service_FS, "called, stubbed: version={}", version);
#           rb.Push(ResultSuccess);
#       }
#   src/core/hle/service/fs/fs_user.h:39-55 ClientSlot has ONLY a u64
#       program_id (default 0); there is NO sdk_version/initialized member.
#   src/core/hle/kernel/hle_ipc.cpp:203-205 the kernel replaces the CallingPid
#       descriptor word with `src_process.process_id` in the SERVER-side buffer
#       (never in the client TLS); ipc_helpers.h:445-448 PopPID asserts the
#       descriptor and pops that kernel-written PID.
#
# Therefore the version word is only LOGGED in the pinned source: it is NOT
# persisted anywhere.  This module records the exact observed request value as
# evidence/log data and never stores it as a model `sdk_version` field.
INITIALIZE_WITH_SDK_VERSION = 0x861
#: `rp.Pop<u32>()` is the ONE normal parameter; `rp.PopPID()` is `0x20`
#: (IPC_Desc_CurProcessId) with its single CallingPid word -> 1 normal / 2
#: translate words, declared span 4 + 4 + 8 = 16 bytes.
INIT_SDK_REQUEST_HEADER = 0x08610042
#: `rb.Push(ResultSuccess)` = header (1 normal / 0 translate) + Result 0 = 8B.
INIT_SDK_REPLY_WIRE_WORDS = (0x08610040, 0x00000000)
INIT_SDK_REPLY_BYTES = 8
#: The version the ACTUAL stop scene carried (observed request value only).
INIT_SDK_VERSION_OBSERVED = 0x0B0500C8
#: IPC_Desc_CurProcessId: bit 5 marks the CallingPid replacement, count 0.
INIT_CALLING_PID_DESCRIPTOR = 0x20
INIT_SDK_DECLARED_SPAN = 16
INIT_SDK_RAW_PAYLOAD_OBSERVED = 0x15
INIT_SDK_SOURCE = (
    'azahar 01623d2fb707317410225c0eced82e3e0c84edc1 '
    'src/core/hle/service/fs/fs_user.cpp:1092-1104 (Pop<u32> version, PopPID, '
    'slot->program_id = GetProcessById(pid)->codeset->program_id, '
    'LOG_WARNING STUBBED, MakeBuilder(1,0) Push(ResultSuccess)); '
    'fs_user.h:39-55 ClientSlot{program_id u64} only; hle_ipc.cpp:203-205 '
    'kernel-side CallingPid replacement; ipc_helpers.h:445-448 PopPID')
REGISTRATION_SOURCE = (
    'azahar fs_user.cpp:1092-1104: the ONLY persisted change is '
    'ClientSlot.program_id (u64); the SDK version word is logged and dropped; '
    'no initialized flag/archive/RomFS/file I/O exists in that handler. The '
    'program id comes from the kernel ProcessState parsed from the REAL '
    'exheader, never from the guest payload and never from the synthetic PID.')

#: Explicit default-off policy values of ``--fs-user-init``.
FS_INIT_POLICIES = ('none', 'sdk-version-current-caller')
FS_INIT_POLICY_SDK_CALLER = 'sdk-version-current-caller'


def validate_initialize_with_sdk_version(snapshot) -> dict:
    """Validate the EXACT 0x861 request; unknown shapes get a precise refusal.

    Accepted (whole-word matches, never a masked subset):
      header ``0x08610042`` (command 0x861, 1 normal, 2 translate),
      normal word 0 == ``0x0B0500C8`` (Pop<u32> version, the observed value),
      translate word 0 == ``0x20`` (IPC_Desc_CurProcessId),
      translate word 1 == any fully guest-written u32 (the kernel-replaced
      CallingPid placeholder; its value is RECORDED and otherwise ignored),
      every one of the 16 declared bytes guest-written.

    Command 0x801 (plain Initialize), any other SDK value, any other descriptor,
    extra declared words and unknown bytes are refused here.
    """
    def refuse(reason: str, detail: str, **extra) -> dict:
        return {'ok': False, 'reason': reason, 'detail': detail,
                'command_id': INITIALIZE_WITH_SDK_VERSION, 'reply_sent': False,
                'result_code_fabricated': False, 'guest_state_changed': False,
                **extra}

    if snapshot is None:
        return refuse('fs_user_registration_missing_request',
                      'no validated command-buffer snapshot exists, so no 0x861 '
                      'request is interpreted and no reply is produced')
    header = snapshot.header
    if not (isinstance(header.known, bool) and header.known
            and type(header.value) is int):
        return refuse('fs_user_registration_request_not_fully_guest_known',
                      'the 4-byte command header is not fully guest-written; it is '
                      'reported unknown and never treated as a zero 0x861 header')
    if header.value != INIT_SDK_REQUEST_HEADER:
        return refuse('fs_user_registration_header_unsupported',
                      'only the exact 16-byte 0x08610042 request is accepted; command '
                      '0x801 and every other header/parameter count is unsupported',
                      header=hex(header.value))
    normal, translate = snapshot.normal_words, snapshot.translate_words
    if len(normal) != 1 or len(translate) != 2:
        return refuse('fs_user_registration_parameter_count_unsupported',
                      'the 0x861 request declares exactly 1 normal and 2 translate '
                      'words; any other count is refused',
                      normal_words=len(normal), translate_words=len(translate))
    if not all(w.known and type(w.value) is int for w in normal + translate):
        return refuse('fs_user_registration_request_not_fully_guest_known',
                      'not every declared request byte was written by the original '
                      'guest; an unknown word is never treated as zero')
    sdk_version = normal[0].value
    if sdk_version != INIT_SDK_VERSION_OBSERVED:
        return refuse('fs_user_registration_sdk_version_unsupported',
                      'only the pinned observed SDK version 0x0B0500C8 is accepted; '
                      'no version meaning is decoded and no other value is handled',
                      sdk_version=hex(sdk_version))
    descriptor = translate[0].value
    if descriptor != INIT_CALLING_PID_DESCRIPTOR:
        return refuse('fs_user_registration_descriptor_unsupported',
                      'only the exact IPC_Desc_CurProcessId word 0x20 is accepted; '
                      'other descriptors are not translated',
                      descriptor=hex(descriptor))
    raw_payload = translate[1].value
    return {'ok': True, 'reason': None, 'command_id': INITIALIZE_WITH_SDK_VERSION,
            'header': header.value, 'sdk_version': sdk_version,
            'descriptor': descriptor, 'raw_payload': raw_payload,
            'declared_span_bytes': INIT_SDK_DECLARED_SPAN,
            'address': snapshot.command_buffer,
            'words': (header.value, sdk_version, descriptor, raw_payload),
            'raw_payload_is_a_caller_pid_placeholder': True,
            'sdk_version_persisted': False, 'reply_sent': False,
            'result_code_fabricated': False, 'guest_state_changed': False,
            'source': INIT_SDK_SOURCE}


class CallerProgramResolver:
    """Read-only trusted-caller resolver of the registration seam.

    ``resolve(context)`` receives the kernel's own sealed
    :class:`kernel_3ds.TrustedCallContext` (the caller PID and the program id are
    re-read from the LIVE kernel ProcessIdentity / ProcessState, never from the
    guest payload) and returns ``{'ok': True, 'pid': int, 'program_id': int, ...}``
    or a bounded refusal.  The default implementation refuses: nothing is
    resolved without an explicit profile/backend.
    """

    type = 'CallerProgramResolver'

    def resolve(self, context) -> dict:
        raise NotImplementedError

    def snapshot(self) -> object:
        return None

    def restore(self, snapshot) -> bool | None:
        return None

    def as_record(self) -> dict:
        raise NotImplementedError


class FsClientRegistrationBackend:
    """Replaceable per-session client-registration seam (default: fail closed).

    ``prepare(plan)`` is READ-ONLY (called inside the SVC hook): it may only say
    whether the typed plan is acceptable.  ``resolve(plan)`` runs OUTSIDE
    ``emu_start`` inside the one guarded transaction and returns the trusted
    caller PID / program id.  The transaction itself owns the one visible write
    (the per-session ``program_id``), the 8-byte reply and the counters, so a
    replacement keeps the same standard record while its private state stays
    opaque (``snapshot``/``restore``/``same_state``).
    """

    type = 'FsClientRegistrationBackend'
    supported_commands: tuple[int, ...] = ()
    #: Ownership of the resolver's private state.  The TOP provider's opaque
    #: snapshot is the ONE snapshot that restores its own resolver, so the
    #: deferred transaction calls ``restore`` exactly ONCE on the provider and
    #: never a second time on the resolver (a double restore of the same
    #: resolver transaction would be a real bug).  A replacement that does NOT
    #: own its resolver declares ``owns_resolver_snapshot = False``; it is then
    #: snapshotted and restored separately, still exactly once.
    owns_resolver_snapshot: bool = True

    def supports(self, command_id) -> bool:
        return type(command_id) is int and command_id in self.supported_commands

    def prepare(self, plan) -> dict:
        return {'ok': False, 'reason': 'fs_user_registration_unimplemented',
                'detail': ('this registration backend implements no fs:USER client '
                           'registration'), 'internal_error': False}

    def resolve(self, plan) -> dict:
        return {'ok': False, 'reason': 'fs_user_registration_unimplemented',
                'detail': 'this registration backend resolves no caller'}

    def record_completion(self) -> None:
        return None

    def snapshot(self) -> object:
        return None

    def restore(self, snapshot) -> bool | None:
        return None

    def same_state(self, before, after) -> bool:
        try:
            return bool(before == after)
        except Exception:  # noqa: BLE001 - an uncomparable opaque snapshot is different
            return False

    def as_record(self) -> dict:
        return {'type': self.type, 'supported_commands': [],
                'implemented': False,
                'note': 'fail-closed registration seam; no program id is resolved'}


class FailClosedFsClientRegistration(FsClientRegistrationBackend):
    """Default registration backend: every 0x861 request is refused unchanged."""

    type = 'FailClosedFsClientRegistration'


class CurrentCallerProgramRegistration(FsClientRegistrationBackend):
    """The ONE opt-in registration policy behind ``--fs-user-init``.

    It persists exactly the pinned source's change: ``slot.program_id`` gets the
    program id of the real calling process (u64, from the kernel ProcessState
    parsed from the exheader).  It never stores the SDK-version word, never sets
    ``initialized``, never creates an archive/RomFS/file handle and never binds
    the server session PID.
    """

    type = 'CurrentCallerProgramRegistration'
    supported_commands = (INITIALIZE_WITH_SDK_VERSION,)

    def __init__(self, resolver: CallerProgramResolver) -> None:
        if not isinstance(resolver, CallerProgramResolver):
            raise TypeError('the registration backend needs a CallerProgramResolver')
        self.resolver = resolver
        self.registrations = 0

    def prepare(self, plan) -> dict:
        return {'ok': True, 'reason': None, 'command_id': INITIALIZE_WITH_SDK_VERSION,
                'internal_error': False, 'sdk_version_persisted': False,
                'persistent_fields': ['program_id'],
                'source': REGISTRATION_SOURCE}

    def resolve(self, plan) -> dict:
        return self.resolver.resolve(getattr(plan, 'context', None))

    def record_completion(self) -> None:
        self.registrations += 1

    def snapshot(self) -> object:
        """This provider's private state, with the resolver's OPAQUE state NESTED.

        ``owns_resolver_snapshot`` is True here: one ``restore`` of this tuple puts
        back both this counter and the resolver's own counter, and the transaction
        never calls the resolver's ``restore`` a second time.
        """
        resolver = getattr(self, 'resolver', None)
        nested = (resolver.snapshot()
                  if isinstance(resolver, CallerProgramResolver) else None)
        return (id(self), self.registrations, nested)

    def restore(self, snapshot) -> bool | None:
        try:
            if not (isinstance(snapshot, tuple) and len(snapshot) == 3
                    and snapshot[0] == id(self)):
                return False
            self.registrations = snapshot[1]
            nested = snapshot[2]
            if nested is not None:
                resolver = getattr(self, 'resolver', None)
                if not isinstance(resolver, CallerProgramResolver):
                    return False
                if resolver.restore(nested) is not True:
                    return None
        except Exception:  # noqa: BLE001 - an unverifiable restore is reported unknown
            return None
        return self.registrations == snapshot[1]

    def as_record(self) -> dict:
        return {'type': self.type,
                'supported_commands': [hex(INITIALIZE_WITH_SDK_VERSION)],
                'implemented': True,
                'registrations': self.registrations,
                'resolver': self.resolver.as_record(),
                'persistent_fields': ['program_id'],
                'sdk_version_persisted': False,
                'initialized_set': False,
                'archives_created': False,
                'romfs_mounted': False,
                'file_io': False,
                'server_session_pid_bound': False,
                'source': REGISTRATION_SOURCE}


def registration_for(handler=None) -> FsClientRegistrationBackend:  # noqa: ARG001
    """The injected registration backend or the fail-closed default; never None."""
    return handler if handler is not None else FailClosedFsClientRegistration()


def registration_record(backend: FsClientRegistrationBackend) -> dict:
    """Data-only registration record; a hostile ``as_record`` cannot escape."""
    try:
        record = backend.as_record()
        return record if isinstance(record, dict) else {'type': 'unreadable_registration_record'}
    except Exception as error:  # noqa: BLE001 - a broken record is reported
        return {'type': 'unreadable_registration_record',
                'error': type(error).__name__, 'detail': str(error)[:200]}


# ---------------------------------------------------------------------------
# FS-service priority seam: `SetPriority` (command 0x862)
# ---------------------------------------------------------------------------
#
# Pinned source (azahar 01623d2fb707317410225c0eced82e3e0c84edc1):
#   src/core/hle/service/fs/fs_user.cpp:1106-1115
#       void FS_USER::SetPriority(Interface* self) {
#           u32 priority = rp.Pop<u32>();
#           rb = MakeBuilder(1, 0); rb.Push(ResultSuccess);
#           LOG_DEBUG(Service_FS, "called priority={}", priority);
#       }
#   src/core/hle/service/fs/fs_user.cpp:1117-1128 GetPriority reads the SAME
#       service-object field (NOT implemented in this round).
#   src/core/hle/service/fs/fs_user.h:770 `u32 priority = -1;` is a PRIVATE
#       member of the FS_USER service OBJECT: it is shared by every ClientSlot /
#       session, and it is NOT a ClientSlot field, a thread priority or an
#       archive priority.
#
# The pinned handler does not clamp the value, and the constructor sentinel
# 0xFFFFFFFF was never observed as guest state: this model starts at ``None``
# (explicit unknown) and NEVER adopts the sentinel and NEVER seeds 0.
SET_PRIORITY = 0x862
#: `rp.Pop<u32>()` is the ONE normal parameter (0 translate words) -> 0x40.
SET_PRIORITY_REQUEST_HEADER = 0x08620040
#: `MakeBuilder(1, 0); Push(ResultSuccess)` -> header + Result 0 = 8 bytes, which
#: is BYTE-IDENTICAL to the request payload (the zero value makes the two equal):
#: a write into the command buffer can therefore never be proven by a byte
#: difference; the real receipt is the uc.mem_write + readback + the kernel-write
#: ledger + the model state delta.
SET_PRIORITY_REPLY_WIRE_WORDS = (0x08620040, 0x00000000)
SET_PRIORITY_REPLY_BYTES = 8
SET_PRIORITY_DECLARED_SPAN = 8
#: The ONLY value this round accepts: the exact u32 zero the original guest sent.
SET_PRIORITY_ZERO = 0
SET_PRIORITY_REQUEST_HEX = '4000620800000000'
SET_PRIORITY_INITIAL = None
SET_PRIORITY_SOURCE = (
    'azahar 01623d2fb707317410225c0eced82e3e0c84edc1 '
    'src/core/hle/service/fs/fs_user.cpp:1106-1115 (Pop<u32> priority, '
    'MakeBuilder(1,0), Push(ResultSuccess), LOG_DEBUG - no clamp, no other '
    'state touched); fs_user.h:770 u32 priority = -1 in the FS_USER service '
    'OBJECT (shared by every session, not per ClientSlot/thread/archive); '
    'GetPriority at fs_user.cpp:1117-1128 reads the same field and is NOT '
    'implemented here')

#: Explicit default-off policy values of ``--fs-user-priority``.
FS_USER_PRIORITY_POLICIES = ('none', 'set-zero')
FS_USER_PRIORITY_SET_ZERO = 'set-zero'


def validate_set_priority(snapshot) -> dict:
    """Validate the EXACT 0x862 request; unknown shapes get a precise refusal.

    Accepted (whole-word matches, never a masked subset):
      header ``0x08620040`` (command 0x862, 1 normal, 0 translate),
      normal word 0 == ``0`` (an exact ``int``; ``bool`` is NOT an int here),
      every one of the 8 declared bytes guest-written.

    Any other u32, a partial/unknown 8-byte span, extra or translate words and
    every other header are refused here with NO reply and NO Result word.
    """
    def refuse(reason: str, detail: str, **extra) -> dict:
        return {'ok': False, 'reason': reason, 'detail': detail,
                'command_id': SET_PRIORITY, 'reply_sent': False,
                'result_code_fabricated': False, 'guest_state_changed': False,
                **extra}

    if snapshot is None:
        return refuse('fs_user_priority_missing_request',
                      'no validated command-buffer snapshot exists, so no 0x862 '
                      'request is interpreted and no reply is produced')
    header = snapshot.header
    if not (isinstance(header.known, bool) and header.known
            and type(header.value) is int):
        return refuse('fs_user_priority_request_not_fully_guest_known',
                      'the 4-byte command header is not fully guest-written; it is '
                      'reported unknown and never treated as a zero 0x08620040 header')
    if header.value != SET_PRIORITY_REQUEST_HEADER:
        return refuse('fs_user_priority_header_unsupported',
                      'only the exact 8-byte 0x08620040 request is accepted; command '
                      '0x801, GetPriority 0x863 and every other header or parameter '
                      'count is unsupported', header=hex(header.value))
    normal, translate = snapshot.normal_words, snapshot.translate_words
    if len(normal) != 1 or len(translate) != 0:
        return refuse('fs_user_priority_parameter_count_unsupported',
                      'the 0x862 request declares exactly 1 normal and 0 translate '
                      'words; any other count is refused',
                      normal_words=len(normal), translate_words=len(translate))
    if not all(w.known and type(w.value) is int for w in normal):
        return refuse('fs_user_priority_request_not_fully_guest_known',
                      'not every declared request byte was written by the original '
                      'guest; an unknown word is never treated as zero')
    priority = normal[0].value
    if priority != SET_PRIORITY_ZERO:
        return refuse('fs_user_priority_value_unsupported',
                      'only the exact u32 zero is accepted this round; no other '
                      'priority value is clamped, masked or auto-supported',
                      priority=hex(priority))
    return {'ok': True, 'reason': None, 'command_id': SET_PRIORITY,
            'header': header.value, 'priority': priority,
            'priority_is_u32_zero': True, 'normal_words': 1, 'translate_words': 0,
            'declared_span_bytes': SET_PRIORITY_DECLARED_SPAN,
            'address': snapshot.command_buffer,
            'words': (header.value, priority),
            'request_hex': SET_PRIORITY_REQUEST_HEX,
            'request_equals_reply_bytes': True,
            'reply_sent': False, 'result_code_fabricated': False,
            'guest_state_changed': False, 'source': SET_PRIORITY_SOURCE}


class FsUserPriorityController:
    """Replaceable FS-service priority seam (default: fail closed).

    Ownership: exactly ONE controller belongs to the ONE shared
    :class:`kernel_3ds.FsUserBackend`; the backend binds itself as the owner at
    construction (``bind``), and the ONE state field (``fs_user_priority``) plus
    the host metric (``priority_writes``) live on that shared service object -
    never on a typed session ref.  Two sessions of the same backend therefore
    observe the SAME value, close/reconnect does not reset it, and another
    kernel/backend is isolated.

    Every method is only ever called inside the stopped-engine protected region
    (never from the SVC hook): ``prepare`` and ``expected_priority`` are
    READ-ONLY, ``apply`` is the ONE mutator and returns the host receipt, and the
    private state stays opaque (``snapshot``/``restore``/``same_state``).  The
    opaque snapshot is interpreted ONLY by its owner.
    """

    type = 'FsUserPriorityController'
    command = SET_PRIORITY
    implements_getter = False
    #: The ONE live shared FS service object this controller writes.  It is an
    #: opaque host object (``kernel_3ds.FsUserBackend``); the controller itself
    #: never imports the kernel module, so the binding stays a one-way reference.
    owner: Any = None
    #: The TOP provider's opaque snapshot owns the shared service field it writes,
    #: so the deferred transaction restores it exactly ONCE.
    owns_owner_snapshot: bool = True
    supported_commands: tuple[int, ...] = ()

    def __init__(self, owner: Any = None) -> None:
        self.owner = owner
        self.writes = 0
        self.refusals = 0

    def bind(self, owner) -> bool:
        """Operator/backend-time binding to the ONE live shared FS service."""
        if getattr(owner, 'priority_controller', None) is not self:
            return False
        self.owner = owner
        return True

    def available(self) -> bool:
        return False

    def supports(self, command_id) -> bool:
        return type(command_id) is int and command_id in self.supported_commands

    def prepare(self, plan) -> dict:
        return {'ok': False, 'reason': 'fs_user_priority_unimplemented',
                'detail': ('this priority controller implements no fs:USER '
                           'SetPriority'), 'internal_error': False,
                'reply_sent': False, 'result_code_fabricated': False}

    def expected_priority(self, plan) -> int | None:  # noqa: ARG002 - independent
        return None

    def apply(self, plan) -> dict:  # noqa: ARG002 - the ONE real mutator
        return {'ok': False, 'reason': 'fs_user_priority_unimplemented',
                'detail': 'this priority controller writes no service state',
                'guest_state_changed': False}

    def record_completion(self) -> None:
        return None

    def snapshot(self) -> object:
        return None

    def restore(self, snapshot) -> bool | None:
        return None

    def same_state(self, before, after) -> bool:
        try:
            return bool(before == after)
        except Exception:  # noqa: BLE001 - an uncomparable opaque snapshot differs
            return False

    def as_record(self) -> dict:
        return {'type': self.type, 'command': hex(SET_PRIORITY),
                'implemented': False, 'getter_implemented': False,
                'priority': None, 'priority_known': False, 'writes': None,
                'note': ('fail-closed priority seam: no FS service priority state is '
                         'seeded, adopted or written')}


class FailClosedFsUserPriority(FsUserPriorityController):
    """Default controller: 0x862 stays the published unimplemented boundary."""

    type = 'FailClosedFsUserPriority'


class SourceZeroFsUserPriority(FsUserPriorityController):
    """The ONE source-backed operation: ``SetPriority`` of the exact u32 zero.

    ``fs_user.cpp:1106-1115`` persists nothing but the service-object field, so
    the only real mutation is ``owner.fs_user_priority = 0`` (from an explicit
    unknown ``None``); the reply is the 8-byte ``[0x08620040, 0]`` pair, which is
    byte-identical to the request.  No SDK version, program id, archive, RomFS
    mount, file I/O, PID binding, thread priority or scheduler state is touched.
    """

    type = 'SourceZeroFsUserPriority'
    supported_commands = (SET_PRIORITY,)

    def available(self) -> bool:
        return self.owner is not None

    def _owner_of(self, plan) -> Any:
        """The ONE live shared FS service of this plan, or None."""
        owner = self.owner
        if owner is None or plan is None or plan.backend is not owner:
            return None
        if getattr(owner, 'priority_controller', None) is not self:
            return None
        return owner

    def prepare(self, plan) -> dict:
        """READ-ONLY: only re-state the sealed plan's acceptance."""
        owner = self._owner_of(plan)
        if owner is None:
            return {'ok': False, 'reason': 'fs_user_priority_controller_unbound',
                    'detail': ('the controller is not bound to the live shared '
                               'fs:USER backend of this plan'),
                    'internal_error': False, 'reply_sent': False}
        expected = self.expected_priority(plan)
        if type(plan.expected_priority) is not int or plan.expected_priority != expected:
            return {'ok': False, 'reason': 'fs_user_priority_value_unsupported',
                    'detail': ('the sealed expectation is not the accepted u32 zero; '
                               'nothing is written'),
                    'internal_error': False, 'reply_sent': False}
        return {'ok': True, 'command_id': SET_PRIORITY,
                'expected_priority': expected,
                'priority_before': owner.fs_user_priority,
                'implements_getter': False, 'reply_sent': False,
                'result_code_fabricated': False, 'guest_state_changed': False}

    def expected_priority(self, plan) -> int:  # noqa: ARG002 - pinned source value
        return SET_PRIORITY_ZERO

    def apply(self, plan) -> dict:
        """THE ONE real mutation of the shared FS service object."""
        owner = self._owner_of(plan)
        if owner is None:
            return {'ok': False, 'reason': 'fs_user_priority_controller_unbound',
                    'detail': ('the controller is not bound to the live shared '
                               'fs:USER backend of this plan'),
                    'guest_state_changed': False}
        previous = owner.fs_user_priority
        owner.fs_user_priority = SET_PRIORITY_ZERO
        readback = owner.fs_user_priority
        owner.priority_writes += 1
        self.writes += 1
        return {'ok': True, 'previous': previous, 'written': SET_PRIORITY_ZERO,
                'readback': readback, 'host_writes': 1,
                'getter_implemented': False,
                'note': ('the shared FS service object field is the ONLY mutated '
                         'state; no SDK/program id/archive/RomFS/IO/PID/scheduler '
                         'state is touched')}

    def snapshot(self) -> object:
        owner = self.owner
        if owner is None:
            return None
        return (owner.fs_user_priority, self.writes)

    def restore(self, snapshot) -> bool | None:
        owner = self.owner
        if snapshot is None or owner is None:
            return None
        value, writes = snapshot
        owner.fs_user_priority = value
        self.writes = writes
        return (owner.fs_user_priority == value and self.writes == writes)

    def as_record(self) -> dict:
        owner = self.owner
        value = None if owner is None else owner.fs_user_priority
        return {'type': self.type, 'command': hex(SET_PRIORITY),
                'implemented': True, 'getter_implemented': False,
                'priority': value, 'priority_known': type(value) is int,
                'writes': None if owner is None else owner.priority_writes,
                'source_initial': ('unknown (the source u32 sentinel 0xFFFFFFFF is NOT '
                                   'adopted and 0 is never seeded)'),
                'shared_service_state': True}


def priority_for(controller=None) -> FsUserPriorityController:
    """The injected controller or the fail-closed default; never None."""
    return controller if controller is not None else FailClosedFsUserPriority()


def priority_record(controller: FsUserPriorityController) -> dict:
    """Data-only priority record; a hostile ``as_record`` cannot escape."""
    try:
        record = controller.as_record()
        return record if isinstance(record, dict) else {'type': 'unreadable_priority_record'}
    except Exception as error:  # noqa: BLE001 - a broken record is reported
        return {'type': 'unreadable_priority_record',
                'error': type(error).__name__,
                'detail': record_bound.bounded_text(str(error)[:200])}


#: A hostile ``__str__`` is only called when the class did NOT override the
#: default exception ``__str__`` (an infinite/raising override would otherwise
#: escape the bounded text budget), and even then the text is pre-capped to this
#: many characters before the accepted 400-JSON-byte bound is applied.
HOSTILE_STR_CHAR_LIMIT = 1024


def safe_error_fields(error: BaseException) -> dict:
    """Bounded, hostile-safe description of a handler exception.

    ``str(error)`` is NEVER called for a subclass that overrides ``__str__``: an
    override can raise, return an unbounded string or allocate forever.  The type
    name is reported instead.  The text is bounded with the accepted
    ``bounded_text`` (400 JSON bytes including quotes/escapes) so a record can
    never grow past its headroom through an error message.
    """
    kind = type(error).__name__
    overrides_str = getattr(type(error), '__str__', None) is not BaseException.__str__
    text = None
    if not overrides_str:
        try:
            text = str(error)
        except Exception:  # noqa: BLE001 - an unprintable error is reported, not raised
            text = None
    if not isinstance(text, str):
        return {'error_type': kind, 'str_is_default': not overrides_str,
                'error_text': record_bound.bounded_text(
                    '<' + kind + ': __str__ suppressed (non-default or unprintable)>')}
    return {'error_type': kind, 'str_is_default': True,
            'error_text': record_bound.bounded_text(text[:HOSTILE_STR_CHAR_LIMIT])}


def normalize_decision(raw) -> dict:
    """Validate a handler decision; only a bounded refusal or a plan is admitted.

    Every returned field is rebuilt here (never trusted verbatim): a decision may
    not claim it wrote a reply/Result, and every text is bounded.
    """
    if not isinstance(raw, dict):
        return {'valid': False, 'reason': 'fs_user_handler_invalid_decision',
                'detail': 'the handler returned no decision dict',
                'raw_type': type(raw).__name__}
    ok = raw.get('ok')
    if not isinstance(ok, bool):
        return {'valid': False, 'reason': 'fs_user_handler_invalid_decision',
                'detail': "the decision's 'ok' is not a bool",
                'raw_type': type(raw).__name__}
    reason = raw.get('reason')
    detail = raw.get('detail')
    if not ok:
        if not isinstance(reason, str) or not reason:
            return {'valid': False, 'reason': 'fs_user_handler_invalid_decision',
                    'detail': 'a refusal must carry a non-empty string reason',
                    'raw_type': type(raw).__name__}
        return {'valid': True, 'ok': False,
                'reason': record_bound.bounded_text(reason[:HOSTILE_STR_CHAR_LIMIT]),
                'detail': record_bound.bounded_text(
                    detail[:HOSTILE_STR_CHAR_LIMIT]) if isinstance(detail, str) else None,
                'command_id': raw.get('command_id'),
                'reply_sent': False, 'result_code_fabricated': False,
                'internal_error': False}
    return {'valid': True, 'ok': True,
            'command_id': raw.get('command_id'),
            'reply_sent': False, 'result_code_fabricated': False,
            'internal_error': False}


def handler_record(handler: FsUserCommandHandler) -> dict:
    """Data-only handler record; a hostile ``as_record`` cannot escape."""
    try:
        record = handler.as_record()
        return record if isinstance(record, dict) else {'type': 'unreadable_handler_record'}
    except Exception as error:  # noqa: BLE001 - a broken handler record is reported
        return {'type': 'unreadable_handler_record',
                'error': type(error).__name__, 'detail': str(error)[:200]}
