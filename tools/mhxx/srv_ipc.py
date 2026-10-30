"""``srv:`` IPC records and exact RegisterClient evaluator.

The separate explicit app-notifications profile adds command2 through the
kernel/notification helpers; it never uses RegisterClient as PM registration.

Compatibility source (not a Nintendo capture)
---------------------------------------------
The semantics implemented here are the *Luma3DS sysmodule* ``sm`` (TuxSH's
open-source ``3ds_sm`` replacement, MIT), ``sysmodules/sm/source/srv.c:20-31``
(sha256 ``e6737358b405cc86da91a9071bd009b30f2dda5e86e9cd833cde450c70ffdd4e``,
Luma3DS ``master`` = ``cef6015b5d7005e51675855ff8b451299dcf5706``)::

    case 1:
        if(cmdbuf[0] == IPC_MakeHeader(1,0,2) && cmdbuf[1] == IPC_Desc_CurProcessId())
        {
            sessionData->pid = cmdbuf[2];
            cmdbuf[0] = IPC_MakeHeader(1,1,0);
            cmdbuf[1] = 0;
        }
        else goto invalid_command;

Three properties of that branch drive this module:

1. the header is matched as a **whole word** (``0x00010002``: command id 1,
   0 normal words, 2 translate words). A header with an extra parameter count
   or a non-zero unused field (bits 12..15) is a DIFFERENT word and is not the
   command -- so the match cannot be reduced to "command id == 1";
2. the descriptor word is matched as a whole word against ``0x20``
   (``IPC_Desc_CurProcessId``, one CallingPid word);
3. the only state change is ``sessionData->pid = cmdbuf[2]`` -- binding the
   session to the caller PID -- plus the reply ``IPC_MakeHeader(1,1,0) / 0``.

``cmdbuf[2]`` is NOT data from the client: libctru never writes it
(``source/srv.c:82-92``) and its documentation calls it "a placeholder that
will be replaced by the current process ID by the kernel"
(``include/3ds/ipc.h:63-67``). Luma reads it because the kernel has already
translated the CallingPid descriptor into the caller's process id. This host
therefore NEVER reads the guest placeholder word: the server-side translated
request is built from this kernel's own process identity (see
``ProcessIdentity`` in kernel_3ds), exactly like the reference kernel writes
``cmd_buf[i++] = src_process.process_id`` (azahar ``hle_ipc.cpp:203-205``).

What is deliberately NOT here
-----------------------------
* No other ``srv:`` command (GetServiceHandle, IsServiceRegistered, GetPort,
  EnableNotification, ...), no ``srv:pm`` command, no PM registration, no
  service-ACL table. Luma's own ACL check is compiled out
  (``services.c:39-46`` ``checkServiceAccess`` returns true unconditionally),
  so this module binds NO privilege and no ACL: binding a PID to a session is
  not a grant.
* No fallback error reply. Luma answers an invalid/unknown command with
  ``0x00000040 / 0xD9001830`` and Azahar's stub answers an unimplemented
  command with a fabricated success (``service.cpp:155-186`` "Hack - ignore
  error"). Both are *reply* policies; this host produces NO reply at all for
  anything but the one verified command -- the run stops instead. That is the
  only policy that cannot be mistaken for a service that works.
* No general IPC interpreter: there is exactly one entry point
  (:func:`evaluate_register_client`) and exactly one command it can accept.
"""

from __future__ import annotations

from dataclasses import dataclass, field

# IPC header bit layout (azahar src/core/hle/ipc.h:38-43 `union Header`;
# libctru include/3ds/ipc.h:29-31 `IPC_MakeHeader(id, normal, translate)`).
IPC_TRANSLATE_WORDS_SHIFT = 0
IPC_TRANSLATE_WORDS_MASK = 0x3F
IPC_NORMAL_WORDS_SHIFT = 6
IPC_NORMAL_WORDS_MASK = 0x3F
IPC_COMMAND_ID_SHIFT = 16
IPC_COMMAND_ID_MASK = 0xFFFF
# bits 12..15 are unused by the reference header; a non-zero value makes the
# word a DIFFERENT word, which the whole-word match below rejects.
IPC_HEADER_UNUSED_SHIFT = 12
IPC_HEADER_UNUSED_MASK = 0xF

#: Luma srv.c:24 `IPC_MakeHeader(1,0,2)` -- the ONLY accepted request header.
SRV_COMMAND_REGISTER_CLIENT = 1
#: Luma srv.c:26 `IPC_MakeHeader(1,1,0)` -- the ONLY reply header emitted.
REGISTER_CLIENT_REPLY_NORMAL_WORDS = 1
REGISTER_CLIENT_REPLY_SERVICE_RESULT = 0

