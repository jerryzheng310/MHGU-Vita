"""Host-state-only NDM daemon controller: ONE replaceable interface + two backends.

This module is the *replacement seam* for the ``ndm:u`` daemon state.  A real
background-daemon implementation (a process, a socket, a network peer) can be
added later by implementing :class:`DaemonController` and passing it to
:class:`kernel_3ds.NdmUserBackend`; the kernel and the deferred stopped-engine
transaction only talk to that interface.  Nothing in the business layer hard-codes
the state-only policy.

Three backends exist today:

``FailClosedBackend`` (default, policy ``'none'``)
    Refuses EVERY ``ndm:u`` business command with ``ndm_command_unimplemented``;
    no reply, no Result and no daemon state is created.  This is the accepted
    boundary of the typed-session round, unchanged.

``AzaharStateOnlyBackend`` (policy ``'azahar-override-all-state'``)
    Answers exactly ONE command, and only for the one parameter value the pinned
    source makes unambiguous: command ``0x14`` (OverrideDefaultDaemons) with a
    fully guest-written u32 parameter of exactly ``0xF``.  It writes the REAL
    host-model daemon state (``default_daemon_bit_mask`` and
    ``daemon_bit_mask`` become ``0xF``; the four ``daemon_status`` slots whose
    mask bit is set become ``Idle`` = ``1``) and increments a real application
    counter.  Every other command, mask, header, type or unknown word is refused
    before any state change.

``AzaharCounterZeroStateBackend`` (policy ``'azahar-counter-zero-state'``)
    The explicit default-off second policy.  It models the SAME command ``0x14``
    (exact mask ``0xF``) PLUS exactly ONE more business command: ``0x06``
    ``SuspendDaemons`` with a fully guest-written u32 bit mask of exactly
    ``0x6``.  Unlike the older policy it ALSO models the four
    ``daemon_suspend_counter`` slots as KNOWN ``0`` **at backend birth, before
    the first guest instruction** (reference ``ndm_u.h:270``
    ``std::array<u32, 4> daemon_suspend_counter{}`` zero-initialisation, adopted
    as an explicitly operator-approved emulator startup policy and recorded with
    per-slot provenance).  That birth state is the only reason the first
    suspend is expressible at all: ``SuspendDaemons`` increments each selected
    counter and only writes ``Suspended`` when the pre-increment value was 0.
    The counters are never lazily zeroed, never reset by ``0x14``, and the OLD
    policy keeps them unknown (``None``).

**This is NOT a daemon implementation.**  No daemon process is started, no
network/socket is opened, no hardware daemon state is observed, and no value is
invented beyond the pinned source's own assignment.  The fields the source does
not touch by this command stay UNKNOWN (``None``), never ``0``: the four
``suspend_counters``, ``exclusive``, ``lock``, ``scan_interval`` and
``retry_interval``.  The Azahar constructor defaults (``default_daemon_bit_mask
= 9``, ``scan_interval = 10``, ``retry_interval = 30``, zeroed counters) are
emulator initializers with verify-TODOs and are deliberately NOT copied as
observations.

Pinned read-only sources (emulator host compatibility, not 3DS hardware facts):

  azahar ``01623d2fb707317410225c0eced82e3e0c84edc1``
    ``src/core/hle/service/ndm/ndm_u.cpp:182-196``
        ``bit_mask = rp.Pop<u32>() & 0xF;``
        ``default_daemon_bit_mask = bit_mask;``
        ``daemon_bit_mask = default_daemon_bit_mask;``
        ``for (u32 index = 0; index < daemon_status.size(); ++index)``
        ``    if (bit_mask & (1 << index)) daemon_status[index] = Idle;``
        ``auto rb = ...MakeBuilder(1, 0); rb.Push(ResultSuccess);``
        (``LOG_WARNING`` STUBBED -- no daemon is contacted)
    ``src/core/hle/service/ndm/ndm_u.h``
        ``enum class DaemonStatus { Idle = 1, Suspended = 3, ... }`` and
        ``enum class DaemonMask { CEC = 1, BOSS = 2, NIM = 4, FRIEND = 8, All = 0xF }``
        (four status slots, indexed by the mask bit).
    ``src/core/hle/service/ndm/ndm_u.cpp:61-75`` (``SuspendDaemons``)
        ``bit_mask = rp.Pop<u32>() & 0xF;``
        ``daemon_bit_mask = default_daemon_bit_mask & ~bit_mask;``  (the DEFAULT
        mask, NOT the current one)
        ``for index < daemon_status.size():``
        ``    if (bit_mask & (1 << index) && daemon_suspend_counter[index]++ == 0)``
        ``        daemon_status[index] = DaemonStatus::Suspended;``  (``= 3``)
        ``MakeBuilder(1, 0); Push(ResultSuccess);`` (``LOG_WARNING`` STUBBED)
    ``src/core/hle/service/ndm/ndm_u.h:270``
        ``std::array<u32, 4> daemon_suspend_counter{};``  (zero-initialised)
"""
from __future__ import annotations

import copy
import struct
from abc import ABC, abstractmethod

import ndm_service_3ds

POLICY_NONE = 'none'
POLICY_AZAHAR_OVERRIDE_ALL_STATE = 'azahar-override-all-state'
POLICY_AZAHAR_COUNTER_ZERO_STATE = 'azahar-counter-zero-state'
POLICIES = (POLICY_NONE, POLICY_AZAHAR_OVERRIDE_ALL_STATE,
            POLICY_AZAHAR_COUNTER_ZERO_STATE)
#: The two policies that implement ANY host-state-only business command.  The
#: deferred transaction never tests a concrete backend class: it asks whether the
#: controller's own declared policy is in this tuple.
HOST_STATE_POLICIES = (POLICY_AZAHAR_OVERRIDE_ALL_STATE,
                       POLICY_AZAHAR_COUNTER_ZERO_STATE)

#: The ONLY business command this host-state model answers.
COMMAND_OVERRIDE_DEFAULT_DAEMONS = 0x14
#: Its exact whole-word request header: translate 0, normal 1, command 0x14.
OVERRIDE_HEADER = 0x00140040
#: The ONLY accepted parameter: the source's own ``& 0xF`` includes all four
#: daemon slots.  A different value (0x15, 0xE, 0x1F, ...) is REFUSED -- this
#: model does not mask high bits on the caller's behalf.
OVERRIDE_ALL_MASK = 0xF
#: ``ndm_u.h``: four daemon status slots (CEC=1, BOSS=2, NIM=4, FRIEND=8).
DAEMON_STATUS_COUNT = 4
#: ``ndm_u.h``: ``DaemonStatus::Idle`` is 1 (NOT 0).
DAEMON_STATUS_IDLE = 1
#: ``ndm_u.h``: ``DaemonStatus::Suspended`` is 3 (Idle 1 and Suspending 2 are
#: different values and are never written by the suspend assignment).
DAEMON_STATUS_SUSPENDED = 3
COMMAND_LABEL = 'host-state-only OverrideDefaultDaemons'
COMMANDS_IMPLEMENTED = (COMMAND_OVERRIDE_DEFAULT_DAEMONS,)

