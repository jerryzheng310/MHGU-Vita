"""Deferred (stopped-engine) transactions for the typed ``fs:USER`` lifecycle.

This is the ``fs:USER`` face of the shared engine in :mod:`ndm_service_boot`: the
endpoint descriptor ``service_endpoint_3ds.ENDPOINT_FS_USER`` selects the service
name, the record kinds, the pending-slot names, the kernel backend attribute
(``kernel.fs_user_backend``), the bounded history (``runner.fs_user_service_records``)
and the fail-closed reason prefix (``fs_user_``).  The engine's own steps are
UNCHANGED for the accepted ``ndm:u`` endpoint, which keeps its exact kinds,
records and guards.

Flow (identical to the accepted deferred design):

1. ``request`` runs INSIDE the real SVC 0x32 hook and is READ-ONLY: it re-runs
   :func:`service_handles_3ds.prepare` (pure), proves the live trap / srv session
   / ACL slot / fully guest-known 20-byte request / TLS slot scene, freezes the
   strong roots and stops the engine.  No session, no namespace entry and no
   guest byte is created here.
2. ``apply_transition`` runs OUTSIDE ``emu_start`` and performs the ONE real
   action: connect a real ClientSession/ServerSession pair that inherits the ONE
   shared :class:`kernel_3ds.FsUserBackend`, allocate the real monotonic handle,
   write the real 16-byte MOVE reply ``[0x50042, 0, 0x10, h]``, read it back,
   mark the kernel-written TLS bytes, set ``R0 = 0`` / ``PC = trap + 4``, then
   charge the completion counters exactly once.  A close performs the real
   handle close, the transport slot release (``active_sessions - 1``) and the
   server-map / typed-ref removal.
3. Any failure after the ``pre`` boundary is fully rolled back (model fields,
   containers, ``_next_handle``, counters, the 16 guest bytes and the real CPU /
   CP15 state) and the verdict is ``transaction_committed = False`` only when
   that restore is confirmed, otherwise ``None``.  These internal categories are
   NOT platform stops: ``main()`` reports them as tool errors (exit 2).
4. On success ONE bounded record (``<= 8``) is appended with a fresh post /
   final readback and the strong native observer of the real srv helper bytes.

No FS business command is ever answered here and no FSInitialize / archive /
RomFS / file I/O exists in this module.
"""
from __future__ import annotations

import ndm_service_boot as engine
import service_endpoint_3ds

ENDPOINT = service_endpoint_3ds.ENDPOINT_FS_USER
KIND_GET = ENDPOINT.kind_get
KIND_CLOSE = ENDPOINT.kind_close
KINDS = (KIND_GET, KIND_CLOSE)
RECORD_CAPACITY = engine.RECORD_CAPACITY
MAX_RECORD_BYTES = engine.MAX_RECORD_BYTES


def is_fs_user_plan(kernel, plan) -> bool:
    """True only for the LIVE registered ``fs:USER`` endpoint of this profile."""
    return engine.is_service_plan(kernel, plan, ENDPOINT)


def request(runner, uc, pc, raw, mode, size, rec, answer, session) -> None:
    """Read-only hook proof for ``srv:`` command 5 on ``fs:USER``; then stop."""
    engine.request(runner, uc, pc, raw, mode, size, rec, answer, session)


def request_close(runner, uc, pc, raw, mode, size, handle) -> bool:
    """Defer an SVC 0x23 close of an owned ``fs:USER`` session; True when deferred."""
    return engine.request_close(runner, uc, pc, raw, mode, size, handle)


def apply_transition(runner, uc, pending=None):
    """Stopped-engine transaction for one deferred ``fs:USER`` action."""
    pending = pending if pending is not None else (
        getattr(runner, ENDPOINT.pending_get, None)
        or getattr(runner, ENDPOINT.pending_close, None))
    return engine.apply_transition(runner, uc, pending)


def observe(runner, uc, pc, size) -> None:
    """Per-code-hook native witness (shared registry; endpoint-tagged bindings)."""
    engine.observe(runner, uc, pc, size)


def binding_count(runner) -> int:
    return engine.binding_count(runner)


def record(runner) -> dict | None:
    """The bounded ``fs:USER`` transaction history of this run (or None)."""
    return engine.record(runner, ENDPOINT)