#: `IPC_Desc_CurProcessId()` (libctru include/3ds/ipc.h:68-71). Bit 5 marks the
#: CallingPid replacement, the count field is zero -> exactly one following
#: word (3dbrew IPC: bits 26-31 = number of items - 1, bit 5 = replace with
#: PID). The whole word is compared, never a masked subset.
IPC_DESC_CURRENT_PROCESS_ID = 0x20

#: `ResultSuccess` (Luma returns plain 0 in the service-result word).
SRV_RESULT_SUCCESS = 0


def make_ipc_header(command_id: int, normal_words: int, translate_words: int) -> int:
    """Build an IPC header word from its three fields (libctru `IPC_MakeHeader`)."""
    return (((command_id & IPC_COMMAND_ID_MASK) << IPC_COMMAND_ID_SHIFT)
            | ((normal_words & IPC_NORMAL_WORDS_MASK) << IPC_NORMAL_WORDS_SHIFT)
            | ((translate_words & IPC_TRANSLATE_WORDS_MASK)
               << IPC_TRANSLATE_WORDS_SHIFT))


#: `IPC_MakeHeader(1,0,2)` = 0x00010002.
REGISTER_CLIENT_HEADER = make_ipc_header(SRV_COMMAND_REGISTER_CLIENT, 0, 2)
#: `IPC_MakeHeader(1,1,0)` = 0x00010040.
REGISTER_CLIENT_REPLY_HEADER = make_ipc_header(
    SRV_COMMAND_REGISTER_CLIENT, REGISTER_CLIENT_REPLY_NORMAL_WORDS, 0)


@dataclass(frozen=True)
class IpcHeader:
    """One decoded IPC header word (raw value kept: the match is whole-word)."""

    raw: int

    @property
    def command_id(self) -> int:
        return (self.raw >> IPC_COMMAND_ID_SHIFT) & IPC_COMMAND_ID_MASK

    @property
    def normal_words(self) -> int:
        return (self.raw >> IPC_NORMAL_WORDS_SHIFT) & IPC_NORMAL_WORDS_MASK

    @property
    def translate_words(self) -> int:
        return (self.raw >> IPC_TRANSLATE_WORDS_SHIFT) & IPC_TRANSLATE_WORDS_MASK

    @property
    def unused_bits(self) -> int:
        return (self.raw >> IPC_HEADER_UNUSED_SHIFT) & IPC_HEADER_UNUSED_MASK

    @property
    def declared_span_bytes(self) -> int:
        return 4 + 4 * (self.normal_words + self.translate_words)

    def as_record(self) -> dict:
        return {
            'value': hex(self.raw),
            'command_id': self.command_id,
            'normal_params_words': self.normal_words,
            'translate_params_words': self.translate_words,
            'unused_bits_12_15': self.unused_bits,
            'declared_span_bytes': self.declared_span_bytes,
            'whole_word_match_required': True,
            'bitfield_source': ('azahar src/core/hle/ipc.h:38-43 `union Header` '
                                '(bits 0-5 translate words, 6-11 normal words, '
                                '16-31 command id); libctru '
                                'include/3ds/ipc.h:29-31 IPC_MakeHeader'),
        }


@dataclass(frozen=True)
class IpcWord:
    """One declared request word, with its TLS provenance.

    ``known`` means every byte of the word was written by the original guest
    (TLS initialized mask). An unknown word has ``value is None`` -- it is
    never reported as zero, and it is never read from the engine.
    """

    section: str          # 'normal' or 'translate'
    index: int            # index within its section
    address: int
    known: bool
    value: int | None

    def as_record(self) -> dict:
        return {
            'section': self.section,
            'index': self.index,
            'address': hex(self.address),
            'guest_written': self.known,
            'value': None if self.value is None else hex(self.value),
        }


@dataclass(frozen=True)
class RequestSnapshot:
    """A read-only copy of the declared request region of the command buffer.

    Built by the runner from the ORIGINAL guest's TLS command buffer (TLS+0x80,
    0x100 bytes). Only the header and the declared normal/translate words are
    included, and only as far as the guest actually wrote them; the caller of
    this module never sees a zero-filled region.
    """

    command_buffer: int
    span_limit: int
    header: IpcWord
    normal_words: tuple[IpcWord, ...] = ()
    translate_words: tuple[IpcWord, ...] = ()
    capture_note: str = ''

    @property
    def words(self) -> tuple[IpcWord, ...]:
        return self.normal_words + self.translate_words

    def as_record(self) -> dict:
        return {
            'command_buffer': hex(self.command_buffer),
            'span_limit': self.span_limit,
            'capture_note': self.capture_note,
            'header': self.header.as_record(),
            'normal_words': [w.as_record() for w in self.normal_words],
            'translate_words': [w.as_record() for w in self.translate_words],
            'unknown_words_are_not_zero': True,
        }