# ---------------------------------------------------------------------------
# Command 0x06 SuspendDaemons (the SECOND command, only in the counter-zero
# policy) + the explicit birth-time suspend-counter state that makes it
# expressible.
# ---------------------------------------------------------------------------
#: ``ndm_u.cpp:61-75``: ``SuspendDaemons``.  Whole-word request header: translate
#: 0, normal 1, command 0x06.
COMMAND_SUSPEND_DAEMONS = 0x06
SUSPEND_HEADER = 0x00060040
#: The ONLY accepted parameter: the two daemon slots (BOSS = 2, NIM = 4) this
#: host model is prepared to suspend.  Any other value is refused; the source's
#: ``& 0xF`` is never applied on the caller's behalf.
SUSPEND_BIT_MASK = 0x6
SUSPEND_SELECTED_INDICES = (1, 2)
#: ``daemon_bit_mask = default_daemon_bit_mask & ~bit_mask`` = 0xF & ~0x6.
SUSPEND_RESULT_MASK = 0x9
SUSPEND_LABEL = 'host-state-only SuspendDaemons'
COMMANDS_IMPLEMENTED_COUNTER_ZERO = (COMMAND_OVERRIDE_DEFAULT_DAEMONS,
                                    COMMAND_SUSPEND_DAEMONS)
#: The explicit, operator-approved startup policy of this mode: the four suspend
#: counters are KNOWN 0 at backend birth (before the first guest instruction).
COUNTER_ZERO_BIRTH_POLICY = 'azahar-counter-zero-startup-state'
COUNTER_ZERO_SOURCE = (
    'azahar 01623d2fb707317410225c0eced82e3e0c84edc1 '
    'src/core/hle/service/ndm/ndm_u.h:270 '
    'std::array<u32, 4> daemon_suspend_counter{} (zero-initialised) adopted as the '
    'explicit, operator-approved emulator startup policy of the '
    "'azahar-counter-zero-state' mode; written once at backend birth, before the "
    'first guest instruction')
COUNTER_ZERO_PROVENANCE = (
    'known 0 at backend birth: azahar ndm_u.h:270 zero-initialised '
    'daemon_suspend_counter[{}]; operator-approved emulator startup policy, not a '
    'hardware observation; never lazily re-zeroed')
BIRTH_POLICY_NOTE = (
    'birth-time host-state policy: the four suspend counters are KNOWN 0 because the '
    'pinned source zero-initialises them and this mode explicitly models that '
    'startup state. They are NOT a hardware observation, NOT read from any daemon, '
    'NOT reset by any command and NOT re-created when a session is opened or closed')
SUSPEND_SOURCE = (
    'azahar 01623d2fb707317410225c0eced82e3e0c84edc1 '
    'src/core/hle/service/ndm/ndm_u.cpp:61-75 (SuspendDaemons) and ndm_u.h:270 '
    '(zero-initialised daemon_suspend_counter[4]) + the explicit birth policy '
    "'azahar-counter-zero-startup-state'")
SUSPEND_RULE = ('bit_mask = param & 0xF; daemon_bit_mask = default_daemon_bit_mask & '
                '~bit_mask (the DEFAULT mask, not the current one); for index < '
                'daemon_status.size(): if (bit_mask & (1 << index) && '
                'daemon_suspend_counter[index]++ == 0) daemon_status[index] = '
                'Suspended(3); ResultSuccess')
SUSPEND_MASK_PROVENANCE = (
    'host-state-only: ndm_u.cpp:64-65 sets daemon_bit_mask = '
    'default_daemon_bit_mask & ~bit_mask = 0xF & ~0x6 = 0x9 for this exact '
    'request; default_daemon_bit_mask is NOT changed')
SUSPEND_COUNTER_PROVENANCE = (
    'host-state-only: ndm_u.cpp:67 post-increments daemon_suspend_counter[index] for '
    'each selected bit; the birth value was known 0, so this is the first suspend '
    'and the value becomes 1')
SUSPEND_STATUS_PROVENANCE = (
    'host-state-only: ndm_u.cpp:67-68 writes DaemonStatus::Suspended for a selected '
    'index only when the pre-increment counter was 0; ndm_u.h Suspended = 3')
SOURCE_COUNTER_ZERO_RULE = (
    'command 0x14: param & 0xF == 0xF -> default_daemon_bit_mask = daemon_bit_mask = '
    '0xF, status[index] = Idle(1) for every set bit; command 0x06: '
    'daemon_bit_mask = default_daemon_bit_mask & ~0x6 and status[index] = '
    'Suspended(3) + daemon_suspend_counter[index] = 1 for the selected indices, only '
    'for the first suspend (birth counter 0)')
SOURCE_COUNTER_ZERO = (
    'azahar 01623d2fb707317410225c0eced82e3e0c84edc1 '
    'src/core/hle/service/ndm/ndm_u.cpp:182-196 (OverrideDefaultDaemons), '
    'ndm_u.cpp:61-75 (SuspendDaemons) and ndm_u.h:270 '
    '(std::array<u32,4> daemon_suspend_counter{}); ndm_u.h (DaemonStatus Idle = 1 / '
    'Suspended = 3, DaemonMask CEC/BOSS/NIM/FRIEND/All = 0xF, four status slots)')
COUNTER_ZERO_NOTE = (
    'host-state-only: the state below is this host model\'s own assignment of the '
    'pinned source lines plus the explicit birth-time suspend-counter policy. No '
    'daemon process is started, no socket/network is opened and no hardware daemon '
    'state was observed')

SOURCE = ('azahar 01623d2fb707317410225c0eced82e3e0c84edc1 '
          'src/core/hle/service/ndm/ndm_u.cpp:182-196 (OverrideDefaultDaemons) and '
          'ndm_u.h (DaemonStatus::Idle = 1, DaemonMask CEC/BOSS/NIM/FRIEND/All = '
          '0xF, four status slots)')
SOURCE_MASK_RULE = ('bit_mask = param & 0xF; default_daemon_bit_mask = bit_mask; '
                    'daemon_bit_mask = default_daemon_bit_mask; for index < '
                    'daemon_status.size(): if (bit_mask & (1 << index)) '
                    'daemon_status[index] = Idle(1)')
HOST_STATE_NOTE = ('host-state-only: the state below is this host model\'s own '
                   'assignment of the pinned source lines. No daemon process is '
                   'started, no socket/network is opened and no hardware daemon '
                   'state was observed')
MASK_PROVENANCE = ('host-state-only: ndm_u.cpp:186-187 sets '
                   'default_daemon_bit_mask = daemon_bit_mask = (param & 0xF) = 0xF '
                   'for this exact request; not a hardware observation')
STATUS_PROVENANCE = ('host-state-only: ndm_u.cpp:189-193 sets status[index] = Idle '
                     'for every set mask bit; ndm_u.h DaemonStatus::Idle = 1; the '
                     'command does not read or reset the counters')
UNKNOWN_PROVENANCE = 'unknown: the pinned source does not touch this field in command 0x14'

#: Field order used by every record; the first three are written by command 0x14.
FIELDS = ('default_daemon_mask', 'daemon_mask', 'daemon_status',
          'suspend_counters', 'exclusive', 'lock', 'scan_interval', 'retry_interval')
#: Fields that this interface does NOT write: a value that was unknown stays
#: ``None`` and a value that was already known is retained.  They are NOT
#: "always unknown" (a future backend may know them from a real daemon).
UNKNOWN_AFTER_OVERRIDE = ('suspend_counters', 'exclusive', 'lock', 'scan_interval',
                          'retry_interval')
