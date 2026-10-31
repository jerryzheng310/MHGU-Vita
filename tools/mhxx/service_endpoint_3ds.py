"""Endpoint descriptors for the deferred SM service-handle lifecycle engine.

One object describes EVERY service-specific fact the shared stopped-engine
transaction engine (:mod:`ndm_service_boot`) needs:

  * the SM service name and the registry descriptor name,
  * the two record kinds (get/close) and the fail-closed reason PREFIX,
  * the runner attribute that holds the bounded transaction history and the
    ``_pending_*`` attribute the stopped engine reads back,
  * the kernel attribute that owns the ONE shared backend object and the typed
    backend class that attribute must hold,
  * the profile predicate (a superset-aware helper, never ``==`` on one name).

The two endpoints modeled today are ``ndm:u`` (the accepted, unchanged one) and
``fs:USER`` (this round's registration + session lifecycle).  Both hit the SAME
real srv: GetServiceHandle helper and therefore share one engine; the engine
never guesses an endpoint from a name string, it only accepts a plan whose entry
is the registered endpoint of the descriptor that was selected.
"""
from __future__ import annotations

import service_handles_3ds


class ServiceEndpoint:
    """Data-only description of one typed SM endpoint (see module docstring)."""

    def __init__(self, *, name: str, service_name: str, kind_get: str, kind_close: str,
                 pending_get: str, pending_close: str, records_attr: str,
                 backend_attr: str, backend_class: str, profile_enabled) -> None:
        self.name = name
        self.service_name = service_name
        self.kind_get = kind_get
        self.kind_close = kind_close
        self.pending_get = pending_get
        self.pending_close = pending_close
        self.records_attr = records_attr
        self.backend_attr = backend_attr
        self.backend_class = backend_class
        self.profile_enabled = profile_enabled

    def reason(self, suffix: str) -> str:
        """``fs_user_get_capacity_changed`` style reason; the prefix is the endpoint."""
        return f'{self.name}_{suffix}'

    @property
    def stale_reason(self) -> str:
        """Stale-plan refusal of this endpoint (keeps the published NDM wording)."""
        return f'stale_{self.name}_transaction_plan'

    @property
    def transactions_key(self) -> str:
        return f'{self.name}_service_transactions'

    @property
    def report_key(self) -> str:
        return f'{self.name}_service'

    def kinds(self) -> tuple[str, str]:
        return (self.kind_get, self.kind_close)

    def enabled(self, profile: str | None) -> bool:
        return bool(self.profile_enabled(profile))

    def backend_of(self, kernel):
        return getattr(kernel, self.backend_attr, None)

    def backend_type(self):
        import kernel_3ds  # local import: kernel_3ds imports this module chain
        return getattr(kernel_3ds, self.backend_class)

    def matches(self, kernel, entry) -> bool:
        """True only for the LIVE registered endpoint of this descriptor."""
        if kernel is None or entry is None:
            return False
        if not self.enabled(getattr(kernel, 'service_handles', None)):
            return False
        if kernel.service_registry.get(self.service_name) is not entry:
            return False
        if entry.descriptor.get('service_name') != self.service_name:
            return False
        backend = entry.transport.server_backend
        return (isinstance(backend, self.backend_type())
                and backend is self.backend_of(kernel)
                and getattr(backend, 'service_name', None) == self.service_name)

    def record(self) -> dict:
        return {'name': self.name, 'service_name': self.service_name,
                'record_kinds': list(self.kinds()),
                'reason_prefix': self.name + '_',
                'records_attribute': self.records_attr,
                'kernel_backend_attribute': self.backend_attr,
                'backend_class': self.backend_class,
                'profile_enabled': (self.profile_enabled.__name__
                                    if hasattr(self.profile_enabled, '__name__') else None)}


ENDPOINT_NDM = ServiceEndpoint(
    name='ndm', service_name='ndm:u',
    kind_get='ndm_get_service_handle', kind_close='ndm_close_client_session',
    pending_get='_pending_ndm_get', pending_close='_pending_ndm_close',
    records_attr='ndm_service_records', backend_attr='ndm_backend',
    backend_class='NdmUserBackend', profile_enabled=service_handles_3ds.ndm_enabled)

ENDPOINT_FS_USER = ServiceEndpoint(
    name='fs_user', service_name='fs:USER',
    kind_get='fs_user_get_service_handle', kind_close='fs_user_close_client_session',
    pending_get='_pending_fs_user_get', pending_close='_pending_fs_user_close',
    records_attr='fs_user_service_records', backend_attr='fs_user_backend',
    backend_class='FsUserBackend', profile_enabled=service_handles_3ds.fs_user_enabled)

ENDPOINTS = (ENDPOINT_NDM, ENDPOINT_FS_USER)


def endpoint_by_name(name: str) -> ServiceEndpoint:
    for endpoint in ENDPOINTS:
        if endpoint.name == name:
            return endpoint
    raise KeyError(name)


def endpoint_for_plan(kernel, plan) -> ServiceEndpoint | None:
    """The endpoint whose LIVE registry entry is this plan's entry (never guessed)."""
    entry = getattr(plan, 'entry', None)
    if kernel is None or entry is None:
        return None
    for endpoint in ENDPOINTS:
        if endpoint.matches(kernel, entry):
            return endpoint
    return None
