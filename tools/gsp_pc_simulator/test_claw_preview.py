"""Exercise the preview HTTP contract without hardware or third-party services."""
import io
import json
import unittest
from pathlib import Path
from types import SimpleNamespace

from claw_preview import ClawPreview


class PreviewTests(unittest.TestCase):
    def setUp(self):
        self.commands = []
        self.preview = ClawPreview(Path(__file__).resolve().parents[2], SimpleNamespace(send=self.commands.append))

    def request(self, method, path, data=None, token=None):
        raw = data if isinstance(data, bytes) else json.dumps(data or {}).encode()
        response = []
        headers = {'Content-Length': str(len(raw))}
        if token:
            headers['Authorization'] = 'Bearer ' + token
        handler = SimpleNamespace(command=method, path=path, headers=headers, rfile=io.BytesIO(raw),
                                  _json=lambda code, value: response.append((code, value)),
                                  _send=lambda code, kind, value: response.append((code, value)))
        self.assertTrue(self.preview.handle(handler))
        return response[0]

    def pair(self):
        self.assertEqual(self.request('POST', '/api/esp-claw/pairing/start')[0], 200)
        self.assertTrue(self.commands[-1].startswith('pairing '))
        code, result = self.request('POST', '/api/esp-claw/pairing/confirm', {'code': self.preview.code})
        self.assertEqual(code, 200)
        return result['token']

    def test_web_uses_original_bundle_with_explicit_preview_notice(self):
        code, html = self.request('GET', '/claw')
        self.assertEqual(code, 200)
        self.assertIn('模拟器 · 配置和文件'.encode(), html)
        self.assertIn(b'mosaico.claw.pairing-token', html)

    def test_provider_pairing_and_restart(self):
        self.assertEqual(self.request('POST', '/api/esp-claw/provider', {'provider': 'claw'})[0], 401)
        token = self.pair()
        self.assertEqual(self.request('POST', '/api/esp-claw/provider', {'provider': 'unknown'}, token)[0], 400)
        self.assertEqual(self.request('POST', '/api/esp-claw/provider', {'provider': 'claw'}, token)[0], 200)
        self.assertTrue(self.request('GET', '/api/esp-claw/provider')[1]['restart_required'])
        self.assertEqual(self.request('POST', '/api/restart', token=token)[0], 200)
        state = self.request('GET', '/api/esp-claw/provider')[1]
        self.assertEqual(state['active_provider'], 'claw')
        self.assertFalse(state['restart_required'])
        self.assertEqual(self.request('POST', '/api/config', {}, token)[0], 401)

    def test_config_files_and_isolation(self):
        token = self.pair()
        self.request('POST', '/api/config', {'llm_model': 'preview-model'}, token)
        self.assertEqual(self.request('GET', '/api/config', token=token)[1]['llm_model'], 'preview-model')
        self.assertEqual(self.request('POST', '/api/files/mkdir', {'path': '/test'}, token)[0], 200)
        self.assertEqual(self.request('POST', '/api/files/upload?path=/test/a.md', b'preview', token)[0], 200)
        self.assertEqual(self.request('GET', '/files/test/a.md', token=token), (200, b'preview'))
        self.assertEqual(self.request('DELETE', '/api/files?path=/test', token=token)[0], 400)
        self.assertEqual(self.request('DELETE', '/api/files?path=/test&recursive=1', token=token)[0], 200)
        self.assertEqual(self.request('GET', '/files/test/a.md', token=token)[0], 404)
        self.assertEqual(self.request('POST', '/api/files/upload?path=/../real-file', b'bad', token)[0], 400)
        self.assertEqual(self.request('POST', '/api/webim/send', {'text': 'hello'}, token)[0], 501)
        self.assertFalse(self.request('GET', '/api/webim/status', token=token)[1]['bound'])


if __name__ == '__main__':
    unittest.main()