#: The fields that are STILL unknown in the counter-zero policy: only the four
#: suspend counters are known at birth, everything else in
#: :data:`UNKNOWN_AFTER_OVERRIDE` stays unknown.
UNKNOWN_AFTER_COUNTER_ZERO = ('exclusive', 'lock', 'scan_interval', 'retry_interval')

#: The STANDARD state-record contract a backend must return from ``record()`` /
#: ``apply()['record']`` / ``expected_after()``.  These are LOGICAL keys the
#: deferred transaction and the report rely on; the *internal* state object of a
#: backend is free (the transaction never reads it).  A real backend must provide
#: all of them (``fields``/``knownness``/``known_fields``/``unknown_fields`` are
#: its own logical value map, not this module's NdmDaemonState attributes).
RECORD_CONTRACT = (
    'policy', 'host_state_only', 'initialized', 'real_daemon_process',
    'network_io', 'fields', 'knownness', 'known_fields', 'unknown_fields',
    'commands_applied', 'last_application', 'implemented_commands',
    'command_label', 'source', 'note',
)
#: Extra NDM-shaped keys this implementation provides (optional for a backend).
RECORD_OPTIONAL_KEYS = ('status_idle_value', 'status_count', 'source_mask_rule',
                        'backend_type', 'replaceable_interface')


KIND_OVERRIDE = 'ndm_override_default_daemons'
KIND_SUSPEND = 'ndm_suspend_daemons'


def _wire_fields(header, param, kind, command_id):
    """Data-only description of one accepted 8-byte request/reply pair."""
    request = struct.pack('<II', header, param)
    reply = struct.pack('<II', header, 0)
    return {'kind': kind, 'command_id': command_id, 'header': header, 'param': param,
            'request_words': (header, param), 'reply_words': (header, 0),
            'request_bytes': request, 'reply_bytes': reply,
            'request_hex': request.hex(), 'reply_hex': reply.hex()}


def _refuse(reason, detail, implemented=None, **extra):
    return {'ok': False, 'reason': reason, 'detail': detail,
            'implemented_commands': list(COMMANDS_IMPLEMENTED if implemented is None
                                         else implemented), **extra}


def _unknown_knownness():
    knownness = {}
    for field in FIELDS:
        knownness[field] = (['unknown'] * DAEMON_STATUS_COUNT
                            if field in ('daemon_status', 'suspend_counters')
                            else 'unknown')
    return knownness


def _empty_fields():
    return {'default_daemon_mask': None,
            'daemon_mask': None,
            'daemon_status': [None] * DAEMON_STATUS_COUNT,
            'suspend_counters': [None] * DAEMON_STATUS_COUNT,
            'exclusive': None,
            'lock': None,
            'scan_interval': None,
            'retry_interval': None}


def _fully_known(knownness, field):
    value = knownness[field]
    if isinstance(value, list):
        return all(item != 'unknown' for item in value)
    return value != 'unknown'


def known_fields(fields, knownness):
    del fields  # the knownness map is the authority; values are validated there
    return [field for field in FIELDS if _fully_known(knownness, field)]


def unknown_fields(fields, knownness):
    del fields
    return [field for field in FIELDS if not _fully_known(knownness, field)]


def _assign_override(fields, knownness, counter, mask):
    """The ONE state assignment of command 0x14 (shared by apply and expectation).

    It mutates ``fields``/``knownness`` in place, returns
    ``(new_counter, last_application)``.  It touches ONLY the three fields the
    pinned source writes; every other value (including a KNOWN counter seeded by
    a test or a future backend) is preserved exactly and never zeroed.
    """
    fields['default_daemon_mask'] = mask
    knownness['default_daemon_mask'] = MASK_PROVENANCE
    fields['daemon_mask'] = mask
    knownness['daemon_mask'] = MASK_PROVENANCE
    for index in range(DAEMON_STATUS_COUNT):
        if mask & (1 << index):
            fields['daemon_status'][index] = DAEMON_STATUS_IDLE
            knownness['daemon_status'][index] = STATUS_PROVENANCE
    new_counter = counter + 1
    last_application = {
        'command_id': COMMAND_OVERRIDE_DEFAULT_DAEMONS,
        'command_label': COMMAND_LABEL,
        'header': OVERRIDE_HEADER,
        'param_mask': mask,
        'applied_mask': mask,
        'status_indices_set_idle': [index for index in range(DAEMON_STATUS_COUNT)
                                    if mask & (1 << index)],
        'result_success': 0,
        'counter_before': counter,
        'counter_after': new_counter,
        'host_state_only': True,
        'real_daemon_process': False,
        'network_io': False,
        'source_line': SOURCE_MASK_RULE,
    }
    return new_counter, last_application


def _record_from(fields, knownness, counter, last_application, *,
                 policy=POLICY_AZAHAR_OVERRIDE_ALL_STATE, source=SOURCE,
                 source_mask_rule=SOURCE_MASK_RULE, note=HOST_STATE_NOTE,
                 birth_policy=None, implemented=COMMANDS_IMPLEMENTED,
                 command_label=COMMAND_LABEL):
    record = {'policy': policy,
              'host_state_only': True,
              'initialized': False,
              'real_daemon_process': False,
              'network_io': False,
              'fields': copy.deepcopy(fields),
              'knownness': copy.deepcopy(knownness),
              'known_fields': known_fields(fields, knownness),
              'unknown_fields': unknown_fields(fields, knownness),
              'commands_applied': counter,
              'last_application': copy.deepcopy(last_application),
              'implemented_commands': list(implemented),
              'command_label': command_label,
              'source': source,
              'source_mask_rule': source_mask_rule,
              'status_idle_value': DAEMON_STATUS_IDLE,
              'status_count': DAEMON_STATUS_COUNT,
              'note': note}
    if birth_policy is not None:
        record['birth_policy'] = birth_policy
        record['birth_policy_source'] = COUNTER_ZERO_SOURCE
        record['birth_policy_note'] = BIRTH_POLICY_NOTE
    return record


def _independent_known_list(knownness):
    """Expectation-side knownness projection (independent of the live helpers)."""
    known = []
    for key in ('default_daemon_mask', 'daemon_mask', 'daemon_status',
                'suspend_counters', 'exclusive', 'lock', 'scan_interval',
                'retry_interval'):
        value = knownness[key]
        if isinstance(value, list):
            if all(item != 'unknown' for item in value):
                known.append(key)
        elif value != 'unknown':
            known.append(key)
    return known


