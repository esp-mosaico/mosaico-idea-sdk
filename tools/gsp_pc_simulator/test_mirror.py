import json
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from mirror import ProjectMirror, device_online, discover_project_mirror


class MirrorTests(unittest.TestCase):
    framework = Path('/tmp/framework')
    product = Path('/tmp/pillowstar')

    def discovery(self, devices, project=None, reachable=True):
        status = {'reachable': reachable,
                  'session': {'project_path': str(project or self.product),
                              'url': 'http://127.0.0.1:57527'},
                  'device_ids': devices}
        result = SimpleNamespace(returncode=0, stdout=json.dumps(status))
        with patch('mirror.subprocess.run', return_value=result) as run:
            value = discover_project_mirror(self.framework, self.product)
            command = run.call_args.args[0]
            self.assertLess(command.index('--json'), command.index('iris'))
            self.assertEqual(command[command.index('--project') + 1], str(self.product))
            return value

    def test_resolves_the_product_gateway(self):
        self.assertEqual(self.discovery(['target']), ('http://127.0.0.1:57527', 'target'))

    def test_never_selects_another_project_or_ambiguous_device(self):
        self.assertIsNone(self.discovery(['target'], Path('/tmp/other')))
        self.assertIsNone(self.discovery(['one', 'two']))
        self.assertIsNone(self.discovery([]))
        self.assertIsNone(self.discovery(['target'], reachable=False))

    def test_refreshes_after_a_device_arrives_or_gateway_restarts(self):
        with patch('mirror.time.monotonic', side_effect=[0, 1, 3, 6]), \
             patch('mirror.discover_project_mirror', side_effect=[None, ('http://a', 'target'), ('http://b', 'target')]) as discover:
            binding = ProjectMirror(self.framework, self.product)
            self.assertIsNone(binding.resolve())
            self.assertIsNone(binding.resolve())
            self.assertEqual(binding.resolve(), ('http://a', 'target'))
            self.assertEqual(binding.resolve(), ('http://b', 'target'))
            self.assertEqual(discover.call_count, 3)

    def test_explicit_binding_does_not_switch_devices(self):
        with patch('mirror.discover_project_mirror') as discover:
            binding = ProjectMirror(self.framework, self.product, 'http://a/', 'selected')
            self.assertEqual(binding.resolve(), ('http://a', 'selected'))
            discover.assert_not_called()

    def test_online_uses_live_presence_and_staleness(self):
        self.assertTrue(device_online({'state': 'busy', 'present': False, 'stale': False}))
        self.assertTrue(device_online({'state': 'idle', 'present': False, 'stale': False}))
        self.assertFalse(device_online({'state': 'busy', 'present': True, 'stale': True}))
        self.assertFalse(device_online({'state': 'offline', 'present': False, 'stale': False}))
        self.assertFalse(device_online({}))
        self.assertTrue(device_online({'present': True, 'stale': False}))
        self.assertFalse(device_online({'present': False}))
        self.assertFalse(device_online({'present': True, 'stale': True}))
        self.assertFalse(device_online({'connected': False}))


if __name__ == '__main__':
    unittest.main()