@dataclass(frozen=True)
class ReplyPlan:
    """The exact bytes the kernel writes back into the client command buffer."""

    address: int
    wire_words: tuple[int, ...]

    @property
    def payload(self) -> bytes:
        return b''.join((w & 0xFFFFFFFF).to_bytes(4, 'little') for w in self.wire_words)

    @property
    def byte_length(self) -> int:
        return len(self.wire_words) * 4

    def as_record(self) -> dict:
        return {
            'address': hex(self.address),
            'wire_words': [hex(w) for w in self.wire_words],
            'payload_hex': self.payload.hex(),
            'byte_length': self.byte_length,
            'header': hex(self.wire_words[0]) if self.wire_words else None,
            'normal_params_words': IpcHeader(self.wire_words[0]).normal_words if self.wire_words else 0,
            'translate_params_words': IpcHeader(self.wire_words[0]).translate_words if self.wire_words else 0,
            'service_result': (self.wire_words[1] if len(self.wire_words) > 1 else None),
            'service_result_name': ('ResultSuccess' if len(self.wire_words) > 1
                                    and self.wire_words[1] == 0 else None),
            'source': ('apt.cpp:384-388 MakeBuilder(3,2), Result0, attrs0 echo, reference state0; '
                       'ipc_helpers.h:176-202 PushCopyObjects COPY descriptor0; 24B'
                       if self.wire_words and self.wire_words[0] == 0x100C2 else
                       'L_srv.c:63-77 GetServiceHandle: header50042, Result0, MoveHandles(1)=0x10, '
                       'single translated client endpoint' if self.wire_words and self.wire_words[0] == 0x50042 else
                       'L_processes.c:25-35/notifications.c:50-66; L_srv.c:33-40: '
                       'IPC_MakeHeader(2,1,2), Result0, IPC_Desc_SharedHandles(1)=0, '
                       'kernel-translated client reference (not service numeric handle)'
                       if len(self.wire_words) == 4 else
                       'Luma sysmodules/sm/source/srv.c:24-26 '
                       '`cmdbuf[0]=IPC_MakeHeader(1,1,0); cmdbuf[1]=0;` -- '
                       'header + ONE normal (untranslated) word, which is why the '
                       'reply header declares 1 normal / 0 translate words '
                       '(the reference kernel copies only the untranslated reply '
                       'words back, hle_ipc.cpp:244-248)'),
        }


@dataclass(frozen=True)
class Decision:
    """The outcome of one request: a reply plan, or a fail-closed refusal.

    ``action`` is ``'reply'`` or ``'refuse'``. A refusal has NO reply plan and
    NO Result code: this host does not invent an error reply.
    """

    action: str
    reason: str | None
    detail: str
    reply: ReplyPlan | None
    translated_words: tuple[int, ...] | None
    record: dict = field(default_factory=dict)

    @property
    def ok(self) -> bool:
        return self.action == 'reply'


def _refuse(reason: str, detail: str, extra: dict) -> Decision:
    record = {'action': 'refuse', 'reason': reason, 'detail': detail,
              'reply': None, 'translated_request': None, **extra}
    return Decision(action='refuse', reason=reason, detail=detail, reply=None,
                    translated_words=None, record=record)