def expected_record_after(record):
    """Independent expectation of the record after command 0x14/mask 0xF.

    This deliberately does NOT call :func:`_assign_override`, :func:`known_fields`,
    :func:`unknown_fields` or any other live-state writer: the expectation is a
    second, literal implementation so a defect in the live mutator (wrong Idle
    value, an overwritten counter, a dropped mask bit) makes the expected and the
    actual records DIFFER, and the deferred transaction rolls back.  The only
    fields allowed to change are the three the pinned source writes; a known
    counter is retained and an unknown value stays ``None`` (the record is
    deep-copied first).
    """
    if not isinstance(record, dict):
        raise TypeError('the daemon record must be a dict')
    fields = record['fields']
    knownness = record['knownness']
    if not isinstance(fields, dict) or not isinstance(knownness, dict):
        raise TypeError('the daemon record needs fields/knownness maps')
    for key in FIELDS:
        if key not in fields or key not in knownness:
            raise KeyError('the daemon record is missing the logical field ' + key)
    if len(fields['daemon_status']) != DAEMON_STATUS_COUNT:
        raise ValueError('daemon_status must have four slots')
    if len(knownness['daemon_status']) != DAEMON_STATUS_COUNT:
        raise ValueError('daemon_status knownness must have four slots')
    counter = record['commands_applied']
    if type(counter) is not int:
        raise TypeError('commands_applied must be an int')
    expected = copy.deepcopy(record)
    fields = expected['fields']
    knownness = expected['knownness']
    # The ONLY three-field delta of the pinned source (literal 0xF / Idle 1).
    fields['default_daemon_mask'] = OVERRIDE_ALL_MASK
    fields['daemon_mask'] = OVERRIDE_ALL_MASK
    knownness['default_daemon_mask'] = MASK_PROVENANCE
    knownness['daemon_mask'] = MASK_PROVENANCE
    for index in range(DAEMON_STATUS_COUNT):
        if OVERRIDE_ALL_MASK & (1 << index):
            fields['daemon_status'][index] = DAEMON_STATUS_IDLE
            knownness['daemon_status'][index] = STATUS_PROVENANCE
    known = _independent_known_list(knownness)
    expected['known_fields'] = known
    expected['unknown_fields'] = [key for key in
                                  ('default_daemon_mask', 'daemon_mask',
                                   'daemon_status', 'suspend_counters', 'exclusive',
                                   'lock', 'scan_interval', 'retry_interval')
                                  if key not in known]
    new_counter = counter + 1
    expected['commands_applied'] = new_counter
    expected['last_application'] = {
        'command_id': COMMAND_OVERRIDE_DEFAULT_DAEMONS,
        'command_label': COMMAND_LABEL,
        'header': OVERRIDE_HEADER,
        'param_mask': OVERRIDE_ALL_MASK,
        'applied_mask': OVERRIDE_ALL_MASK,
        'status_indices_set_idle': [index for index in range(DAEMON_STATUS_COUNT)
                                    if OVERRIDE_ALL_MASK & (1 << index)],
        'result_success': 0,
        'counter_before': counter,
        'counter_after': new_counter,
        'host_state_only': True,
        'real_daemon_process': False,
        'network_io': False,
        'source_line': SOURCE_MASK_RULE,
    }
    return expected


def _suspend_preconditions(fields, knownness):
    """The explicit accepted pre-state of the ONLY suspend shape this model has.

    The pinned ``SuspendDaemons`` is expressible in this host model ONLY after a
    real command ``0x14``/mask ``0xF`` and ONLY for the FIRST suspend of the two
    selected slots (the source writes ``Suspended`` when the post-increment value
    is 1, i.e. the pre-increment value was 0).  Anything else -- an unknown or
    non-zero counter, an overflowed counter, a different mask state, an unknown
    status -- is refused instead of being guessed or treated as a broad NDM
    implementation.
    """
    if (knownness['default_daemon_mask'] == 'unknown'
            or type(fields['default_daemon_mask']) is not int):
        return ('ndm_suspend_default_mask_unknown',
                ('default_daemon_bit_mask is unknown, so daemon_bit_mask = '
                 'default & ~bit_mask cannot be derived'))
    if fields['default_daemon_mask'] != OVERRIDE_ALL_MASK:
        return ('ndm_suspend_default_mask_not_modeled',
                ('only the 0xF default mask produced by an accepted command '
                 '0x14/mask 0xF is modeled'))
    if (knownness['daemon_mask'] == 'unknown'
            or type(fields['daemon_mask']) is not int):
        return ('ndm_suspend_daemon_mask_unknown',
                'daemon_bit_mask is unknown before the suspend')
    if fields['daemon_mask'] != OVERRIDE_ALL_MASK:
        return ('ndm_suspend_daemon_mask_not_modeled',
                ('only the post-0x14 daemon_bit_mask 0xF is modeled before the '
                 'first suspend'))
    for index in SUSPEND_SELECTED_INDICES:
        value = fields['suspend_counters'][index]
        if knownness['suspend_counters'][index] == 'unknown' or type(value) is not int:
            return ('ndm_suspend_counter_unknown',
                    (f'suspend counter {index} is unknown; an unknown counter is '
                     'never treated as zero'))
        if value == 0xFFFFFFFF:
            return ('ndm_suspend_counter_overflow',
                    f'suspend counter {index} would overflow on the post-increment')
        if value != 0:
            return ('ndm_suspend_counter_not_first_suspend',
                    (f'suspend counter {index} is {value}, not the first suspend; '
                     'repeated suspends are not modeled'))
        status = fields['daemon_status'][index]
        if knownness['daemon_status'][index] == 'unknown' or type(status) is not int:
            return ('ndm_suspend_status_unknown',
                    f'daemon_status[{index}] is unknown before the suspend')
        if status != DAEMON_STATUS_IDLE:
            return ('ndm_suspend_status_not_idle',
                    f'daemon_status[{index}] is {status}, not Idle 1')
    return None


def _assign_suspend(fields, knownness, counter, bit_mask):
    """The ONE state assignment of command 0x06 (first suspend, bit mask 0x6).

    It mutates ``fields``/``knownness`` in place and returns
    ``(new_counter, last_application)``.  ``default_daemon_mask`` is NOT touched;
    ``daemon_bit_mask`` is ``default & ~bit_mask`` (the DEFAULT mask, exactly as
    the pinned source) and each selected counter is post-incremented from its
    known 0 to 1 with ``Suspended`` = 3 written to the selected status slot.
    Every unselected value (known or unknown) is preserved exactly.
    """
    if type(bit_mask) is not int or bit_mask != SUSPEND_BIT_MASK:
        raise ValueError(f'refusing to assign an unsupported suspend bit mask {bit_mask!r}')
    refusal = _suspend_preconditions(fields, knownness)
    if refusal is not None:
        raise ValueError(f'{refusal[0]}: {refusal[1]}')
    fields['daemon_mask'] = fields['default_daemon_mask'] & ~bit_mask
    knownness['daemon_mask'] = SUSPEND_MASK_PROVENANCE
    selected = []
    for index in range(DAEMON_STATUS_COUNT):
        if bit_mask & (1 << index):
            fields['suspend_counters'][index] += 1
            knownness['suspend_counters'][index] = SUSPEND_COUNTER_PROVENANCE
            fields['daemon_status'][index] = DAEMON_STATUS_SUSPENDED
            knownness['daemon_status'][index] = SUSPEND_STATUS_PROVENANCE
            selected.append(index)
    new_counter = counter + 1
    last_application = {
        'command_id': COMMAND_SUSPEND_DAEMONS,
        'command_label': SUSPEND_LABEL,
        'header': SUSPEND_HEADER,
        'param_mask': SUSPEND_BIT_MASK,
        'bit_mask': SUSPEND_BIT_MASK,
        'applied_mask': fields['daemon_mask'],
        'daemon_bit_mask_after': fields['daemon_mask'],
        'default_daemon_mask_used': fields['default_daemon_mask'],
        'status_indices_set_suspended': selected,
        'suspend_counter_indices_incremented': selected,
        'suspend_counter_values_after': [fields['suspend_counters'][index]
                                         for index in selected],
        'first_suspend_only': True,
        'resumed': False,
        'result_success': 0,
        'counter_before': counter,
        'counter_after': new_counter,
        'host_state_only': True,
        'real_daemon_process': False,
        'network_io': False,
        'source_line': SUSPEND_RULE,
    }
    return new_counter, last_application


