"""Focused object-identity and no-publication tests for contention preparation."""
import copy
import json
import unittest
from unittest import mock

import apt_contended_3ds as model
from apt_lock_3ds import ServiceMutexBacking, ServiceMutexRef
from kernel_3ds import APTServerService
from test_apt_lock import lock_backing
from test_apt_mutex import fixture as apt_fixture
from test_create_thread import fixture as thread_fixture
from thread_boot import snapshot


def fixture():
    k, runner, _ = thread_fixture(waiting=True, wait_policy='notification-infinite', three=True)
    other, h = apt_fixture()
    assert k.handles is not None and other.handles is not None and k.thread_manager is not None
    # Reuse the actual service/handle objects, with the fixture process identity.
    k.service_registry['APT:A'] = other.service_registry['APT:A']
    ref = other.handles.lookup(h)
    assert isinstance(ref, ServiceMutexRef) and k.process_identity is not None
    h = 200
    k.handles.objects[h] = ref
    ref.handle = h
    ref.owner_pid = k.process_identity.pid
    k.mutex_waits = model.PROFILE
    m = k.thread_manager
    owner, waiter = m.primary, k.thread_state
    assert waiter is not None
    backing = lock_backing(k)
    backing.holding_owner = owner
    backing.recursion = 1
    backing.priority = 48
    owner.held_mutexes.add(backing)
    m.priorities[owner.thread_id] = m.nominal_priorities[owner.thread_id] = 48
    m.priorities[waiter.thread_id] = m.nominal_priorities[waiter.thread_id] = 47
    return k, runner, h


def prepare(k, h):
    return model.prepare(k, h, 0xffffffff, 0xffffffff)


class ContendedTests(unittest.TestCase):
    def test_real_objects_read_only(self):
        k, runner, h = fixture()
        m = k.thread_manager
        assert m is not None and k.handles is not None
        backing = lock_backing(k)
        before = (copy.deepcopy(k.handles.as_record()), copy.deepcopy(m.as_record(k)),
                  snapshot(runner.uc), bytes(m.contexts[m.primary.thread_id]))
        p = prepare(k, h)
        self.assertTrue(p['ok'], p)
        self.assertIs(p['owner'], m.primary)
        self.assertIs(p['waiter'], k.thread_state)
        self.assertIs(p['backing'], backing)
        self.assertIs(p['selected_ready'], m.primary)
        self.assertEqual((p['owner_effective_before'], p['mutex_priority_after'], p['owner_effective_after']), (48, 47, 47))
        self.assertEqual(before, (k.handles.as_record(), m.as_record(k), snapshot(runner.uc),
                                  bytes(m.contexts[m.primary.thread_id])))

    def test_rejections(self):
        variants = ('timeout', 'thumb', 'none', 'old', 'wrongkind', 'closed', 'foreign', 'self', 'noowner',
                    'recursive', 'notrunning', 'notready', 'epoch', 'priority', 'ready', 'duplicate')
        for variant in variants:
            with self.subTest(variant=variant):
                k, _, h = fixture()
                m = k.thread_manager
                assert m is not None and k.handles is not None and k.thread_state is not None
                b = lock_backing(k)
                low, mode = 0xffffffff, 'arm'
                if variant == 'timeout': low = 0
                elif variant == 'thumb': mode = 'thumb'
                elif variant == 'none': k.mutex_waits = 'none'
                elif variant == 'old': k.mutex_waits = 'apt-unlocked'
                elif variant == 'wrongkind': h = 0
                elif variant == 'closed':
                    ref = k.handles.lookup(h)
                    assert isinstance(ref, ServiceMutexRef)
                    ref.closed = True
                elif variant == 'foreign':
                    backend = k.service_registry['APT:A'].transport.server_backend
                    assert isinstance(backend, APTServerService)
                    backend.lock = ServiceMutexBacking()
                elif variant == 'self': b.holding_owner = k.thread_state
                elif variant == 'noowner': b.holding_owner = None
                elif variant == 'recursive': b.recursion = 2
                elif variant == 'notrunning': m.status[k.thread_state.thread_id] = 'Ready'
                elif variant == 'notready': m.status[m.primary.thread_id] = 'WaitSynchAny'
                elif variant == 'epoch': m.creation_context_archives_by_child.pop(k.thread_state.thread_id)
                elif variant == 'priority': m.priorities[k.thread_state.thread_id] = 48
                elif variant == 'ready': m.status[next(t for t in m.threads if t not in (m.primary.thread_id, k.thread_state.thread_id))] = 'Ready'
                elif variant == 'duplicate': m.waits[k.thread_state.thread_id] = object()
                self.assertFalse(model.prepare(k, h, low, 0xffffffff, mode)['ok'])


