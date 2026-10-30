"""Typed ``ndm:u`` (NDM) SM service: registration plus REAL session lifecycle only.

Scope of this module is deliberately one service registration and the session
object graph behind it.  It implements NO NDM business command: every request on
an ``ndm:u`` session (command id ``0x0..0xFFFF``) is refused fail-closed with
reason ``ndm_command_unimplemented``, no reply is written, no ``Result`` code is
invented and no daemon state is created or advanced.  In particular the Azahar
``ReportUnimplemented`` path (which rewrites the reply header and pushes Result
``0``) is an emulator host hack and is NOT reproduced here.

Pinned read-only sources (emulator/libctru host compatibility, NOT 3DS/PSV
hardware facts and NOT a claim that a retail NDM daemon exists behind the port):

  azahar ``01623d2fb707317410225c0eced82e3e0c84edc1``
    ``src/core/hle/service/ndm/ndm_u.cpp:222``
        ``NDM_U::NDM_U() : ServiceFramework("ndm:u", 6)``            -> 6 sessions
    ``src/core/hle/service/ndm/ndm_u.cpp:253-256``
        ``InstallInterfaces``: ``std::make_shared<NDM_U>()->InstallAsService(manager)``
        (installed ONCE; the instance is shared by every session)
    ``src/core/hle/service/service/service.cpp:135-139``
        ``InstallAsService``: ``RegisterService(&port, service_name, max_sessions)``
        then ``port->SetHleHandler(shared_from_this())``
    ``src/core/hle/service/service/service.h:41``
        ``static const u32 DefaultMaxSessions = 10``  (NOT used: 6 is explicit)
    ``src/core/hle/kernel/client_port.cpp:29-33``
        ``R_UNLESS(active_sessions < max_sessions, ResultMaxConnectionsReached)``
        then ``active_sessions++`` and the session inherits the port handler
    ``src/core/hle/kernel/client_port.cpp:48-51``
        ``ConnectionClosed()``: ``--active_sessions``
  libctru ``1f8d386e375ce734e11a3199eb51b8c98cc7e93a``
    ``source/services/ndm.c:14-26``
        ``ndmuInit`` only calls ``srvGetServiceHandle(&ndmuHandle, "ndm:u")``
    ``source/services/ndm.c:28-34``
        ``ndmuExit`` only calls ``svcCloseHandle(ndmuHandle)``

What is therefore KNOWN and modeled: the service name ``"ndm:u"``, the explicit
session limit 6, one shared backend instance installed once through the SM
registry, the session pair lifecycle, the connection counter and the fail-closed
business-RPC policy.  What is UNKNOWN and therefore never invented: the NDM
daemon's state (daemon mask/status/intervals/counters), any command Result, any
PID binding for an NDM session, any real hardware availability.
"""
from __future__ import annotations

SERVICE_NAME = 'ndm:u'
#: Stored SM service name: 5 significant bytes plus the three zero bytes that
#: make up the 8-byte slot (``names_equal`` reads ``stored[length] == 0``).
STORED_NAME = b'ndm:u\0\0\0'
MAX_SESSIONS = 6
MAX_SESSIONS_SOURCE = ('azahar ndm_u.cpp:222 ServiceFramework("ndm:u", 6) - the 6 is '
                       'explicit, NOT service.h:41 DefaultMaxSessions=10')
MODULE_ID = '0x0004013000002B02'
#: Command ids that appear in the pinned source handler table (ndm_u.cpp:223-251).
#: Declared so a report can separate "documented in the source table" from
#: "implemented here".  The label STRINGS are deliberately not transcribed from
#: memory and not guessed, so ``KNOWN_COMMAND_LABELS`` stays empty.
SOURCE_COMMAND_IDS = tuple(range(1, 0x18))
KNOWN_COMMAND_LABELS: dict[str, str] = {}
COMMANDS_IMPLEMENTED: tuple[int, ...] = ()

REGISTRATION = {
    'kind': ('SM service registry entry answered by srv: command 5 GetServiceHandle; '
             'NOT a public kernel.named_ports entry, so svcConnectToPort cannot reach it '
             'and the ACL/session checks of the srv route are not bypassed'),
    'installed_by': ('explicit host/source policy --service-handles apt-a-and-ndm-u at '
                     'kernel construction, before any guest CPU instruction'),
    'emulator_install_site': ('azahar ndm_u.cpp:253-256 InstallInterfaces -> '
                              'InstallAsService once; service.cpp:135-139 RegisterService + '
                              'SetHleHandler(shared_from_this())'),
    'backend_instances': 1,
    'backend_sharing': ('the single typed backend object is inherited by every session '
                        '(client_port.cpp:33); it is never rebuilt per client'),
    'guest_srv_register_service_call': False,
    'hardware_availability_claimed': False,
    'libctru_client': ('ndm.c:16-26 ndmuInit = srvGetServiceHandle("ndm:u") only; '
                       'ndm.c:28-34 ndmuExit = svcCloseHandle(ndmuHandle)'),
    'max_sessions_source': MAX_SESSIONS_SOURCE,
    'module_id': MODULE_ID,
    'note': ('host/source-backed registration. No guest RegisterService SVC ran, no '
             'hardware availability is claimed and no NDM daemon is started'),
}

DAEMON_STATE = {
    'initialized': False,
    'fields': None,
    'known_fields': [],
    'policy': ('no daemon mask/status/scan interval/retry interval/suspend counter/'
               'exclusive state is seeded, and no command may create one: the pinned '
               'source values are emulator initializers with verify-TODOs, not hardware '
               'observations, and no observed MHGU NDM call exists'),
}

BUSINESS_RPC = {
    'implemented_command_ids': list(COMMANDS_IMPLEMENTED),
    'source_documented_command_ids': list(SOURCE_COMMAND_IDS),
    'refusal_reason': 'ndm_command_unimplemented',
    'reply_sent_on_refusal': False,
    'result_code_fabricated': False,
    'policy': ('every command id 0x0..0xFFFF is refused before any state change; the '
               'three nullptr source handlers and every alwaysSuccess source stub are '
               'NOT followed (an emulator "ignore error" Result 0 is not a real reply)'),
}

NDM_NAME_HEX = STORED_NAME.hex()