def expected_record_after_suspend(record):
    """Independent expectation of the record after command 0x06/bit mask 0x6.

    A SECOND, literal implementation: it does not call :func:`_assign_suspend`,
    :func:`_suspend_preconditions` or any live writer, so a defective live
    mutator (wrong ``daemon_bit_mask``, a ``Suspended`` written to an unselected
    slot, a counter reset instead of incremented) makes expected and actual
    differ and the deferred transaction rolls back.  The literal values are the
    pinned source's own: ``0xF & ~0x6 = 0x9``, ``Suspended = 3`` and the first
    suspend turning the known birth counter 0 into 1.
    """
    if not isinstance(record, dict):
        raise TypeError('the daemon record must be a dict')
    fields = record['fields']
    knownness = record['knownness']
    if not isinstance(fields, dict) or not isinstance(knownness, dict):
        raise TypeError('the daemon record needs fields/knownness maps')
    for key in FIELDS:
        if key not in fields or key not in knownness:
            raise KeyError('the daemon record is missing the logical field ' + key)
    if len(fields['daemon_status']) != DAEMON_STATUS_COUNT:
        raise ValueError('daemon_status must have four slots')
    if len(fields['suspend_counters']) != DAEMON_STATUS_COUNT:
        raise ValueError('suspend_counters must have four slots')
    if fields['default_daemon_mask'] != OVERRIDE_ALL_MASK:
        raise ValueError('the expectation only covers the 0xF default mask after 0x14')
    for index in SUSPEND_SELECTED_INDICES:
        if fields['suspend_counters'][index] != 0:
            raise ValueError(f'suspend counter {index} is not the first suspend')
    counter = record['commands_applied']
    if type(counter) is not int:
        raise TypeError('commands_applied must be an int')
    expected = copy.deepcopy(record)
    values = expected['fields']
    known = expected['knownness']
    # Literal delta of the pinned SuspendDaemons lines.
    values['daemon_mask'] = SUSPEND_RESULT_MASK
    known['daemon_mask'] = SUSPEND_MASK_PROVENANCE
    for index in SUSPEND_SELECTED_INDICES:
        values['suspend_counters'][index] = 1
        known['suspend_counters'][index] = SUSPEND_COUNTER_PROVENANCE
        values['daemon_status'][index] = DAEMON_STATUS_SUSPENDED
        known['daemon_status'][index] = SUSPEND_STATUS_PROVENANCE
    independent = _independent_known_list(known)
    expected['known_fields'] = independent
    expected['unknown_fields'] = [key for key in
                                  ('default_daemon_mask', 'daemon_mask',
                                   'daemon_status', 'suspend_counters', 'exclusive',
                                   'lock', 'scan_interval', 'retry_interval')
                                  if key not in independent]
    new_counter = counter + 1
    expected['commands_applied'] = new_counter
    expected['last_application'] = {
        'command_id': COMMAND_SUSPEND_DAEMONS,
        'command_label': SUSPEND_LABEL,
        'header': SUSPEND_HEADER,
        'param_mask': SUSPEND_BIT_MASK,
        'bit_mask': SUSPEND_BIT_MASK,
        'applied_mask': SUSPEND_RESULT_MASK,
        'daemon_bit_mask_after': SUSPEND_RESULT_MASK,
        'default_daemon_mask_used': OVERRIDE_ALL_MASK,
        'status_indices_set_suspended': list(SUSPEND_SELECTED_INDICES),
        'suspend_counter_indices_incremented': list(SUSPEND_SELECTED_INDICES),
        'suspend_counter_values_after': [1 for _ in SUSPEND_SELECTED_INDICES],
        'first_suspend_only': True,
        'resumed': False,
        'result_success': 0,
        'counter_before': counter,
        'counter_after': new_counter,
        'host_state_only': True,
        'real_daemon_process': False,
        'network_io': False,
        'source_line': SUSPEND_RULE,
    }
    return expected


class NdmDaemonState:
    """The live host-model daemon state (unknown values are ``None``, never 0).

    ``suspend_counters_zero=True`` is the EXPLICIT birth policy of the
    ``azahar-counter-zero-state`` mode: the four suspend counters are known ``0``
    with per-slot provenance from the moment the state object exists (i.e. when
    the backend/controller is built, before the first guest instruction).  There
    is deliberately NO lazy zeroing at any suspend/read site and the default
    (old policy) state keeps every counter unknown ``None``.
    """

    def __init__(self, *, policy: str = POLICY_AZAHAR_OVERRIDE_ALL_STATE,
                 source: str = SOURCE, source_mask_rule: str = SOURCE_MASK_RULE,
                 note: str = HOST_STATE_NOTE, implemented=COMMANDS_IMPLEMENTED,
                 command_label: str = COMMAND_LABEL,
                 suspend_counters_zero: bool = False) -> None:
        self.fields = _empty_fields()
        self.knownness = _unknown_knownness()
        self.commands_applied = 0
        self.last_application = None
        self.policy = policy
        self.source = source
        self.source_mask_rule = source_mask_rule
        self.note = note
        self.implemented = tuple(implemented)
        self.command_label = command_label
        self.birth_policy = None
        if suspend_counters_zero:
            self._birth_counter_zero()

    def _birth_counter_zero(self) -> None:
        """The birth-time policy: known 0 counters, with provenance, exactly once."""
        if (self.birth_policy is not None or self.commands_applied != 0
                or self.last_application is not None):
            raise RuntimeError('the suspend-counter birth policy is set only at birth')
        for index in range(DAEMON_STATUS_COUNT):
            self.fields['suspend_counters'][index] = 0
            self.knownness['suspend_counters'][index] = (
                COUNTER_ZERO_PROVENANCE.format(index))
        self.birth_policy = COUNTER_ZERO_BIRTH_POLICY

    def record(self):
        return _record_from(self.fields, self.knownness, self.commands_applied,
                            self.last_application, policy=self.policy,
                            source=self.source,
                            source_mask_rule=self.source_mask_rule, note=self.note,
                            birth_policy=self.birth_policy,
                            implemented=self.implemented,
                            command_label=self.command_label)

    def apply_override_all(self, decision):
        """Write the source assignment exactly once and return the new record."""
        if not isinstance(decision, dict) or decision.get('ok') is not True:
            raise ValueError('ndm override state assignment without an accepted decision')
        mask = decision.get('mask')
        if type(mask) is not int or mask != OVERRIDE_ALL_MASK:
            raise ValueError(f'refusing to assign an unsupported override mask {mask!r}')
        self.commands_applied, self.last_application = _assign_override(
            self.fields, self.knownness, self.commands_applied, mask)
        return self.record()

    def apply_suspend_daemons(self, decision):
        """Write the pinned SuspendDaemons assignment for the first suspend."""
        if not isinstance(decision, dict) or decision.get('ok') is not True:
            raise ValueError('ndm suspend state assignment without an accepted decision')
        bit_mask = decision.get('bit_mask')
        if type(bit_mask) is not int or bit_mask != SUSPEND_BIT_MASK:
            raise ValueError(f'refusing to assign an unsupported suspend bit mask '
                             f'{bit_mask!r}')
        self.commands_applied, self.last_application = _assign_suspend(
            self.fields, self.knownness, self.commands_applied, bit_mask)
        return self.record()

    def snapshot(self):
        """Data-only undo snapshot of every field/counter (no live object)."""
        return {'fields': copy.deepcopy(self.fields),
                'knownness': copy.deepcopy(self.knownness),
                'commands_applied': self.commands_applied,
                'last_application': copy.deepcopy(self.last_application)}

    def restore(self, snapshot):
        self.fields.clear()
        self.fields.update(copy.deepcopy(snapshot['fields']))
        self.knownness.clear()
        self.knownness.update(copy.deepcopy(snapshot['knownness']))
        self.commands_applied = snapshot['commands_applied']
        self.last_application = copy.deepcopy(snapshot['last_application'])


