"""Real-object read-only release planning; no original game is executed."""
import unittest

import apt_contended_boot as boot
import apt_release_3ds as model
import thread_boot
from apt_lock_3ds import ServiceMutexBacking, ServiceMutexRef
from kernel_3ds import APTServerService
from test_apt_contended_boot import fixture as contended_fixture
from test_apt_lock import lock_backing
from unicorn import arm_const as arm


def fixture():
    k, runner = contended_fixture()
    pc = runner.uc.reg_read(arm.UC_ARM_REG_PC)
    assert boot.request(runner, runner.uc, pc, bytes.fromhex('240000ef'), 'arm', 4)['ok']
    assert boot.apply_transition(runner, runner.uc)['ok']
    return k, runner, 200


def snapshot(k, runner):
    m = k.thread_manager
    b = lock_backing(k)
    return (thread_boot.snapshot(runner.uc), bytes(runner.uc.mem_read(m.primary.page_start, 0x1000)),
            tuple((tid, id(t), m.status[tid], m.priorities[tid], m.nominal_priorities[tid],
                   frozenset(t.held_mutexes), frozenset(t.pending_mutexes)) for tid, t in m.threads.items()),
            tuple((tid, id(w)) for tid, w in m.waits.items()),
            tuple((id(backing), tuple((tid, id(w)) for tid, w in waits.items()))
                  for backing, waits in m.backing_waiters.items()),
            tuple((tid, id(ctx), bytes(ctx)) for tid, ctx in m.contexts.items()),
            tuple((h, id(ref), ref.closed, id(getattr(ref, 'backing', None)))
                  for h, ref in k.handles.objects.items()),
            id(b.holding_owner), b.recursion, b.priority, b.guest_refs,
            tuple(id(t) for t in b.waiters))


class ReleasePrepareTests(unittest.TestCase):
    def test_real_objects_and_priority(self):
        k, runner, h = fixture()
        m = k.thread_manager
        assert m is not None and k.handles is not None
        b = lock_backing(k)
        before = snapshot(k, runner)
        p = model.prepare(k, h)
        self.assertTrue(p['ok'], p)
        self.assertIs(p['owner'], m.primary)
        self.assertIs(p['waiter'], b.waiters[0])
        self.assertIs(p['ref'], k.handles.lookup(h))
        self.assertIs(p['backing'], b)
        self.assertIs(p['wait'], m.waits[p['waiter'].thread_id])
        self.assertIs(p['waiter_context'], p['wait'].context)
        self.assertIs(p['owner_context_archive'], m.contexts[m.primary.thread_id])
        self.assertEqual((p['owner_effective_before'], p['owner_effective_after'],
                          p['waiter_effective_after'], p['mutex_priority_after']), (47, 48, 47, 63))
        self.assertFalse(p['result_ready'])
        self.assertEqual(before, snapshot(k, runner))

    def test_rejects_without_side_effects(self):
        variants = ('foreign', 'closed', 'wrongowner', 'rec0', 'rec2', 'multiple', 'ready',
                    'context', 'mismatch', 'priority', 'stale', 'mode', 'size', 'waitresult',
                    'missing_pending', 'wrong_handle', 'extra_held')
        for variant in variants:
            with self.subTest(variant=variant):
                k, runner, h = fixture()
                m, b = k.thread_manager, lock_backing(k)
                assert m is not None and k.handles is not None
                waiter = b.waiters[0]
                wait = m.waits[waiter.thread_id]
                mode, size = 'arm', 4
                if variant == 'foreign':
                    backend = k.service_registry['APT:A'].transport.server_backend
                    assert isinstance(backend, APTServerService)
                    backend.lock = ServiceMutexBacking()
                elif variant == 'closed':
                    ref = k.handles.lookup(h)
                    assert isinstance(ref, ServiceMutexRef)
                    ref.closed = True
                elif variant == 'wrongowner': b.holding_owner = waiter
                elif variant == 'rec0': b.recursion = 0
                elif variant == 'rec2': b.recursion = 2
                elif variant == 'multiple': b.waiters = (waiter, waiter)
                elif variant == 'ready': m.status[next(t for t in m.threads if t not in (m.primary.thread_id, waiter.thread_id))] = 'Ready'
                elif variant == 'context': m.contexts.pop(waiter.thread_id)
                elif variant == 'mismatch': wait.backing = ServiceMutexBacking()
                elif variant == 'priority':
                    m.nominal_priorities[m.primary.thread_id] = 47
                elif variant == 'stale': m.creation_context_archives_by_child.pop(waiter.thread_id)
                elif variant == 'mode': mode = 'thumb'
                elif variant == 'size': size = 2
                elif variant == 'waitresult': wait.result_ready = True
                elif variant == 'missing_pending': waiter.pending_mutexes.clear()
                elif variant == 'wrong_handle': h = 0
                elif variant == 'extra_held': m.primary.held_mutexes.add(ServiceMutexBacking())
                before = snapshot(k, runner)
                result = model.prepare(k, h, mode, size)
                self.assertFalse(result['ok'], result)
                self.assertEqual(before, snapshot(k, runner))


if __name__ == '__main__':
    unittest.main()
