"""Host-state-only NDM daemon controller: ONE replaceable interface + two backends.

This module is the *replacement seam* for the ``ndm:u`` daemon state.  A real
background-daemon implementation (a process, a socket, a network peer) can be
added later by implementing :class:`DaemonController` and passing it to
:class:`kernel_3ds.NdmUserBackend`; the kernel and the deferred stopped-engine
transaction only talk to that interface.  Nothing in the business layer hard-codes
the state-only policy.

Two backends exist today:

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
        ``enum class DaemonStatus { Idle = 1, ... }`` and
        ``enum class DaemonMask { CEC = 1, BOSS = 2, NIM = 4, FRIEND = 8, All = 0xF }``
        (four status slots, indexed by the mask bit).
"""
from __future__ import annotations

import copy
from abc import ABC, abstractmethod

import ndm_service_3ds

POLICY_NONE = 'none'
POLICY_AZAHAR_OVERRIDE_ALL_STATE = 'azahar-override-all-state'
POLICIES = (POLICY_NONE, POLICY_AZAHAR_OVERRIDE_ALL_STATE)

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
COMMAND_LABEL = 'host-state-only OverrideDefaultDaemons'
COMMANDS_IMPLEMENTED = (COMMAND_OVERRIDE_DEFAULT_DAEMONS,)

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


def _refuse(reason, detail, **extra):
    return {'ok': False, 'reason': reason, 'detail': detail,
            'implemented_commands': list(COMMANDS_IMPLEMENTED), **extra}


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


def _record_from(fields, knownness, counter, last_application):
    return {'policy': POLICY_AZAHAR_OVERRIDE_ALL_STATE,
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
            'implemented_commands': list(COMMANDS_IMPLEMENTED),
            'command_label': COMMAND_LABEL,
            'source': SOURCE,
            'source_mask_rule': SOURCE_MASK_RULE,
            'status_idle_value': DAEMON_STATUS_IDLE,
            'status_count': DAEMON_STATUS_COUNT,
            'note': HOST_STATE_NOTE}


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


class NdmDaemonState:
    """The live host-model daemon state (unknown values are ``None``, never 0)."""

    def __init__(self) -> None:
        self.fields = _empty_fields()
        self.knownness = _unknown_knownness()
        self.commands_applied = 0
        self.last_application = None

    def record(self):
        return _record_from(self.fields, self.knownness, self.commands_applied,
                            self.last_application)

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
        return {'ok': True, 'command_id': COMMAND_OVERRIDE_DEFAULT_DAEMONS,
                'command_label': COMMAND_LABEL, 'header': value,
                'normal_words': 1, 'translate_words': 0,
                'mask': word.value, 'request_bytes': 8,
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


_BACKENDS = {POLICY_NONE: FailClosedBackend,
             POLICY_AZAHAR_OVERRIDE_ALL_STATE: AzaharStateOnlyBackend}


def controller_for(policy):
    """Build the controller for a policy; an unknown policy is a hard error."""
    if policy not in _BACKENDS:
        raise ValueError(f'unknown ndm-daemons policy {policy!r} (known: '
                         + ', '.join(POLICIES) + ')')
    return _BACKENDS[policy]()