class DaemonController(ABC):
    """The replaceable daemon-control interface (abstract contract).

    A future REAL implementation (daemon process/IPC/network) subclasses this and
    is passed to ``NdmUserBackend``.  The deferred transaction only calls these
    methods plus the standard record shape (:data:`RECORD_CONTRACT`); it never
    reads the backend's internal state object, so a backend may use any internal
    structure.

    * ``prepare(snapshot) -> dict`` is READ-ONLY: an ``ok`` decision is a plan.
    * ``apply(decision) -> dict`` is the ONE state-changing step; it must return
      ``{'record': <post record>, 'counter': <int>, ...}``.
    * ``expected_after(decision, before_record) -> dict`` is a READ-ONLY,
      independent expectation of the post record (it must NOT call ``apply`` or a
      shared mutator; a backend that cannot express this independently must not
      accept the decision).
    * ``snapshot()/restore(snapshot)`` are the complete undo of the internal
      state (data only, no live objects).
    * ``record()`` returns the standard record of the CURRENT state.
    * ``business_rpc_record()`` returns what this backend can really answer.
    """

    policy = POLICY_NONE
    host_state_only = True
    state = None
    implemented_commands: tuple[int, ...] = ()
    #: ``((command id, label), ...)`` of the commands this backend really
    #: answers; the kernel builds its ``known_command_labels`` from THIS
    #: declaration, so the business layer never hard-codes a concrete backend
    #: class.  A tuple (not a mutable dict) so a shared class attribute cannot be
    #: mutated by a caller.
    command_labels: tuple[tuple[int, str], ...] = ()

    @abstractmethod
    def prepare(self, snapshot) -> dict:
        """Read-only decision for ONE IPC request snapshot."""

    @abstractmethod
    def apply(self, decision) -> dict:
        """Perform the single state change; return the standard result dict."""

    @abstractmethod
    def expected_after(self, decision, before_record) -> dict:
        """Independent (mutator-free) expected post record."""

    @abstractmethod
    def record(self) -> dict:
        """The standard record of the current state."""

    @abstractmethod
    def business_rpc_record(self) -> dict:
        """The business-RPC policy of THIS backend (what it can really answer)."""

    @abstractmethod
    def snapshot(self) -> dict | None:
        """Data-only undo snapshot of the internal state."""

    @abstractmethod
    def restore(self, snapshot) -> None:
        """Restore the internal state from ``snapshot()``."""

    def as_record(self):
        return {'policy': self.policy, 'host_state_only': True,
                'replaceable_interface': 'DaemonController',
                'backend_type': type(self).__name__,
                'record_contract': list(RECORD_CONTRACT)}


class FailClosedBackend(DaemonController):
    """Default backend: every ``ndm:u`` business command is refused, no state."""

    policy = POLICY_NONE

    def prepare(self, snapshot):
        command = None
        header = getattr(snapshot, 'header', None) if snapshot is not None else None
        if header is not None and header.known and header.value is not None:
            command = header.value >> 16
        return {'ok': False, 'reason': 'ndm_command_unimplemented',
                'detail': ('ndm:u business RPC is not modeled: registration + session '
                           'lifecycle only; no reply, Result code, daemon state or '
                           'completion is fabricated'),
                'command_id': command, 'implemented_commands': [],
                'ndm_daemons_policy': self.policy}

    def apply(self, decision):
        raise RuntimeError('the fail-closed NDM backend has no state to apply')

    def expected_after(self, decision, before_record):
        raise RuntimeError('the fail-closed NDM backend has no expected transition')

    def record(self):
        return dict(ndm_service_3ds.DAEMON_STATE)

    def business_rpc_record(self) -> dict:
        return dict(ndm_service_3ds.BUSINESS_RPC)

    def snapshot(self) -> dict | None:
        return None

    def restore(self, snapshot) -> None:
        raise RuntimeError('the fail-closed NDM backend has no state to restore')


