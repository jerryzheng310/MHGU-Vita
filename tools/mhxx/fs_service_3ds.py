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

from typing import TYPE_CHECKING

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