class CommitTests(unittest.TestCase):
    def test_commit_graph_and_close(self):
        k, runner, h = fixture()
        m, waiter = k.thread_manager, k.thread_state
        assert m is not None and waiter is not None and k.handles is not None
        b = lock_backing(k)
        old_wait = next(iter(m.waits.values()))
        arch = snapshot(runner.uc)
        tls = bytes(runner.uc.mem_read(m.primary.page_start, 0x1000))
        ctx = runner.uc.context_save()
        result = model.commit(k, prepare(k, h), runner.uc, ctx, arch['gpr']['pc'])
        self.assertTrue(result['ok'], result)
        wait = result['wait']
        self.assertIs(m.waits[waiter.thread_id], wait)
        self.assertIs(m.backing_waiters[b][waiter.thread_id], wait)
        self.assertIs(wait.thread, waiter)
        self.assertIs(wait.backing, b)
        self.assertIs(wait.context, ctx)
        self.assertIs(m.contexts[waiter.thread_id], ctx)
        self.assertIs(b.waiters[0], waiter)
        self.assertIn(b, waiter.pending_mutexes)
        self.assertIs(b.holding_owner, m.primary)
        self.assertEqual((b.recursion, b.priority, m.priorities[m.primary.thread_id]), (1, 47, 47))
        self.assertIn(b, m.primary.held_mutexes)
        self.assertIs(m.waits[old_wait.thread.thread_id], old_wait)
        self.assertEqual(m.status[waiter.thread_id], 'WaitSynchAny')
        self.assertFalse(wait.as_record()['result_ready'])
        self.assertFalse(wait.as_record()['timer_scheduled'])
        self.assertFalse(wait.as_record()['wake_implemented'])
        self.assertEqual(snapshot(runner.uc), arch)
        self.assertEqual(bytes(runner.uc.mem_read(m.primary.page_start, 0x1000)), tls)
        self.assertFalse(model.commit(k, prepare(k, h), runner.uc, ctx, arch['gpr']['pc'])['ok'])
        json.dumps(m.as_record(k))
        json.dumps(k.handles.as_record())
        k.handles.close(h)
        self.assertEqual(b.guest_refs, 0)
        self.assertFalse(b.destroyed)
        self.assertIs(b.waiters[0], waiter)
        self.assertIs(b.holding_owner, m.primary)
        self.assertIs(m.waits[waiter.thread_id], wait)

    def test_stale_and_foreign_and_invalid_context(self):
        for variant in ('priority', 'epoch', 'foreign', 'duplicate', 'fake_context', 'other_context'):
            with self.subTest(variant=variant):
                k, runner, h = fixture()
                m = k.thread_manager
                assert m is not None and k.thread_state is not None
                plan = prepare(k, h)
                ctx = runner.uc.context_save()
                pc = snapshot(runner.uc)['gpr']['pc']
                if variant == 'priority': m.priorities[m.primary.thread_id] = 49
                elif variant == 'epoch': m.creation_context_archives_by_child.pop(k.thread_state.thread_id)
                elif variant == 'foreign':
                    backend = k.service_registry['APT:A'].transport.server_backend
                    assert isinstance(backend, APTServerService)
                    backend.lock = ServiceMutexBacking()
                elif variant == 'duplicate': m.waits[k.thread_state.thread_id] = object()
                elif variant == 'fake_context': ctx = object()
                elif variant == 'other_context': ctx = m.contexts[m.primary.thread_id]
                before = (dict(m.waits), dict(m.priorities), lock_backing(k).priority)
                self.assertFalse(model.commit(k, plan, runner.uc, ctx, pc)['ok'])
                self.assertEqual(before, (m.waits, m.priorities, lock_backing(k).priority))

    def test_rollback_all_published_fields(self):
        for stage in ('relations', 'priority'):
            with self.subTest(stage=stage):
                k, runner, h = fixture()
                m, waiter = k.thread_manager, k.thread_state
                assert m is not None and waiter is not None
                b = lock_backing(k)
                before = (dict(m.waits), dict(m.backing_waiters), dict(m.contexts), dict(m.status),
                          dict(m.priorities), list(m.mutex_reschedules), b.waiters,
                          set(waiter.pending_mutexes), b.priority, snapshot(runner.uc))
                def fault(point, injected_stage=stage):
                    if point == injected_stage:
                        raise RuntimeError('injected')
                ctx = runner.uc.context_save()
                with mock.patch.object(model, '_checkpoint', side_effect=fault):
                    result = model.commit(k, prepare(k, h), runner.uc, ctx, before[-1]['gpr']['pc'])
                self.assertEqual(result['reason'], 'commit_rolled_back')
                self.assertTrue(result['restoration_confirmed'])
                self.assertEqual(before, (m.waits, m.backing_waiters, m.contexts, m.status,
                                          m.priorities, m.mutex_reschedules, b.waiters,
                                          waiter.pending_mutexes, b.priority, snapshot(runner.uc)))


if __name__ == '__main__':
    unittest.main()