class AzaharStateOnlyBackend(DaemonController):
    """Host-state-only backend for command 0x14 with the exact mask 0xF."""

    policy = POLICY_AZAHAR_OVERRIDE_ALL_STATE
    implemented_commands = COMMANDS_IMPLEMENTED
    command_labels = ((COMMAND_OVERRIDE_DEFAULT_DAEMONS, COMMAND_LABEL),)

    def __init__(self) -> None:
        self.state = NdmDaemonState()

    def prepare(self, snapshot):
        if snapshot is None:
            return _refuse('ndm_request_unreadable',
                           'the NDM request could not be read from the guest TLS '
                           'command buffer; nothing is answered')
        header = snapshot.header
        if not header.known or header.value is None:
            return _refuse('ndm_request_header_unknown',
                           'the 4-byte IPC header was not fully written by the guest; '
                           'no command is inferred')
        value = header.value
        command = value >> 16
        normal = (value >> 6) & 0x3F
        translate = value & 0x3F
        if translate:
            return _refuse('ndm_translate_params_not_supported',
                           'this host-state subset implements no translate parameters',
                           command_id=command, translate_words=translate)
        if value != OVERRIDE_HEADER:
            return _refuse('ndm_command_not_host_state_supported',
                           (f'header {value:#010x} is not the exact '
                            f'{OVERRIDE_HEADER:#010x} OverrideDefaultDaemons header '
                            '(translate 0, normal 1, command 0x14); refused before '
                            'any state change'),
                           command_id=command, header=value, normal_words=normal)
        if len(snapshot.translate_words):
            return _refuse('ndm_translate_params_not_supported',
                           'a translate parameter word is present', command_id=command)
        words = snapshot.normal_words
        if len(words) != 1:
            return _refuse('ndm_override_param_shape',
                           f'OverrideDefaultDaemons carries exactly one normal word; '
                           f'got {len(words)}', command_id=command)
        word = words[0]
        if not word.known or word.value is None or type(word.value) is not int:
            return _refuse('ndm_override_param_unknown',
                           ('the mask parameter word was not fully written by the '
                            'guest (or is not a u32); an unknown word is never '
                            'treated as zero or as a mask'), command_id=command)
        if not 0 <= word.value <= 0xFFFFFFFF:
            return _refuse('ndm_override_param_out_of_range',
                           'the parameter is not a u32 word', command_id=command)
        if word.value != OVERRIDE_ALL_MASK:
            return _refuse('ndm_override_mask_not_supported',
                           (f'OverrideDefaultDaemons mask {word.value:#x} is not the '
                            f'only value this host-state model supports '
                            f'({OVERRIDE_ALL_MASK:#x}); high bits are NOT masked on '
                            'the caller\'s behalf'),
                           command_id=command, param_mask=word.value)
        return {'ok': True, **_wire_fields(value, word.value, KIND_OVERRIDE,
                                           COMMAND_OVERRIDE_DEFAULT_DAEMONS),
                'command_label': COMMAND_LABEL,
                'normal_words': 1, 'translate_words': 0,
                'mask': word.value, 'request_byte_count': 8,
                'ndm_daemons_policy': self.policy,
                'source': SOURCE, 'source_mask_rule': SOURCE_MASK_RULE,
                'host_state_only': True, 'real_daemon_process': False,
                'network_io': False}

    def apply(self, decision):
        if not isinstance(decision, dict) or decision.get('ok') is not True:
            raise ValueError('ndm override apply without an accepted decision')
        self.state.apply_override_all(decision)
        record = self.record()
        # STANDARD result contract: the transaction uses only these keys.
        return {'record': record, 'counter': record['commands_applied'],
                'changed_fields': ['default_daemon_mask', 'daemon_mask',
                                   'daemon_status'],
                'host_state_only': True}

    def expected_after(self, decision, before_record):
        """Independent literal expectation (delegates to the mutator-free helper)."""
        if not isinstance(decision, dict) or decision.get('ok') is not True:
            raise ValueError('ndm override expectation without an accepted decision')
        if type(decision.get('mask')) is not int \
                or decision.get('mask') != OVERRIDE_ALL_MASK:
            raise ValueError('ndm override expectation for an unsupported mask')
        return expected_record_after(before_record)

    def record(self):
        record = self.state.record()
        record['backend_type'] = type(self).__name__
        record['replaceable_interface'] = 'DaemonController'
        return record

    def business_rpc_record(self) -> dict:
        return {'implemented_command_ids': list(COMMANDS_IMPLEMENTED),
                'source_documented_command_ids': list(ndm_service_3ds.SOURCE_COMMAND_IDS),
                'host_state_only': True,
                'real_daemon_process': False,
                'network_io': False,
                'command_label': COMMAND_LABEL,
                'accepted_header': OVERRIDE_HEADER,
                'accepted_param_mask': OVERRIDE_ALL_MASK,
                'refusal_reason': 'ndm_command_not_host_state_supported',
                'reply_sent_on_refusal': False,
                'result_code_fabricated': False,
                'policy': ('exactly one command (0x14 OverrideDefaultDaemons) with a '
                           'fully guest-written u32 param of exactly 0xF is answered with '
                           'the pinned source assignment; every other command, header, '
                           'type or mask fails closed without a state change')}

    def snapshot(self) -> dict:
        return self.state.snapshot()

    def restore(self, snapshot):
        self.state.restore(snapshot)