def evaluate_register_client(snapshot: RequestSnapshot | None,
                             owner_pid: int | None) -> Decision:
    """Accept exactly one command -- ``srv:`` command 1 -- or refuse.

    ``owner_pid`` is this host kernel's process identity for the process that
    owns the connected session (``ServerSession.owner_pid``). It is the value
    bound to the session and the value written into the SERVER-SIDE translated
    request; it is never taken from guest memory or from the request itself.
    """
    if snapshot is None:
        return _refuse('missing_ipc_snapshot',
                       'no validated command-buffer snapshot was supplied, so no '
                       'request can be interpreted and no reply is produced', {})
    hdr_word = snapshot.header
    if not hdr_word.known or hdr_word.value is None:
        return _refuse('uninitialized_command_header',
                       ('the 4-byte command header was not fully written by the '
                        'guest; it is UNKNOWN (never treated as zero), so no header '
                        'is decoded and no reply is produced'),
                       {'header': hdr_word.as_record()})
    header = IpcHeader(hdr_word.value)
    common = {'header': header.as_record(),
              'command_id': header.command_id,
              'declared_span': {'bytes': header.declared_span_bytes,
                                'limit': snapshot.span_limit,
                                'within_limit': (header.declared_span_bytes
                                                 <= snapshot.span_limit)},
              'captured_words': [w.as_record() for w in snapshot.words]}
    if header.declared_span_bytes > snapshot.span_limit:
        return _refuse('declared_span_exceeds_command_buffer',
                       (f'the header declares {header.declared_span_bytes} bytes of '
                        f'header+parameters, past the {snapshot.span_limit:#x}-byte '
                        'TLS command buffer'), common)
    if hdr_word.value != REGISTER_CLIENT_HEADER:
        if header.command_id != SRV_COMMAND_REGISTER_CLIENT:
            return _refuse('unsupported_command',
                           (f'command id {header.command_id} is not the one command '
                            'this host answers (RegisterClient = 1). No reply is '
                            'invented -- neither Luma\'s invalid-command reply nor '
                            'the reference emulator\'s unimplemented-command '
                            '"success"'), common)
        return _refuse('register_client_header_mismatch',
                       (f'command id 1 was requested with header '
                        f'{hdr_word.value:#010x}, but the only accepted RegisterClient '
                        f'header is {REGISTER_CLIENT_HEADER:#010x} '
                        '(0 normal / 2 translate words, unused bits 12-15 zero). '
                        'The header is matched as a WHOLE WORD: a different '
                        'parameter count or a non-zero unused field is not the '
                        'command'), common)
    # Exact header 0x00010002 => exactly 1 normal? no: 0 normal, 2 translate.
    if len(snapshot.translate_words) != 2 or snapshot.normal_words:
        return _refuse('request_shape_mismatch',
                       ('the snapshot does not carry exactly the two declared '
                        'translate words of header 0x00010002'),
                       common)
    desc = snapshot.translate_words[0]
    if not desc.known or desc.value is None:
        return _refuse('unverified_descriptor_uninitialized',
                       ('translate word 0 (the descriptor) was not fully written by '
                        'the guest; an unverified descriptor is not accepted and no '
                        'reply is produced'),
                       {**common, 'descriptor': desc.as_record()})
    if desc.value != IPC_DESC_CURRENT_PROCESS_ID:
        return _refuse('unverified_descriptor',
                       (f'translate word 0 is {desc.value:#010x}, not the only '
                        f'verified descriptor {IPC_DESC_CURRENT_PROCESS_ID:#010x} '
                        '(`IPC_Desc_CurProcessId`, exactly one CallingPid word), so '
                        'the CallingPid translation is not licensed'),
                       {**common, 'descriptor': desc.as_record()})
    if owner_pid is None:
        return _refuse('no_process_identity',
                       ('this guest kernel has no process identity for the session '
                        'owner, so the CallingPid word cannot be produced and no '
                        'reply is written'), common)
    # The PID placeholder: recorded, NEVER consumed.
    placeholder = snapshot.translate_words[1]
    placeholder_record = {
        'address': hex(placeholder.address),
        'guest_written': placeholder.known,
        'observed_guest_value': (None if placeholder.value is None
                                 else hex(placeholder.value)),
        'consumed': False,
        'used_as_caller_pid': False,
        'note': ('the client placeholder word (command buffer +0x8) is '
                 'NOT read by this host kernel: the CallingPid translation is '
                 'generated in the SERVER-SIDE view from the session owner\'s '
                 'process identity. libctru never writes that word '
                 '(source/srv.c:82-92) and documents it as a kernel-replaced '
                 'placeholder (include/3ds/ipc.h:63-67); the reference kernel '
                 'writes its own src_process.process_id into the SERVER copy '
                 '(hle_ipc.cpp:203-205) and does not store it back to the client'),
    }
    translated = (REGISTER_CLIENT_HEADER, IPC_DESC_CURRENT_PROCESS_ID, owner_pid)
    reply = ReplyPlan(address=snapshot.command_buffer,
                      wire_words=(REGISTER_CLIENT_REPLY_HEADER,
                                  REGISTER_CLIENT_REPLY_SERVICE_RESULT))
    record = {
        'action': 'reply',
        'reason': None,
        'detail': ('RegisterClient accepted: the header is exactly 0x00010002 and '
                   'the descriptor exactly 0x20, so this session is bound to its '
                   'owner process PID and the reply writes 0x00010040 / 0 into the '
                   'client command buffer'),
        'command_id': SRV_COMMAND_REGISTER_CLIENT,
        'command_name': 'RegisterClient',
        'header': header.as_record(),
        'descriptor': desc.as_record(),
        'placeholder': placeholder_record,
        'captured_words': [w.as_record() for w in snapshot.words],
        'translated_request': {
            'words': [hex(w) for w in translated],
            'provenance': ('server-side view only: words 0-1 are the VERIFIED guest '
                           'words (0x00010002 header, 0x20 CallingPid descriptor) and '
                           'word 2 is this host kernel\'s synthetic process identity '
                           'for the session owner (ProcessIdentity.pid). NOT written '
                           'to client memory and NOT derived from the guest '
                           'placeholder word'),
            'bound_pid': hex(owner_pid),
            'written_to_client_memory': False,
        },
        'reply': reply.as_record(),
    }
    return Decision(action='reply', reason=None, detail=record['detail'], reply=reply,
                    translated_words=translated, record=record)
