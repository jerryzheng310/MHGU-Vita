"""Host-side retention for event backings held by an active multi-object wait.

This is NOT a guest reference, NOT a handle and NOT a resource quota: it only
records, inside this host model, that an active WaitSynchronizationN wait state
still strongly references the backing.  While retained, closing the reference or
changing the event state must fail closed because no group wake/release path
exists in this round.
"""
from __future__ import annotations

from weakref import WeakKeyDictionary

_retained: WeakKeyDictionary = WeakKeyDictionary()


def count(backing) -> int:
    try:
        return _retained.get(backing, 0)
    except TypeError:
        return 0


def retained(backing) -> bool:
    return count(backing) > 0


def retain(backing, amount=1) -> int:
    value = count(backing) + amount
    _retained[backing] = value
    return value


def release(backing, amount=1) -> int:
    value = count(backing) - amount
    if value <= 0:
        _retained.pop(backing, None)
        return 0
    _retained[backing] = value
    return value


def restore(backing, value: int) -> None:
    if value <= 0:
        _retained.pop(backing, None)
    else:
        _retained[backing] = value