class AzaharCounterZeroStateBackend(DaemonController):
    """Host-state-only backend for command 0x14/0xF AND the first 0x06/0x6.

    This is the DEFAULT-OFF second policy (``azahar-counter-zero-state``).  It
    differs from :class:`AzaharStateOnlyBackend` in exactly two respects:

    * its state is BORN with the four ``daemon_suspend_counter`` slots KNOWN
      ``0`` (pinned ``ndm_u.h:270`` zero-initialisation, adopted as an
      explicit operator-approved startup policy and recorded per slot);
    * it therefore also answers ``0x06 SuspendDaemons`` with the exact bit mask
      ``0x6``, but ONLY for the first suspend of the two selected slots.

    It is still NOT a daemon implementation: no daemon process, socket, network,
    PID binding or hardware daemon state is involved, and only the values the
    pinned source assigns for these exact requests are written.
    """

    policy = POLICY_AZAHAR_COUNTER_ZERO_STATE
    implemented_commands = COMMANDS_IMPLEMENTED_COUNTER_ZERO
    command_labels = ((COMMAND_OVERRIDE_DEFAULT_DAEMONS, COMMAND_LABEL),
                      (COMMAND_SUSPEND_DAEMONS, SUSPEND_LABEL))

    def __init__(self) -> None:
        self.state = NdmDaemonState(
            policy=self.policy, source=SOURCE_COUNTER_ZERO,
            source_mask_rule=SOURCE_COUNTER_ZERO_RULE, note=COUNTER_ZERO_NOTE,
            implemented=COMMANDS_IMPLEMENTED_COUNTER_ZERO,
            command_label='host-state-only OverrideDefaultDaemons + SuspendDaemons',
            suspend_counters_zero=True)

    # -- read-only decision -------------------------------------------------
    def prepare(self, snapshot):
        implemented = COMMANDS_IMPLEMENTED_COUNTER_ZERO
        if snapshot is None:
            return _refuse('ndm_request_unreadable',
                           'the NDM request could not be read from the guest TLS '
                           'command buffer; nothing is answered', implemented)
        header = snapshot.header
        if not header.known or header.value is None:
            return _refuse('ndm_request_header_unknown',
                           'the 4-byte IPC header was not fully written by the guest; '
                           'no command is inferred', implemented)
        value = header.value
        command = value >> 16
        normal = (value >> 6) & 0x3F
        translate = value & 0x3F
        if translate:
            return _refuse('ndm_translate_params_not_supported',
                           'this host-state subset implements no translate parameters',
                           implemented, command_id=command, translate_words=translate)
        if value == OVERRIDE_HEADER:
            return self._prepare_override(snapshot, value, command, normal)
        if value == SUSPEND_HEADER:
            return self._prepare_suspend(snapshot, value, command, normal)
        return _refuse('ndm_command_not_host_state_supported',
                       (f'header {value:#010x} is neither the exact '
                        f'{OVERRIDE_HEADER:#010x} OverrideDefaultDaemons header nor the '
                        f'exact {SUSPEND_HEADER:#010x} SuspendDaemons header (translate '
                        '0, normal 1); refused before any state change'),
                       implemented, command_id=command, header=value,
                       normal_words=normal, implemented_commands=list(implemented))

    def _prepare_override(self, snapshot, value, command, normal):
        implemented = COMMANDS_IMPLEMENTED_COUNTER_ZERO
        if len(snapshot.translate_words):
            return _refuse('ndm_translate_params_not_supported',
                           'a translate parameter word is present', implemented,
                           command_id=command)
        words = snapshot.normal_words
        if len(words) != 1:
            return _refuse('ndm_override_param_shape',
                           f'OverrideDefaultDaemons carries exactly one normal word; '
                           f'got {len(words)}', implemented, command_id=command)
        word = words[0]
        if not word.known or word.value is None or type(word.value) is not int:
            return _refuse('ndm_override_param_unknown',
                           ('the mask parameter word was not fully written by the '
                            'guest (or is not a u32); an unknown word is never '
                            'treated as zero or as a mask'), implemented,
                           command_id=command)
        if not 0 <= word.value <= 0xFFFFFFFF:
            return _refuse('ndm_override_param_out_of_range',
                           'the parameter is not a u32 word', implemented,
                           command_id=command)
        if word.value != OVERRIDE_ALL_MASK:
            return _refuse('ndm_override_mask_not_supported',
                           (f'OverrideDefaultDaemons mask {word.value:#x} is not the '
                            f'only value this host-state model supports '
                            f'({OVERRIDE_ALL_MASK:#x}); high bits are NOT masked on '
                            "the caller's behalf"), implemented,
                           command_id=command, param_mask=word.value)
        return {'ok': True,
                **_wire_fields(value, word.value, KIND_OVERRIDE,
                               COMMAND_OVERRIDE_DEFAULT_DAEMONS),
                'command_label': COMMAND_LABEL, 'normal_words': 1,
                'translate_words': 0, 'mask': word.value, 'request_byte_count': 8,
                'ndm_daemons_policy': self.policy, 'source': SOURCE,
                'source_mask_rule': SOURCE_MASK_RULE, 'host_state_only': True,
                'real_daemon_process': False, 'network_io': False,
                'implemented_commands': list(implemented)}

    def _prepare_suspend(self, snapshot, value, command, normal):
        implemented = COMMANDS_IMPLEMENTED_COUNTER_ZERO
        if len(snapshot.translate_words):
            return _refuse('ndm_translate_params_not_supported',
                           'a translate parameter word is present', implemented,
                           command_id=command)
        words = snapshot.normal_words
        if len(words) != 1:
            return _refuse('ndm_suspend_param_shape',
                           f'SuspendDaemons carries exactly one normal word; got '
                           f'{len(words)}', implemented, command_id=command)
        word = words[0]
        if not word.known or word.value is None or type(word.value) is not int:
            return _refuse('ndm_suspend_param_unknown',
                           ('the bit mask parameter word was not fully written by the '
                            'guest (or is not a u32); an unknown word is never treated '
                            'as zero or as a mask'), implemented, command_id=command)
        if not 0 <= word.value <= 0xFFFFFFFF:
            return _refuse('ndm_suspend_param_out_of_range',
                           'the parameter is not a u32 word', implemented,
                           command_id=command)
        if word.value != SUSPEND_BIT_MASK:
            return _refuse('ndm_suspend_mask_not_supported',
                           (f'SuspendDaemons bit mask {word.value:#x} is not the only '
                            f'value this host-state model supports '
                            f'({SUSPEND_BIT_MASK:#x}); high bits are NOT masked on the '
                            "caller's behalf"), implemented,
                           command_id=command, param_mask=word.value)
        refusal = _suspend_preconditions(self.state.fields, self.state.knownness)
        if refusal is not None:
            return _refuse(refusal[0], refusal[1], implemented,
                           command_id=command, param_mask=word.value,
                           first_suspend_only=True)
        return {'ok': True,
                **_wire_fields(value, word.value, KIND_SUSPEND,
                               COMMAND_SUSPEND_DAEMONS),
                'command_label': SUSPEND_LABEL, 'normal_words': 1,
                'translate_words': 0, 'bit_mask': word.value, 'request_byte_count': 8,
                'ndm_daemons_policy': self.policy, 'source': SUSPEND_SOURCE,
                'source_mask_rule': SUSPEND_RULE,
                'birth_policy': COUNTER_ZERO_BIRTH_POLICY,
                'first_suspend_only': True, 'host_state_only': True,
                'real_daemon_process': False, 'network_io': False,
                'implemented_commands': list(implemented)}

    # -- the one state-changing step ---------------------------------------
    def apply(self, decision):
        if not isinstance(decision, dict) or decision.get('ok') is not True:
            raise ValueError('ndm daemons apply without an accepted decision')
        command = decision.get('command_id')
        if command == COMMAND_OVERRIDE_DEFAULT_DAEMONS:
            self.state.apply_override_all(decision)
            changed = ['default_daemon_mask', 'daemon_mask', 'daemon_status']
        elif command == COMMAND_SUSPEND_DAEMONS:
            if type(decision.get('bit_mask')) is not int \
                    or decision.get('bit_mask') != SUSPEND_BIT_MASK:
                raise ValueError('ndm suspend apply for an unsupported bit mask')
            self.state.apply_suspend_daemons(decision)
            changed = ['daemon_mask', 'daemon_status', 'suspend_counters']
        else:
            raise ValueError(f'refusing to apply an unsupported ndm command {command!r}')
        record = self.record()
        return {'record': record, 'counter': record['commands_applied'],
                'changed_fields': changed, 'host_state_only': True}

    def expected_after(self, decision, before_record):
        """Independent, mutator-free expectation for the accepted command."""
        if not isinstance(decision, dict) or decision.get('ok') is not True:
            raise ValueError('ndm daemons expectation without an accepted decision')
        command = decision.get('command_id')
        if command == COMMAND_OVERRIDE_DEFAULT_DAEMONS:
            if (type(decision.get('mask')) is not int
                    or decision.get('mask') != OVERRIDE_ALL_MASK):
                raise ValueError('ndm override expectation for an unsupported mask')
            return expected_record_after(before_record)
        if command == COMMAND_SUSPEND_DAEMONS:
            if (type(decision.get('bit_mask')) is not int
                    or decision.get('bit_mask') != SUSPEND_BIT_MASK):
                raise ValueError('ndm suspend expectation for an unsupported bit mask')
            return expected_record_after_suspend(before_record)
        raise ValueError(f'no expectation for the unsupported ndm command {command!r}')

    def record(self):
        record = self.state.record()
        record['backend_type'] = type(self).__name__
        record['replaceable_interface'] = 'DaemonController'
        return record

    def business_rpc_record(self) -> dict:
        return {'implemented_command_ids': list(COMMANDS_IMPLEMENTED_COUNTER_ZERO),
                'source_documented_command_ids': list(ndm_service_3ds.SOURCE_COMMAND_IDS),
                'host_state_only': True,
                'real_daemon_process': False,
                'network_io': False,
                'command_label': ('host-state-only OverrideDefaultDaemons + '
                                  'SuspendDaemons'),
                'accepted_headers': [OVERRIDE_HEADER, SUSPEND_HEADER],
                'accepted_param_masks': {'0x14': OVERRIDE_ALL_MASK,
                                         '0x06': SUSPEND_BIT_MASK},
                'birth_policy': COUNTER_ZERO_BIRTH_POLICY,
                'birth_policy_source': COUNTER_ZERO_SOURCE,
                'first_suspend_only': True,
                'refusal_reason': 'ndm_command_not_host_state_supported',
                'reply_sent_on_refusal': False,
                'result_code_fabricated': False,
                'policy': ('command 0x14 with an exact 0xF mask AND command 0x06 with '
                           'an exact 0x6 bit mask (first suspend only, from the birth '
                           'counter 0) are answered with the pinned source assignments; '
                           'every other command, header, type, mask, repeated suspend or '
                           'unknown counter fails closed without a state change')}

    def snapshot(self) -> dict:
        return self.state.snapshot()

    def restore(self, snapshot):
        self.state.restore(snapshot)


_BACKENDS = {POLICY_NONE: FailClosedBackend,
             POLICY_AZAHAR_OVERRIDE_ALL_STATE: AzaharStateOnlyBackend,
             POLICY_AZAHAR_COUNTER_ZERO_STATE: AzaharCounterZeroStateBackend}


def controller_for(policy):
    """Build the controller for a policy; an unknown policy is a hard error."""
    if policy not in _BACKENDS:
        raise ValueError(f'unknown ndm-daemons policy {policy!r} (known: '
                         + ', '.join(POLICIES) + ')')
    return _BACKENDS[policy]()
