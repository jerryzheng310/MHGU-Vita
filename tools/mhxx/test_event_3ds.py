import unittest

import event_3ds
import resource_3ds


class ApplicationEventModelTests(unittest.TestCase):
    def test_lifecycle_and_multiple_refs(self):
        app = resource_3ds.ResourceLimit(0, 0x5000000, 'test')
        registry = event_3ds.ApplicationEventRegistry(app)
        backing = event_3ds.ApplicationEventBacking(registry, 1)
        first = event_3ds.EventRef(backing, 0, 0)
        second = event_3ds.EventRef(backing, 0, 0)
        backing.guest_refs = 2  # stand-in for two internal handle-table bindings
        registry.publish(backing)
        self.assertEqual((registry.as_record()['current'], backing.reset_type, backing.signaled),
                         (1, 'OneShot', False))
        first.close()
        self.assertEqual(backing.guest_refs, 1)
        self.assertFalse(backing.destroyed)
        second.close()
        self.assertEqual(registry.as_record()['current'], 0)
        self.assertTrue(backing.destroyed)
        with self.assertRaises(ValueError):
            second.close()

    def test_application_category_and_capacity(self):
        with self.assertRaises(ValueError):
            event_3ds.ApplicationEventRegistry(resource_3ds.ResourceLimit(1, 0x1000, 'test'))
        registry = event_3ds.ApplicationEventRegistry(resource_3ds.ResourceLimit(0, 0x1000, 'test'))
        for _ in range(32):
            backing = event_3ds.ApplicationEventBacking(registry, 1)
            backing.guest_refs = 1
            registry.publish(backing)
        extra = event_3ds.ApplicationEventBacking(registry, 1)
        extra.guest_refs = 1
        with self.assertRaises(ValueError):
            registry.publish(extra)
        self.assertEqual(registry.as_record()['current'], 32)


if __name__ == '__main__':
    unittest.main()
